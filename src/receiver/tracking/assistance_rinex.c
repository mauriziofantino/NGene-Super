/** @file assistance_rinex.c @brief Native RINEX broadcast orbit and clock import. */
#include "receiver/tracking/assistance_providers.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/** @brief Decode one finite 19-column RINEX number, including Fortran D exponents. */
static double Field(const char *line, size_t offset)
{
    char field[20];
    if (strlen(line) < offset + 19) {
        return NAN;
    }
    memcpy(field, line + offset, 19);
    field[19] = 0;
    for (size_t index = 0; index < 19; ++index) {
        if (field[index] == 'D' || field[index] == 'd') {
            field[index] = 'E';
        }
    }
    char *end;
    const double value = strtod(field, &end);
    if (field == end || !isfinite(value)) {
        return NAN;
    }
    while (isspace((unsigned char)*end)) {
        ++end;
    }
    return *end == 0 ? value : NAN;
}

/** @brief Convert a civil epoch to Unix seconds in its native time scale. */
static double Epoch(const char *line)
{
    int year, hour, minute, second;
    unsigned month, day;
    int end = 0;
    if (sscanf(line + 4, "%4d %2u %2u %2d %2d %2d%n", &year, &month, &day, &hour, &minute, &second,
               &end) != 6 ||
        end != 19 || year < 1980 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) {
        return NAN;
    }
    static const unsigned monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day > monthDays[month - 1] + (month == 2 && year % 4 == 0)) {
        return NAN;
    }
    year -= month <= 2;
    const int era = year / 400;
    const unsigned yearOfEra = (unsigned)(year - era * 400);
    const unsigned shiftedMonth = month > 2 ? month - 3 : month + 9;
    const unsigned dayOfEra =
        yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + (153 * shiftedMonth + 2) / 5 + day - 1;
    const double days = era * 146097 + (double)dayOfEra - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

/** @brief Check an integer broadcast field before converting untrusted text to C integers. */
static int UnsignedField(double value, unsigned maximum)
{
    return isfinite(value) && value >= 0 && value <= maximum && floor(value) == value;
}

