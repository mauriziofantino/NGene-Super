#include "receiver/core/channel_dispatch.h"
#include "receiver/tracking/bank.h"
/** @file control.c @brief Serialize lifecycle work away from the sample path. */
#include "ngene/control.h"
#include "common/platform/platform.h"
#include "common/platform/files.h"
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>

/** Monitoring tap ownership selected by the manager or the profile at run start. */
enum { NG_MONITOR_DORMANT, NG_MONITOR_LEGACY, NG_MONITOR_COMMON };

/** @brief One receiver engine, command manager and optional recorder/diagnostic worker. */
struct TNgControl {
    unsigned observedChannel; /**< Diagnostic interest, protected by controller mutex. */
    double observedUntil;     /**< Short lease expires after browser disconnect. */
    /** Protects shared state; never perform transport or disk I/O while holding it. */
    TNgMutex mutex;
    /** Protects recorder lifetime/publication separately from service status. */
    TNgMutex recorderMutex;
    /** Owned command-manager thread; joins the receiver worker. */
    TNgThread manager;
    /** Commands and source completion wake the manager; idle service does not poll. */
    TNgCondition managerWake;
    /** Owned receiver-run thread handle. */
    TNgThread worker;
    /** Atomic service shutdown request. */
    TNgAtomicInt terminate;
    /** Atomic request for the worker/engine to stop. */
    TNgAtomicInt stop;
    /** Atomic publication that the receiver worker has completed. */
    TNgAtomicInt done;
    /** Manager-owned flag recording whether worker requires a join. */
    int workerLive;
    /** Worker result published before done. */
    int workerResult;
    /** Sample-side record failure communicated to the command manager. */
    int fatalRecordError;
    /** Nonzero while an asynchronous lifecycle command is outstanding. */
    int busy;
    /** Pending lifecycle command protected by mutex. */
    TNgCommand pending;
    /** Explicit source-only stream remains open until stopped or EOF. */
    int holdInput;
    /** Copied validated configuration; owned by this instance. */
    TNgConfig config;
    /** Startup configuration frozen for the active run. */
    TNgConfig runConfig;
    /** Live analysis settings before workspace lane overrides. Protected by mutex. */
    TNgAnalysisConfig liveAnalysis;
    /** Owned copied lifecycle snapshot protected by the controller mutex. */
    TNgControlStatus status;
    /** Owned current disk writer; lifetime protected by recorderMutex. */
    TNgRecorder *recorder;
    /** Owned optional diagnostic worker; destroyed after the receiver stops. */
    TNgAnalysis *analysis;
    /** Receiver-worker-owned acquisition; accessed only on its ordered callbacks. */
    TNgAcquisition *acquisition;
    /** Channel registrations and dispatcher owned by the source worker. */
    TNgChannel channels[NG_CONSTELLATION_COUNT];
    TNgChannelDispatch *dispatch;
    /** Requested GNSS activation, read by the source owner between frontend reads. */
    TNgAtomicInt receiverRequested;
    uint64_t recordingStartCommandId; /**< Recorder start ownership, guarded by mutex. */
    /** Input-thread ownership of the published channel set. */
    int channelsAttached;
    /** Input has detached the channel set. Protected by the controller mutex. */
    int channelsRetired;
    /** Monitoring sample tap enable flag. */
    TNgAtomicInt monitorTap;
    int useDiagnosticLeases;       /**< Workspace diagnostic work requires web client demand. */
    double diagnosticDeadlines[3]; /**< Latest web leases, protected by the controller mutex. */
    /** A frozen waterfall is computing outside the controller lock. */
    int waterfallComputing;
    TNgTrackingBank
        *trackingBanks[NG_CONSTELLATION_COUNT]; /**< Run-owned composite registrations. */
    TNgAcquisition *beidouAcquisition;
    TNgAcquisition *galileoAcquisition; /**< Galileo run-owned worker. */
    TNgAcquisitionSearchSpace
        beidouSearchSpaces[NG_SATELLITE_MAX_PRN];      /**< Archived BeiDou maps. */
    TNgAcquisitionSearchSpace galileoSearchSpaces[32]; /**< Archived Galileo maps. */
    TNgAcquisitionSearchSpace searchSpaces[32]; /**< Heap-owned display archive, mutex-protected. */
    /** Cumulative pairs from completed recording sessions. */
    uint64_t completedWritten;
    /** Copied rate/RF metadata; identity strings point into controller-owned storage. */
    TNgStreamInfo info;
    /** Absolute receiver-side profile location; independent of capture directory. */
    char profileDirectory[320];
    /** Owned copy of frontend source name. */
    char source[64];
    /** Owned copy of frontend clock-domain name. */
    char clock[96];
    /** Owned copy of frontend device identity. */
    char device[128];
    /** Worker result counters, published before done. */
    TNgReceiverStats finalStats;
    /** Worker diagnostic, published before done. */
    TNgError workerError;
};

/**
 * @brief Check a capture prefix without directory components.
 *
 * @details
 * Allows 1..64 ASCII letters, digits, underscores and hyphens; the path is configured
 * separately.
 *
 * @param label NUL-terminated proposed filename prefix.
 *
 * @return Nonzero for an accepted label, zero otherwise.
 */
