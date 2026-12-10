/** @file assistance.c @brief Persistent broadcast assistance and relative code-time alignment. */
#include "tracking/assistance.h"
#include "platform/files.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/** Local-reuse cap for both toe and toc, in seconds; broadcast solver checks still apply. */
#define NG_ASSIST_AGE 7200.0
#define NG_ASSIST_WEEK 604800.0
#define NG_ASSIST_C 299792458.0

/** Fixed text schema. Only committed SI orbit/clock values are serialized. */
static const size_t fieldOffsets[] = {
    offsetof(TNgBroadcast, eph.toe),
    offsetof(TNgBroadcast, clk.toc),
    offsetof(TNgBroadcast, eph.sqrtA),
    offsetof(TNgBroadcast, eph.eccentricity),
    offsetof(TNgBroadcast, eph.meanAnomaly0),
    offsetof(TNgBroadcast, eph.deltaN),
    offsetof(TNgBroadcast, eph.capitalOmega0),
    offsetof(TNgBroadcast, eph.i0),
    offsetof(TNgBroadcast, eph.omega),
    offsetof(TNgBroadcast, eph.capitalOmegaDot),
    offsetof(TNgBroadcast, eph.iDot),
    offsetof(TNgBroadcast, eph.capitalCuc),
    offsetof(TNgBroadcast, eph.capitalCus),
    offsetof(TNgBroadcast, eph.capitalCrc),
    offsetof(TNgBroadcast, eph.capitalCrs),
    offsetof(TNgBroadcast, eph.capitalCic),
    offsetof(TNgBroadcast, eph.capitalCis),
    offsetof(TNgBroadcast, eph.axisRate),
    offsetof(TNgBroadcast, eph.meanMotionRate),
    offsetof(TNgBroadcast, clk.af[0]),
    offsetof(TNgBroadcast, clk.af[1]),
    offsetof(TNgBroadcast, clk.af[2]),
    offsetof(TNgBroadcast, clk.tGroupDelay),
    offsetof(TNgBroadcast, clk.bgd_E1E5a),
    offsetof(TNgBroadcast, clk.bgd_E1E5b),
    offsetof(TNgBroadcast, clk.beidouDataIsc),
    offsetof(TNgBroadcast, clk.beidouB2aTgd),
    offsetof(TNgBroadcast, clk.gpsL1cIsc),
    offsetof(TNgBroadcast, iono.alphaGps[0]),
    offsetof(TNgBroadcast, iono.alphaGps[1]),
    offsetof(TNgBroadcast, iono.alphaGps[2]),
    offsetof(TNgBroadcast, iono.alphaGps[3]),
    offsetof(TNgBroadcast, iono.betaGps[0]),
    offsetof(TNgBroadcast, iono.betaGps[1]),
    offsetof(TNgBroadcast, iono.betaGps[2]),
    offsetof(TNgBroadcast, iono.betaGps[3]),
    offsetof(TNgBroadcast, iono.alphaGal[0]),
    offsetof(TNgBroadcast, iono.alphaGal[1]),
    offsetof(TNgBroadcast, iono.alphaGal[2]),
    offsetof(TNgBroadcast, iono.alphaBds[0]),
    offsetof(TNgBroadcast, iono.alphaBds[1]),
    offsetof(TNgBroadcast, iono.alphaBds[2]),
    offsetof(TNgBroadcast, iono.alphaBds[3]),
    offsetof(TNgBroadcast, iono.alphaBds[4]),
    offsetof(TNgBroadcast, iono.alphaBds[5]),
    offsetof(TNgBroadcast, iono.alphaBds[6]),
    offsetof(TNgBroadcast, iono.alphaBds[7]),
    offsetof(TNgBroadcast, iono.alphaBds[8]),
};

/** Map a constellation and GPS code to an independent cache bank. */
static unsigned Bank(unsigned system, TNgGpsSignal signal)
{
    if (system == NG_CONSTELLATION_GPS && signal != NG_GPS_L1_CA) {
        return signal == NG_GPS_L1C_PILOT ? 3u : 4u;
    }
    return system - 1u;
}

/** Wrap native code time to one broadcast week. */
static double Tow(double time)
{
    return time - NG_ASSIST_WEEK * floor(time / NG_ASSIST_WEEK);
}

