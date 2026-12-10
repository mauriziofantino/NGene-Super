/** @file assistance.c @brief Persistent broadcast assistance and relative code-time alignment. */
#include "tracking/assistance.h"
#include "platform/files.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#else
extern char **environ;
#endif
#endif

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
    return record->broadcast.ephemeridesReceived && !record->broadcast.eph.health &&
           !record->broadcast.eph.galileoDataValidity && elapsed >= 0 && elapsed <= NG_ASSIST_AGE &&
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
                const int generation = CompareGeneration(&record, current);
                if (generation > 0 ||
                    (local && generation == 0 && record.unixSeconds >= current->unixSeconds)) {
                    if (current->ionoUnix > record.ionoUnix) {
                        record.broadcast.iono = current->broadcast.iono;
                        record.broadcast.ionoReceived = current->broadcast.ionoReceived;
                        record.ionoUnix = current->ionoUnix;
                    }
                    *current = record;
                    changed = 1;
                } else if (record.ionoUnix > current->ionoUnix) {
                    current->broadcast.iono = record.broadcast.iono;
                    current->broadcast.ionoReceived = record.broadcast.ionoReceived;
                    current->ionoUnix = record.ionoUnix;
                    changed = 1;
                }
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

/** Locate the packaged importer beside the receiver, or the source importer in a build. */
static const char *ImportScript(char path[1024])
{
    int located = 0;
#ifdef _WIN32
    const DWORD length = GetModuleFileNameA(NULL, path, 1024);
    located = length > 0 && length < 1024;
#elif defined(__APPLE__)
    uint32_t capacity = 1024;
    located = _NSGetExecutablePath(path, &capacity) == 0;
#else
    const ssize_t length = readlink("/proc/self/exe", path, 1023);
    if (length > 0 && length < 1023) {
        path[length] = 0;
        located = 1;
    }
#endif
    if (located) {
        char *separator = strrchr(path, '/');
#ifdef _WIN32
        char *backslash = strrchr(path, '\\');
        if (backslash && (!separator || backslash > separator)) {
            separator = backslash;
        }
#endif
        const char script[] = "import-gnss-navigation.py";
        uint64_t bytes;
        if (separator && (size_t)(separator + 1 - path) + sizeof(script) <= 1024) {
            memcpy(separator + 1, script, sizeof(script));
            if (NgRegularFile(path, &bytes) == 0) {
                return path;
            }
        }
    }
    return NGENE_NAV_IMPORT_SOURCE;
}

void NgAssistanceStartWeb(TNgAssistance *assistance, const char *directory)
{
    char path[1024];
    const char *script = ImportScript(path);
    uint64_t bytes;
    if (NgRegularFile(script, &bytes) != 0) {
        fprintf(stderr, "NGene: navigation web importer is unavailable\n");
        return;
    }
#ifdef _WIN32
    char command[2048];
    char python[1024];
    DWORD pythonLength = GetEnvironmentVariableA("NGENE_NAV_PYTHON", python, sizeof(python));
    if (!pythonLength) {
        pythonLength = SearchPathA(NULL, "python.exe", NULL, sizeof(python), python, NULL);
    }
    if (!pythonLength || pythonLength >= sizeof(python)) {
        fprintf(stderr, "NGene: Python 3 is required for navigation web refresh\n");
        return;
    }
    /* A trailing directory separator must not escape the closing argument quote. */
    const int count = snprintf(command, sizeof(command),
                               "python -I \"%s\" --bkg-live --profile \"%s/.\"", script, directory);
    STARTUPINFOA startup = {0};
    PROCESS_INFORMATION process = {0};
    startup.cb = sizeof(startup);
    if (count > 0 && (size_t)count < sizeof(command) &&
        CreateProcessA(python, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup,
                       &process)) {
        CloseHandle(process.hThread);
        assistance->webProcess = (intptr_t)process.hProcess;
        return;
    }
#else
    char *python = getenv("NGENE_NAV_PYTHON");
    char *const arguments[] = {python && *python ? python : "python3",
                               "-I",
                               (char *)script,
                               "--bkg-live",
                               "--profile",
                               (char *)directory,
                               NULL};
    pid_t process;
#if defined(__APPLE__)
    char **environment = *_NSGetEnviron();
#else
    char **environment = environ;
#endif
    if (posix_spawnp(&process, arguments[0], NULL, NULL, arguments, environment) == 0) {
        assistance->webProcess = (intptr_t)process;
        return;
    }
#endif
    fprintf(stderr, "NGene: unable to start navigation web refresh (Python 3 required)\n");
}

int NgAssistancePollWeb(TNgAssistance *assistance)
{
    if (!assistance->webProcess) {
        return 0;
    }
#ifdef _WIN32
    HANDLE process = (HANDLE)assistance->webProcess;
    DWORD status = 1;
    if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
        return 0;
    }
    const int success = GetExitCodeProcess(process, &status) && status == 0;
    CloseHandle(process);
#else
    int status;
    const pid_t result = waitpid((pid_t)assistance->webProcess, &status, WNOHANG);
    if (!result || (result < 0 && errno == EINTR)) {
        return 0;
    }
    const int success = result > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
    assistance->webProcess = 0;
    if (!success) {
        fprintf(stderr, "NGene: navigation web refresh failed; retaining local data\n");
        return 0;
    }
    return Load(assistance, assistance->importPath, 0);
}

void NgAssistanceStopWeb(TNgAssistance *assistance)
{
    if (!assistance->webProcess || NgAssistancePollWeb(assistance) || !assistance->webProcess) {
        return;
    }
#ifdef _WIN32
    HANDLE process = (HANDLE)assistance->webProcess;
    if (TerminateProcess(process, 1)) {
        WaitForSingleObject(process, INFINITE);
    }
    CloseHandle(process);
#else
    const pid_t process = (pid_t)assistance->webProcess;
    kill(process, SIGKILL);
    while (waitpid(process, NULL, 0) < 0 && errno == EINTR) {
    }
#endif
    assistance->webProcess = 0;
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
    if (solution && solution->available && !(solution->startupAssistance & 2)) {
        assistance->positionUnix = now;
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
                        TNgGpsSignal signal, double now, double *doppler, double *range)
{
    const TNgBroadcast *broadcast = NgAssistanceBroadcast(assistance, system, prn, signal, now);
    if (!broadcast || signal != NG_GPS_L1_CA || !PositionValid(assistance, now)) {
        return 0;
    }
    const TNgAssistRecord *record = &assistance->records[Bank(system, signal)][prn - 1];
    double rate, elevation;
    if (!Geometry(broadcast, system, assistance->position,
                  Tow(record->nativeTow + now - record->unixSeconds), range, &rate, &elevation)) {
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
            applied |= Fresh(cached, now);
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
        const double rangeBound = 2.0 * positionBound + 300.0;
        if (rangeBound >= period * NG_ASSIST_C / 2.0 || !isfinite(mismatch) ||
            fabs(mismatch) * NG_ASSIST_C > rangeBound) {
            continue;
        }
        const TNgBroadcast current = channel->navigation.broadcast;
        channel->navigation.broadcast = *broadcast;
        channel->navigation.broadcast.iono = current.iono;
        channel->navigation.broadcast.ionoReceived = current.ionoReceived;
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
