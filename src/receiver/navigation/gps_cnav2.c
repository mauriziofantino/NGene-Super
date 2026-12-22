/** @file gps_cnav2.c @brief IS-GPS-800J BCH, deinterleaving, binary LDPC and CRC. */
#include "ngene/gps_cnav2.h"
#include "receiver/navigation/gps_cnav2_matrix.h"
#include <math.h>
#include <string.h>

#define SF2_LENGTH 600u
#define SF3_LENGTH 274u
#define LDPC_SWEEPS 48u

static unsigned Parity(unsigned value)
{
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return value & 1u;
}

int NgGpsCnav2Toi(const float symbols[NG_GPS_CNAV2_TOI_SYMBOLS], int inverted, unsigned *toi)
{
    if (!symbols || !toi) {
        return NG_ERROR;
    }
    uint64_t received = 0;
    for (unsigned index = 0; index < NG_GPS_CNAV2_TOI_SYMBOLS; ++index) {
        if (!isfinite(symbols[index])) {
            return NG_ERROR;
        }
        received = (received << 1) | (unsigned)((symbols[index] < 0) != (inverted != 0));
    }
    unsigned best = 3, selected = 0;
    int unique = 0;
    for (unsigned candidate = 0; candidate < 400; ++candidate) {
        unsigned state = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            state = (state << 1) | ((candidate >> bit) & 1u);
        }
        const unsigned msb = candidate >> 8;
        uint64_t code = msb;
        for (unsigned bit = 1; bit < NG_GPS_CNAV2_TOI_SYMBOLS; ++bit) {
            code = (code << 1) | ((state & 1u) ^ msb);
            state = (state >> 1) | (Parity(state & 0x9fu) << 7);
        }
        uint64_t errors = received ^ code;
        unsigned distance = 0;
        while (errors) {
            errors &= errors - 1;
            ++distance;
        }
        if (distance < best) {
            best = distance;
            selected = candidate;
            unique = 1;
        } else if (distance == best) {
            unique = 0;
        }
    }
    if (!unique) {
        return NG_END;
    }
    *toi = selected;
    return NG_OK;
}

static int CrcAndPack(const float *beliefs, unsigned length, uint8_t *payload)
{
    uint32_t crc = 0;
    unsigned ones = 0;
    uint8_t packed[75] = {0};
    for (unsigned index = 0; index < length; ++index) {
        const unsigned bit = beliefs[index] < 0;
        const unsigned feedback = (crc >> 23) ^ bit;
        crc = ((crc << 1) & 0xffffffu) ^ (feedback ? 0x864cfbu : 0);
        packed[index / 8] |= (uint8_t)(bit << (7 - index % 8));
        ones += bit;
    }
    if (crc || !ones || ones == length) {
        return 0;
    }
    memcpy(payload, packed, (length + 7) / 8);
    return 1;
}

/** Layered normalized min-sum, with syndrome checked before accepting a codeword. */
static int Decode(const float *symbols, unsigned length, const uint16_t *rows,
                  const uint16_t *columns, uint8_t *payload)
{
    float beliefs[2 * SF2_LENGTH], messages[sizeof(sf2Columns) / sizeof(sf2Columns[0])] = {0};
    memcpy(beliefs, symbols, 2 * length * sizeof(*beliefs));
    for (unsigned sweep = 0; sweep <= LDPC_SWEEPS; ++sweep) {
        unsigned syndrome = 0;
        for (unsigned row = 0; row < length; ++row) {
            unsigned bit = 0;
            for (unsigned edge = rows[row]; edge < rows[row + 1]; ++edge) {
                bit ^= beliefs[columns[edge]] < 0;
            }
            syndrome |= bit;
        }
        if (!syndrome) {
            return CrcAndPack(beliefs, length, payload);
        }
        if (sweep == LDPC_SWEEPS) {
            break;
        }
        for (unsigned row = 0; row < length; ++row) {
            float smallest = INFINITY, next = INFINITY;
            unsigned leastEdge = rows[row], parity = 0;
            for (unsigned edge = rows[row]; edge < rows[row + 1]; ++edge) {
                const float incoming = beliefs[columns[edge]] - messages[edge];
                const float magnitude = fabsf(incoming);
                parity ^= incoming < 0;
                if (magnitude < smallest) {
                    next = smallest;
                    smallest = magnitude;
                    leastEdge = edge;
                } else if (magnitude < next) {
                    next = magnitude;
                }
            }
            for (unsigned edge = rows[row]; edge < rows[row + 1]; ++edge) {
                const unsigned column = columns[edge];
                const float incoming = beliefs[column] - messages[edge];
                const float magnitude = 0.75f * (edge == leastEdge ? next : smallest);
                messages[edge] = (parity ^ (incoming < 0)) ? -magnitude : magnitude;
                beliefs[column] = incoming + messages[edge];
            }
        }
    }
    return 0;
}