/** Check the age of both the persisted time reference and broadcast orbit/clock. */
static int Fresh(const TNgAssistRecord *record, double now)
{
    const double elapsed = now - record->unixSeconds;
    const double nativeTow = record->nativeTow + elapsed;
    return record->broadcast.ephemeridesReceived && elapsed >= 0 && elapsed <= NG_ASSIST_AGE &&
           record->broadcast.eph.toe >= 0 && record->broadcast.eph.toe < NG_ASSIST_WEEK &&
           record->broadcast.clk.toc >= 0 && record->broadcast.clk.toc < NG_ASSIST_WEEK &&
           record->broadcast.eph.sqrtA >= 4000 && record->broadcast.eph.sqrtA <= 7000 &&
           record->broadcast.eph.eccentricity >= 0 && record->broadcast.eph.eccentricity < 1 &&
           fabs(remainder(nativeTow - record->broadcast.eph.toe, NG_ASSIST_WEEK)) <=
               NG_ASSIST_AGE &&
           fabs(remainder(nativeTow - record->broadcast.clk.toc, NG_ASSIST_WEEK)) <= NG_ASSIST_AGE;
}

/** Accept a persisted surface position, independently of the orbit/clock age limit. */
static int PositionValid(const TNgAssistance *assistance, double now)
{
    const double radius =
        hypot(hypot(assistance->position[0], assistance->position[1]), assistance->position[2]);
    return assistance->positionUnix > 0 && now >= assistance->positionUnix && radius > 6200000 &&
           radius < 6600000;
}

/**
 * @brief Compare orbit and clock generations on a common UTC timeline.
 * @details The older of toe and toc limits reuse. Allow two seconds for the
 * wall-clock timestamp and the propagation delay of a live sample reference.
 * @param candidate Valid incoming orbit and clock record.
 * @param current Record already available for this satellite and signal.
 * @return Positive for newer, zero for equivalent, negative for older.
 */
static int CompareGeneration(const TNgAssistRecord *candidate, const TNgAssistRecord *current)
{
    if (!current->broadcast.ephemeridesReceived) {
        return 1;
    }
    const double candidateEpoch =
        candidate->unixSeconds +
        fmin(remainder(candidate->broadcast.eph.toe - candidate->nativeTow, NG_ASSIST_WEEK),
             remainder(candidate->broadcast.clk.toc - candidate->nativeTow, NG_ASSIST_WEEK));
    const double currentEpoch =
        current->unixSeconds +
        fmin(remainder(current->broadcast.eph.toe - current->nativeTow, NG_ASSIST_WEEK),
             remainder(current->broadcast.clk.toc - current->nativeTow, NG_ASSIST_WEEK));
    const double differenceSeconds = candidateEpoch - currentEpoch;
    return (differenceSeconds > 2.0) - (differenceSeconds < -2.0);
}

