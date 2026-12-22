/** @file rx_native_probe_linux.c @brief Measure only the native frontend and queue. */
#define _POSIX_C_SOURCE 200809L
#include "ngene/frontend.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/** @brief Read seconds from a Linux wall or CPU clock. */
static double ClockSeconds(clockid_t clock)
{
    struct timespec value;
    return clock_gettime(clock, &value) == 0 ? value.tv_sec + value.tv_nsec * 1e-9 : -1;
}

/** @brief Drain immutable native blocks and check continuity without touching their payloads. */
static int Measure(TNgFrontend *frontend, double seconds, TNgError *error)
{
    const double warmupEnd = ClockSeconds(CLOCK_MONOTONIC) + 0.4;
    double wallStart = 0, cpuStart = 0, threadStart = 0, wallEnd;
    uint64_t expected = 0, epoch = 0, pairs = 0, blocks = 0, gaps = 0;
    int result = NG_OK;
    do {
        TNgIqView view = {0};
        int acquireResult = frontend->ops->acquire(frontend->context, &view, 100, error);
        wallEnd = ClockSeconds(CLOCK_MONOTONIC);
        if (acquireResult == NG_OK) {
            if (blocks && (view.meta.firstSample != expected || view.meta.epoch != epoch ||
                           (view.meta.flags & NG_BLOCK_GAP))) {
                ++gaps;
            }
            ++blocks;
            expected = view.meta.firstSample + view.meta.count;
            epoch = view.meta.epoch;
            if (wallStart > 0) {
                pairs += view.meta.count;
            } else if (wallEnd >= warmupEnd) {
                wallStart = wallEnd;
                cpuStart = ClockSeconds(CLOCK_PROCESS_CPUTIME_ID);
                threadStart = ClockSeconds(CLOCK_THREAD_CPUTIME_ID);
            }
            frontend->ops->release(frontend->context);
        } else if (acquireResult != NG_TIMEOUT || wallEnd > warmupEnd + seconds + 2.0) {
            result = NG_ERROR;
            break;
        }
    } while (wallStart == 0 || wallEnd - wallStart < seconds);

    const double cpuEnd = ClockSeconds(CLOCK_PROCESS_CPUTIME_ID);
    const double threadEnd = ClockSeconds(CLOCK_THREAD_CPUTIME_ID);
    TNgError stopError = {{0}};
    if (frontend->ops->stop(frontend->context, &stopError) != NG_OK && result == NG_OK) {
        *error = stopError;
        result = NG_ERROR;
    }
    TNgFrontendStats stats = {0};
    frontend->ops->stats(frontend->context, &stats);
    printf("pairs=%" PRIu64 " gaps=%" PRIu64 " known_input_drops=%" PRIu64
           " transport_errors=%" PRIu64 " first_transfer_pairs=%" PRIu64
           " native_peak=%zu actual_rate=%u wall_s=%.9f cpu_s=%.9f consumer_cpu_s=%.9f\n",
           pairs, gaps, stats.droppedSamples, stats.transportErrors, stats.firstTransferSamples,
           stats.ingress.highWaterBlocks, frontend->info.sampleRateHz, wallEnd - wallStart,
           cpuEnd - cpuStart, threadEnd - threadStart);
    return result;
}

/** @brief Start the adapter directly, with no receiver, DSP, recording or common worker. */
int main(int argc, char **argv)
{
    TNgConfig config;
    TNgFrontend frontend = {0};
    TNgError error = {{0}};
    if (argc != 3 || strcmp(argv[1], "--config") != 0) {
        fputs("Usage: rx_native_probe_linux --config FILE\n", stderr);
        return 2;
    }
    NgConfigDefaults(&config);
    if (NgConfigLoad(argv[2], &config, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 2;
    }
    if (config.frontend == NG_FRONTEND_FILE || config.runSeconds <= 0 || config.recordingEnabled ||
        config.recordOnly) {
        fputs("Select a live source, a positive duration and capture without recording.\n", stderr);
        return 2;
    }
    if (NgFrontendOpenNative(&config, &frontend, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    int result = frontend.ops->start(frontend.context, &error);
    if (result == NG_OK) {
        result = Measure(&frontend, config.runSeconds, &error);
    }
    NgFrontendDestroy(&frontend);
    if (result != NG_OK) {
        fprintf(stderr, "%s\n", error.message[0] ? error.message : "Native stream ended early");
        return 1;
    }
    return 0;
}