/** @brief Import a complete supported ephemeris with matching orbit and clock issue. */
static int Ephemeris(TNgAssistance *cache, char lines[10][256], unsigned count, int bank,
                     unsigned prn, double now, int gpsUtc)
{
    if (count < (bank == 2 ? 10u : 7u) || !NgSatellitePrnValid((TNgConstellation)(bank + 1), prn)) {
        return 0;
    }
    static const double epochs[] = {315964800, 935280000, 1136073600};
    const int leap = gpsUtc - (bank == 2 ? 14 : 0);
    const double native = Epoch(lines[0]);
    const double reference = native - leap;
    const double age = now - reference;
    /* Keep historical GPS/Galileo records for a first search only. The PVT
     * consumer still ages the UTC reference, toe and toc independently. */
    const double limit = bank == 2 ? 7200.0 : NG_ACQUISITION_ORBIT_AGE;
    if (!isfinite(native) || native < epochs[bank] || age < 0 || age > limit) {
        return 0;
    }
    const double week = floor((native - epochs[bank]) / 604800.0);
    const double toc = native - epochs[bank] - week * 604800.0;
    double row[9][4] = {{0}};
    for (unsigned rowIndex = 0; rowIndex + 1 < count; ++rowIndex) {
        for (unsigned column = 0; column < 4; ++column) {
            row[rowIndex][column] = Field(lines[rowIndex + 1], 4 + 19 * column);
        }
    }
    const double issue = bank == 2 ? row[8][3] : row[0][0];
    const double clockIssue = bank == 2 ? row[7][3] : bank == 0 ? row[5][3] : issue;
    const double health = bank == 2 ? row[7][1] : row[5][1];
    if (!UnsignedField(issue, 1023) || !UnsignedField(clockIssue, 1023) ||
        !UnsignedField(health, 1023)) {
        return 0;
    }
    if (bank == 1) {
        if (!UnsignedField(row[4][1], 1023) || !((unsigned)row[4][1] & 1u) ||
            ((unsigned)health & 7u)) {
            return 0;
        }
    } else if (health != 0 || (unsigned)issue != ((unsigned)clockIssue & 255u) ||
               (bank == 2 && ((row[4][2] != 2 && row[4][2] != 3) || row[7][2] != 0))) {
        return 0;
    }
    const double toe = row[2][0];
    if (!isfinite(toe) || toe < 0 || toe >= 604800 ||
        fabs(remainder(toc + age - toe, 604800)) > limit ||
        (age > 7200 && fabs(remainder(toc - toe, 604800)) > 7200)) {
        return 0;
    }
    TNgAssistRecord record = {0};
    TNgBroadcast *broadcast = &record.broadcast;
    broadcast->eph.toe = toe;
    broadcast->clk.toc = toc;
    double *const destination[] = {&broadcast->eph.capitalCrs,
                                   &broadcast->eph.deltaN,
                                   &broadcast->eph.meanAnomaly0,
                                   &broadcast->eph.capitalCuc,
                                   &broadcast->eph.eccentricity,
                                   &broadcast->eph.capitalCus,
                                   &broadcast->eph.sqrtA,
                                   &broadcast->eph.capitalCic,
                                   &broadcast->eph.capitalOmega0,
                                   &broadcast->eph.capitalCis,
                                   &broadcast->eph.i0,
                                   &broadcast->eph.capitalCrc,
                                   &broadcast->eph.omega,
                                   &broadcast->eph.capitalOmegaDot,
                                   &broadcast->eph.iDot,
                                   &broadcast->clk.af[0],
                                   &broadcast->clk.af[1],
                                   &broadcast->clk.af[2],
                                   &broadcast->clk.tGroupDelay,
                                   &broadcast->clk.bgd_E1E5a,
                                   &broadcast->clk.bgd_E1E5b,
                                   &broadcast->eph.axisRate,
                                   &broadcast->eph.meanMotionRate,
                                   &broadcast->clk.beidouDataIsc,
                                   &broadcast->clk.beidouB2aTgd};
    const double source[] = {row[0][1],
                             row[0][2],
                             row[0][3],
                             row[1][0],
                             row[1][1],
                             row[1][2],
                             row[1][3],
                             row[2][1],
                             row[2][2],
                             row[2][3],
                             row[3][0],
                             row[3][1],
                             row[3][2],
                             row[3][3],
                             row[4][0],
                             Field(lines[0], 23),
                             Field(lines[0], 42),
                             Field(lines[0], 61),
                             bank == 0   ? row[5][2]
                             : bank == 2 ? row[6][2]
                                         : 0,
                             bank == 1 ? row[5][2] : 0,
                             bank == 1 ? row[5][3] : 0,
                             bank == 2 ? row[0][0] : 0,
                             bank == 2 ? row[4][1] : 0,
                             bank == 2 ? row[6][0] : 0,
                             bank == 2 ? row[6][3] : 0};
    for (size_t index = 0; index < sizeof(source) / sizeof(source[0]); ++index) {
        if (!isfinite(source[index])) {
            return 0;
        }
        *destination[index] = source[index];
    }
    if (broadcast->eph.sqrtA <= 0 || broadcast->eph.eccentricity < 0 ||
        broadcast->eph.eccentricity >= 1) {
        return 0;
    }
    record.unixSeconds = reference;
    record.nativeTow = toc;
    broadcast->satelliteId = (int)prn;
    broadcast->ephemeridesReceived = 1;
    broadcast->eph.iode2 = (int)issue;
    broadcast->clk.iodc = (int)clockIssue;
    broadcast->wn = (int)week;
    broadcast->wnValid = 1;
    broadcast->iono.utcLeap = leap;
    return NgAssistanceMergeImport(cache, (unsigned)bank, prn, &record);
}