/** Read one bounded text record. Imported data cannot write the receiver position. */
static void Load(TNgAssistance *assistance, const char *path, int local)
{
    FILE *input = fopen(path, "r");
    char line[2048];
    if (!input) {
        return;
    }
    if (!fgets(line, sizeof(line), input) || strncmp(line, "NGNAV1\n", 7) != 0) {
        fclose(input);
        return;
    }
    for (unsigned lineIndex = 0;
         lineIndex < 5u * NG_SATELLITE_MAX_PRN + 1 && fgets(line, sizeof(line), input);
         ++lineIndex) {
        if (local && line[0] == 'P') {
            double unixSeconds, position[3];
            if (sscanf(line, "P %lf %lf %lf %lf", &unixSeconds, &position[0], &position[1],
                       &position[2]) == 4 &&
                isfinite(unixSeconds)) {
                assistance->positionUnix = unixSeconds;
                memcpy(assistance->position, position, sizeof(position));
            }
        } else if (line[0] == 'E') {
            TNgAssistRecord record = {0};
            unsigned bank, prn;
            int offset, issue, clockIssue, week, isc, leap, count;
            if (sscanf(line, "E %u %u %lf %lf %d %d %d %d %lf %d %n", &bank, &prn,
                       &record.unixSeconds, &record.nativeTow, &issue, &clockIssue, &week, &isc,
                       &record.ionoUnix, &leap, &offset) != 10 ||
                !isfinite(record.ionoUnix) || leap < 0 || leap > 60 || bank >= 5 ||
                (!local && bank >= 3) ||
                !(record.unixSeconds > 0 && isfinite(record.unixSeconds)) ||
                !(record.nativeTow >= 0 && record.nativeTow < NG_ASSIST_WEEK) ||
                !NgSatellitePrnValid((TNgConstellation)(bank >= 3 ? 1 : bank + 1), prn)) {
                continue;
            }
            int valid = 1;
            for (size_t fieldIndex = 0;
                 valid && fieldIndex < sizeof(fieldOffsets) / sizeof(fieldOffsets[0]);
                 ++fieldIndex) {
                double *field =
                    (double *)((unsigned char *)&record.broadcast + fieldOffsets[fieldIndex]);
                valid = sscanf(line + offset, "%lf %n", field, &count) == 1 && isfinite(*field);
                if (valid) {
                    offset += count;
                }
            }
            if (valid && (!line[offset] || line[offset] == '\n')) {
                record.broadcast.satelliteId = (int)prn;
                record.broadcast.ephemeridesReceived = 1;
                record.broadcast.eph.iode2 = issue;
                record.broadcast.clk.iodc = clockIssue;
                record.broadcast.wn = week;
                record.broadcast.wnValid = week >= 0;
                record.broadcast.clk.gpsL1cIscValid = isc == 1;
                record.broadcast.iono.utcLeap = leap;
                record.broadcast.ionoReceived = record.ionoUnix > 0;
                TNgAssistRecord *current = &assistance->records[bank][prn - 1];
                const int generation = CompareGeneration(&record, current);
                if (generation > 0 ||
                    (local && generation == 0 && record.unixSeconds >= current->unixSeconds)) {
                    if (current->ionoUnix > record.ionoUnix) {
                        record.broadcast.iono = current->broadcast.iono;
                        record.broadcast.ionoReceived = current->broadcast.ionoReceived;
                        record.ionoUnix = current->ionoUnix;
                    }
                    *current = record;
                } else if (record.ionoUnix > current->ionoUnix) {
                    current->broadcast.iono = record.broadcast.iono;
                    current->broadcast.ionoReceived = record.broadcast.ionoReceived;
                    current->ionoUnix = record.ionoUnix;
                }
            }
        }
    }
    fclose(input);
}

void NgAssistanceOpen(TNgAssistance *assistance, const char *directory)
{
    char imported[384];
    snprintf(assistance->path, sizeof(assistance->path), "%s/navigation-cache.txt", directory);
    snprintf(imported, sizeof(imported), "%s/navigation-import.txt", directory);
    Load(assistance, assistance->path, 1);
    Load(assistance, imported, 0);
}

int NgAssistanceSave(const TNgAssistance *assistance)
{
    char temporary[400];
    if (!assistance->path[0] || !assistance->dirty) {
        return 0;
    }
    snprintf(temporary, sizeof(temporary), "%s.tmp", assistance->path);
    FILE *output = fopen(temporary, "w");
    if (!output) {
        return -1;
    }
    fprintf(output, "NGNAV1\nP %.0f %.17g %.17g %.17g\n", assistance->positionUnix,
            assistance->position[0], assistance->position[1], assistance->position[2]);
    for (unsigned bank = 0; bank < 5; ++bank) {
        for (unsigned prnIndex = 0; prnIndex < NG_SATELLITE_MAX_PRN; ++prnIndex) {
            const TNgAssistRecord *record = &assistance->records[bank][prnIndex];
            if (!record->broadcast.ephemeridesReceived) {
                continue;
            }
            fprintf(output, "E %u %u %.0f %.17g %d %d %d %d %.0f %d", bank, prnIndex + 1,
                    record->unixSeconds, record->nativeTow, record->broadcast.eph.iode2,
                    record->broadcast.clk.iodc,
                    record->broadcast.wnValid ? record->broadcast.wn : -1,
                    record->broadcast.clk.gpsL1cIscValid, record->ionoUnix,
                    record->broadcast.iono.utcLeap);
            for (size_t fieldIndex = 0; fieldIndex < sizeof(fieldOffsets) / sizeof(fieldOffsets[0]);
                 ++fieldIndex) {
                const double *field = (const double *)((const unsigned char *)&record->broadcast +
                                                       fieldOffsets[fieldIndex]);
                fprintf(output, " %.17g", *field);
            }
            fputc('\n', output);
        }
    }
    const int failed = ferror(output);
    if (fclose(output) != 0 || failed || NgFileReplace(temporary, assistance->path) != 0) {
        remove(temporary);
        return -1;
    }
    return 0;
}

