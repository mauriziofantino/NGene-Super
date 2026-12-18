#include "receiver/tracking/bank.h"
#include "common/platform/files.h"
/** @file main.c
 * @brief NGene command-line and embedded console entry point.
 */
#include "ngene/receiver.h"
#include "ngene/capture.h"
#include "ngene/build.h"
#include "ngene/dsp/fft.h"
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
#include "common/dsp/x86/avx2_available.h"
#endif
#ifdef NGENE_HAVE_WEB
#include "ngene/web.h"
#endif
#include <stdlib.h>
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
/** Signal-handler stop flag; accessed only as a volatile sig_atomic_t. */
static volatile sig_atomic_t interrupted = 0;

/**
 * @brief Latch a stop request from SIGINT or SIGTERM.
 *
 * @details
 * Signal handler only stores a sig_atomic_t flag; no allocation, I/O or locking.
 *
 * @param signum Signal number, intentionally unused.
 */
static void OnSignal(int signum)
{
    (void)signum;
    interrupted = 1;
}

/**
 * @brief Expose the signal flag through the engine stop predicate.
 *
 * @details
 * Called by receiver/service loops; no locks or side effects.
 *
 * @param context Unused predicate context.
 *
 * @return Nonzero when a signal requested shutdown.
 */
static int ShouldStop(void *context)
{
    (void)context;
    return interrupted != 0;
}

/**
 * @brief Select CLI/web mode, configure the receiver and run until completion.
 *
 * @details
 * Handles informational/device-list commands, INI loading, signal hooks and cleanup. Web mode
 * serves the embedded console; CLI mode captures/records samples and optionally searches GPS.
 * Tracking and navigation are not yet integrated.
 *
 * @param argc Command-line argument count.
 * @param argv NUL-terminated argument vector valid for process lifetime.
 *
 * @return Zero on success; 1 on runtime/startup failure; 2 on invalid command-line arguments.
 */
