/** @file hackrf_rx_probe_win.c @brief Measure the live RX transport and ring on Windows. */
#include "ngene/receiver.h"
#include "common/platform/platform.h"
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <tlhelp32.h>

typedef struct {
    HANDLE handle;        /**< Retained until RX stops so joined threads can still be measured. */
    int priority;         /**< Windows scheduling priority at startup. */
    DWORD threadId;       /**< Windows thread identifier within the run. */
    uint64_t created;     /**< Thread creation time in Windows FILETIME units. */
    uint64_t startCycles; /**< Cumulative thread cycles sampled immediately after RX start. */
    uint64_t startCpu;    /**< Cumulative user and kernel CPU in 100 ns units. */
} TNgRxProbeThread;

typedef struct {
    TNgRxProbeThread threads[32]; /**< Threads present when frontend start returns. */
    size_t threadCount;           /**< Entries with valid handles and initial measurements. */
    unsigned stallMs;    /**< Requested receiver pause in milliseconds, zero if disabled. */
    unsigned stallCount; /**< Number of receiver pauses completed. */
    double nextStall;    /**< Monotonic deadline for the next receiver pause, seconds. */
    double longestStall; /**< Longest observed receiver pause, seconds. */
} TNgRxProbe;

/** @brief Decode the unsigned 64-bit Windows time value in 100 ns units. */
static uint64_t Ticks(FILETIME time)
{
    return ((uint64_t)time.dwHighDateTime << 32) | time.dwLowDateTime;
}

/** @brief Query CPU ticks and cycles for a retained live or joined thread handle. */
static int ReadThread(TNgRxProbeThread *thread, uint64_t *cpu, uint64_t *cycles)
{
    FILETIME creation;
    FILETIME exitTime;
    FILETIME kernel;
    FILETIME user;
    if (!GetThreadTimes(thread->handle, &creation, &exitTime, &kernel, &user) ||
        !QueryThreadCycleTime(thread->handle, cycles)) {
        return 0;
    }
    thread->created = Ticks(creation);
    *cpu = Ticks(kernel) + Ticks(user);
    return 1;
}

/** @brief Sort by creation time to inspect worker order against frontend startup. */
static int ByCreation(const void *left, const void *right)
{
    const TNgRxProbeThread *first = left;
    const TNgRxProbeThread *second = right;
    return (first->created > second->created) - (first->created < second->created);
}

/** @brief Capture worker identities once after startup, before the receiver begins reading. */
static void Started(void *context, const TNgStreamInfo *info)
{
    TNgRxProbe *probe = context;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry = {sizeof(entry)};
    (void)info;
    if (snapshot != INVALID_HANDLE_VALUE) {
        for (BOOL have = Thread32First(snapshot, &entry); have;
             have = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != GetCurrentProcessId() ||
                probe->threadCount == sizeof(probe->threads) / sizeof(probe->threads[0])) {
                continue;
            }
            TNgRxProbeThread *thread = &probe->threads[probe->threadCount];
            thread->threadId = entry.th32ThreadID;
            thread->handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread->threadId);
            if (thread->handle != NULL &&
                ReadThread(thread, &thread->startCpu, &thread->startCycles)) {
                thread->priority = GetThreadPriority(thread->handle);
                ++probe->threadCount;
            } else if (thread->handle != NULL) {
                CloseHandle(thread->handle);
            }
        }
        CloseHandle(snapshot);
    }
    qsort(probe->threads, probe->threadCount, sizeof(probe->threads[0]), ByCreation);
    probe->nextStall = NgMonotonicSeconds() + 2.0;
}

/** @brief Delay the receiver every two seconds while USB and the common worker remain runnable. */
static void Progress(void *context, const TNgReceiverStats *stats)
{
    TNgRxProbe *probe = context;
    double now = NgMonotonicSeconds();
    (void)stats;
    if (now >= probe->nextStall) {
        Sleep(probe->stallMs);
        double delay = NgMonotonicSeconds() - now;
        if (delay > probe->longestStall) {
            probe->longestStall = delay;
        }
        ++probe->stallCount;
        probe->nextStall += 2.0;
    }
}

