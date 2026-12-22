/** @file rx_probe_linux.c @brief Exercise live RX and its queues independently of GNSS. */
#include "ngene/receiver.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/** @brief Run the operational RX path without acquisition workers, plots or recording. */
int main(int argc, char **argv)
{
    TNgConfig config;
    TNgFrontend frontend = {0};
    TNgReceiverStats stats = {0};
    TNgError error = {{0}};
    TNgConditioner bypass = NgConditionerBypass();

    if (argc != 3 || strcmp(argv[1], "--config") != 0) {
        fputs("Usage: rx_probe_linux --config FILE\n", stderr);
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
    if (NgFrontendOpen(&config, &frontend, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    int result =
        NgReceiverRunEx(&config, &frontend, &bypass, NULL, 0, NULL, NULL, &stats, NULL, &error);
    const TNgFrontendStats *input = &stats.frontend;
    printf("windows=%" PRIu64 " processed_pairs=%" PRIu64 " written_pairs=%" PRIu64 " gaps=%" PRIu64
           " known_input_drops=%" PRIu64 " queued_discarded_at_stop=%" PRIu64
           " received_pairs=%" PRIu64 " transport_errors=%" PRIu64 " first_transfer_pairs=%" PRIu64
           " native_peak=%zu common_peak=%zu wall_seconds=%.6f first_transfer_seconds=%.9f\n",
           stats.windows, stats.processedSamples, stats.recording.samples, stats.gapEvents,
           input->droppedSamples, input->discardedOnStop, input->receivedSamples,
           input->transportErrors, input->firstTransferSamples,
           input->nativeIngress.highWaterBlocks, input->commonIngress.highWaterBlocks,
           stats.wallSeconds, input->firstTransferSeconds);
    NgFrontendDestroy(&frontend);
    if (result != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    return 0;
}