typedef struct {
    double reference;       /**< Model reference as Unix UTC seconds. */
    double coefficients[9]; /**< System-specific broadcast coefficients. */
} TNgRinexModel;

/** @brief Read one tagged RINEX 4 ionosphere model for the supported signals. */
static void Ionosphere(TNgRinexModel *model, char lines[10][256], unsigned count, int bank,
                       const char *message, double now, int gpsUtc)
{
    const int accepted = bank == 0 ? strcmp(message, "LNAV") == 0 || strcmp(message, "CNVX") == 0
                         : bank == 1
                             ? strcmp(message, "IFNV") == 0 || strcmp(message, "INAV") == 0 ||
                                   strcmp(message, "FNAV") == 0
                             : strcmp(message, "CNVX") == 0 || strcmp(message, "CNV1") == 0 ||
                                   strcmp(message, "CNV2") == 0 || strcmp(message, "CNV3") == 0;
    if (!accepted || count < (bank == 1 ? 1u : 3u)) {
        return;
    }
    const double reference = Epoch(lines[0]) - gpsUtc + (bank == 2 ? 14 : 0);
    if (!isfinite(reference) || reference <= model->reference || now < reference ||
        now - reference > 7200) {
        return;
    }
    TNgRinexModel candidate = {0};
    candidate.reference = reference;
    const unsigned size = bank == 0 ? 8u : bank == 1 ? 3u : 9u;
    for (unsigned index = 0; index < size; ++index) {
        const unsigned row = index < 3 ? 0u : index < 7 ? 1u : 2u;
        const unsigned column = row == 0 ? index : row == 1 ? index - 3 : index - 7;
        candidate.coefficients[index] = Field(lines[row], (row == 0 ? 23u : 4u) + 19 * column);
        if (!isfinite(candidate.coefficients[index])) {
            return;
        }
    }
    *model = candidate;
}

/** @brief Attach an imported model to its orbit with the existing cache merge rules. */
static int ApplyModel(TNgAssistance *cache, unsigned bank, unsigned prn, const TNgRinexModel *model,
                      int gpsUtc)
{
    const TNgAssistRecord *stored = &cache->records[bank][prn - 1];
    if (!stored->broadcast.ephemeridesReceived || model->reference <= stored->ionoUnix) {
        return 0;
    }
    TNgAssistRecord record = *stored;
    record.ionoUnix = model->reference;
    record.broadcast.ionoReceived = 1;
    record.broadcast.iono.utcLeap = gpsUtc - (bank == 2 ? 14 : 0);
    if (bank == 0) {
        memcpy(record.broadcast.iono.alphaGps, model->coefficients, 4 * sizeof(double));
        memcpy(record.broadcast.iono.betaGps, model->coefficients + 4, 4 * sizeof(double));
    } else if (bank == 1) {
        memcpy(record.broadcast.iono.alphaGal, model->coefficients, 3 * sizeof(double));
    } else {
        memcpy(record.broadcast.iono.alphaBds, model->coefficients, 9 * sizeof(double));
    }
    return NgAssistanceMergeImport(cache, bank, prn, &record);
}

/** @brief Decode a satellite identifier and map it to the exported cache bank. */
static int Satellite(const char *identifier, unsigned *prn)
{
    if (strlen(identifier) != 3 || !isdigit((unsigned char)identifier[1]) ||
        !isdigit((unsigned char)identifier[2])) {
        return -1;
    }
    *prn = (unsigned)(identifier[1] - '0') * 10u + (unsigned)(identifier[2] - '0');
    return identifier[0] == 'G' ? 0 : identifier[0] == 'E' ? 1 : identifier[0] == 'C' ? 2 : -1;
}