void NgAssistanceUpdate(TNgAssistance *assistance, const TNgTrackingSnapshot channels[64],
                        const TNgPvtSnapshot *solution, double now)
{
    if (!assistance->path[0] || !(now > 0)) {
        return;
    }
    if (solution->available && !(solution->startupAssistance & 2)) {
        assistance->positionUnix = now;
        memcpy(assistance->position, solution->ecef, sizeof(assistance->position));
        assistance->dirty = 1;
    }
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        const TNgTrackingSnapshot *channel = &channels[slotIndex];
        const TNgBroadcast *broadcast = &channel->navigation.broadcast;
        if (!channel->active || !channel->pll || !channel->navigation.towValid ||
            !NgSatellitePrnValid((TNgConstellation)channel->constellation, channel->prn)) {
            continue;
        }
        TNgAssistRecord *entry =
            &assistance
                 ->records[Bank(channel->constellation, channel->gpsSignal)][channel->prn - 1];
        const TNgAssistRecord next = {*broadcast, now, channel->navigation.transmitTimeSeconds, 0};
        const int generation = CompareGeneration(&next, entry);
        if (broadcast->eph.health || broadcast->eph.galileoDataValidity) {
            if (broadcast->ephemeridesReceived && entry->broadcast.ephemeridesReceived &&
                generation >= 0) {
                memset(entry, 0, sizeof(*entry));
                assistance->dirty = 1;
            }
            continue;
        }
        if (Fresh(&next, now) && generation >= 0) {
            double ionoUnix = entry->ionoUnix;
            if (broadcast->ionoReceived &&
                (!entry->broadcast.ionoReceived ||
                 memcmp(&broadcast->iono, &entry->broadcast.iono, sizeof(broadcast->iono)) != 0)) {
                ionoUnix = now;
            }
            if (!broadcast->ionoReceived && entry->broadcast.ionoReceived) {
                const TNgBroadcast old = entry->broadcast;
                *entry = next;
                entry->broadcast.iono = old.iono;
                entry->broadcast.ionoReceived = 1;
            } else {
                *entry = next;
            }
            entry->ionoUnix = ionoUnix;
            entry->broadcast.towValid = 0;
            assistance->dirty = 1;
        }
    }
}

const TNgBroadcast *NgAssistanceBroadcast(const TNgAssistance *assistance, unsigned system,
                                          unsigned prn, TNgGpsSignal signal, double now)
{
    if (!NgSatellitePrnValid((TNgConstellation)system, prn)) {
        return NULL;
    }
    const TNgAssistRecord *record = &assistance->records[Bank(system, signal)][prn - 1];
    return Fresh(record, now) ? &record->broadcast : NULL;
}

/** Reuse the model only inside its independent local age bound. */
static int FreshIono(const TNgAssistRecord *record, double now)
{
    return record->broadcast.ionoReceived && record->ionoUnix > 0 && now >= record->ionoUnix &&
           now - record->ionoUnix <= NG_ASSIST_AGE;
}

void NgAssistanceApplyIono(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                           double now)
{
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        TNgTrackingSnapshot *channel = &channels[slotIndex];
        if (!channel->active || channel->navigation.broadcast.ionoReceived ||
            !NgSatellitePrnValid((TNgConstellation)channel->constellation, channel->prn)) {
            continue;
        }
        const TNgAssistRecord *record =
            &assistance
                 ->records[Bank(channel->constellation, channel->gpsSignal)][channel->prn - 1];
        if (FreshIono(record, now)) {
            channel->navigation.broadcast.iono = record->broadcast.iono;
            channel->navigation.broadcast.ionoReceived = 1;
        }
    }
}