int main(int argc, char **argv)
{
    const char *path = "config/hackrf.ini";
    const char *replayPath = NULL;
    TNgError error = {{0}};
    TNgConfig config;
    TNgFrontend frontend;
    TNgReceiverStats stats;
    TNgAcquisition *acquisition = NULL;
    TNgTrackingBank *trackingBanks[NG_CONSTELLATION_COUNT] = {NULL};
    TNgAcquisition *galileoAcquisition = NULL;
    TNgAcquisition *beidouAcquisition = NULL;
    TNgChannel acquisitionChannels[NG_CONSTELLATION_COUNT];
    size_t acquisitionCount = 0;
    TNgConditioner conditioner = NgConditionerBypass();
    int result = NG_ERROR;
    int web = 0;
    int k;
    unsigned port = 8080;
    const char *outputDirectory = "captures";
    int explicitConfig = 0;
    if (argc == 2 && strcmp(argv[1], "--help") == 0) {
        puts(
            "NGene: [--web] [--config FILE] [--replay FILE] [--port 8080] [--output-dir "
            "captures]\n       "
            "--list-devices | --version\nC receiver, optional GPS/Galileo acquisition and local web console; no "
            "qualified navigation or PVT yet.");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("NGene %s %s/%s native-HackRF=%s; FFT=%s\n", NGENE_VERSION, NGENE_OS, NGENE_ARCH,
               (NgHackrfAvailable()) != 0 ? "yes" : "no", NgFftBackend());
        printf("native-RTL-SDR=%s; native-bladeRF=%s; native-SiGe=%s\n",
               NgFrontendAvailable(NG_FRONTEND_RTLSDR) ? "yes" : "no",
               NgFrontendAvailable(NG_FRONTEND_BLADERF) ? "yes" : "no",
               NgFrontendAvailable(NG_FRONTEND_SIGE) ? "yes" : "no");
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
        printf("CPU SSE2=%s; AVX2=%s\n", NgDspSse2Available() ? "yes" : "no",
               NgDspAvx2Available() ? "yes" : "no");
#endif
        printf("Compiled FFT kernels: Q14-AVX2=%s; INT32-AVX2=%s; INT32-NEON=%s\n",
               NGENE_BUILD_Q14_AVX2 ? "yes" : "no", NGENE_BUILD_INT32_AVX2 ? "yes" : "no",
               NGENE_BUILD_INT32_NEON ? "yes" : "no");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--list-devices") == 0) {
        TNgFrontendKind kind;
        result = NG_OK;
        for (kind = NG_FRONTEND_HACKRF; kind <= NG_FRONTEND_PLUTO;
             kind = (TNgFrontendKind)(kind + 1)) {
            if (NgFrontendAvailable(kind) && NgFrontendList(kind, stdout, &error) != NG_OK) {
                result = NG_ERROR;
            }
        }
        if (result != NG_OK) {
            fprintf(stderr, "%s\n", error.message);
        }
        return result == NG_OK ? 0 : 1;
    }
    for (k = 1; k < argc; ++k) {
        if (strcmp(argv[k], "--web") == 0) {
            web = 1;
        } else if (strcmp(argv[k], "--config") == 0 && k + 1 < argc) {
            path = argv[++k];
            explicitConfig = 1;
        } else if (strcmp(argv[k], "--replay") == 0 && k + 1 < argc) {
            replayPath = argv[++k];
        } else if (strcmp(argv[k], "--output-dir") == 0 && k + 1 < argc) {
            outputDirectory = argv[++k];
        } else if (strcmp(argv[k], "--port") == 0 && k + 1 < argc) {
            char *end;
            unsigned long value;
            errno = 0;
            value = strtoul(argv[++k], &end, 10);
            if (errno != 0 || *end != 0 || value < 1024 || value > 65535) {
                fputs("Invalid port\n", stderr);
                return 2;
            }
            port = (unsigned)value;
        } else {
            fputs("Usage: ngene [--web] [--config FILE] [--replay FILE] [--port N] [--output-dir "
                  "DIR]\n",
                  stderr);
            return 2;
        }
    }
#ifndef NGENE_HAVE_WEB
    (void)port;
    (void)outputDirectory;
    (void)explicitConfig;
#endif
    (void)signal(SIGINT, OnSignal);
    (void)signal(SIGTERM, OnSignal);
    if (web != 0) {
#ifdef NGENE_HAVE_WEB
        if (explicitConfig != 0) {
            if (NgConfigLoad(path, &config, &error) != NG_OK) {
                fprintf(stderr, "%s\n", error.message);
                return 1;
            }
        } else {
            NgConfigDefaults(&config);
            config.frontend = (NgHackrfAvailable()) != 0 ? NG_FRONTEND_HACKRF : NG_FRONTEND_FILE;
            config.runSeconds = 0;
            /* Reload the profile saved by the GUI, if it already exists. */
            char profile[1024];
            FILE *saved;
            if (snprintf(profile, sizeof(profile), "%s/receiver.ini", outputDirectory) >=
                (int)sizeof(profile)) {
                return 2;
            }
            saved = fopen(profile, "rb");
            if (saved != NULL) {
                result = NgConfigRead(saved, &config, &error);
                fclose(saved);
                if (result != NG_OK) {
                    fprintf(stderr,
                            "NGene: cannot load saved profile %s (%s). Opening the "
                            "stopped console with defaults. Save to replace it.\n",
                            profile, error.message);
                    NgConfigDefaults(&config);
                    config.frontend = NgHackrfAvailable() ? NG_FRONTEND_HACKRF : NG_FRONTEND_FILE;
                    config.runSeconds = 0;
                    error.message[0] = 0;
                }
            }
        }
        if (replayPath != NULL) {
            TNgCaptureMetadata metadata = {0};
            if (NgReplayConfigure(replayPath, &config, &metadata, &error) != NG_OK ||
                (metadata.available == 0 && explicitConfig == 0)) {
                fprintf(stderr, "%s\n",
                        error.message[0] != '\0' ? error.message
                                                 : "No capture metadata; provide an explicit "
                                                   "--config with stream parameters");
                return 1;
            }
        }
        result = NgWebRun(&config, port, outputDirectory, ShouldStop, NULL, &error);
        if (result != NG_OK) {
            fprintf(stderr, "%s\n", error.message);
        }
        return result == NG_OK ? 0 : 1;
#else
        fputs("Web support disabled; build with -DNGENE_WITH_WEB=ON\n", stderr);
        return 1;
#endif
    }
    if (replayPath != NULL) {
        TNgCaptureMetadata metadata = {0};
        NgConfigDefaults(&config);
        if ((explicitConfig != 0 && NgConfigLoad(path, &config, &error) != NG_OK) ||
            NgReplayConfigure(replayPath, &config, &metadata, &error) != NG_OK ||
            (metadata.available == 0 && explicitConfig == 0)) {
            fprintf(
                stderr, "%s\n",
                error.message[0] != '\0'
                    ? error.message
                    : "No capture metadata; provide an explicit --config with stream parameters");
            return 1;
        }
    } else if (NgConfigLoad(path, &config, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    if (NgFrontendOpen(&config, &frontend, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    (void)signal(SIGINT, OnSignal);
    (void)signal(SIGTERM, OnSignal);
    printf("NGene %s %s/%s\nsource=%s format=%s fs=%u pairs/s tune=%" PRIu64
           " Hz filter=%u Hz window=%zu pairs\n",
           NGENE_VERSION, NGENE_OS, NGENE_ARCH, frontend.info.sourceName,
           NgSampleFormatName(frontend.info.format), frontend.info.sampleRateHz,
           frontend.info.centerFrequencyHz, frontend.info.bandwidthHz, config.windowSamples);
    printf("signal=%" PRIu64 " Hz digital_IF=%" PRId64 " Hz conditioning=%s\n",
           frontend.info.signalFrequencyHz, frontend.info.digitalIfHz, conditioner.name);
    config.acquisition.enabled = config.galileoAcquisition.enabled = 1;
    config.tracking.enabled = 1;
    if (!config.recordOnly &&
        NgAcquisitionCreate(&config.acquisition, &frontend.info, &acquisition,
                            &acquisitionChannels[acquisitionCount], &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        NgFrontendDestroy(&frontend);
        return 1;
    }
    if (acquisition) {
        acquisitionCount++;
    }
    if (!config.recordOnly &&
        NgAcquisitionCreateGalileo(&config.galileoAcquisition, &frontend.info, &galileoAcquisition,
                                   &acquisitionChannels[acquisitionCount], &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        NgAcquisitionDestroy(acquisition);
        NgFrontendDestroy(&frontend);
        return 1;
    }
    if (galileoAcquisition) {
        acquisitionCount++;
    }
    if (!config.recordOnly && config.beidouAcquisition.enabled) {
        if (NgAcquisitionCreateBeidou(&config.beidouAcquisition, &frontend.info, &beidouAcquisition,
                                      &acquisitionChannels[acquisitionCount], &error) != NG_OK) {
            goto cleanup;
        }
        ++acquisitionCount;
    }
    {
        size_t trackingIndex = 0;
        TNgAcquisition *workers[NG_CONSTELLATION_COUNT] = {acquisition, galileoAcquisition,
                                                           beidouAcquisition};
        unsigned system;
        for (system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
            if (!workers[system]) {
                continue;
            }
            if (NgTrackingBankCreate(&config.tracking, &frontend.info, workers[system],
                                     &acquisitionChannels[trackingIndex++], &trackingBanks[system],
                                     &error) != NG_OK) {
                goto cleanup;
            }
        }
    }
    TNgTrackingBank *trackingOwner = NULL;
    for (unsigned systemIndex = 0; systemIndex < NG_CONSTELLATION_COUNT; ++systemIndex) {
        TNgTrackingBank *bank = trackingBanks[systemIndex];
        if (!trackingOwner) {
            trackingOwner = bank;
        } else if (NgTrackingBankLink(trackingOwner, bank, &error) != NG_OK) {
            goto cleanup;
        }
    }
    if (trackingOwner && !config.recordOnly && config.frontend != NG_FRONTEND_FILE) {
        char profilePath[320];
        if (NgDirectoryPrepare(outputDirectory, profilePath, sizeof(profilePath)) != 0) {
            NgFail(&error, "Cannot open the receiver profile directory for navigation cache");
            goto cleanup;
        }
        NgTrackingBankAssistance(trackingOwner, profilePath);
    }
    result = NgReceiverRun(&config, &frontend, &conditioner,
                           acquisitionCount ? acquisitionChannels : NULL, acquisitionCount,
                           ShouldStop, NULL, &stats, &error);
    printf("windows=%" PRIu64 " processed_pairs=%" PRIu64 " written_pairs=%" PRIu64 " gaps=%" PRIu64
           " known_input_drops=%" PRIu64 " queued_discarded_at_stop=%" PRIu64
           " wall_seconds=%.6f\n",
           stats.windows, stats.processedSamples, stats.recording.samples, stats.gapEvents,
           stats.frontend.droppedSamples, stats.frontend.discardedOnStop, stats.wallSeconds);
    if (acquisition != NULL) {
        TNgAcquisitionSnapshot snapshot;
        unsigned prn;
        NgAcquisitionRead(acquisition, &snapshot);
        printf("GPS acquisition: searches=%" PRIu64 " skipped_pairs=%" PRIu64 " gaps=%" PRIu64 "\n",
               snapshot.searches, snapshot.skippedSamples, snapshot.gaps);
        for (prn = 0; prn < 32; ++prn) {
            const TNgAcquisitionResult *found = &snapshot.results[prn];
            if (found->prn != 0) {
                printf("GPS PRN%02u %s Doppler=%.1f Hz code_phase=%.6f chips peak/threshold=%.3f "
                       "confirmation=%u/4 epoch=%" PRIu64 " sample=%" PRIu64 "\n",
                       found->prn, found->confirmed ? "CONFIRMED" : "not confirmed",
                       found->dopplerHz, found->codePhaseChips, found->peakRatio, found->successes,
                       found->epoch, found->firstSample);
            }
        }
    }
    if (galileoAcquisition != NULL) {
        TNgAcquisitionSnapshot snapshot;
        unsigned prn;
        NgAcquisitionRead(galileoAcquisition, &snapshot);
        printf("Galileo acquisition: searches=%" PRIu64 " skipped_pairs=%" PRIu64 " gaps=%" PRIu64
               "\n",
               snapshot.searches, snapshot.skippedSamples, snapshot.gaps);
        for (prn = 0; prn < 32; ++prn) {
            const TNgAcquisitionResult *found = &snapshot.results[prn];
            if (found->prn != 0) {
                printf(
                    "Galileo PRN%02u %s Doppler=%.1f Hz code_phase=%.6f chips peak/threshold=%.3f "
                    "confirmation=%u/4 epoch=%" PRIu64 " sample=%" PRIu64 "\n",
                    found->prn, found->confirmed ? "CONFIRMED" : "not confirmed", found->dopplerHz,
                    found->codePhaseChips, found->peakRatio, found->successes, found->epoch,
                    found->firstSample);
            }
        }
    }
cleanup:
    for (unsigned system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
        NgTrackingBankDestroy(trackingBanks[system]);
    }
    NgAcquisitionDestroy(beidouAcquisition);
    NgAcquisitionDestroy(acquisition);
    NgAcquisitionDestroy(galileoAcquisition);
    NgFrontendDestroy(&frontend);
    if (result != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    return 0;
}