/** @brief Read the next line from a bounded NUL-terminated RINEX buffer. */
static const char *NextLine(const char *input, char line[256])
{
    const char *ending = strchr(input, '\n');
    const size_t length = ending ? (size_t)(ending - input) : strlen(input);
    if (length >= 256) {
        line[0] = 0;
    } else {
        memcpy(line, input, length);
        line[length] = 0;
    }
    return ending ? ending + 1 : input + length;
}

/** @brief Decode RINEX 3/4 broadcast ephemerides into the existing cache schema. */
int NgAssistanceImportRinex(TNgAssistance *cache, const char *input, double now, int gpsUtc)
{
    static const char *const messageType[] = {"LNAV", "INAV", "CNV1"};
    char line[256], lines[10][256], identifier[4] = {0};
    input = NextLine(input, line);
    const double version = strtod(line, NULL);
    if ((!(version >= 3 && version < 5)) || strlen(line) <= 20 || line[20] != 'N' || gpsUtc < 14 ||
        gpsUtc > 60) {
        return -1;
    }
    const int tagged = version >= 4;
    while (*input) {
        input = NextLine(input, line);
        if (strlen(line) >= 73 && memcmp(line + 60, "END OF HEADER", 13) == 0) {
            break;
        }
    }
    if (strlen(line) < 73 || memcmp(line + 60, "END OF HEADER", 13) != 0) {
        return -1;
    }
    unsigned count = 0, prn = 0;
    int bank = -1, changed = 0, ionosphere = 0;
    char message[8] = {0};
    TNgRinexModel models[3][NG_SATELLITE_MAX_PRN + 1] = {{{0}}};
    while (*input) {
        input = NextLine(input, line);
        const int boundary = tagged ? line[0] == '>' : isupper((unsigned char)line[0]);
        if (boundary) {
            if (bank >= 0 && count) {
                if (ionosphere) {
                    Ionosphere(&models[bank][prn], lines, count, bank, message, now, gpsUtc);
                } else if (memcmp(lines[0], identifier, 3) == 0) {
                    changed += Ephemeris(cache, lines, count, bank, prn, now, gpsUtc);
                }
            }
            count = 0;
            if (tagged) {
                char category[8];
                bank = -1;
                if (sscanf(line + 1, "%7s %3s %7s", category, identifier, message) == 3) {
                    bank = Satellite(identifier, &prn);
                    ionosphere = strcmp(category, "ION") == 0;
                    if (bank >= 0 && (prn > NG_SATELLITE_MAX_PRN ||
                                      (!ionosphere && (strcmp(category, "EPH") != 0 ||
                                                       strcmp(message, messageType[bank]) != 0)))) {
                        bank = -1;
                    }
                }
                continue;
            }
            if (strlen(line) < 3) {
                bank = -1;
                continue;
            }
            memcpy(identifier, line, 3);
            bank = Satellite(identifier, &prn);
            if (bank == 2) {
                bank = -1;
            }
        }
        if (bank >= 0 && count < 10 && line[0]) {
            strcpy(lines[count++], line);
        }
    }
    if (bank >= 0 && count) {
        if (ionosphere) {
            Ionosphere(&models[bank][prn], lines, count, bank, message, now, gpsUtc);
        } else if (memcmp(lines[0], identifier, 3) == 0) {
            changed += Ephemeris(cache, lines, count, bank, prn, now, gpsUtc);
        }
    }
    for (unsigned system = 0; system < 3; ++system) {
        const TNgRinexModel *fallback = &models[system][0];
        for (unsigned satellite = 1; satellite <= NG_SATELLITE_MAX_PRN; ++satellite) {
            if (models[system][satellite].reference > fallback->reference) {
                fallback = &models[system][satellite];
            }
        }
        for (unsigned satellite = 1; satellite <= NG_SATELLITE_MAX_PRN; ++satellite) {
            const TNgRinexModel *model = &models[system][satellite];
            changed +=
                ApplyModel(cache, system, satellite, model->reference ? model : fallback, gpsUtc);
        }
    }
    return changed;
}