/** Compute geometric range and range rate in the receiver ECEF frame. */
static int Geometry(const TNgBroadcast *broadcast, unsigned system, const double receiver[3],
                    double transmitTow, double *range, double *rate, double *elevation)
{
    double satellite[3], velocity[3], clock, drift, difference[3];
    if (!NgPvtSatellite(broadcast, system, transmitTow, satellite, velocity, &clock, &drift)) {
        return 0;
    }
    for (unsigned axisIndex = 0; axisIndex < 3; ++axisIndex) {
        difference[axisIndex] = satellite[axisIndex] - receiver[axisIndex];
    }
    *range = hypot(hypot(difference[0], difference[1]), difference[2]);
    *rate =
        (difference[0] * velocity[0] + difference[1] * velocity[1] + difference[2] * velocity[2]) /
            *range -
        NG_ASSIST_C * drift;
    *elevation =
        difference[0] * receiver[0] + difference[1] * receiver[1] + difference[2] * receiver[2];
    *range -= NG_ASSIST_C * clock;
    return isfinite(*range) && isfinite(*rate);
}

int NgAssistancePredict(const TNgAssistance *assistance, unsigned system, unsigned prn,
                        TNgGpsSignal signal, double now, double *doppler)
{
    const TNgBroadcast *broadcast = NgAssistanceBroadcast(assistance, system, prn, signal, now);
    if (!broadcast || signal != NG_GPS_L1_CA || !PositionValid(assistance, now)) {
        return 0;
    }
    const TNgAssistRecord *record = &assistance->records[Bank(system, signal)][prn - 1];
    double range, rate, elevation;
    if (!Geometry(broadcast, system, assistance->position,
                  Tow(record->nativeTow + now - record->unixSeconds), &range, &rate, &elevation)) {
        return 0;
    }
    *doppler = -rate * 1575420000.0 / NG_ASSIST_C;
    return elevation > 0;
}

int NgAssistanceApplyBroadcast(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                               uint64_t epoch, double now)
{
    int applied = 0;
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        TNgTrackingSnapshot *channel = &channels[slotIndex];
        if (channel->active && channel->pll && channel->epoch == epoch &&
            channel->navigation.towValid && !channel->navigation.broadcast.ephemeridesReceived) {
            const TNgBroadcast *broadcast = NgAssistanceBroadcast(
                assistance, channel->constellation, channel->prn, channel->gpsSignal, now);
            if (broadcast) {
                TNgBroadcast current = channel->navigation.broadcast;
                channel->navigation.broadcast = *broadcast;
                channel->navigation.broadcast.iono = current.iono;
                channel->navigation.broadcast.ionoReceived = current.ionoReceived;
                applied = 1;
            }
        }
    }
    return applied;
}