static int DecodeFrame(const float symbols[NG_GPS_CNAV2_SYMBOLS], unsigned polarities,
                       TNgGpsCnav2Frame *frame)
{
    if (!symbols || !frame) {
        return NG_ERROR;
    }
    memset(frame, 0, sizeof(*frame));
    float deinterleaved[2 * (SF2_LENGTH + SF3_LENGTH)];
    for (unsigned index = 0; index < 2 * (SF2_LENGTH + SF3_LENGTH); ++index) {
        const float symbol = symbols[NG_GPS_CNAV2_TOI_SYMBOLS + index % 46 * 38 + index / 46];
        if (!isfinite(symbol)) {
            return NG_ERROR;
        }
        deinterleaved[index] = fmaxf(-64, fminf(64, symbol));
    }
    for (int inverted = 0; inverted < 2; ++inverted) {
        TNgGpsCnav2Frame candidate = {0};
        if ((polarities & (1u << inverted)) &&
            NgGpsCnav2Toi(symbols, inverted, &candidate.toi) == NG_OK) {
            candidate.sf2Valid =
                Decode(deinterleaved, SF2_LENGTH, sf2Rows, sf2Columns, candidate.sf2);
            candidate.sf3Valid = Decode(deinterleaved + 2 * SF2_LENGTH, SF3_LENGTH, sf3Rows,
                                        sf3Columns, candidate.sf3);
            if (candidate.sf2Valid || candidate.sf3Valid) {
                if (frame->sf2Valid || frame->sf3Valid) {
                    memset(frame, 0, sizeof(*frame));
                    return NG_END;
                }
                *frame = candidate;
            }
        }
        if (!inverted) {
            for (unsigned index = 0; index < 2 * (SF2_LENGTH + SF3_LENGTH); ++index) {
                deinterleaved[index] = -deinterleaved[index];
            }
        }
    }
    return frame->sf2Valid || frame->sf3Valid ? NG_OK : NG_END;
}

int NgGpsCnav2Decode(const float symbols[NG_GPS_CNAV2_SYMBOLS], TNgGpsCnav2Frame *frame)
{
    return DecodeFrame(symbols, 3u, frame);
}

