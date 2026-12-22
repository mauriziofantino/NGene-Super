/** @file assistance_rtcm.c @brief Convert RTCM 1019 and 1046 broadcasts to the native cache. */
#include "receiver/tracking/assistance_providers.h"
#include <math.h>

typedef struct {
    const unsigned char *payload; /**< Borrowed complete CRC-checked payload. */
    unsigned offset;              /**< Bit offset, in network order. */
} TNgRtcmBits;

/** @brief Read an unsigned field from a payload already checked for exact message length. */
static uint32_t Bits(TNgRtcmBits *reader, unsigned width)
{
    uint32_t value = 0;
    for (unsigned index = 0; index < width; ++index, ++reader->offset) {
        value =
            (value << 1) | ((reader->payload[reader->offset / 8] >> (7 - reader->offset % 8)) & 1u);
    }
    return value;
}

/** @brief Sign-extend a binary field in double precision before applying its exponent. */
static double Binary(TNgRtcmBits *reader, unsigned width, int exponent)
{
    const uint32_t bits = Bits(reader, width);
    const double value = bits & (UINT32_C(1) << (width - 1)) ? bits - ldexp(1.0, (int)width) : bits;
    return ldexp(value, exponent);
}

/** @brief Decode one complete GPS or Galileo ephemeris payload. */
static int Orbit(TNgAssistance *cache, const unsigned char *payload, unsigned bytes, double now,
                 int gpsUtc, double maxAge)
{
    TNgRtcmBits reader = {payload, 0};
    const uint32_t message = Bits(&reader, 12);
    const int gps = message == 1019;
    if ((gps && bytes != 61) || (!gps && (message != 1046 || bytes != 63))) {
        return 0;
    }
    const unsigned prn = Bits(&reader, 6);
    if (!NgSatellitePrnValid(gps ? NG_CONSTELLATION_GPS : NG_CONSTELLATION_GALILEO, prn)) {
        return 0;
    }
    const unsigned weekBits = gps ? 10 : 12;
    const unsigned week = Bits(&reader, weekBits);
    unsigned issue = gps ? 0u : Bits(&reader, 10);
    const unsigned accuracy = Bits(&reader, gps ? 4 : 8);
    if (gps) {
        (void)Bits(&reader, 2);
    }
    const double pi = 3.14159265358979323846;
    TNgAssistRecord record = {0};
    TNgBroadcast *broadcast = &record.broadcast;
    broadcast->eph.iDot = Binary(&reader, 14, -43) * pi;
    if (gps) {
        issue = Bits(&reader, 8);
    }
    const unsigned epochBits = gps ? 16 : 14;
    const unsigned epochScale = gps ? 16 : 60;
    const double toc = Bits(&reader, epochBits) * epochScale;
    broadcast->clk.af[2] = Binary(&reader, gps ? 8 : 6, gps ? -55 : -59);
    broadcast->clk.af[1] = Binary(&reader, gps ? 16 : 21, gps ? -43 : -46);
    broadcast->clk.af[0] = Binary(&reader, gps ? 22 : 31, gps ? -31 : -34);
    const unsigned clockIssue = gps ? Bits(&reader, 10) : issue;
    broadcast->eph.capitalCrs = Binary(&reader, 16, -5);
    broadcast->eph.deltaN = Binary(&reader, 16, -43) * pi;
    broadcast->eph.meanAnomaly0 = Binary(&reader, 32, -31) * pi;
    broadcast->eph.capitalCuc = Binary(&reader, 16, -29);
    broadcast->eph.eccentricity = ldexp(Bits(&reader, 32), -33);
    broadcast->eph.capitalCus = Binary(&reader, 16, -29);
    broadcast->eph.sqrtA = ldexp(Bits(&reader, 32), -19);
    const double toe = Bits(&reader, epochBits) * epochScale;
    broadcast->eph.capitalCic = Binary(&reader, 16, -29);
    broadcast->eph.capitalOmega0 = Binary(&reader, 32, -31) * pi;
    broadcast->eph.capitalCis = Binary(&reader, 16, -29);
    broadcast->eph.i0 = Binary(&reader, 32, -31) * pi;
    broadcast->eph.capitalCrc = Binary(&reader, 16, -5);
    broadcast->eph.omega = Binary(&reader, 32, -31) * pi;
    broadcast->eph.capitalOmegaDot = Binary(&reader, 24, -43) * pi;
    if (gps) {
        broadcast->clk.tGroupDelay = Binary(&reader, 8, -31);
        if (Bits(&reader, 6) || accuracy == 15 || issue != (clockIssue & 255u)) {
            return 0;
        }
    } else {
        broadcast->clk.bgd_E1E5a = Binary(&reader, 10, -32);
        broadcast->clk.bgd_E1E5b = Binary(&reader, 10, -32);
        (void)Bits(&reader, 3);
        if (Bits(&reader, 3) || accuracy == 255) {
            return 0;
        }
    }
    const double weekSeconds = 604800.0;
    const double origin = gps ? 315964800.0 : 935280000.0;
    const double modulus = (double)(1u << weekBits);
    const double currentWeek = floor((now + gpsUtc - origin) / weekSeconds);
    const double fullWeek = week + modulus * floor((currentWeek - week + modulus / 2) / modulus);
    const double reference = origin + fullWeek * weekSeconds + toc - gpsUtc;
    const double age = now - reference;
    if (fullWeek < 0 || fullWeek > 10000 || toc >= weekSeconds || toe >= weekSeconds || age < 0 ||
        age > maxAge || fabs(remainder(toc + age - toe, weekSeconds)) > maxAge ||
        broadcast->eph.sqrtA < 4000 || broadcast->eph.sqrtA > 7000 ||
        broadcast->eph.eccentricity >= 1) {
        return 0;
    }
    record.unixSeconds = reference;
    record.nativeTow = toc;
    broadcast->satelliteId = (int)prn;
    broadcast->ephemeridesReceived = 1;
    broadcast->eph.toe = toe;
    broadcast->clk.toc = toc;
    broadcast->eph.iode2 = (int)issue;
    broadcast->clk.iodc = (int)clockIssue;
    broadcast->wn = (int)fullWeek;
    broadcast->wnValid = 1;
    broadcast->iono.utcLeap = gpsUtc;
    return NgAssistanceMergeImport(cache, gps ? 0u : 1u, prn, &record);
}