int NgAssistanceAlign(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                      uint64_t epoch, uint64_t sample, double sampleRate, double now,
                      double positionBound)
{
    if (!(positionBound > 0) || !PositionValid(assistance, now)) {
        return 0;
    }
    int aligned = 0;
    double referenceTow[NG_CONSTELLATION_COUNT] = {0};
    double referenceRange[NG_CONSTELLATION_COUNT] = {0};
    int referenceValid[NG_CONSTELLATION_COUNT] = {0};
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        const TNgTrackingSnapshot *channel = &channels[slotIndex];
        TNgPvtObservation observation;
        if (channel->gpsSignal != NG_GPS_L1_CA ||
            NgPvtObserve(channel, epoch, sample, sampleRate, 0.0, &observation) != NG_OK) {
            continue;
        }
        const unsigned systemIndex = channel->constellation - 1;
        double rate, elevation;
        if (!referenceValid[systemIndex] &&
            Geometry(&channel->navigation.broadcast, channel->constellation, assistance->position,
                     observation.nativeTransmitTow, &referenceRange[systemIndex], &rate,
                     &elevation)) {
            referenceTow[systemIndex] = observation.nativeTransmitTow;
            referenceValid[systemIndex] = 1;
        }
    }
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        TNgTrackingSnapshot *channel = &channels[slotIndex];
        if (!channel->active || !channel->pll || !channel->mainPeakVerified || channel->holdover ||
            channel->epoch != epoch || channel->navigation.towValid ||
            sample < channel->endSample || sample - channel->endSample > ceil(0.01 * sampleRate) ||
            channel->gpsSignal != NG_GPS_L1_CA ||
            !NgSatellitePrnValid((TNgConstellation)channel->constellation, channel->prn)) {
            continue;
        }
        const unsigned systemIndex = channel->constellation - 1;
        const TNgBroadcast *broadcast = NgAssistanceBroadcast(
            assistance, channel->constellation, channel->prn, channel->gpsSignal, now);
        double range, rate, elevation;
        if (!referenceValid[systemIndex] || !broadcast ||
            !Geometry(broadcast, channel->constellation, assistance->position,
                      referenceTow[systemIndex], &range, &rate, &elevation) ||
            elevation <= 0) {
            continue;
        }
        const double period = channel->constellation == NG_CONSTELLATION_GPS       ? 0.001
                              : channel->constellation == NG_CONSTELLATION_GALILEO ? 0.004
                                                                                   : 0.010;
        const double offset =
            (double)(sample - channel->endSample) / sampleRate * channel->codeRateHz / 1023000.0;
        const double phase = channel->codePhaseChips / 1023000.0 + offset;
        const double predicted =
            referenceTow[systemIndex] - (range - referenceRange[systemIndex]) / NG_ASSIST_C;
        const double mismatch = remainder(predicted - phase, period);
        /* Bound differential range error by twice the prior position uncertainty.
         * Allow 300 m for orbit approximation, rotation and propagation. */
        if (!isfinite(mismatch) || fabs(mismatch) * NG_ASSIST_C > 2.0 * positionBound + 300.0) {
            continue;
        }
        channel->navigation.broadcast = *broadcast;
        channel->navigation.broadcast.ionoReceived = 0;
        channel->navigation.transmitTimeSeconds = Tow(predicted - mismatch - offset);
        channel->navigation.towValid = 1;
        aligned = 1;
    }
    NgAssistanceApplyIono(assistance, channels, now);
    return aligned;
}

void NgAssistanceCodeHints(const TNgAssistance *assistance, const TNgTrackingSnapshot channels[64],
                           unsigned system, uint64_t epoch, uint64_t sample, double sampleRate,
                           double now, double positionBound, double dopplerBound,
                           TNgAcquisitionCodeHint hints[NG_SATELLITE_MAX_PRN])
{
    memset(hints, 0, NG_SATELLITE_MAX_PRN * sizeof(*hints));
    if (!(positionBound > 0) || !(dopplerBound > 0) || !PositionValid(assistance, now)) {
        return;
    }
    double referenceTow = NAN;
    double referenceRange = 0;
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        const TNgTrackingSnapshot *channel = &channels[slotIndex];
        TNgPvtObservation observation;
        double rate, elevation;
        if (channel->constellation == system && channel->gpsSignal == NG_GPS_L1_CA &&
            NgPvtObserve(channel, epoch, sample, sampleRate, 0.0, &observation) == NG_OK &&
            Geometry(&channel->navigation.broadcast, system, assistance->position,
                     observation.nativeTransmitTow, &referenceRange, &rate, &elevation)) {
            referenceTow = observation.nativeTransmitTow;
            break;
        }
    }
    if (!isfinite(referenceTow)) {
        return;
    }
    const double period = system == NG_CONSTELLATION_GPS       ? 0.001
                          : system == NG_CONSTELLATION_GALILEO ? 0.004
                                                               : 0.010;
    for (unsigned prn = 1; prn <= NgConstellationPrnLimit((TNgConstellation)system); ++prn) {
        const TNgBroadcast *broadcast =
            NgAssistanceBroadcast(assistance, system, prn, NG_GPS_L1_CA, now);
        double range, rate, elevation;
        if (broadcast &&
            Geometry(broadcast, system, assistance->position, referenceTow, &range, &rate,
                     &elevation) &&
            elevation > 0) {
            const double offset = (range - referenceRange) / NG_ASSIST_C;
            TNgAcquisitionCodeHint *hint = &hints[prn - 1];
            hint->epoch = epoch;
            hint->sample = sample;
            hint->phaseChips = remainder(referenceTow - offset, period) * 1023000.0;
            hint->rateHz = (1.0 - rate / NG_ASSIST_C) * 1023000.0;
            hint->widthChips = (2.0 * positionBound + 300.0) * 1023000.0 / NG_ASSIST_C;
            hint->rateWidthHz = dopplerBound * 1023000.0 / 1575420000.0;
        }
    }
}
