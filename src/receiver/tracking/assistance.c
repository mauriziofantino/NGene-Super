/** @file assistance.c @brief Persistent broadcast assistance and relative code-time alignment. */
#include "receiver/tracking/assistance.h"
#include "ngene/limits.h"
#include "common/platform/files.h"
#include "common/platform/platform.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "receiver/tracking/assistance_providers.h"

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
static int WithinAge(const TNgAssistRecord *record, double now, double limit)
{
    const double elapsed = now - record->unixSeconds;
    const double nativeTow = record->nativeTow + elapsed;
    return record->broadcast.ephemeridesReceived && !record->broadcast.eph.health &&
           !record->broadcast.eph.galileoDataValidity && elapsed >= 0 && elapsed <= limit &&
           record->broadcast.eph.toe >= 0 && record->broadcast.eph.toe < NG_ASSIST_WEEK &&
           record->broadcast.clk.toc >= 0 && record->broadcast.clk.toc < NG_ASSIST_WEEK &&
           record->broadcast.eph.sqrtA >= 4000 && record->broadcast.eph.sqrtA <= 7000 &&
           record->broadcast.eph.eccentricity >= 0 && record->broadcast.eph.eccentricity < 1 &&
           fabs(remainder(nativeTow - record->broadcast.eph.toe, NG_ASSIST_WEEK)) <= limit &&
           fabs(remainder(nativeTow - record->broadcast.clk.toc, NG_ASSIST_WEEK)) <= limit;
}

/** Never extrapolate downloaded or stored measurements for navigation. */
static int Fresh(const TNgAssistRecord *record, double now)
{
    return WithinAge(record, now, NG_ASSIST_AGE);
}

int NgAssistanceSearchOnly(const TNgAssistance *assistance, unsigned system, unsigned prn,
                           double now)
{
    if ((system != NG_CONSTELLATION_GPS && system != NG_CONSTELLATION_GALILEO) ||
        !NgSatellitePrnValid((TNgConstellation)system, prn)) {
        return 0;
    }
    const TNgAssistRecord *record = &assistance->records[system - 1][prn - 1];
    return !Fresh(record, now) && WithinAge(record, now, NG_ACQUISITION_ORBIT_AGE);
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
 * @brief Compare native reference times on a common week timeline.
 * @details UTC reception references resolve the week only. The exact native
 * epochs decide the ordering within and across adjacent weeks, independently
 * of processing delay or rounding in the host UTC timestamp.
 */
static double EpochDifference(const TNgAssistRecord *candidate, double candidateTow,
                              const TNgAssistRecord *current, double currentTow)
{
    const double estimatedDifference =
        candidate->unixSeconds - current->unixSeconds +
        remainder(candidateTow - candidate->nativeTow, NG_ASSIST_WEEK) -
        remainder(currentTow - current->nativeTow, NG_ASSIST_WEEK);
    const double nativeDifference = candidateTow - currentTow;
    return nativeDifference +
           NG_ASSIST_WEEK * round((estimatedDifference - nativeDifference) / NG_ASSIST_WEEK);
}

/** Return positive for newer, zero for equivalent, or negative if either epoch regresses. */
static int CompareGeneration(const TNgAssistRecord *candidate, const TNgAssistRecord *current)
{
    if (!candidate->broadcast.ephemeridesReceived) {
        return -1;
    }
    if (!current->broadcast.ephemeridesReceived) {
        return 1;
    }
    const double orbitDifference = EpochDifference(candidate, candidate->broadcast.eph.toe, current,
                                                   current->broadcast.eph.toe);
    const double clockDifference = EpochDifference(candidate, candidate->broadcast.clk.toc, current,
                                                   current->broadcast.clk.toc);
    if (orbitDifference < 0 || clockDifference < 0) {
        return -1;
    }
    return orbitDifference > 0 || clockDifference > 0;
}

/** Merge an orbit and clock pair and an independently dated ionosphere model. */
static int MergeRecord(TNgAssistRecord *current, const TNgAssistRecord *candidate, int local)
{
    const int generation = CompareGeneration(candidate, current);
    if (generation > 0 ||
        (local && generation == 0 && candidate->unixSeconds >= current->unixSeconds)) {
        const TNgAssistRecord previous = *current;
        *current = *candidate;
        if (previous.ionoUnix > candidate->ionoUnix) {
            current->broadcast.iono = previous.broadcast.iono;
            current->broadcast.ionoReceived = previous.broadcast.ionoReceived;
            current->ionoUnix = previous.ionoUnix;
        }
        return 1;
    }
    if (candidate->ionoUnix > current->ionoUnix) {
        current->broadcast.iono = candidate->broadcast.iono;
        current->broadcast.ionoReceived = candidate->broadcast.ionoReceived;
        current->ionoUnix = candidate->ionoUnix;
        return 1;
    }
    return 0;
}

/** @brief Merge a validated imported orbit into the existing cache. */
int NgAssistanceMergeImport(TNgAssistance *cache, unsigned bank, unsigned prn,
                            const TNgAssistRecord *record)
{
    return MergeRecord(&cache->records[bank][prn - 1], record, 0);
}

/** Read one bounded text record. Imported data cannot write the receiver position. */
static int Load(TNgAssistance *assistance, const char *path, int local)
{
    FILE *input = fopen(path, "r");
    char line[2048];
    int changed = 0;
    if (!input) {
        return 0;
    }
    if (!fgets(line, sizeof(line), input) || strncmp(line, "NGNAV1\n", 7) != 0) {
        fclose(input);
        return 0;
    }
    for (unsigned lineIndex = 0;
         lineIndex < 5u * NG_SATELLITE_MAX_PRN + 1 && fgets(line, sizeof(line), input);
         ++lineIndex) {
        if (local && line[0] == 'P') {
            double unixSeconds, position[3];
            if (sscanf(line, "P %lf %lf %lf %lf", &unixSeconds, &position[0], &position[1],
                       &position[2]) == 4 &&
                isfinite(unixSeconds) && unixSeconds >= assistance->positionUnix) {
                assistance->positionUnix = unixSeconds;
                memcpy(assistance->position, position, sizeof(position));
            }
        } else if (line[0] == 'E' || line[0] == 'I' || line[0] == 'U') {
            TNgAssistRecord record = {0};
            unsigned bank, prn;
            int offset, issue, clockIssue, week, isc, leap, count;
            if (sscanf(line + 1, " %u %u %lf %lf %d %d %d %d %lf %d %n", &bank, &prn,
                       &record.unixSeconds, &record.nativeTow, &issue, &clockIssue, &week, &isc,
                       &record.ionoUnix, &leap, &offset) != 10 ||
                !isfinite(record.ionoUnix) || leap < 0 || leap > 60 || bank >= 5 ||
                (!local && (bank >= 3 || line[0] == 'U')) ||
                !(record.unixSeconds > 0 && isfinite(record.unixSeconds)) ||
                !(record.nativeTow >= 0 && record.nativeTow < NG_ASSIST_WEEK) ||
                !NgSatellitePrnValid((TNgConstellation)(bank >= 3 ? 1 : bank + 1), prn)) {
                continue;
            }
            ++offset; /* sscanf counted from after the record type. */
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
                record.broadcast.ephemeridesReceived = line[0] != 'I';
                record.broadcast.eph.health = line[0] == 'U';
                record.broadcast.eph.iode2 = issue;
                record.broadcast.clk.iodc = clockIssue;
                record.broadcast.wn = week;
                record.broadcast.wnValid = week >= 0;
                record.broadcast.clk.gpsL1cIscValid = isc == 1;
                record.broadcast.iono.utcLeap = leap;
                record.broadcast.ionoReceived = record.ionoUnix > 0;
                TNgAssistRecord *current = &assistance->records[bank][prn - 1];
                changed |= MergeRecord(current, &record, local);
            }
        }
    }
    fclose(input);
    return changed;
}