int NgGpsCnav2Push(TNgGpsCnav2Stream *stream, float prompt, uint64_t firstSample,
                   TNgGpsCnav2Frame *frame, uint64_t *frameEndSample)
{
    if (!stream || !frame || !frameEndSample || !isfinite(prompt)) {
        return NG_ERROR;
    }
    const unsigned previous =
        (stream->next + NG_GPS_CNAV2_SYNC_SYMBOLS - 1) % NG_GPS_CNAV2_SYNC_SYMBOLS;
    if (stream->count && firstSample <= stream->samples[previous]) {
        stream->count = 0;
        stream->next = 0;
    }
    stream->symbols[stream->next] = prompt;
    stream->samples[stream->next] = firstSample;
    stream->next = (stream->next + 1) % NG_GPS_CNAV2_SYNC_SYMBOLS;
    if (stream->count < NG_GPS_CNAV2_SYNC_SYMBOLS) {
        ++stream->count;
        if (stream->count < NG_GPS_CNAV2_SYNC_SYMBOLS) {
            return NG_END;
        }
    }

    float first[NG_GPS_CNAV2_TOI_SYMBOLS], following[NG_GPS_CNAV2_TOI_SYMBOLS];
    const unsigned boundary = (stream->next + NG_GPS_CNAV2_SYMBOLS) % NG_GPS_CNAV2_SYNC_SYMBOLS;
    for (unsigned index = 0; index < NG_GPS_CNAV2_TOI_SYMBOLS; ++index) {
        first[index] = stream->symbols[(stream->next + index) % NG_GPS_CNAV2_SYNC_SYMBOLS];
        following[index] = stream->symbols[(boundary + index) % NG_GPS_CNAV2_SYNC_SYMBOLS];
    }
    unsigned polarities = 0;
    for (int inverted = 0; inverted < 2; ++inverted) {
        unsigned current, next;
        if (NgGpsCnav2Toi(first, inverted, &current) == NG_OK &&
            NgGpsCnav2Toi(following, inverted, &next) == NG_OK && next == (current + 1) % 400) {
            polarities |= 1u << inverted;
        }
    }
    if (!polarities) {
        return NG_END;
    }
    float aligned[NG_GPS_CNAV2_SYMBOLS];
    for (unsigned index = 0; index < NG_GPS_CNAV2_SYMBOLS; ++index) {
        aligned[index] = stream->symbols[(stream->next + index) % NG_GPS_CNAV2_SYNC_SYMBOLS];
    }
    const int status = DecodeFrame(aligned, polarities, frame);
    if (status == NG_OK) {
        *frameEndSample = stream->samples[boundary];
    }
    return status;
}

/* The ICD numbers fields from one, with the most significant bit first. */
static uint64_t Bits(const uint8_t *payload, unsigned position, unsigned length)
{
    uint64_t result = 0;
    const unsigned start = position - 1;
    for (unsigned index = start; index < start + length; ++index) {
        result = (result << 1) | ((payload[index / 8] >> (7u - index % 8u)) & 1u);
    }
    return result;
}

static double Scaled(const uint8_t *payload, unsigned position, unsigned length, int power)
{
    const uint64_t value = Bits(payload, position, length);
    const int64_t sign = INT64_C(1) << (length - 1);
    return ldexp((double)(((int64_t)value ^ sign) - sign), power);
}

static void OrbitAndClock(const uint8_t *payload, TNgGpsSignal signal, TNgBroadcast *broadcast)
{
    const double pi = 3.14159265358979323846;
    TNgOrbit orbit = {0};
    TNgBroadcastClock clock = {0};
    orbit.health = (int)Bits(payload, 33, 1);
    orbit.sisa = (int)Scaled(payload, 34, 5, 0);
    orbit.toe = 300.0 * (double)Bits(payload, 39, 11);
    orbit.sqrtA = sqrt(26559710.0 + Scaled(payload, 50, 26, -9));
    orbit.axisRate = Scaled(payload, 76, 25, -21);
    orbit.deltaN = pi * Scaled(payload, 101, 17, -44);
    orbit.meanMotionRate = pi * Scaled(payload, 118, 23, -57);
    orbit.meanAnomaly0 = pi * Scaled(payload, 141, 33, -32);
    orbit.eccentricity = ldexp((double)Bits(payload, 174, 33), -34);
    orbit.omega = pi * Scaled(payload, 207, 33, -32);
    orbit.capitalOmega0 = pi * Scaled(payload, 240, 33, -32);
    orbit.i0 = pi * Scaled(payload, 273, 33, -32);
    orbit.capitalOmegaDot = pi * (-2.6e-9 + Scaled(payload, 306, 17, -44));
    orbit.iDot = pi * Scaled(payload, 323, 15, -44);
    orbit.capitalCis = Scaled(payload, 338, 16, -30);
    orbit.capitalCic = Scaled(payload, 354, 16, -30);
    orbit.capitalCrs = Scaled(payload, 370, 24, -8);
    orbit.capitalCrc = Scaled(payload, 394, 24, -8);
    orbit.capitalCus = Scaled(payload, 418, 21, -30);
    orbit.capitalCuc = Scaled(payload, 439, 21, -30);
    clock.toc = orbit.toe;
    clock.af[0] = Scaled(payload, 471, 26, -35);
    clock.af[1] = Scaled(payload, 497, 20, -48);
    clock.af[2] = Scaled(payload, 517, 10, -60);
    clock.tGroupDelay = Scaled(payload, 527, 13, -35);
    const unsigned iscBit = signal == NG_GPS_L1C_PILOT ? 540u : 553u;
    clock.gpsL1cIsc = Scaled(payload, iscBit, 13, -35);
    clock.gpsL1cIscValid = Bits(payload, iscBit, 13) != 4096 && Bits(payload, 527, 13) != 4096;
    broadcast->eph = orbit;
    broadcast->clk = clock;
    broadcast->subframe2Received = 1;
    broadcast->ephemeridesReceived = orbit.toe < 604800 && orbit.eccentricity <= 0.03;
}