static int SafeLabel(const char *label)
{
    size_t k;
    size_t length = strlen(label);
    if (length == 0 || length > 64) {
        return 0;
    }
    for (k = 0; k < length; ++k) {
        char ch = label[k];
        if (((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
             ch == '-' || ch == '_') == 0) {
            return 0;
        }
    }
    return 1;
}

/**
 * @brief Delete one confirmed closed capture file in the selected receiver directory.
 *
 * @details
 * Requires matching profile expectedRevision. Rejects traversal, unsupported suffixes,
 * symlinks/nonregular files and active capture names. Serializes directory/state checks with
 * configuration and recorder publication; sample dispatch does not acquire this mutex. Deletes
 * one file only, leaving related files untouched.
 *
 * Parameter control: Live controller.
 * Parameter name: Immediate filename with .cs8, .index.csv or .meta.ini suffix; no directories.
 * Parameter expectedRevision: Revision returned by the capture-file list.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK if removed; NG_FULL for stale expectedRevision/active recording; NG_END if absent;
 * NG_ERROR for invalid name or filesystem failure.
 */
int NgControlDeleteFile(TNgControl *control, const char *name, uint64_t expectedRevision,
                        TNgError *error)
{
    size_t k;
    size_t n;
    size_t active;
    int result;
    if (name == NULL || (n = strlen(name)) == 0 || n >= 240 || name[0] == '.' ||
        strstr(name, "..") != NULL) {
        return NgFail(error, "Invalid capture filename");
    }
    for (k = 0; k < n; ++k) {
        if (((name[k] >= 'a' && name[k] <= 'z') || (name[k] >= 'A' && name[k] <= 'Z') ||
             (name[k] >= '0' && name[k] <= '9') || name[k] == '_' || name[k] == '-' ||
             name[k] == '.') == 0) {
            return NgFail(error, "Invalid capture filename");
        }
    }
    if (((n > 4 && (strcmp(name + n - 4, ".cs8") == 0 || strcmp(name + n - 4, ".cu8") == 0)) ||
         (n > 8 && strcmp(name + n - 8, ".sc16q11") == 0) ||
         (n > 5 && strcmp(name + n - 5, ".ci16") == 0) ||
         (n > 9 && strcmp(name + n - 9, ".meta.ini") == 0) ||
         (n > 10 && strcmp(name + n - 10, ".index.csv") == 0)) == 0) {
        return NgFail(error, "Only capture data, index and metadata files can be deleted");
    }
    NgMutexLock(&control->mutex);
    active = strlen(control->status.recordingName);
    if (expectedRevision != control->status.revision ||
        control->status.recordingState == NG_REC_STARTING ||
        (control->status.recordingState != NG_REC_OFF && active > 0 && n > active &&
         strncmp(name, control->status.recordingName, active) == 0 &&
         (name[active] == '.' || name[active] == '_'))) {
        NgMutexUnlock(&control->mutex);
        NgFail(error,
               "Refresh files after a profile change; files still being written cannot be deleted");
        return NG_FULL;
    }
    /* Serialized with configuration and recorder publication. Sample hooks never need this
     * mutex for data dispatch; progress may skip while filesystem removal runs. */
    result = NgDirectoryRemoveFile(control->status.outputDirectory, name);
    NgMutexUnlock(&control->mutex);
    if (result == 1) {
        NgFail(error, "Capture file not found");
        return NG_END;
    }
    return result == 0
               ? NG_OK
               : NgFail(error,
                        "Cannot delete file: not regular, access denied or filesystem error");
}

/**
 * @brief Publish completion of the pending lifecycle command.
 *
 * @details
 * Caller holds controller mutex. Copies the message, records command ID/success and clears
 * busy; does not send telemetry or perform I/O.
 *
 * @param c Locked controller.
 * @param ok Nonzero for successful completion.
 * @param message NUL-terminated completion message copied into status.
 */
static void CommandResult(TNgControl *c, int ok, const char *message)
{
    c->status.completedCommandId = c->status.commandId;
    c->status.commandOk = ok;
    snprintf(c->status.message, sizeof(c->status.message), "%s", message);
    c->busy = 0;
}

/**
 * @brief Create a unique capture session and publish its recorder between windows.
 *
 * @details
 * Only manager or receiver startup may call. Opens/allocates outside block callbacks,
 * generates a random suffix and publishes under controller then recorder lock.
 *
 * @param c Controller with stable run configuration and stream metadata.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR otherwise.
 */
static int OpenRecording(TNgControl *c, TNgError *error)
{
    TNgConfig config = c->runConfig;
    TNgRecorder *recorder = NULL;
    unsigned char random[8];
    char suffix[17];
    char name[160];
    size_t k;
    if (NgRandomBytes(random, sizeof(random)) != 0) {
        return NgFail(error, "Cannot generate recording identifier");
    }
    for (k = 0; k < sizeof(random); ++k) {
        snprintf(suffix + 2 * k, 3, "%02x", random[k]);
    }
    snprintf(name, sizeof(name), "%.64s_%" PRId64 "_%s", config.recordingPrefix,
             (int64_t)time(NULL), suffix);
    snprintf(config.recordingPrefix, sizeof(config.recordingPrefix), "%s", name);
    config.recordingEnabled = 1;
    if (NgRecorderOpen(&config, &c->info, "bypass", &recorder, error) != NG_OK) {
        return NG_ERROR;
    }
    NgMutexLock(&c->mutex);
    NgMutexLock(&c->recorderMutex);
    c->recorder = recorder;
    NgMutexUnlock(&c->recorderMutex);
    memset(&c->status.recording, 0, sizeof(c->status.recording));
    snprintf(c->status.recordingName, sizeof(c->status.recordingName), "%s", name);
    c->status.recordingState = NG_REC_ACTIVE;
    NgConditionSignal(&c->managerWake);
    NgMutexUnlock(&c->mutex);
    return NG_OK;
}

/**
 * @brief Detach a recorder between windows and finish its pending writes.
 *
 * @details
 * Called by manager after coordinated lifetime access. Detaches under controller/recorder
 * locks, drains outside locks, then updates counters. No-op if no recorder.
 *
 * @param c Controller.
 * @param successful Nonzero if run/session ended successfully.
 * @param source Optional final frontend counters.
 * @param error Optional error destination.
 *
 * @return NG_OK on successful close/no recorder; NG_ERROR on finalization failure.
 */
static int CloseRecording(TNgControl *c, int successful, const TNgFrontendStats *source,
                          TNgError *error)
{
    TNgRecorder *recorder;
    TNgRecordingStats stats = {0};
    int result;
    NgMutexLock(&c->mutex);
    NgMutexLock(&c->recorderMutex);
    recorder = c->recorder;
    /* This lock is also held by the block callback. Detaching is therefore
     * between whole windows, never halfway through an I/Q block. */
    c->recorder = NULL;
    if (recorder != NULL) {
        NgRecorderSnapshot(recorder, &c->status.recording);
        c->status.recordingState = NG_REC_STOPPING;
    }
    NgMutexUnlock(&c->recorderMutex);
    NgMutexUnlock(&c->mutex);
    if (recorder == NULL) {
        return NG_OK;
    }
    result = NgRecorderFinish(recorder, successful, source, &stats, error);
    NgMutexLock(&c->mutex);
    c->status.recording = stats;
    c->completedWritten += stats.samples;
    c->status.totalWrittenSamples = c->completedWritten;
    c->status.recordingState = NG_REC_OFF;
    NgMutexUnlock(&c->mutex);
    return result;
}

/**
 * @brief Read the controller stop flag for the engine predicate.
 *
 * @details
 * No blocking lock or I/O. Context remains valid for the receiver thread.
 *
 * @param context Controller predicate context.
 *
 * @return Nonzero when the engine should stop.
 */
static int StopRequested(void *context)
{
    return NgAtomicGet(&((TNgControl *)context)->stop);
}

/**
 * @brief Publish successful receiver startup and applied stream metadata.
 *
 * @details
 * Engine startup hook; takes controller mutex briefly. Completes Start only if the lifecycle
 * is still Starting.
 *
 * @param context Controller.
 * @param info Borrowed applied stream metadata copied into status.
 */
static void Started(void *context, const TNgStreamInfo *info)
{
    TNgControl *c = context;
    NgMutexLock(&c->mutex);
    c->status.actualBandwidthHz = info->bandwidthHz;
    c->status.actualSampleRateHz = info->sampleRateHz;
    c->status.sampleFormat = info->format;
    c->status.nativeFormat = info->nativeFormat;
    c->status.adcBits = info->adcBits;
    c->status.hardwareFrequencyHz = info->centerFrequencyHz;
    c->status.signalFrequencyHz = info->signalFrequencyHz;
    c->status.digitalIfHz = info->digitalIfHz;
    if (c->status.state == NG_STARTING) {
        c->status.state = NG_RUNNING;
        if (c->status.receiverError) {
            CommandResult(c, 0, c->workerError.message);
        } else {
            CommandResult(c, 1, c->status.modular ? "Shared input streaming" : "Receiver running");
        }
    }
    NgMutexUnlock(&c->mutex);
}

/** Forward ingress occupancy to the shared tracking scheduler. */
static void Backpressure(void *context, const TNgFrontendStats *stats)
{
    TNgControl *c = context;
    if (c->channelsAttached) {
        NgTrackingBankBackpressure(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                                   stats->ingressAvailable, stats->ingress.occupancyPercent);
    }
}

/**
 * @brief Offer a conditioned window to diagnostics and the active recorder.
 *
 * @details
 * Synchronous engine hook. Analysis uses try-lock; recorder lifetime is protected by its
 * separate mutex. Copies only, no file or network I/O. A recorder error stops capture.
 *
 * @param context Controller with live recorder/analysis ownership.
 * @param view Borrowed post-conditioning view; never retained.
 * @param error Optional recorder error destination.
 *
 * @return NG_OK normally; NG_ERROR when recorder submit fails.
 */
static int Block(void *context, const TNgIqView *view, TNgError *error)
{
    TNgControl *c = context;
    int result = NG_OK;
    /* Lifetime: analysis is published before thread start, destroyed only after join. */
    if (NgAtomicGet(&c->monitorTap) != NG_MONITOR_DORMANT) {
        NgAnalysisWaterfallOffer(c->analysis, view);
        if (NgAnalysisHasInterest(c->analysis)) {
            NgAnalysisPause(c->analysis,
                            c->channelsAttached && !NgTrackingBankBackgroundAllowed(
                                                       c->trackingBanks[0] ? c->trackingBanks[0]
                                                                           : c->trackingBanks[1]));
            NgAnalysisSubmitAt(c->analysis, view, 0);
        }
    }
    NgMutexLock(&c->recorderMutex);
    if (c->recorder != NULL && c->runConfig.recordingPreConditioning == 0 &&
        NgRecorderSubmit(c->recorder, view) != NG_OK) {
        result = NgFail(error, "Recorder queue full or writer failed; receiver stopped");
    }
    NgMutexUnlock(&c->recorderMutex);
    return result;
}

/**
 * @brief Offer the original frontend window to selected pre-conditioning taps.
 *
 * @details
 * Runs before conditioning. Analysis uses try-lock; only a pre-selected recorder receives a
 * copy. No file or network I/O.
 *
 * @param context Controller with live recorder/analysis ownership.
 * @param view Borrowed pre-conditioning view; never retained.
 * @param error Optional recorder error destination.
 *
 * @return NG_OK normally; NG_ERROR when recorder submit fails.
 */
static int RawBlock(void *context, const TNgIqView *view, TNgError *error)
{
    TNgControl *c = context;
    int result = NG_OK;
    if (NgAtomicGet(&c->monitorTap) == NG_MONITOR_LEGACY) {
        NgAnalysisSubmitAt(c->analysis, view, 1);
    }
    NgMutexLock(&c->recorderMutex);
    if (c->recorder != NULL && c->runConfig.recordingPreConditioning != 0 &&
        NgRecorderSubmit(c->recorder, view) != NG_OK) {
        result = NgFail(error, "Pre-conditioning recorder queue full or writer failed");
    }
    NgMutexUnlock(&c->recorderMutex);
    return result;
}

/** Archive newly completed maps on the receiver worker, with the controller mutex held.
 * Copy only changed PRNs; API readers never access the run-owned acquisition pointer. */
static void ArchiveSearchSpaces(TNgControl *c)
{
    unsigned k;
    for (k = 0; k < 32; ++k) {
        const TNgAcquisitionResult *result = &c->status.acquisition.results[k];
        const TNgAcquisitionResult *archived = &c->searchSpaces[k].result;
        if (result->prn &&
            (result->confirmed || (c->observedChannel && c->observedUntil > NgMonotonicSeconds() &&
                                   c->status.tracking[c->observedChannel - 1].constellation == 1 &&
                                   c->status.tracking[c->observedChannel - 1].prn == k + 1)) &&
            (!archived->prn || result->epoch != archived->epoch ||
             result->firstSample != archived->firstSample)) {
            NgAcquisitionReadSearchSpace(c->acquisition, k + 1, &c->searchSpaces[k]);
        }
    }
    for (k = 0; k < 32; ++k) {
        const TNgAcquisitionResult *result = &c->status.galileoAcquisition.results[k];
        const TNgAcquisitionResult *archived = &c->galileoSearchSpaces[k].result;
        if (result->prn &&
            (result->confirmed || (c->observedChannel && c->observedUntil > NgMonotonicSeconds() &&
                                   c->status.tracking[c->observedChannel - 1].constellation == 2 &&
                                   c->status.tracking[c->observedChannel - 1].prn == k + 1)) &&
            (!archived->prn || result->epoch != archived->epoch ||
             result->firstSample != archived->firstSample)) {
            NgAcquisitionReadSearchSpace(c->galileoAcquisition, k + 1, &c->galileoSearchSpaces[k]);
        }
    }
    for (k = 0; k < NG_SATELLITE_MAX_PRN; ++k) {
        const TNgAcquisitionResult *result = &c->status.beidouResults[k];
        const TNgAcquisitionResult *archived = &c->beidouSearchSpaces[k].result;
        if (result->confirmed && (!archived->prn || result->epoch != archived->epoch ||
                                  result->firstSample != archived->firstSample)) {
            NgAcquisitionReadSearchSpace(c->beidouAcquisition, k + 1, &c->beidouSearchSpaces[k]);
        }
    }
}

/** Publish counters and completed display maps without waiting for GUI locks. */
static void Progress(void *context, const TNgReceiverStats *stats)
{
    TNgControl *c = context;
    if (NgMutexTryLock(&c->mutex) != 0) {
        c->status.receiver = *stats;
        if (!c->channelsAttached) {
            NgMutexUnlock(&c->mutex);
            return;
        }
        NgAcquisitionRead(c->acquisition, &c->status.acquisition);
        NgAcquisitionRead(c->galileoAcquisition, &c->status.galileoAcquisition);
        NgAcquisitionRead(c->beidouAcquisition, &c->status.beidouAcquisition);
        NgAcquisitionReadResults(c->beidouAcquisition, c->status.beidouResults);
        NgTrackingBankReadAll(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                              c->status.tracking);
        NgTrackingBankReadEgnos(c->trackingBanks[0],
                                &c->status.tracking[NG_TRACKING_EGNOS_CHANNEL - 1]);
        NgTrackingBankReadPvt(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                              &c->status.pvt);
        {
            unsigned id = c->observedUntil > NgMonotonicSeconds() ? c->observedChannel : 0;
            const TNgTrackingSnapshot *selected = id ? &c->status.tracking[id - 1] : NULL;
            NgTrackingBankObserve(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                                  id);
            NgAcquisitionObserve(c->acquisition,
                                 selected && selected->constellation == 1 ? selected->prn : 0);
            NgAcquisitionObserve(c->galileoAcquisition,
                                 selected && selected->constellation == 2 ? selected->prn : 0);
        }
        ArchiveSearchSpaces(c);
        NgMutexUnlock(&c->mutex);
    }
}

/** Clear GNSS snapshots at an operational boundary with the controller mutex held. */
static void ClearChannels(TNgControl *c)
{
    memset(c->status.tracking, 0, sizeof(c->status.tracking));
    memset(&c->status.pvt, 0, sizeof(c->status.pvt));
    memset(&c->status.acquisition, 0, sizeof(c->status.acquisition));
    memset(c->searchSpaces, 0, sizeof(c->searchSpaces));
    memset(c->beidouSearchSpaces, 0, sizeof(c->beidouSearchSpaces));
    memset(c->galileoSearchSpaces, 0, sizeof(c->galileoSearchSpaces));
    memset(&c->status.galileoAcquisition, 0, sizeof(c->status.galileoAcquisition));
    memset(&c->status.beidouAcquisition, 0, sizeof(c->status.beidouAcquisition));
    memset(c->status.beidouResults, 0, sizeof(c->status.beidouResults));
}

/** Release the run-local scheduler and all GNSS state after a completed window. */
static void DestroyChannels(TNgControl *c)
{
    NgChannelDispatchDestroy(c->dispatch);
    c->dispatch = NULL;
    for (unsigned system = 0; system < NG_CONSTELLATION_COUNT; ++system) {
        NgTrackingBankDestroy(c->trackingBanks[system]);
        c->trackingBanks[system] = NULL;
    }
    NgAcquisitionDestroy(c->beidouAcquisition);
    c->beidouAcquisition = NULL;
    NgAcquisitionDestroy(c->acquisition);
    c->acquisition = NULL;
    NgAcquisitionDestroy(c->galileoAcquisition);
    c->galileoAcquisition = NULL;
}

/** Initialize the original composite registrations against the already applied stream format. */
static int CreateChannels(TNgControl *c, const TNgConfig *config, TNgError *error)
{
    TNgConfig receiverConfig = *config;
    receiverConfig.acquisition.enabled = 1;
    receiverConfig.galileoAcquisition.enabled = 1;
    receiverConfig.beidouAcquisition.enabled = 1;
    receiverConfig.tracking.enabled = 1;
    size_t acquisitionCount = 0;
    int result = NG_OK;
    if (result == NG_OK) {
        result = NgAcquisitionCreate(&receiverConfig.acquisition, &c->info, &c->acquisition,
                                     &c->channels[acquisitionCount], error);
        if (result == NG_OK && c->acquisition) {
            result =
                NgTrackingBankCreate(&receiverConfig.tracking, &c->info, c->acquisition,
                                     &c->channels[acquisitionCount], &c->trackingBanks[0], error);
        }
        if (c->acquisition) {
            acquisitionCount++;
        }
    }
    if (result == NG_OK) {
        result = NgAcquisitionCreateGalileo(&receiverConfig.galileoAcquisition, &c->info,
                                            &c->galileoAcquisition, &c->channels[acquisitionCount],
                                            error);
        if (result == NG_OK && c->galileoAcquisition) {
            result =
                NgTrackingBankCreate(&receiverConfig.tracking, &c->info, c->galileoAcquisition,
                                     &c->channels[acquisitionCount], &c->trackingBanks[1], error);
        }
        if (c->galileoAcquisition) {
            acquisitionCount++;
        }
    }
    if (result == NG_OK) {
        result = NgTrackingBankLink(c->trackingBanks[0], c->trackingBanks[1], error);
    }
    if (result == NG_OK) {
        result =
            NgAcquisitionCreateBeidou(&receiverConfig.beidouAcquisition, &c->info,
                                      &c->beidouAcquisition, &c->channels[acquisitionCount], error);
        if (result == NG_OK) {
            result =
                NgTrackingBankCreate(&receiverConfig.tracking, &c->info, c->beidouAcquisition,
                                     &c->channels[acquisitionCount++], &c->trackingBanks[2], error);
        }
        if (result == NG_OK) {
            result =
                NgTrackingBankLink(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                                   c->trackingBanks[2], error);
        }
    }

    if (result == NG_OK) {
        if (c->runConfig.frontend != NG_FRONTEND_FILE) {
            TNgTrackingBank *owner = c->trackingBanks[0]   ? c->trackingBanks[0]
                                     : c->trackingBanks[1] ? c->trackingBanks[1]
                                                           : c->trackingBanks[2];
            NgTrackingBankAssistance(owner, c->profileDirectory);
        }
        result = NgChannelDispatchCreate(c->channels, acquisitionCount, 1, &c->dispatch, error);
    }
    return result;
}

static int StopIdleInput(TNgControl *c);

/** @brief Attach or detach an already prepared channel set at the window boundary. */
static int ChannelWork(void *context, const TNgIqView *view, TNgError *error)
{
    TNgControl *c = context;
    if (view != NULL) {
        return c->channelsAttached ? NgChannelDispatchProcess(c->dispatch, view, error) : NG_OK;
    }
    const int requested = NgAtomicGet(&c->receiverRequested);
    if (requested == c->channelsAttached) {
        return NG_OK;
    }
    c->channelsAttached = requested;
    NgMutexLock(&c->mutex);
    c->status.receiverActive = requested;
    if (requested) {
        ++c->status.receiverGeneration;
    } else {
        memset(&c->status.pvt, 0, sizeof(c->status.pvt));
    }
    if (!requested) {
        c->channelsRetired = 1;
        NgConditionSignal(&c->managerWake);
    } else if (c->status.state == NG_RUNNING && c->busy && !c->pending) {
        CommandResult(c, 1, "GNSS receiver active");
    }
    NgMutexUnlock(&c->mutex);
    return NG_OK;
}

/** @brief Prepare a hot activation on the manager before publishing to the input thread. */
static void PrepareLiveChannels(TNgControl *control)
{
    TNgError error = {{0}};
    NgMutexLock(&control->mutex);
    const TNgConfig receiverConfig = control->config;
    NgMutexUnlock(&control->mutex);
    const int result = CreateChannels(control, &receiverConfig, &error);
    if (result != NG_OK) {
        DestroyChannels(control);
    }
    NgMutexLock(&control->mutex);
    if (control->status.state == NG_RUNNING && !NgAtomicGet(&control->done)) {
        if (result == NG_OK) {
            ClearChannels(control);
            control->status.activeStartMode = receiverConfig.tracking.startMode;
            NgAtomicSet(&control->receiverRequested, 1);
        } else {
            control->status.receiverError = 1;
            CommandResult(control, 0, error.message);
            (void)StopIdleInput(control);
        }
    }
    NgMutexUnlock(&control->mutex);
}

/**
 * @brief Open frontend/conditioner and run the shared-stream engine.
 *
 * @details
 * Owns run-local hardware and conditioner instances, installs controller hooks, cleans up
 * after engine return and publishes final result through the done flag.
 *
 * @param context Controller retained until worker join.
 */
static void ReceiverWorker(void *context)
{
    NgThreadSchedulingPriority(1);
    TNgControl *c = context;
    c->channelsAttached = 0;
    TNgFrontend source;
    TNgConditioner conditioner = NgConditionerBypass();
    TNgReceiverHooks hooks = {c, 1, Started, Block, Progress, RawBlock, Backpressure, ChannelWork};
    memset(&source, 0, sizeof(source));
    memset(&c->finalStats, 0, sizeof(c->finalStats));
    memset(&c->workerError, 0, sizeof(c->workerError));
    NgMutexLock(&c->mutex);
    ClearChannels(c);
    NgMutexUnlock(&c->mutex);
    c->workerResult = NgFrontendOpen(&c->runConfig, &source, &c->workerError);
    if (c->workerResult == NG_OK) {
        (void)NgAnalysisSetSampleRate(c->analysis, source.info.sampleRateHz);
        /* Strings outlive source destruction while recorder headers are written. */
        snprintf(c->source, sizeof(c->source), "%s", source.info.sourceName);
        snprintf(c->clock, sizeof(c->clock), "%s", source.info.clockDomain);
        snprintf(c->device, sizeof(c->device), "%s",
                 (source.info.deviceIdentifier) != NULL ? source.info.deviceIdentifier
                                                        : "unavailable");
        c->info = source.info;
        c->info.sourceName = c->source;
        c->info.clockDomain = c->clock;
        c->info.deviceIdentifier = c->device;
        if (c->runConfig.recordingEnabled != 0 && NgAtomicGet(&c->stop) == 0) {
            c->workerResult = OpenRecording(c, &c->workerError);
        }
        if (c->workerResult == NG_OK && NgAtomicGet(&c->stop) == 0) {
            if (NgAtomicGet(&c->receiverRequested)) {
                c->workerResult = CreateChannels(c, &c->runConfig, &c->workerError);
                if (c->workerResult == NG_OK) {
                    (void)ChannelWork(c, NULL, &c->workerError);
                } else {
                    DestroyChannels(c);
                    NgMutexLock(&c->mutex);
                    c->status.receiverError = 1;
                    if (c->status.monitorActiveMask) {
                        NgAtomicSet(&c->receiverRequested, 0);
                        c->workerResult = NG_OK;
                    }
                    NgMutexUnlock(&c->mutex);
                }
            }
        }
        if (c->workerResult == NG_OK && NgAtomicGet(&c->stop) == 0) {
            c->workerResult =
                NgReceiverRunEx(&c->runConfig, &source, &conditioner, NULL, 0, StopRequested, c,
                                &c->finalStats, &hooks, &c->workerError);
        }
        if (c->channelsAttached) {
            NgTrackingBankFinishPvt(c->trackingBanks[0]   ? c->trackingBanks[0]
                                    : c->trackingBanks[1] ? c->trackingBanks[1]
                                                          : c->trackingBanks[2]);
        }
        NgMutexLock(&c->mutex);
        if (c->channelsAttached) {
            NgAcquisitionRead(c->acquisition, &c->status.acquisition);
            NgAcquisitionRead(c->galileoAcquisition, &c->status.galileoAcquisition);
            NgAcquisitionRead(c->beidouAcquisition, &c->status.beidouAcquisition);
            NgAcquisitionReadResults(c->beidouAcquisition, c->status.beidouResults);
            NgTrackingBankReadAll(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                                  c->status.tracking);
            NgTrackingBankReadEgnos(c->trackingBanks[0],
                                    &c->status.tracking[NG_TRACKING_EGNOS_CHANNEL - 1]);
            NgTrackingBankReadPvt(c->trackingBanks[0] ? c->trackingBanks[0] : c->trackingBanks[1],
                                  &c->status.pvt);
            ArchiveSearchSpaces(c);
            c->status.acquisition.searching = 0;
            c->status.acquisition.currentPrn = 0;
            c->status.galileoAcquisition.searching = 0;
            c->status.galileoAcquisition.currentPrn = 0;
            c->status.beidouAcquisition.searching = 0;
            c->status.beidouAcquisition.currentPrn = 0;
        }
        NgMutexUnlock(&c->mutex);
        NgFrontendDestroy(&source);
    }
    NgMutexLock(&c->mutex);
    NgAtomicSet(&c->done, 1);
    NgConditionSignal(&c->managerWake);
    NgMutexUnlock(&c->mutex);
}

/**
 * @brief Join a completed receiver run and finish its dependent resources.
 *
 * @details
 * Manager-only. Finishes recording, joins/destroys diagnostics, publishes final counters/state
 * and acknowledges pending Stop only after cleanup.
 *
 * @param c Controller with a completed live worker.
 */
static void FinishRun(TNgControl *c)
{
    TNgError error = {{0}};
    int ok;
    TNgAnalysis *analysis;
    NgThreadJoin(c->worker);
    DestroyChannels(c);
    NgMutexLock(&c->mutex);
    if (c->channelsRetired) {
        ClearChannels(c);
        c->channelsRetired = 0;
    }
    analysis = c->analysis;
    if (analysis != NULL) {
        NgAnalysisRead(analysis, &c->status.analysis);
    }
    c->analysis = NULL;
    while (c->waterfallComputing) {
        NgConditionWait(&c->managerWake, &c->mutex, UINT_MAX);
    }
    NgMutexUnlock(&c->mutex);
    NgAnalysisDestroy(analysis);
    c->workerLive = 0;
    ok = c->workerResult == NG_OK && !c->fatalRecordError;
    if (CloseRecording(c, ok, &c->finalStats.frontend, &error) != NG_OK) {
        ok = 0;
    }
    NgMutexLock(&c->mutex);
    c->status.receiver = c->finalStats;
    c->status.state = (ok) != 0 ? NG_STOPPED : NG_FAILED;
    c->status.receiverActive = 0;
    c->status.monitorActiveMask = 0;
    c->status.recordingState = NG_REC_OFF;
    if (ok == 0 && c->workerError.message[0] != 0) {
        snprintf(c->status.message, sizeof(c->status.message), "%s", c->workerError.message);
    } else if (ok == 0 && error.message[0] != 0) {
        snprintf(c->status.message, sizeof(c->status.message), "%s", error.message);
    } else if (ok != 0) {
        const char *reason = "Shared input stopped; accepted recording data flushed";
        if (c->finalStats.inputEnded) {
            reason = "End of input; accepted recording data flushed";
        }
        snprintf(c->status.message, sizeof(c->status.message), "%s", reason);
    }
    c->status.completedCommandId = c->status.commandId;
    c->status.commandOk = ok;
    if (ok != 0 && c->pending == NG_CMD_RECORD_START) {
        c->status.commandOk = 0;
        snprintf(c->status.message, sizeof(c->status.message),
                 "Receiver ended before recording could start");
    }
    c->busy = 0;
    /* A pending command cannot target a run that has already reached EOF. */
    c->pending = 0;
    NgMutexUnlock(&c->mutex);
}

/** Workspace monitoring always observes the common ring. Preserve legacy tap configuration. */
static TNgAnalysisConfig MonitoringConfig(const TNgAnalysisConfig *config, int modular)
{
    TNgAnalysisConfig analysisConfig = *config;
    if (modular) {
        /* Explicit workspace lane selection owns enablement. The INI flags still
         * control the legacy session and its per-client interest.
         */
        analysisConfig.spectrumEnabled = 1;
        analysisConfig.histogramEnabled = 1;
        analysisConfig.spectrumPre = 0;
        analysisConfig.histogramPre = 0;
    }
    return analysisConfig;
}

/** Apply monitoring work and acknowledge only after removed work completes. */
static void ApplyMonitorLanes(TNgControl *c)
{
    const unsigned lanes = c->status.monitorMask;
    if (lanes == 0) {
        NgAtomicSet(&c->monitorTap, NG_MONITOR_DORMANT);
        NgAnalysisWaterfallArm(c->analysis, 0, NULL);
    }
    NgAnalysisSetLeasedLanes(c->analysis, lanes,
                             c->useDiagnosticLeases ? c->diagnosticDeadlines : NULL);
    if (lanes != 0) {
        NgAtomicSet(&c->monitorTap, NG_MONITOR_COMMON);
    } else {
        while (c->waterfallComputing) {
            NgConditionWait(&c->managerWake, &c->mutex, UINT_MAX);
        }
    }
    c->status.monitorActiveMask = lanes;
    if (lanes == 0) {
        NgAnalysisRead(c->analysis, &c->status.analysis);
    }
}

/** Determine source demand with the control lock held. */
static int InputNeeded(const TNgControl *c)
{
    return c->holdInput || !c->status.modular || c->status.receiverActive ||
           c->status.monitorActiveMask || c->status.recordingState != NG_REC_OFF;
}

/** Start source closure only after the last consumer has released it. */
static int StopIdleInput(TNgControl *c)
{
    if (c->status.state == NG_RUNNING && !InputNeeded(c)) {
        c->status.state = NG_STOPPING;
        NgAtomicSet(&c->stop, 1);
        return 1;
    }
    return 0;
}

/**
 * @brief Serialize lifecycle transitions outside HTTP and sample callbacks.
 *
 * @details
 * Dispatches one pending command, joins completed runs, opens/closes recordings, samples
 * recorder counters and polls termination. Controller owns the thread.
 *
 * @param context Controller valid until manager join.
 */
static void Manager(void *context)
{
    TNgControl *c = context;
    for (;;) {
        TNgCommand command;
        TNgError error = {{0}};
        int result = NG_OK;
        if (c->workerLive != 0 && NgAtomicGet(&c->done) != 0) {
            FinishRun(c);
        }
        if (NgAtomicGet(&c->terminate) != 0) {
            NgAtomicSet(&c->stop, 1);
            if (c->workerLive == 0) {
                break;
            }
            NgSleepMs(10);
            continue;
        }
        NgMutexLock(&c->mutex);
        command = c->pending;
        c->pending = 0;
        const int retired = c->channelsRetired;
        c->channelsRetired = 0;
        NgMutexUnlock(&c->mutex);
        if (retired) {
            DestroyChannels(c);
            NgMutexLock(&c->mutex);
            ClearChannels(c);
            if (c->status.state == NG_RUNNING && c->busy && !StopIdleInput(c)) {
                CommandResult(c, 1, "GNSS receiver inactive");
            }
            NgMutexUnlock(&c->mutex);
        }
        if (command == NG_CMD_START) {
            NgAtomicSet(&c->done, 0);
            c->fatalRecordError = 0;
            c->completedWritten = 0;
            TNgAnalysis *analysis = NULL;
            const TNgAnalysisConfig analysisConfig =
                MonitoringConfig(&c->liveAnalysis, c->status.modular);
            if (NgAnalysisCreate(c->runConfig.sampleRateHz, &analysisConfig, &analysis, &error) !=
                NG_OK) {
                NgMutexLock(&c->mutex);
                c->status.state = NG_FAILED;
                CommandResult(c, 0, error.message);
                NgMutexUnlock(&c->mutex);
                continue;
            }
            NgMutexLock(&c->mutex);
            c->analysis = analysis;
            if (c->status.modular) {
                ApplyMonitorLanes(c);
            } else {
                NgAnalysisInterest(analysis, 7, 0);
            }
            NgMutexUnlock(&c->mutex);
            if (NgThreadStart(&c->worker, ReceiverWorker, c) != 0) {
                NgMutexLock(&c->mutex);
                c->analysis = NULL;
                c->status.state = NG_FAILED;
                CommandResult(c, 0, "Cannot create receiver thread");
                NgMutexUnlock(&c->mutex);
                NgAnalysisDestroy(analysis);
            } else {
                c->workerLive = 1;
            }
        } else if (command == NG_CMD_RECEIVER_ON) {
            PrepareLiveChannels(c);
        } else if (command == NG_CMD_RECEIVER_OFF) {
            NgAtomicSet(&c->receiverRequested, 0);
        } else if (command >= NG_CMD_MONITOR_MASK_0 || command == NG_CMD_MONITOR_OFF) {
            NgMutexLock(&c->mutex);
            ApplyMonitorLanes(c);
            if (!StopIdleInput(c)) {
                CommandResult(c, 1,
                              c->status.monitorRequested ? "Monitoring selection applied"
                                                         : "Signal monitoring inactive");
            }
            NgMutexUnlock(&c->mutex);
        } else if (command == NG_CMD_STOP) {
            NgAtomicSet(&c->stop, 1); /* Completion is acknowledged only after join/flush. */
        } else if (command == NG_CMD_RECORD_START) {
            result = OpenRecording(c, &error);
            NgMutexLock(&c->mutex);
            if (result != NG_OK) {
                c->status.recordingState = NG_REC_OFF;
            }
            CommandResult(c, result == NG_OK,
                          result == NG_OK ? "Recording started" : error.message);
            NgMutexUnlock(&c->mutex);
        } else if (command == NG_CMD_RECORD_STOP) {
            result = CloseRecording(c, 1, NULL, &error);
            NgMutexLock(&c->mutex);
            if (result != NG_OK || !StopIdleInput(c)) {
                CommandResult(c, result == NG_OK,
                              result == NG_OK ? "Recording closed" : error.message);
            }
            if (result != NG_OK) {
                c->fatalRecordError = 1;
                c->status.state = NG_STOPPING;
                NgAtomicSet(&c->stop, 1);
            }
            NgMutexUnlock(&c->mutex);
        }
        {
            TNgRecordingStats recording = {0};
            int active;
            NgMutexLock(&c->recorderMutex);
            active = c->recorder != NULL;
            if (active != 0) {
                NgRecorderSnapshot(c->recorder, &recording);
            }
            NgMutexUnlock(&c->recorderMutex);
            if (active != 0) {
                NgMutexLock(&c->mutex);
                c->status.recording = recording;
                c->status.totalWrittenSamples = c->completedWritten + recording.samples;
                NgMutexUnlock(&c->mutex);
            }
        }
        NgMutexLock(&c->mutex);
        if (!c->pending && !c->channelsRetired && !NgAtomicGet(&c->terminate) &&
            (!c->workerLive || !NgAtomicGet(&c->done))) {
            const unsigned waitMs = c->status.recordingState == NG_REC_ACTIVE ? 10u : UINT_MAX;
            NgConditionWait(&c->managerWake, &c->mutex, waitMs);
        }
        NgMutexUnlock(&c->mutex);
    }
}

/**
 * @brief Validate a web-controllable receiver profile and capture label.
 *
 * @details
 * Adds safe recording-prefix restrictions to the core INI checks. No file or device operation
 * occurs.
 *
 * Parameter config: Configuration to check.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK if valid; NG_ERROR otherwise.
 */
int NgControlValidate(const TNgConfig *config, TNgError *error)
{
    if (NgConfigValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    if (SafeLabel(config->recordingPrefix) == 0) {
        return NgFail(error, "Web recording prefix: 1..64 letters, digits, _ or -. Select the "
                             "recording.directory separately");
    }
    return NG_OK;
}

/**
 * @brief Create a lifecycle controller and its manager thread.
 *
 * @details
 * Validates config, prepares/normalizes profile and capture directories, and starts the
 * manager. It does not start the receiver. The caller owns the controller and must destroy it
 * after the web/service layer stops.
 *
 * Parameter config: Initial validated receiver settings.
 * Parameter outputDirectory: Profile directory; parents must exist. Capture directory may be
 * separately configured. Parameter out: Receives owned controller on success. Parameter error:
 * Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for validation, directory, allocation or synchronization
 * errors.
 */
int NgControlCreate(const TNgConfig *config, const char *outputDirectory, TNgControl **out,
                    TNgError *error)
{
    TNgControl *c;
    if (out == NULL || NgControlValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    *out = NULL;
    c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NgFail(error, "Cannot allocate controller");
    }
    if (NgDirectoryPrepare(outputDirectory, c->status.outputDirectory,
                           sizeof(c->status.outputDirectory)) != 0 ||
        strlen(c->status.outputDirectory) > 240) {
        free(c);
        return NgFail(error, "Cannot create/resolve output directory (maximum 240 bytes)");
    }
    snprintf(c->profileDirectory, sizeof(c->profileDirectory), "%s", c->status.outputDirectory);
    if (config->recordingDirectory[0] != 0 &&
        (NgDirectoryPrepare(config->recordingDirectory, c->status.outputDirectory,
                            sizeof(c->status.outputDirectory)) != 0 ||
         strlen(c->status.outputDirectory) > 240)) {
        free(c);
        return NgFail(error,
                      "Cannot resolve recording directory (maximum 240 bytes; parent must exist)");
    }
    if (NgMutexInit(&c->mutex) != 0) {
        free(c);
        return NgFail(error, "Cannot initialize controller");
    }
    if (NgMutexInit(&c->recorderMutex) != 0) {
        NgMutexDestroy(&c->mutex);
        free(c);
        return NgFail(error, "Cannot initialize recorder lock");
    }
    if (NgConditionInit(&c->managerWake) != 0) {
        NgMutexDestroy(&c->recorderMutex);
        NgMutexDestroy(&c->mutex);
        free(c);
        return NgFail(error, "Cannot initialize controller wakeup");
    }
    c->config = *config;
    snprintf(c->config.recordingDirectory, sizeof(c->config.recordingDirectory), "%s",
             c->status.outputDirectory);
    c->status.revision = 1;
    c->status.analysis.config = config->analysis;
    c->status.commandOk = 1;
    snprintf(c->status.message, sizeof(c->status.message), "Ready to configure and start");
    if (NgThreadStart(&c->manager, Manager, c) != 0) {
        NgConditionDestroy(&c->managerWake);
        NgMutexDestroy(&c->recorderMutex);
        NgMutexDestroy(&c->mutex);
        free(c);
        return NgFail(error, "Cannot create controller thread");
    }
    *out = c;
    return NG_OK;
}

/**
 * @brief Stop and join receiver/manager activity and free the controller.
 *
 * @details
 * The web layer and other control clients must have stopped calling the controller. Finishes
 * any recording and joins diagnostics before releasing resources. NULL is accepted.
 *
 * Parameter control: Controller to destroy; invalid after return.
 */
void NgControlDestroy(TNgControl *control)
{
    if (control == NULL) {
        return;
    }
    NgMutexLock(&control->mutex);
    NgAtomicSet(&control->terminate, 1);
    NgAtomicSet(&control->stop, 1);
    NgConditionSignal(&control->managerWake);
    NgMutexUnlock(&control->mutex);
    NgThreadJoin(control->manager);
    NgConditionDestroy(&control->managerWake);
    NgMutexDestroy(&control->recorderMutex);
    NgMutexDestroy(&control->mutex);
    free(control);
}

/** Clear workspace requests on an explicit whole-session stop. */
static void ClearModuleRequests(TNgControl *control)
{
    if (control->status.modular) {
        control->status.receiverRequested = 0;
        control->status.monitorRequested = 0;
        control->status.monitorMask = 0;
        control->status.receiverError = 0;
    }
}

/**
 * @brief Queue one asynchronous lifecycle command.
 *
 * @details
 * Thread-safe with status readers. Uses a revision guard and rejects conflicting transitions
 * or pending commands. Completion is reported later through command IDs in snapshots; stop
 * completion includes writer flush.
 *
 * Parameter control: Live controller.
 * Parameter command: Start/stop receiver or start/stop recording command.
 * Parameter revision: Expected current profile revision.
 * Parameter commandId: Receives the accepted command identifier.
 * Parameter error: Optional conflict/error destination.
 *
 * Result: NG_OK when queued; NG_ERROR for stale revision, unsupported transition or an already
 * pending command.
 */
int NgControlRequest(TNgControl *control, TNgCommand command, uint64_t revision,
                     uint64_t *commandId, TNgError *error)
{
    int valid = 0;
    NgMutexLock(&control->mutex);
    if (command == NG_CMD_STOP && control->status.state == NG_STARTING &&
        revision == control->status.revision) {
        ClearModuleRequests(control);
        NgAtomicSet(&control->stop, 1);
        *commandId = ++control->status.commandId;
        if (control->pending == NG_CMD_START) {
            control->pending = 0;
            control->status.state = NG_STOPPED;
            control->status.recordingState = NG_REC_OFF;
            CommandResult(control, 1, "Start cancelled before opening frontend");
        } else {
            control->status.state = NG_STOPPING;
            control->busy = 1;
            control->pending = NG_CMD_STOP;
            NgConditionSignal(&control->managerWake);
        }
        NgMutexUnlock(&control->mutex);
        return NG_OK;
    }
    if (control->busy == 0 && control->pending == 0 && revision == control->status.revision) {
        int stopped = control->status.state == NG_STOPPED || control->status.state == NG_FAILED;
        int running = control->status.state == NG_RUNNING;
        int monitor = command >= NG_CMD_MONITOR_MASK_0 && command <= NG_CMD_MONITOR_MASK_7;
        unsigned mask = monitor ? (unsigned)(command - NG_CMD_MONITOR_MASK_0) : 0;
        int stream = command >= NG_CMD_STREAM_MASK_0 && command <= NG_CMD_STREAM_MASK_7;
        int start =
            stopped && (stream || command == NG_CMD_START || command == NG_CMD_RECEIVER_ON ||
                        command == NG_CMD_RECORD_START || (monitor && mask != 0));
        if (start && control->config.frontend == NG_FRONTEND_FILE &&
            control->config.replayPath[0] == '\0') {
            NgMutexUnlock(&control->mutex);
            return NgFail(error, "Choose a replay file before starting the source");
        }
        if (start) {
            control->holdInput = command == NG_CMD_STREAM_MASK_0;
        }
        if (stream && stopped) {
            control->status.modular = 1;
            control->status.receiverRequested = command != NG_CMD_STREAM_MASK_0;
            control->status.monitorMask = (unsigned)(command - NG_CMD_STREAM_MASK_0);
            control->status.monitorRequested = control->status.monitorMask != 0;
            valid = 1;
        } else if (command == NG_CMD_START && stopped) {
            control->status.modular = 0;
            control->status.receiverRequested = !control->config.recordOnly;
            control->status.monitorRequested = 0;
            control->status.monitorMask = 0;
            valid = 1;
        } else if ((stopped || running) &&
                   (monitor || command == NG_CMD_MONITOR_OFF || command == NG_CMD_RECEIVER_ON ||
                    command == NG_CMD_RECEIVER_OFF ||
                    (stopped && command == NG_CMD_RECORD_START))) {
            int entering = !control->status.modular;
            if (entering && running) {
                const TNgAnalysisConfig commonConfig = MonitoringConfig(&control->liveAnalysis, 1);
                NgAtomicSet(&control->monitorTap, NG_MONITOR_DORMANT);
                NgAnalysisWaterfallArm(control->analysis, 0, NULL);
                NgAnalysisSetLanes(control->analysis, 0);
                NgAnalysisConfigure(control->analysis, &commonConfig, error);
                NgAnalysisRead(control->analysis, &control->status.analysis);
            } else if (entering && stopped) {
                control->status.receiverRequested = 0;
            }
            control->status.modular = 1;
            if (monitor || command == NG_CMD_MONITOR_OFF) {
                control->status.monitorRequested = monitor;
                control->status.monitorMask = mask;
            }
            if (command == NG_CMD_RECEIVER_ON || command == NG_CMD_RECEIVER_OFF) {
                int requested = command == NG_CMD_RECEIVER_ON;
                if (!requested && running && control->status.receiverActive) {
                    /* Keep the input available across an explicit GNSS restart. */
                    control->holdInput = 1;
                }
                control->status.receiverError = 0;
                if (running && requested == control->status.receiverActive) {
                    control->status.receiverRequested = requested;
                    *commandId = ++control->status.commandId;
                    CommandResult(control, 1,
                                  requested ? "GNSS receiver active" : "GNSS receiver inactive");
                    NgMutexUnlock(&control->mutex);
                    return NG_OK;
                }
                control->status.receiverRequested = requested;
            }
            valid = 1;
        } else if (command == NG_CMD_STOP && control->status.state == NG_RUNNING &&
                   control->status.recordingState != NG_REC_STOPPING) {
            ClearModuleRequests(control);
            control->status.state = NG_STOPPING;
            valid = 1;
        } else if (command == NG_CMD_RECORD_START && control->status.state == NG_RUNNING &&
                   control->status.recordingState == NG_REC_OFF) {
            control->status.recordingState = NG_REC_STARTING;
            valid = 1;
        } else if (command == NG_CMD_RECORD_STOP && control->status.state == NG_RUNNING &&
                   control->status.recordingState == NG_REC_ACTIVE) {
            control->status.recordingState = NG_REC_STOPPING;
            valid = 1;
        }
    }
    const int recordingStart = command == NG_CMD_RECORD_START;
    if (valid != 0 && (control->status.state == NG_STOPPED || control->status.state == NG_FAILED)) {
        int start = command == NG_CMD_START || command == NG_CMD_RECEIVER_ON ||
                    command == NG_CMD_RECORD_START || command >= NG_CMD_STREAM_MASK_0 ||
                    (command >= NG_CMD_MONITOR_MASK_0 && control->status.monitorMask != 0);
        if (!start) {
            *commandId = ++control->status.commandId;
            CommandResult(control, 1, "Module selection updated");
            NgMutexUnlock(&control->mutex);
            return NG_OK;
        }
        control->runConfig = control->config;
        control->status.activeStartMode = control->runConfig.tracking.startMode;
        control->liveAnalysis = control->runConfig.analysis;
        snprintf(control->status.outputDirectory, sizeof(control->status.outputDirectory), "%s",
                 control->runConfig.recordingDirectory);
        if (control->status.modular) {
            control->runConfig.recordOnly = 0;
            control->runConfig.recordingEnabled = command == NG_CMD_RECORD_START;
        }
        control->status.receiverError = 0;
        NgAtomicSet(&control->stop, 0);
        NgAtomicSet(&control->receiverRequested, control->status.receiverRequested);
        NgAtomicSet(&control->monitorTap,
                    control->status.modular ? NG_MONITOR_DORMANT : NG_MONITOR_LEGACY);
        control->status.activeRevision = revision;
        ++control->status.runId;
        control->recordingStartCommandId = 0;
        ClearChannels(control);
        control->status.state = NG_STARTING;
        control->status.recordingState =
            control->runConfig.recordingEnabled != 0 ? NG_REC_STARTING : NG_REC_OFF;
        memset(&control->status.analysis, 0, sizeof(control->status.analysis));
        memset(&control->status.receiver, 0, sizeof(control->status.receiver));
        memset(&control->status.recording, 0, sizeof(control->status.recording));
        control->status.actualBandwidthHz = 0;
        control->status.totalWrittenSamples = 0;
        control->status.recordingName[0] = '\0';
        command = NG_CMD_START;
    }
    if (valid != 0) {
        control->pending = command;
        NgConditionSignal(&control->managerWake);
        control->busy = 1;
        *commandId = ++control->status.commandId;
        if (recordingStart) {
            control->recordingStartCommandId = *commandId;
        }
        snprintf(control->status.message, sizeof(control->status.message),
                 "Command accepted; transition pending");
    }
    NgMutexUnlock(&control->mutex);
    return (valid) != 0
               ? NG_OK
               : NgFail(error, "Command conflicts with current state, pending operation or "
                               "configuration revision");
}

/**
 * @brief Copy coherent lifecycle status and owned diagnostic data.
 *
 * @details
 * No borrowed sample storage escapes. The caller may serialize the snapshot after return.
 * Protect controller lifetime; JSON/network I/O occurs outside its locks.
 *
 * Parameter control: Live controller.
 * Parameter status: Receives a by-value status snapshot.
 */
void NgControlSnapshot(TNgControl *control, TNgControlStatus *status)
{
    NgMutexLock(&control->mutex);
    if (control->analysis != NULL &&
        (!control->status.modular || control->status.monitorActiveMask != 0)) {
        NgAnalysisRead(control->analysis, &control->status.analysis);
    }
    *status = control->status;
    status->configuredStartMode = control->config.tracking.startMode;
    status->activeReplay = control->runConfig.frontend == NG_FRONTEND_FILE;
    NgMutexUnlock(&control->mutex);
}

/** Copy command and file status under the same lock as the full snapshot. */
void NgControlReadLifecycle(TNgControl *control, TNgControlLifecycle *status)
{
    NgMutexLock(&control->mutex);
    status->state = control->status.state;
    status->recordingState = control->status.recordingState;
    status->revision = control->status.revision;
    status->commandId = control->status.commandId;
    status->completedCommandId = control->status.completedCommandId;
    status->recordingStartCommandId = control->recordingStartCommandId;
    status->replayPath[0] = '\0';
    if (control->runConfig.frontend == NG_FRONTEND_FILE) {
        memcpy(status->replayPath, control->runConfig.replayPath, sizeof(status->replayPath));
    }
    memcpy(status->recordingName, control->status.recordingName, sizeof(status->recordingName));
    memcpy(status->outputDirectory, control->status.outputDirectory,
           sizeof(status->outputDirectory));
    NgMutexUnlock(&control->mutex);
}

/** Store interest only; HTTP never touches live channel workspaces. */
void NgControlObserveChannel(TNgControl *control, unsigned channelId)
{
    NgMutexLock(&control->mutex);
    control->observedChannel = channelId <= NG_TRACKING_EGNOS_CHANNEL ? channelId : 0;
    control->observedUntil = NgMonotonicSeconds() + 2;
    NgMutexUnlock(&control->mutex);
}

void NgControlAcquisitionSearchSpace(TNgControl *control, unsigned prn,
                                     TNgAcquisitionSearchSpace *space)
{
    memset(space, 0, sizeof(*space));
    if (prn < 1 || prn > 32) {
        return;
    }
    NgMutexLock(&control->mutex);
    *space = control->searchSpaces[prn - 1];
    NgMutexUnlock(&control->mutex);
}

/** Copy an archived BeiDou map under the controller mutex. */
void NgControlBeidouSearchSpace(TNgControl *control, unsigned prn, TNgAcquisitionSearchSpace *space)
{
    memset(space, 0, sizeof(*space));
    if (prn < 1 || prn > NG_SATELLITE_MAX_PRN) {
        return;
    }
    NgMutexLock(&control->mutex);
    *space = control->beidouSearchSpaces[prn - 1];
    NgMutexUnlock(&control->mutex);
}

/** Copy an archived Galileo map; never access a live worker from HTTP. */
void NgControlGalileoSearchSpace(TNgControl *control, unsigned prn,
                                 TNgAcquisitionSearchSpace *space)
{
    memset(space, 0, sizeof(*space));
    if (prn < 1 || prn > 32) {
        return;
    }
    NgMutexLock(&control->mutex);
    *space = control->galileoSearchSpaces[prn - 1];
    NgMutexUnlock(&control->mutex);
}

/**
 * @brief Copy the current receiver configuration and revision.
 *
 * @details
 * Thread-safe read; changes are applied through configure APIs, not through this returned
 * copy.
 *
 * Parameter control: Live controller.
 * Parameter config: Receives owned configuration copy.
 * Parameter revision: Receives current profile revision.
 */
void NgControlConfig(TNgControl *control, TNgConfig *config, uint64_t *revision)
{
    NgMutexLock(&control->mutex);
    *config = control->config;
    *revision = control->status.revision;
    NgMutexUnlock(&control->mutex);
}

typedef struct {
    const char *directory;
    int failed;
} TNgNavigationCleanup;

/** Remove an interrupted import's temporary file in the same profile. */
static void ClearImportTemporary(void *context, const char *name, uint64_t bytes)
{
    TNgNavigationCleanup *cleanup = context;
    const char prefix[] = ".navigation-import-";
    const size_t length = strlen(name);
    (void)bytes;
    if (length > sizeof(prefix) + 3 && strncmp(name, prefix, sizeof(prefix) - 1) == 0 &&
        strcmp(name + length - 4, ".tmp") == 0 &&
        NgDirectoryRemoveFile(cleanup->directory, name) < 0) {
        cleanup->failed = 1;
    }
}

int NgControlClearNavigation(TNgControl *control, uint64_t expectedRevision, TNgError *error)
{
    NgMutexLock(&control->mutex);
    if (control->busy != 0 ||
        (control->status.state != NG_STOPPED && control->status.state != NG_FAILED) ||
        expectedRevision != control->status.revision) {
        NgMutexUnlock(&control->mutex);
        return NgFail(error,
                      "Stop receiver before clearing navigation data; reload if revision changed");
    }
    const char *files[] = {"navigation-cache.txt",       "navigation-import.txt",
                           "assistance-status.json",     "assistance-time.txt",
                           "assistance-http-cache.json", "navigation-cache.txt.tmp",
                           "assistance-sntp.txt",        "assistance-sntp.txt.tmp"};
    const char *failed = NULL;
    for (size_t fileIndex = 0; fileIndex < sizeof(files) / sizeof(files[0]); ++fileIndex) {
        if (NgDirectoryRemoveFile(control->profileDirectory, files[fileIndex]) < 0 && !failed) {
            failed = files[fileIndex];
        }
    }
    TNgNavigationCleanup cleanup = {control->profileDirectory, 0};
    if ((NgDirectoryFiles(cleanup.directory, ClearImportTemporary, &cleanup) != 0 ||
         cleanup.failed) &&
        !failed) {
        failed = "temporary navigation imports";
    }
    NgMutexUnlock(&control->mutex);
    return failed ? NgFail(error, "Unable to clear %s from the receiver profile", failed) : NG_OK;
}

/** Provider files belong to the receiver profile even when the capture folder changes. */
int NgControlReadAssistance(const TNgControl *control, int providers, char *content,
                            size_t capacity)
{
    char filename[512];
    const int pathLength =
        snprintf(filename, sizeof(filename), "%s/%s", control->profileDirectory,
                 providers ? "assistance-providers.json" : "assistance-status.json");
    if (pathLength < 0 || (size_t)pathLength >= sizeof(filename) || capacity < 2) {
        return NG_ERROR;
    }
    uint64_t size;
    if (NgRegularFile(filename, &size) != 0) {
        return NgPathExists(filename) ? NG_ERROR : NG_END;
    }
    if (size >= capacity) {
        return NG_ERROR;
    }
    FILE *input = fopen(filename, "rb");
    if (!input) {
        return NG_ERROR;
    }
    const size_t count = fread(content, 1, capacity, input);
    const int invalid = ferror(input) || count >= capacity || memchr(content, '\0', count);
    fclose(input);
    if (invalid) {
        return NG_ERROR;
    }
    content[count] = '\0';
    return NG_OK;
}

/** Write and close the new generation before replacing the current provider configuration. */
int NgControlWriteAssistance(const TNgControl *control, const char *content, TNgError *error)
{
    char destination[512];
    char temporary[512];
    const int destinationLength =
        snprintf(destination, sizeof(destination), "%s/assistance-providers.json",
                 control->profileDirectory);
    const int temporaryLength = snprintf(temporary, sizeof(temporary),
                                         "%s/.assistance-providers.tmp", control->profileDirectory);
    if (destinationLength < 0 || (size_t)destinationLength >= sizeof(destination) ||
        temporaryLength < 0 || (size_t)temporaryLength >= sizeof(temporary)) {
        return NgFail(error, "Receiver profile path is too long");
    }
    FILE *output = NgFopenExclusive(temporary);
    if (!output) {
        return NgFail(error, "Unable to write provider configuration in receiver profile");
    }
    const size_t length = strlen(content);
    const int written = fwrite(content, 1, length, output) == length;
    const int closed = fclose(output) == 0;
    if (!written || !closed || NgFileReplace(temporary, destination) != 0) {
        NgDirectoryRemoveFile(control->profileDirectory, ".assistance-providers.tmp");
        return NgFail(error, "Unable to install provider configuration");
    }
    return NG_OK;
}

/** @brief Copy the runtime analysis settings and profile revision under lock. */
void NgControlAnalysisSettings(TNgControl *control, TNgAnalysisConfig *config, uint64_t *revision)
{
    NgMutexLock(&control->mutex);
    *config =
        control->status.state == NG_RUNNING ? control->liveAnalysis : control->config.analysis;
    *revision = control->status.revision;
    NgMutexUnlock(&control->mutex);
}

/**
 * @brief Validate and atomically persist the profile for subsequent GNSS and stream starts.
 *
 * @details
 * Accepts a stable running, stopped or failed receiver at the expected revision. Prepares the
 * capture directory and atomically replaces the persistent INI. An active run keeps its own
 * frontend, recording directory and analysis settings.
 *
 * Parameter control: Live controller.
 * Parameter config: Complete settings to copy and persist.
 * Parameter expectedRevision: Expected current profile expectedRevision.
 * Parameter error: Optional validation/file/conflict error destination.
 *
 * Result: NG_OK on success; NG_ERROR otherwise.
 */
int NgControlConfigure(TNgControl *control, const TNgConfig *config, uint64_t expectedRevision,
                       TNgError *error)
{
    char temporary[512];
    char destination[512];
    FILE *file;
    int result;
    TNgConfig normalized = *config;
    if (NgControlValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    NgMutexLock(&control->mutex);
    if (expectedRevision != control->status.revision) {
        NgMutexUnlock(&control->mutex);
        return NgFail(error, "Receiver profile changed; reload before saving");
    }
    if (control->busy != 0 || control->status.state == NG_STARTING ||
        control->status.state == NG_STOPPING) {
        NgMutexUnlock(&control->mutex);
        return NgFail(error, "Wait for the current receiver command before saving");
    }
    if (NgDirectoryPrepare(
            config->recordingDirectory[0] ? config->recordingDirectory : control->profileDirectory,
            normalized.recordingDirectory, sizeof(normalized.recordingDirectory)) != 0 ||
        strlen(normalized.recordingDirectory) > 240) {
        NgMutexUnlock(&control->mutex);
        return NgFail(error,
                      "Cannot resolve recording directory (maximum 240 bytes; parent must exist)");
    }
    snprintf(temporary, sizeof(temporary), "%s/receiver.ini.tmp", control->profileDirectory);
    snprintf(destination, sizeof(destination), "%s/receiver.ini", control->profileDirectory);
    file = NgFopenExclusive(temporary);
    if (file == NULL) {
        NgMutexUnlock(&control->mutex);
        return NgFail(
            error,
            "Cannot create temporary profile; check output directory or stale receiver.ini.tmp");
    }
    result = NgConfigWrite(file, &normalized, error);
    if (fclose(file) != 0) {
        result = NgFail(error, "Profile flush failed");
    }
    if (result == NG_OK && NgFileReplace(temporary, destination) != 0) {
        result = NgFail(error, "Cannot replace saved profile");
    }
    if (result == NG_OK) {
        control->config = normalized;
        if (control->status.state != NG_RUNNING) {
            memset(&control->status.analysis, 0, sizeof(control->status.analysis));
            control->status.analysis.config = normalized.analysis;
            snprintf(control->status.outputDirectory, sizeof(control->status.outputDirectory), "%s",
                     normalized.recordingDirectory);
        }
        ++control->status.revision;
        snprintf(control->status.message, sizeof(control->status.message),
                 "Profile saved for subsequent starts");
    } else {
        (void)remove(temporary);
    }
    NgMutexUnlock(&control->mutex);
    return result;
}

/**
 * @brief Apply optional diagnostic parameters without restarting reception.
 *
 * @details
 * Uses expectedRevision checking and rejects start/stop transitions. Copies settings into
 * controller/worker and invalidates older analysis results. Persist the full profile separately.
 *
 * Parameter control: Live controller.
 * Parameter config: New diagnostic settings.
 * Parameter expectedRevision: Expected current profile expectedRevision.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for invalid settings, expectedRevision or transition.
 */
int NgControlAnalysisConfigure(TNgControl *control, const TNgAnalysisConfig *config,
                               uint64_t expectedRevision, TNgError *error)
{
    if (NgAnalysisValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    NgMutexLock(&control->mutex);
    if (control->busy != 0 || expectedRevision != control->status.revision ||
        control->status.state == NG_STARTING || control->status.state == NG_STOPPING) {
        NgMutexUnlock(&control->mutex);
        return NgFail(error, "Analysis change conflicts with transition or profile revision");
    }
    uint32_t rateHz = control->config.sampleRateHz;
    if (control->status.state == NG_RUNNING) {
        rateHz = control->info.sampleRateHz != 0 ? control->info.sampleRateHz
                                                 : control->runConfig.sampleRateHz;
    }
    if (NgAnalysisValidateBand(config, rateHz, error) != NG_OK) {
        NgMutexUnlock(&control->mutex);
        return NG_ERROR;
    }
    if (control->analysis != NULL) {
        const TNgAnalysisConfig analysisConfig = MonitoringConfig(config, control->status.modular);
        if (NgAnalysisConfigure(control->analysis, &analysisConfig, error) != NG_OK) {
            NgMutexUnlock(&control->mutex);
            return NG_ERROR;
        }
        control->liveAnalysis = *config;
        if (control->status.modular) {
            ApplyMonitorLanes(control);
            (void)StopIdleInput(control);
        }
    } else {
        memset(&control->status.analysis, 0, sizeof(control->status.analysis));
        control->status.analysis.config = *config;
    }
    control->config.analysis = *config;
    ++control->status.revision;
    snprintf(control->status.message, sizeof(control->status.message),
             "Analysis applied to session; save full profile while stopped to persist");
    NgMutexUnlock(&control->mutex);
    return NG_OK;
}

/**
 * @brief Renew a two-second consumer lease on optional diagnostics.
 *
 * @details
 * Thread-safe; subscriptions from independent clients combine. Does not stop receiver, channel
 * dispatch or recording when plots become dormant.
 *
 * Parameter control: Live controller.
 * Parameter mask: Mask bits: 1 PSD, 2 histogram, 4 wavelet input.
 */
void NgControlDiagnosticInterest(TNgControl *control, unsigned mask)
{
    NgControlDiagnosticInterestUntil(control, mask, NgMonotonicSeconds() + 2.0);
}

/** Enable browser-owned demand before the service accepts its first command. */
void NgControlUseDiagnosticLeases(TNgControl *control)
{
    NgMutexLock(&control->mutex);
    control->useDiagnosticLeases = 1;
    NgMutexUnlock(&control->mutex);
}

/** @brief Replace aggregated diagnostic deadlines while protecting worker lifetime. */
void NgControlDiagnosticInterestUntil(TNgControl *control, unsigned mask, double expiresSeconds)
{
    NgMutexLock(&control->mutex);
    if (control->useDiagnosticLeases) {
        for (unsigned lane = 0; lane < 3; ++lane) {
            if (mask & (1u << lane)) {
                control->diagnosticDeadlines[lane] = expiresSeconds;
            }
        }
    }
    if (control->analysis && (!control->status.modular || control->useDiagnosticLeases)) {
        const unsigned enabled = control->status.modular ? control->status.monitorMask &
                                                               control->status.monitorActiveMask
                                                         : 7u;
        if (mask & enabled) {
            NgAnalysisInterest(control->analysis, mask & enabled, expiresSeconds);
        }
    }
    NgMutexUnlock(&control->mutex);
}

/** Check run ownership and the effective monitoring tap under the controller lock. */
static int WaterfallRunActive(const TNgControl *control, uint64_t runId)
{
    return control->status.state == NG_RUNNING && control->status.runId == runId &&
           control->analysis != NULL &&
           (!control->status.modular ||
            (control->status.monitorMask != 0 && control->status.monitorActiveMask != 0));
}

int NgControlWaterfallArm(TNgControl *control, uint64_t runId, int enabled, TNgError *error)
{
    NgMutexLock(&control->mutex);
    const int result = WaterfallRunActive(control, runId)
                           ? NgAnalysisWaterfallArm(control->analysis, enabled, error)
                           : NgFail(error, "Start signal monitoring before enabling snapshots");
    NgMutexUnlock(&control->mutex);
    return result;
}

/** Freeze a window and publish completion before monitoring stop is acknowledged. */
int NgControlWaterfallCapture(TNgControl *control, uint64_t runId, unsigned durationUs,
                              unsigned fftSize, unsigned overlap, TNgWaterfallCapture *capture,
                              TNgWaterfallImage *image, TNgError *error)
{
    NgMutexLock(&control->mutex);
    if (!WaterfallRunActive(control, runId) || control->waterfallComputing) {
        NgMutexUnlock(&control->mutex);
        NgFail(error, "Signal monitoring unavailable for this snapshot");
        return NG_FULL;
    }
    if (NgAnalysisWaterfallFreeze(control->analysis, durationUs, fftSize, overlap, capture,
                                  error) != NG_OK) {
        NgMutexUnlock(&control->mutex);
        return NG_FULL;
    }
    control->waterfallComputing = 1;
    NgMutexUnlock(&control->mutex);

    const int result = NgWaterfallCompute(capture, image, error);

    NgMutexLock(&control->mutex);
    control->waterfallComputing = 0;
    NgConditionSignal(&control->managerWake);
    NgMutexUnlock(&control->mutex);
    return result;
}