void NgAssistanceOpen(TNgAssistance *assistance, const char *directory, int usePrevious)
{
    snprintf(assistance->path, sizeof(assistance->path), "%s/navigation-cache.txt", directory);
    snprintf(assistance->importPath, sizeof(assistance->importPath), "%s/navigation-import.txt",
             directory);
    if (usePrevious) {
        Load(assistance, assistance->path, 1);
        Load(assistance, assistance->importPath, 0);
    }
}

void NgAssistanceKeepDiskCache(TNgAssistance *assistance)
{
    if (assistance->dirty) {
        Load(assistance, assistance->path, 1);
    }
}

/** Native provider worker and the latest immutable import for the receiver. */
struct TNgAssistanceFeed {
    TNgAssistRecord records[3][NG_SATELLITE_MAX_PRN]; /**< Snapshot under mutex. */
    TNgAssistTime clock;  /**< Coarse host UTC correction guarded by mutex. */
    TNgMutex mutex;       /**< Bounded handoff; receiver uses try-lock. */
    TNgThread thread;     /**< Worker owning provider, file and parsing operations. */
    TNgAtomicInt stop;    /**< Controller's asynchronous shutdown request. */
    int ready;            /**< One newer snapshot is waiting for the receiver. */
    char directory[384];  /**< Absolute receiver profile path. */
    char importPath[384]; /**< Normalized import atomically replaced by the providers. */
    char sntpPath[416];   /**< Last validated SNTP measurement for offline reuse. */
    char timePath[416];   /**< Provider UTC estimate atomically replaced alongside status. */
    TNgStartMode mode;    /**< Provider selection for this receiver run. */
};

/** Read a versioned UTC offset snapshot. It carries no RF sample-time information. */
static TNgAssistTime ReadTimeReference(const char *path)
{
    TNgAssistTime clock = {0};
    FILE *input = fopen(path, "r");
    if (input) {
        char header[16];
        char values[160];
        char extra;
        if (!fgets(header, sizeof(header), input) || strcmp(header, "NGTIME1\n") != 0 ||
            !fgets(values, sizeof(values), input) ||
            sscanf(values, "%lf %lf %lf %lf %c", &clock.measuredUnix, &clock.offsetSeconds,
                   &clock.uncertaintySeconds, &clock.validSeconds, &extra) != 4 ||
            !isfinite(clock.measuredUnix) || clock.measuredUnix <= 0 ||
            !(fabs(clock.offsetSeconds) <= 300 && clock.uncertaintySeconds > 0 &&
              clock.uncertaintySeconds <= 1 && clock.validSeconds > 0 &&
              clock.validSeconds <= 300)) {
            memset(&clock, 0, sizeof(clock));
        }
        fclose(input);
    }
    return clock;
}

/** Prefer a current explicit reference, then the last bounded SNTP estimate. */
static TNgAssistTime LocalReference(const TNgAssistanceFeed *feed)
{
    const TNgAssistTime manual = ReadTimeReference(feed->timePath);
    const double age = NgAssistanceHostTime() - manual.measuredUnix;
    return age >= 0 && age < manual.validSeconds ? manual : ReadTimeReference(feed->sntpPath);
}

/** Persist only fresh network measurements. Never overwrite an operator's time input. */
static void SaveReference(const TNgAssistanceFeed *feed, const TNgAssistTime *clock)
{
    char temporary[448];
    snprintf(temporary, sizeof(temporary), "%s.tmp", feed->sntpPath);
    FILE *output = fopen(temporary, "w");
    if (output) {
        const int written =
            fprintf(output, "NGTIME1\n%.17g %.17g %.17g %.17g\n", clock->measuredUnix,
                    clock->offsetSeconds, clock->uncertaintySeconds, clock->validSeconds);
        if (fclose(output) == 0 && written > 0 && NgFileReplace(temporary, feed->sntpPath) == 0) {
            return;
        }
        remove(temporary);
    }
    fprintf(stderr, "A-GNSS cannot persist SNTP reference\n");
}

/** Read high-resolution wall time for coarse UTC and provider diagnostics. */
double NgAssistanceHostTime(void)
{
    struct timespec now;
    return timespec_get(&now, TIME_UTC) == TIME_UTC
               ? (double)now.tv_sec + (double)now.tv_nsec * 1e-9
               : 0;
}

/** Apply a current coarse UTC reference without changing sample-derived navigation time. */
double NgAssistanceNow(const TNgAssistance *assistance, double hostUnix)
{
    const TNgAssistTime *clock = &assistance->clock;
    const double age = hostUnix - clock->measuredUnix;
    return age >= 0 && age < clock->validSeconds ? hostUnix + clock->offsetSeconds : hostUnix;
}

/** Publish an import before starting another potentially slow provider. */
static void PublishImport(void *context, const TNgAssistance *snapshot)
{
    TNgAssistanceFeed *feed = context;
    NgMutexLock(&feed->mutex);
    if (memcmp(feed->records, snapshot->records, sizeof(feed->records))) {
        memcpy(feed->records, snapshot->records, sizeof(feed->records));
        feed->ready = 1;
    }
    feed->clock = snapshot->clock;
    NgMutexUnlock(&feed->mutex);
}