int NgGpsCnav2Navigation(const TNgGpsCnav2Frame *frame, unsigned prn, TNgGpsSignal signal,
                         uint64_t boundarySample, TNgNavigationSnapshot *navigation)
{
    if (!frame || !navigation || !NgSatellitePrnValid(NG_CONSTELLATION_GPS, prn) ||
        (signal != NG_GPS_L1C_PILOT && signal != NG_GPS_L1C_DATA)) {
        return NG_ERROR;
    }
    if (frame->toi >= 400 || (!frame->sf2Valid && !frame->sf3Valid) ||
        (frame->sf3Valid && Bits(frame->sf3, 1, 8) != prn)) {
        return NG_END;
    }
    TNgBroadcast *broadcast = &navigation->broadcast;
    if (frame->sf2Valid) {
        const unsigned itow = (unsigned)Bits(frame->sf2, 14, 8);
        if (itow >= 84) {
            return NG_END;
        }
        const int week = (int)Bits(frame->sf2, 1, 13);
        if (broadcast->wnValid && broadcast->wn != week) {
            broadcast->ionoReceived = 0;
        }
        OrbitAndClock(frame->sf2, signal, broadcast);
        broadcast->wn = week;
        broadcast->wnValid = 1;
        broadcast->tow = (int)((7200 * itow + (frame->toi ? 18 * frame->toi : 7200)) % 604800);
        broadcast->towValid = 1;
        navigation->towSeconds = (unsigned)broadcast->tow;
        navigation->transmitTimeSeconds = broadcast->tow;
        navigation->towValid = 1;
        navigation->boundarySample = boundarySample;
    }
    if (frame->sf3Valid) {
        broadcast->subframe3Received = 1;
        navigation->subframeId = (unsigned)Bits(frame->sf3, 9, 6);
        if (navigation->subframeId == 1) {
            static const int alphaExponent[] = {-30, -27, -24, -24};
            static const int betaExponent[] = {11, 14, 16, 16};
            for (unsigned index = 0; index < 4; ++index) {
                broadcast->iono.alphaGps[index] =
                    Scaled(frame->sf3, 113 + 8 * index, 8, alphaExponent[index]);
                broadcast->iono.betaGps[index] =
                    Scaled(frame->sf3, 145 + 8 * index, 8, betaExponent[index]);
            }
            broadcast->ionoReceived = 1;
        }
    }
    broadcast->satelliteId = (int)prn;
    navigation->bitSynchronized = 1;
    navigation->validSubframes +=
        (unsigned)(frame->sf2Valid != 0) + (unsigned)(frame->sf3Valid != 0);
    return NG_OK;
}