/** @brief Check RTCM framing and CRC-24Q and merge supported ephemerides. */
int NgAssistanceImportRtcm(TNgAssistance *cache, const unsigned char *data, size_t length,
                           double now, int gpsUtc, double maxAge, unsigned *validFrames)
{
    int changed = 0;
    *validFrames = 0;
    for (size_t index = 0; length - index >= 6;) {
        if (data[index] != 0xd3 || (data[index + 1] & 0xfcu)) {
            ++index;
            continue;
        }
        const unsigned payload = ((unsigned)data[index + 1] << 8) | data[index + 2];
        const unsigned frame = payload + 6u;
        if (frame > length - index) {
            ++index;
            continue;
        }
        uint32_t crc = 0;
        for (unsigned byteIndex = 0; byteIndex < frame; ++byteIndex) {
            crc ^= (uint32_t)data[index + byteIndex] << 16;
            for (unsigned bitIndex = 0; bitIndex < 8; ++bitIndex) {
                crc <<= 1;
                if (crc & UINT32_C(0x1000000)) {
                    crc ^= UINT32_C(0x1864cfb);
                }
            }
        }
        if (crc) {
            ++index;
            continue;
        }
        ++*validFrames;
        if (payload >= 2) {
            changed += Orbit(cache, data + index + 3, payload, now, gpsUtc, maxAge);
        }
        index += frame;
    }
    return changed;
}