/** Keep provider network transfers, filesystem work and parsing off the receiver thread. */
static void FeedWorker(void *context)
{
    TNgAssistanceFeed *feed = context;
    TNgAssistance *snapshot = calloc(1, sizeof(*snapshot));
    if (!snapshot) {
        return;
    }
    TNgNativeProviders *providers = feed->mode != NG_START_COLD ? NgNativeProvidersCreate() : NULL;
    double nextRead = 0;
    NgThreadSchedulingPriority(-1);
    /* Never queue the first UTC query behind RINEX downloads or NTRIP. */
    if (providers && feed->mode == NG_START_ASSISTED) {
        snapshot->clock = LocalReference(feed);
        const double previous = snapshot->clock.measuredUnix;
        NgNativeProvidersPoll(providers, feed->directory, feed->mode, &feed->stop, snapshot, 1,
                              NULL, NULL);
        if (snapshot->clock.measuredUnix > previous) {
            SaveReference(feed, &snapshot->clock);
        }
        NgMutexLock(&feed->mutex);
        feed->clock = snapshot->clock;
        NgMutexUnlock(&feed->mutex);
    }
    while (!NgAtomicGet(&feed->stop)) {
        const double now = NgMonotonicSeconds();
        if (now >= nextRead) {
            memset(snapshot, 0, sizeof(*snapshot));
            snapshot->clock = LocalReference(feed);
            const double previous = snapshot->clock.measuredUnix;
            if (Load(snapshot, feed->importPath, 0)) {
                PublishImport(feed, snapshot);
            }
            int refreshed =
                providers && NgNativeProvidersPoll(providers, feed->directory, feed->mode,
                                                   &feed->stop, snapshot, 0, PublishImport, feed);
            if (snapshot->clock.measuredUnix > previous) {
                SaveReference(feed, &snapshot->clock);
            }
            if (refreshed && !NgAtomicGet(&feed->stop)) {
                memcpy(snapshot->path, feed->importPath, sizeof(snapshot->path));
                snapshot->dirty = 1;
                if (NgAssistanceSave(snapshot) != 0) {
                    fprintf(stderr, "NGene: could not persist native navigation import\n");
                }
            }
            NgMutexLock(&feed->mutex);
            feed->clock = snapshot->clock;
            NgMutexUnlock(&feed->mutex);
            nextRead = now + 2.0;
        }
        NgSleepMs(100u);
    }
    NgNativeProvidersDestroy(providers);
    free(snapshot);
}

/** Start the worker before any sample callbacks can access the cache. */
void NgAssistanceStartFeed(TNgAssistance *assistance, const char *directory, TNgStartMode mode)
{
    TNgAssistanceFeed *feed = calloc(1, sizeof(*feed));
    if (!feed) {
        return;
    }
    const int pathLength = snprintf(feed->directory, sizeof(feed->directory), "%s", directory);
    if (pathLength < 0 || (size_t)pathLength >= sizeof(feed->directory) ||
        NgMutexInit(&feed->mutex) != 0) {
        free(feed);
        return;
    }
    memcpy(feed->importPath, assistance->importPath, sizeof(feed->importPath));
    snprintf(feed->timePath, sizeof(feed->timePath), "%s/assistance-time.txt", directory);
    snprintf(feed->sntpPath, sizeof(feed->sntpPath), "%s/assistance-sntp.txt", directory);
    feed->mode = mode;
    if (mode != NG_START_COLD) {
        assistance->clock = LocalReference(feed);
        feed->clock = assistance->clock;
    }
    NgAtomicSet(&feed->stop, 0);
    if (NgThreadStart(&feed->thread, FeedWorker, feed) != 0) {
        NgMutexDestroy(&feed->mutex);
        free(feed);
        return;
    }
    assistance->feed = feed;
    /* LocalReference is already available. Poll the first network reply like
     * subsequent ones so DNS and SNTP cannot delay the first RF window. */
}

/** Skip an import on contention and try again at the next navigation epoch. */
int NgAssistancePollFeed(TNgAssistance *assistance)
{
    TNgAssistanceFeed *feed = assistance->feed;
    if (!feed || !NgMutexTryLock(&feed->mutex)) {
        return 0;
    }
    const TNgAssistTime *published = &feed->clock;
    const TNgAssistTime *current = &assistance->clock;
    int changed = current->measuredUnix != published->measuredUnix ||
                  current->offsetSeconds != published->offsetSeconds ||
                  current->uncertaintySeconds != published->uncertaintySeconds ||
                  current->validSeconds != published->validSeconds;
    assistance->clock = *published;
    if (feed->ready) {
        for (unsigned bank = 0; bank < 3; ++bank) {
            for (unsigned prnIndex = 0; prnIndex < NG_SATELLITE_MAX_PRN; ++prnIndex) {
                changed |= MergeRecord(&assistance->records[bank][prnIndex],
                                       &feed->records[bank][prnIndex], 0);
            }
        }
        feed->ready = 0;
    }
    NgMutexUnlock(&feed->mutex);
    return changed;
}