/** @brief Print worker times and close captured handles after all receiver work has exited. */
static int ReportThreads(TNgRxProbe *probe)
{
    int measured = 1;
    for (size_t index = 0; index < probe->threadCount; ++index) {
        TNgRxProbeThread *thread = &probe->threads[index];
        uint64_t cpu;
        uint64_t cycles;
        if (ReadThread(thread, &cpu, &cycles)) {
            printf("thread,%zu,%lu,%d,%d,%" PRIu64 ",%.7f,%" PRIu64 "\n", index,
                   (unsigned long)thread->threadId, thread->threadId == GetCurrentThreadId(),
                   thread->priority, thread->created - probe->threads[0].created,
                   (double)(cpu - thread->startCpu) * 1e-7, cycles - thread->startCycles);
        } else {
            measured = 0;
        }
        CloseHandle(thread->handle);
    }
    return measured && probe->threadCount >= 3;
}

/** @brief Read process-wide user plus kernel CPU seconds, including the USB helper threads. */
static double ProcessCpu(void)
{
    FILETIME creation;
    FILETIME exitTime;
    FILETIME kernel;
    FILETIME user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exitTime, &kernel, &user)) {
        return -1;
    }
    return (double)(Ticks(kernel) + Ticks(user)) * 1e-7;
}

/** @brief Measure the real frontend with no recording, FFT, GNSS channels or transmit. */
int main(int argc, char **argv)
{
    TNgConfig config;
    TNgFrontend frontend = {0};
    TNgReceiverStats stats = {0};
    TNgError error = {{0}};
    TNgConditioner bypass = NgConditionerBypass();
    TNgRxProbe probe = {0};
    TNgReceiverHooks hooks = {0};
    if (argc != 3 && argc != 4) {
        fputs("Usage: hackrf_rx_probe_win {rateHz seconds | --config FILE} [receiverStallMs]\n",
              stderr);
        return 2;
    }
    probe.stallMs = argc == 4 ? (unsigned)strtoul(argv[3], NULL, 10) : 0;
    hooks.context = &probe;
    hooks.started = Started;
    if (probe.stallMs != 0) {
        hooks.progress = Progress;
    }
    if (strcmp(argv[1], "--config") == 0) {
        NgConfigDefaults(&config);
        if (NgConfigLoad(argv[2], &config, &error) != NG_OK) {
            fprintf(stderr, "%s\n", error.message);
            return 2;
        }
        if (config.frontend != NG_FRONTEND_HACKRF && config.frontend != NG_FRONTEND_RTLSDR) {
            fputs("Select a HackRF or RTL-SDR RX profile.\n", stderr);
            return 2;
        }
    } else {
        NgConfigDefaults(&config);
        config.frontend = NG_FRONTEND_HACKRF;
        config.sampleRateHz = (uint32_t)strtoul(argv[1], NULL, 10);
        config.centerFrequencyHz = UINT64_C(1575381500);
        config.signalFrequencyHz = UINT64_C(1575420000);
        config.lnaGainDb = 16;
        config.vgaGainDb = 20;
        config.rfAmp = 0;
        config.antennaPower = 0;
        config.bandwidthHz = config.sampleRateHz == 8183800 ? 8000000 : 15000000;
        config.windowSamples = 16384;
        config.ingressBlocks = 128;
        config.runSeconds = strtod(argv[2], NULL);
    }
    config.recordingEnabled = 0;
    if (config.runSeconds <= 0 || !isfinite(config.runSeconds)) {
        fputs("The run duration must be positive and finite.\n", stderr);
        return 2;
    }
    if (NgFrontendOpen(&config, &frontend, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    double cpuStart = ProcessCpu();
    int result =
        NgReceiverRunEx(&config, &frontend, &bypass, NULL, 0, NULL, NULL, &stats, &hooks, &error);
    double cpuEnd = ProcessCpu();
    const TNgFrontendStats *input = &stats.frontend;
    printf("%u,%.6f,%.6f,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
           ",%zu,%zu,%.9f\n",
           config.sampleRateHz, stats.wallSeconds, cpuEnd - cpuStart, input->receivedSamples,
           stats.processedSamples, input->droppedSamples, input->transportErrors, stats.gapEvents,
           input->discardedOnStop, input->nativeIngress.highWaterBlocks,
           input->commonIngress.highWaterBlocks, input->firstTransferSeconds);
    int hasThreadTimes = ReportThreads(&probe);
    printf("stalls,%u,%.6f\n", probe.stallCount, probe.longestStall);
    printf("queues,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
           input->nativeDroppedSamples, input->commonDroppedSamples, input->queuedSamples,
           input->nativeIngress.overflowEvents, input->commonIngress.overflowEvents);
    NgFrontendDestroy(&frontend);
    if (result != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    if (!hasThreadTimes || cpuStart < 0 || cpuEnd < 0) {
        fputs("CPU measurement incomplete.\n", stderr);
        return 1;
    }
    return 0;
}