/** Join the importer owner before releasing cache-related allocations. */
void NgAssistanceStopFeed(TNgAssistance *assistance)
{
    TNgAssistanceFeed *feed = assistance->feed;
    if (feed) {
        NgAtomicSet(&feed->stop, 1);
        NgThreadJoin(feed->thread);
        NgMutexDestroy(&feed->mutex);
        free(feed);
        assistance->feed = NULL;
    }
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
            if (!record->broadcast.ephemeridesReceived && !record->broadcast.ionoReceived) {
                continue;
            }
            fprintf(output, "%c %u %u %.0f %.17g %d %d %d %d %.0f %d",
                    !record->broadcast.ephemeridesReceived ? 'I'
                    : (record->broadcast.eph.health || record->broadcast.eph.galileoDataValidity)
                        ? 'U'
                        : 'E',
                    bank, prnIndex + 1,
                    record->unixSeconds > 0 ? record->unixSeconds : record->ionoUnix,
                    record->nativeTow, record->broadcast.eph.iode2, record->broadcast.clk.iodc,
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
    if (solution && solution->available) {
        assistance->positionUnix = now;
        assistance->livePosition = 1;
        memcpy(assistance->position, solution->ecef, sizeof(assistance->position));
        assistance->dirty = 1;
    }
    for (unsigned slotIndex = 0; channels && slotIndex < 64; ++slotIndex) {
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
            if (broadcast->ephemeridesReceived && generation >= 0) {
                const TNgBroadcast previous = entry->broadcast;
                entry->broadcast = *broadcast;
                entry->broadcast.towValid = 0;
                entry->broadcast.iono = previous.iono;
                entry->broadcast.ionoReceived = previous.ionoReceived;
                entry->unixSeconds = now;
                entry->nativeTow = next.nativeTow;
                assistance->dirty = 1;
            }
            continue;
        }
        if (broadcast->ionoReceived &&
            (!entry->broadcast.ionoReceived ||
             memcmp(&broadcast->iono, &entry->broadcast.iono, sizeof(broadcast->iono)) != 0)) {
            entry->broadcast.iono = broadcast->iono;
            entry->broadcast.ionoReceived = 1;
            entry->ionoUnix = now;
            assistance->dirty = 1;
        }
        if (Fresh(&next, now) && generation >= 0) {
            const TNgBroadcast previous = entry->broadcast;
            const int ionosphereValid = entry->broadcast.ionoReceived;
            const double ionosphereUnix = entry->ionoUnix;
            *entry = next;
            entry->broadcast.iono = previous.iono;
            entry->broadcast.ionoReceived = ionosphereValid;
            entry->ionoUnix = ionosphereUnix;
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
        if (!FreshIono(record, now)) {
            const unsigned bank = Bank(channel->constellation, channel->gpsSignal);
            for (unsigned prnIndex = 0; prnIndex < NG_SATELLITE_MAX_PRN; ++prnIndex) {
                const TNgAssistRecord *candidate = &assistance->records[bank][prnIndex];
                if (FreshIono(candidate, now) &&
                    (!FreshIono(record, now) || candidate->ionoUnix > record->ionoUnix)) {
                    record = candidate;
                }
            }
        }
        if (FreshIono(record, now)) {
            channel->navigation.broadcast.iono = record->broadcast.iono;
            channel->navigation.broadcast.ionoReceived = 1;
        }
    }
}

/** Compute geometric range and range rate in the receiver ECEF frame. */
static int Geometry(const TNgBroadcast *broadcast, unsigned system, const double receiver[3],
                    double transmitTow, int searchOnly, double *range, double *rate,
                    double *elevation, double *speed, double *geometricRange)
{
    double satellite[3], velocity[3], clock = 0, drift = 0, difference[3];
    if (searchOnly ? !NgPredictSearchOrbit(broadcast, system, transmitTow, satellite, velocity)
                   : !NgPvtSatellite(broadcast, system, transmitTow, satellite, velocity, &clock,
                                     &drift)) {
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
    *speed = hypot(hypot(velocity[0], velocity[1]), velocity[2]);
    *geometricRange = *range;
    *range -= NG_ASSIST_C * clock;
    return isfinite(*range) && isfinite(*rate);
}

/** Convert the configured WGS84 coordinates to an independent ECEF position prior. */
void NgAssistanceSetPosition(TNgAssistance *assistance, const TNgTrackingConfig *config)
{
    const double radiansPerDegree = 0.017453292519943295;
    const double eccentricitySquared = 0.0066943799901413165;
    const double latitude = config->assistanceLatitudeDeg * radiansPerDegree;
    const double longitude = config->assistanceLongitudeDeg * radiansPerDegree;
    const double latitudeSine = sin(latitude);
    const double radius = 6378137.0 / sqrt(1 - eccentricitySquared * latitudeSine * latitudeSine);
    const double height = config->assistanceHeightM;
    const double horizontal = (radius + height) * cos(latitude);
    assistance->manualPosition[0] = horizontal * cos(longitude);
    assistance->manualPosition[1] = horizontal * sin(longitude);
    assistance->manualPosition[2] = (radius * (1 - eccentricitySquared) + height) * latitudeSine;
    assistance->manualRadiusMetres = config->assistancePositionRadiusM;
    assistance->useCachedPosition = config->assistanceUseCachedPosition;
    assistance->assistedStartup = config->startMode == NG_START_ASSISTED;
}

/** Use the configured motion bound independently of orbit age in Assisted.
 * An older centre is a search hypothesis only. It never refreshes an orbit
 * or supplies a measurement, time anchor or estimator state. */
const double *NgAssistanceBoundedPosition(const TNgAssistance *assistance, double now)
{
    if (!(assistance->manualRadiusMetres > 0)) {
        return NULL;
    }
    if (!assistance->useCachedPosition && !assistance->livePosition) {
        return assistance->manualPosition;
    }
    return PositionValid(assistance, now) &&
                   ((assistance->assistedStartup && assistance->useCachedPosition) ||
                    now - assistance->positionUnix <= NG_ASSIST_AGE)
               ? assistance->position
               : NULL;
}

/**
 * @brief Derive approach Doppler and a first-pass window from a bounded position prior.
 * @details For nominal slant range R and position error radius e < R, the unit
 * line of sight can change by at most min(2, 2e/(R-e)). Multiply by the satellite
 * speed v and carrier/c to bound the position contribution in Hz. A fixed
 * conservative 3 m/s² range-rate acceleration envelope covers elapsed UTC
 * uncertainty for the supported L1/E1/B1C MEO/IGSO signals. The user bound covers
 * unmodelled receiver velocity and oscillator frequency. Previous-session
 * positions without an error radius are suitable for ranking only.
 */
int NgAssistancePredictWindow(const TNgAssistance *assistance, unsigned system, unsigned prn,
                              TNgGpsSignal signal, double hostUnix, double unmodelledHz,
                              double *doppler, double *range, double *halfWidth)
{
    *halfWidth = 0;
    const double now = NgAssistanceNow(assistance, hostUnix);
    const int searchOnly =
        signal == NG_GPS_L1_CA && NgAssistanceSearchOnly(assistance, system, prn, now);
    const TNgBroadcast *broadcast =
        searchOnly ? &assistance->records[system - 1][prn - 1].broadcast
                   : NgAssistanceBroadcast(assistance, system, prn, signal, now);
    const double *bounded = NgAssistanceBoundedPosition(assistance, now);
    if (!broadcast || signal != NG_GPS_L1_CA || (!bounded && !PositionValid(assistance, now))) {
        return 0;
    }
    const TNgAssistRecord *record = &assistance->records[Bank(system, signal)][prn - 1];
    const double *receiver = bounded ? bounded : assistance->position;
    double rate, elevation, speed, geometricRange;
    if (!Geometry(broadcast, system, receiver, Tow(record->nativeTow + now - record->unixSeconds),
                  searchOnly, range, &rate, &elevation, &speed, &geometricRange)) {
        return 0;
    }
    const double carrierOverLight = (double)NG_GNSS_L1_FREQUENCY_HZ / NG_ASSIST_C;
    *doppler = -rate * carrierOverLight;
    const double positionError = assistance->manualRadiusMetres;
    if (bounded && unmodelledHz > 0 && geometricRange > positionError) {
        const double age = hostUnix - assistance->clock.measuredUnix;
        const double timeError = 1.0 + (age >= 0 && age < assistance->clock.validSeconds
                                            ? assistance->clock.uncertaintySeconds
                                            : 0.0);
        const double lineOfSightError =
            fmin(2, 2 * positionError / (geometricRange - positionError));
        *halfWidth = unmodelledHz + carrierOverLight * (speed * lineOfSightError + 3 * timeError);
        if (searchOnly) {
            /* Search margin, not an accuracy claim. Add 250 Hz
             * per day of extrapolation and preserve the unrestricted retry. */
            const double elapsed = now - record->unixSeconds;
            const double orbitAge =
                fabs(remainder(record->nativeTow + elapsed - broadcast->eph.toe, NG_ASSIST_WEEK));
            *halfWidth += 250.0 * fmax(elapsed, orbitAge) / 86400.0;
        }
    }
    return elevation > 0;
}

/** Expose a prediction without computing an assisted first-attempt window. */
int NgAssistancePredict(const TNgAssistance *assistance, unsigned system, unsigned prn,
                        TNgGpsSignal signal, double now, double *doppler, double *range)
{
    double halfWidth;
    return NgAssistancePredictWindow(assistance, system, prn, signal, now, 0, doppler, range,
                                     &halfWidth);
}

int NgAssistanceApplyBroadcast(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                               uint64_t epoch, double now)
{
    int applied = 0;
    for (unsigned slotIndex = 0; slotIndex < 64; ++slotIndex) {
        TNgTrackingSnapshot *channel = &channels[slotIndex];
        if (!channel->active || !channel->pll || channel->epoch != epoch ||
            !channel->navigation.towValid ||
            !NgSatellitePrnValid((TNgConstellation)channel->constellation, channel->prn)) {
            continue;
        }
        TNgBroadcast *live = &channel->navigation.broadcast;
        const TNgAssistRecord *cached =
            &assistance
                 ->records[Bank(channel->constellation, channel->gpsSignal)][channel->prn - 1];
        const TNgAssistRecord received = {*live, now, channel->navigation.transmitTimeSeconds, 0};
        if (CompareGeneration(&received, cached) < 0 &&
            (Fresh(cached, now) || cached->broadcast.eph.health ||
             cached->broadcast.eph.galileoDataValidity)) {
            const TNgBroadcast current = *live;
            *live = cached->broadcast;
            live->iono = current.iono;
            live->ionoReceived = current.ionoReceived;
            channel->assistedOrbit = Fresh(cached, now);
            applied |= channel->assistedOrbit;
        }
    }
    return applied;
}

/** Primary period in seconds for the two supported assisted codes. */
static double PrimaryPeriod(unsigned system)
{
    return system == NG_CONSTELLATION_GPS ? 0.001 : 0.004;
}

/** Resolve the single common ambiguity of a coarse-time cohort on the first
 * independent RF label. A mixed cohort must shift by whole E1 periods. Never
 * repair an individual row to make it agree with the others. */
static int AnchorHistory(TNgCodeHistory *history, double difference)
{
    const double period = history->relativePeriod;
    if (period == 0) {
        return 0;
    }
    const double shift = period * round(difference / period);
    if (!isfinite(shift) || fabs(shift) > 2.0) {
        return 0;
    }
    for (unsigned slot = 0; slot < 64; ++slot) {
        if (history->pending[slot].prn) {
            history->pending[slot].boundary = Tow(history->pending[slot].boundary + shift);
        }
    }
    history->relativePeriod = 0;
    return 1;
}

/** Validate the integer itself. Use integration counts, not nominal sample time,
 * so oscillator drift and the DLL do not masquerade as an integer change. */
void NgAssistanceValidateCodes(TNgCodeHistory *history, const TNgTrackingSnapshot channels[64],
                               double sampleRate, TNgPvtSnapshot *solution)
{
    /* Compare the current code displacement to the trapezoidal integral of
     * independent Doppler velocity. A gross inconsistency over at most three
     * epochs with no sample gap prevents feedback and map jumps. Preserve
     * the raw solution and never replace it with an extrapolated position. */
    const TNgPvtSnapshot *last = &history->trusted;
    if (last->available && solution->available && solution->velocityAvailable &&
        last->epoch == solution->epoch && solution->sample > last->sample && sampleRate > 0) {
        const double seconds = (double)(solution->sample - last->sample) / sampleRate;
        if (seconds <= 3.1) {
            double difference[3];
            for (unsigned axis = 0; axis < 3; ++axis) {
                difference[axis] =
                    solution->ecef[axis] - last->ecef[axis] -
                    0.5 * seconds * (solution->velocity[axis] + last->velocity[axis]);
            }
            solution->motionInconsistent =
                hypot(hypot(difference[0], difference[1]), difference[2]) > 100.0;
        }
    }
    for (unsigned slot = 0; slot < 64; ++slot) {
        TNgCodeDecision *pending = &history->pending[slot];
        const TNgTrackingSnapshot *channel = &channels[slot];
        if (!pending->prn) {
            continue;
        }
        if (!channel->active || !channel->pll || channel->holdover ||
            channel->epoch != solution->epoch || channel->prn != pending->prn ||
            channel->constellation != pending->system ||
            channel->trackingStartSample != pending->start ||
            channel->integrations < pending->periods) {
            pending->prn = 0;
            continue;
        }
        if (channel->navigation.towValid) {
            const double period = PrimaryPeriod(channel->constellation);
            const double predicted = pending->boundary +
                                     (double)(channel->integrations - pending->periods) * period +
                                     channel->codePhaseChips / 1023000.0;
            const double error =
                remainder(channel->navigation.transmitTimeSeconds - predicted, NG_ASSIST_WEEK);
            const double commonPeriod = history->relativePeriod;
            const int reference = AnchorHistory(history, error);
            const double residual = reference ? remainder(error, commonPeriod) : error;
            if (fabs(residual) < 0.25 * period) {
                solution->confirmedCodes += !reference;
            } else {
                ++solution->rejectedCodes;
                history->blocked = 1;
                history->trusted.available = 0;
            }
            pending->prn = 0;
        }
    }
    if (NgPvtCodeQualified(solution) && solution->velocityAvailable) {
        history->trusted = *solution;
        history->blocked = 0;
    }
}

/** Correct the geometric code range for satellite clock and Earth rotation.
 * A first-order Sagnac term is sufficient for integer selection. The final QR
 * solver still rotates the satellite iteratively and applies atmospheric delays. */
static int CodeRange(const TNgBroadcast *broadcast, unsigned system, const double receiver[3],
                     double transmit, double *range)
{
    double satellite[3], velocity[3], clock, drift;
    if (!NgPvtSatellite(broadcast, system, Tow(transmit), satellite, velocity, &clock, &drift)) {
        return 0;
    }
    const double rotation =
        7.2921151467e-5 / NG_ASSIST_C * (satellite[0] * receiver[1] - satellite[1] * receiver[0]);
    *range = hypot(hypot(satellite[0] - receiver[0], satellite[1] - receiver[1]),
                   satellite[2] - receiver[2]) +
             rotation - NG_ASSIST_C * clock;
    return isfinite(*range) && *range > 1e7 && *range < 4e7;
}

/** Derive transmit phase at the solution sample from measured receiver time minus
 * clock-corrected flight time. Reuse the short-bridge position allowance. Only
 * constellations with an independently solved clock can supply a phase reference. */
void NgAssistanceCodeWindows(const TNgAssistance *assistance, const TNgPvtSnapshot *solution,
                             double now, TNgCodeWindows windows[2])
{
    memset(windows, 0, 2 * sizeof(*windows));
    if (!NgPvtCodeQualified(solution) || !solution->velocityAvailable) {
        return;
    }
    for (unsigned bank = 0; bank < 2; ++bank) {
        if (!(bank ? solution->galileo : solution->gps)) {
            continue;
        }
        TNgCodeWindows *table = &windows[bank];
        const double bias = bank ? solution->clockGalileo : solution->clockGps;
        const double reception = solution->towSeconds - bias / NG_ASSIST_C;
        table->epoch = solution->epoch;
        table->sample = solution->sample;
        table->radius = 3000.0 * 1023000.0 / NG_ASSIST_C;
        for (unsigned prn = 1; prn <= 32; ++prn) {
            const TNgBroadcast *orbit =
                NgAssistanceBroadcast(assistance, bank + 1, prn, NG_GPS_L1_CA, now);
            double range;
            double rate, elevation, speed, geometricRange;
            if (orbit &&
                Geometry(orbit, bank + 1, solution->ecef, Tow(reception - 0.070), 0, &range, &rate,
                         &elevation, &speed, &geometricRange) &&
                elevation > 0) {
                table->phase[prn - 1] =
                    remainder(reception - range / NG_ASSIST_C, PrimaryPeriod(bank + 1)) * 1023000.0;
                table->valid |= UINT64_C(1) << (prn - 1);
            }
        }
    }
}

/** Restrict tentative rows to current, qualified primary-code tracking. */
static int CodeEligible(const TNgTrackingSnapshot *channel, uint64_t epoch, uint64_t sample,
                        double sampleRate, int assisted)
{
    const unsigned system = channel->constellation;
    return channel->active && channel->pll && !channel->holdover && channel->mainPeakVerified &&
           (system == NG_CONSTELLATION_GALILEO ||
            (system == NG_CONSTELLATION_GPS && channel->gpsSignal == NG_GPS_L1_CA &&
             (assisted || channel->navigation.bitSynchronized))) &&
           NgSatellitePrnValid((TNgConstellation)system, channel->prn) && channel->epoch == epoch &&
           channel->endSample <= sample &&
           (double)(sample - channel->endSample) <= ceil(sampleRate * PrimaryPeriod(system)) &&
           channel->codePhaseChips >= 0 &&
           channel->codePhaseChips < 1023000 * PrimaryPeriod(system) &&
           channel->codeRateHz > 1000000 && channel->codeRateHz < 1050000 &&
           isfinite(channel->dopplerHz);
}

/** Shift only the centres of unclaimed windows. The median rejects outlying
 * tracking loops. A majority within 100 Hz is required, and the original
 * uncertainty is retained for motion, temperature drift and orbit errors.
 * Never subtract this estimate from tracking or PVT observations. */
int NgAssistanceCarrierOffset(const TNgAssistance *assistance,
                              const TNgTrackingSnapshot channels[64], uint64_t epoch,
                              uint64_t sample, double sampleRate, double hostUnix, double *offset)
{
    if (!NgAssistanceBoundedPosition(assistance, NgAssistanceNow(assistance, hostUnix))) {
        return 0;
    }
    uint64_t seen[2] = {0};
    double errors[64];
    unsigned count = 0;
    for (unsigned slot = 0; slot < 64; ++slot) {
        const TNgTrackingSnapshot *channel = &channels[slot];
        const unsigned system = channel->constellation;
        if (!CodeEligible(channel, epoch, sample, sampleRate, 1) ||
            (double)channel->integrations * PrimaryPeriod(system) < 0.1) {
            continue;
        }
        const uint64_t bit = UINT64_C(1) << (channel->prn - 1);
        double doppler, range;
        if ((seen[system - 1] & bit) ||
            !NgAssistancePredict(assistance, system, channel->prn, NG_GPS_L1_CA, hostUnix, &doppler,
                                 &range)) {
            continue;
        }
        seen[system - 1] |= bit;
        const double error = channel->dopplerHz - doppler;
        unsigned index = count++;
        while (index && errors[index - 1] > error) {
            errors[index] = errors[index - 1];
            --index;
        }
        errors[index] = error;
    }
    if (count < 3) {
        return 0;
    }
    const double median = 0.5 * (errors[(count - 1) / 2] + errors[count / 2]);
    unsigned agreeing = 0;
    for (unsigned index = 0; index < count; ++index) {
        agreeing += fabs(errors[index] - median) <= 100;
    }
    if (agreeing < 3 || 2 * agreeing <= count) {
        return 0;
    }
    *offset = median;
    return 1;
}

/** @brief Select a common reception epoch modulo the longest measured primary.
 * @details The orbit reference provides a coarse second only. The receiver
 * clock phase comes from an observed primary plus predicted flight time.
 * A 4 ms E1 reference also fixes the 1 ms GPS lattice. A decoded time
 * label takes precedence, including one that failed the anchor checks.
 */
static double CoarseReception(const TNgAssistance *assistance,
                              const TNgTrackingSnapshot channels[64],
                              const TNgPvtSnapshot *solution, const double receiver[3],
                              double sampleRate, double now, double *reception)
{
    double longest = 0;
    for (unsigned slot = 0; slot < 64; ++slot) {
        const TNgTrackingSnapshot *channel = &channels[slot];
        if (!channel->active || !channel->pll || channel->epoch != solution->epoch) {
            continue;
        }
        if (channel->navigation.towValid || channel->navigation.howValid) {
            return 0;
        }
        if (!CodeEligible(channel, solution->epoch, solution->sample, sampleRate, 1)) {
            continue;
        }
        const unsigned system = channel->constellation;
        const double period = PrimaryPeriod(system);
        if (period <= longest) {
            continue;
        }
        const TNgAssistRecord *record = &assistance->records[system - 1][channel->prn - 1];
        const TNgBroadcast *radio = &channel->navigation.broadcast;
        if (!Fresh(record, now) ||
            (radio->ephemeridesReceived && (radio->eph.health || radio->eph.galileoDataValidity))) {
            continue;
        }
        const double approximate = Tow(record->nativeTow + (now - record->unixSeconds));
        double range;
        if (!CodeRange(&record->broadcast, system, receiver, approximate - 0.070, &range)) {
            continue;
        }
        const double elapsed = (double)(solution->sample - channel->endSample) / sampleRate;
        const double phase = (channel->codePhaseChips + elapsed * channel->codeRateHz) / 1023000;
        *reception = approximate + remainder(phase + range / NG_ASSIST_C - approximate, period);
        longest = period;
    }
    return longest;
}

/** @brief Reject isolated coarse solutions before committing any code integers.
 * @details A newly acquired channel can bias the extra time column while
 * fitting a low residual. Require another independent sample, consistent
 * within 20 ms of integrated time and 25 m of Doppler-propagated position.
 * A failed comparison starts a new pair. Neither trial seeds a PVT solver.
 */
static int ConsistentTrial(TNgCodeHistory *history, const TNgPvtSnapshot *candidate,
                           double sampleRate)
{
    const double bias = candidate->gps ? candidate->clockGps : candidate->clockGalileo;
    const double time = candidate->towSeconds - bias / NG_ASSIST_C;
    const double elapsed = history->trialSample && history->trialEpoch == candidate->epoch &&
                                   candidate->sample > history->trialSample
                               ? (double)(candidate->sample - history->trialSample) / sampleRate
                               : 0;
    double displacement = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double velocity = 0.5 * (candidate->velocity[axis] + history->trialVelocity[axis]);
        displacement = hypot(displacement, candidate->ecef[axis] - history->trialPosition[axis] -
                                               elapsed * velocity);
        history->trialPosition[axis] = candidate->ecef[axis];
        history->trialVelocity[axis] = candidate->velocity[axis];
    }
    const double error = remainder(time - history->trialTime - elapsed, NG_ASSIST_WEEK);
    history->trialTime = time;
    history->trialEpoch = candidate->epoch;
    history->trialSample = candidate->sample;
    return elapsed >= 0.1 && elapsed <= 1.5 && fabs(error) <= 0.020 && displacement <= 25.0;
}

/** @brief Recover code-period integers on a copy, never by synthesizing a range.
 * @details The first parity-valid HOW labels the end of word two as TOW - 4.8 s.
 * At a common sample, tRx = tTx(ref) + rho(ref)/c where rho includes the clock.
 * The conventional solver retains its nominal latest transmit time + 70 ms.
 * Only round (tRx - rho/c - phase) / period when the full differential bound
 * lies inside one cell. The 1 km allowance covers coarse propagation, atmosphere,
 * clock and timing extrapolation. This is a conservative engineering gate, not
 * a certified protection level. Absolute host UTC never labels a USB sample.
 */
void NgAssistanceResolveCodes(const TNgAssistance *assistance, TNgCodeHistory *history,
                              TNgTrackingSnapshot channels[64], const TNgTrackingConfig *config,
                              double sampleRate, double now, const TNgSbasCorrections *corrections,
                              TNgPvtSnapshot *solution)
{
    /* An exactly determined conventional fix confirms no redundant code.
     * Assisted can add still-untimed rows to that epoch. Preserve the radio
     * solution unless the augmented candidate passes every existing check. */
    const int canAddRedundancy = config->startMode == NG_START_ASSISTED &&
                                 !solution->codeDegreesOfFreedom && !solution->provisionalCodes &&
                                 !solution->motionInconsistent && !solution->rejectedCodes;
    if (history->blocked || (solution->available && !canAddRedundancy) || !(sampleRate > 0) ||
        !isfinite(sampleRate) || config->startMode == NG_START_COLD ||
        config->assistanceRadioOrbitOnly) {
        return;
    }
    const TNgPvtSnapshot *trusted = &history->trusted;
    const double elapsed = trusted->available && trusted->epoch == solution->epoch &&
                                   solution->sample >= trusted->sample
                               ? (double)(solution->sample - trusted->sample) / sampleRate
                               : 1e9;
    const int recent = elapsed <= 2.5;
    const double *receiver = recent ? trusted->ecef : NgAssistanceBoundedPosition(assistance, now);
    const double radius = recent ? 1000.0 + 500.0 * elapsed : assistance->manualRadiusMetres;
    const double bound = 2 * radius + 1000.0;
    if (!receiver || !(radius > 0 && bound < 0.0005 * NG_ASSIST_C)) {
        return;
    }
    double reception = 0;
    double commonPeriod = 0;
    const int assisted = config->startMode == NG_START_ASSISTED;
    int anchored = 0;
    uint64_t tentative = 0;
    /* Prefer a fully checked subframe. A two-word anchor must also agree with
     * the epoch of an independently current broadcast record to within 2 s. */
    for (unsigned pass = 0; pass < 2 && !anchored; ++pass) {
        for (unsigned slot = 0; slot < 64; ++slot) {
            TNgTrackingSnapshot *channel = &channels[slot];
            TNgNavigationSnapshot *nav = &channel->navigation;
            if (!CodeEligible(channel, solution->epoch, solution->sample, sampleRate, assisted) ||
                (pass == 0 ? !nav->towValid
                           : nav->towValid || !nav->howValid ||
                                 channel->constellation != NG_CONSTELLATION_GPS ||
                                 nav->howElapsedMs >= 4800)) {
                continue;
            }
            double transmit = nav->transmitTimeSeconds;
            const TNgBroadcast *anchor = &nav->broadcast;
            if (pass) {
                const TNgAssistRecord *record = &assistance->records[0][channel->prn - 1];
                transmit = Tow(nav->howNextTow - 4.8 + nav->howElapsedMs * 0.001 +
                               channel->codePhaseChips / 1023000.0);
                if (!Fresh(record, now) ||
                    fabs(remainder(transmit - record->nativeTow - (now - record->unixSeconds),
                                   NG_ASSIST_WEEK)) > 2.0) {
                    continue;
                }
                if (nav->broadcast.ephemeridesReceived &&
                    (nav->broadcast.eph.health || nav->broadcast.eph.galileoDataValidity)) {
                    continue;
                }
                anchor = &record->broadcast;
            }
            transmit += (double)(solution->sample - channel->endSample) / sampleRate *
                        channel->codeRateHz / 1023000.0;
            double range;
            if (anchor->eph.health || anchor->eph.galileoDataValidity ||
                !CodeRange(anchor, channel->constellation, receiver, transmit, &range)) {
                continue;
            }
            reception = transmit + range / NG_ASSIST_C;
            anchored = 1;
            break;
        }
    }
    if (!anchored && recent && (trusted->gps || trusted->galileo)) {
        const double bias = trusted->gps ? trusted->clockGps : trusted->clockGalileo;
        reception =
            trusted->towSeconds + elapsed - (bias + elapsed * trusted->clockDrift) / NG_ASSIST_C;
    } else if (!anchored) {
        if (!assisted) {
            return;
        }
        commonPeriod =
            CoarseReception(assistance, channels, solution, receiver, sampleRate, now, &reception);
        if (!commonPeriod) {
            return;
        }
    }
    for (unsigned slot = 0; slot < 64; ++slot) {
        TNgTrackingSnapshot *channel = &channels[slot];
        TNgNavigationSnapshot *nav = &channel->navigation;
        if (nav->towValid ||
            !CodeEligible(channel, solution->epoch, solution->sample, sampleRate, assisted)) {
            continue;
        }
        const unsigned system = channel->constellation;
        const TNgBroadcast *orbit =
            NgAssistanceBroadcast(assistance, system, channel->prn, NG_GPS_L1_CA, now);
        double range;
        if (!orbit ||
            (nav->broadcast.ephemeridesReceived &&
             (nav->broadcast.eph.health || nav->broadcast.eph.galileoDataValidity)) ||
            !CodeRange(orbit, system, receiver, reception - 0.070, &range)) {
            continue;
        }
        const double period = PrimaryPeriod(system);
        const double fraction = channel->codePhaseChips / 1023000.0;
        const double delta = (double)(solution->sample - channel->endSample) / sampleRate *
                             channel->codeRateHz / 1023000.0;
        const double estimate = reception - range / NG_ASSIST_C - delta - fraction;
        const double boundary = period * round(estimate / period);
        const double separation = fabs(boundary - estimate) * NG_ASSIST_C;
        if (!(separation <= bound && separation + bound < period * NG_ASSIST_C * 0.5)) {
            continue;
        }
        if (system == NG_CONSTELLATION_GPS && nav->howValid) {
            const double measured = nav->howNextTow - 4.8 + nav->howElapsedMs * 0.001;
            if (fabs(remainder(boundary - measured, NG_ASSIST_WEEK)) > period * 0.25) {
                ++solution->rejectedCodes;
                history->blocked = 1;
                return;
            }
        }
        const TNgCodeDecision *pending = &history->pending[slot];
        if (pending->prn && !commonPeriod) {
            const double elapsedCodes = (double)(channel->integrations - pending->periods) * period;
            const double difference =
                remainder(boundary - pending->boundary - elapsedCodes, NG_ASSIST_WEEK);
            const double lattice = history->relativePeriod;
            const double residual =
                AnchorHistory(history, difference) ? remainder(difference, lattice) : difference;
            if (!(fabs(residual) < period * 0.25)) {
                history->blocked = 1;
                ++solution->rejectedCodes;
                return;
            }
        }
        nav->transmitTimeSeconds = Tow(boundary + fraction);
        nav->towValid = 1;
        /* Orbit freshness does not qualify the separately aged ionosphere
         * record. Preserve the RF model or let ApplyIono qualify a local one. */
        const TNgBroadcast current = nav->broadcast;
        nav->broadcast = *orbit;
        channel->assistedOrbit = 1;
        nav->broadcast.iono = current.iono;
        nav->broadcast.ionoReceived = current.ionoReceived;
        tentative |= UINT64_C(1) << slot;
    }
    if (!tentative) {
        return;
    }
    unsigned fittedRows = 0;
    if (commonPeriod) {
        double offset;
        fittedRows = NgPvtRefineCodeEpoch(channels, tentative, solution->epoch, solution->sample,
                                          sampleRate, receiver, reception, &offset);
        if (!fittedRows) {
            return;
        }
        const double shift = commonPeriod * round(offset / commonPeriod);
        for (unsigned slot = 0; slot < 64; ++slot) {
            if (tentative & (UINT64_C(1) << slot)) {
                TNgNavigationSnapshot *nav = &channels[slot].navigation;
                nav->transmitTimeSeconds = Tow(nav->transmitTimeSeconds + shift);
            }
        }
    }
    NgAssistanceApplyIono(assistance, channels, now);
    TNgPvtSnapshot candidate;
    /* Evaluate the selected method on one epoch so that the qualification
     * still requires current Doppler, and provisional ambiguities cannot
     * affect the conventional estimator's history. */
    TNgPvtEstimator provisionalEstimator = {0};
    NgPvtComputeConfigured(&provisionalEstimator, config->pvtMethod, &config->pvtProcessNoise,
                           channels, solution->epoch, solution->sample, sampleRate,
                           config->broadcastIonosphere, config->preferGpsL1c, corrections,
                           &candidate);
    if (commonPeriod) {
        if (candidate.satellites != fittedRows || candidate.codeDegreesOfFreedom <= 1) {
            return;
        }
        --candidate.codeDegreesOfFreedom;
        candidate.coarseTime = 1;
    }
    if (!NgPvtCodeQualified(&candidate) || !candidate.velocityAvailable ||
        hypot(hypot(candidate.ecef[0] - receiver[0], candidate.ecef[1] - receiver[1]),
              candidate.ecef[2] - receiver[2]) > radius) {
        return;
    }
    if (commonPeriod && !ConsistentTrial(history, &candidate, sampleRate)) {
        return;
    }
    /* Preserve the first unanchored cohort until independent time arrives.
     * A new fit can move by whole primaries and must not overwrite those
     * decisions or mix them with a previous absolute assignment. */
    int retain = 0;
    for (unsigned slot = 0; slot < 64; ++slot) {
        retain |= history->pending[slot].prn != 0;
    }
    if (!retain) {
        history->relativePeriod = commonPeriod;
    } else if (!commonPeriod && history->relativePeriod) {
        return;
    }
    for (unsigned slot = 0; slot < 64; ++slot) {
        if (!(tentative & (UINT64_C(1) << slot))) {
            continue;
        }
        const TNgTrackingSnapshot *channel = &channels[slot];
        for (unsigned row = 0; row < candidate.skyCount; ++row) {
            if (candidate.sky[row].prn == channel->prn &&
                candidate.sky[row].constellation == channel->constellation) {
                if (!commonPeriod || !retain) {
                    history->pending[slot] =
                        (TNgCodeDecision){channel->trackingStartSample, channel->integrations,
                                          channel->navigation.transmitTimeSeconds -
                                              channel->codePhaseChips / 1023000.0,
                                          channel->prn, channel->constellation};
                }
                ++candidate.provisionalCodes;
                break;
            }
        }
    }
    if (candidate.provisionalCodes) {
        candidate.startupAssistance = 1;
        candidate.confirmedCodes = solution->confirmedCodes;
        *solution = candidate;
    }
}
