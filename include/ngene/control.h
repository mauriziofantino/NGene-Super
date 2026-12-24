/** @file control.h @brief Thread-safe lifecycle control, independent of HTTP and GUI. */
#ifndef NGENE_CONTROL_H
#define NGENE_CONTROL_H
#include "ngene/receiver.h"
#include "ngene/pvt.h"

#include "ngene/waterfall.h"

/** @brief Opaque owned TNgControl handle; release with the matching destroy operation. */
typedef struct TNgControl TNgControl;

/** @brief Receiver service lifecycle states. */
typedef enum { NG_STOPPED, NG_STARTING, NG_RUNNING, NG_STOPPING, NG_FAILED } TNgRunState;

/** @brief Independent disk-capture lifecycle states. */
typedef enum { NG_REC_OFF, NG_REC_STARTING, NG_REC_ACTIVE, NG_REC_STOPPING } TNgRecordState;

/** @brief Asynchronous lifecycle commands accepted by a controller. */
typedef enum {
    NG_CMD_START = 1,
    NG_CMD_STOP,
    NG_CMD_RECORD_START,
    NG_CMD_RECORD_STOP,
    NG_CMD_RECEIVER_ON,
    NG_CMD_RECEIVER_OFF,
    NG_CMD_MONITOR_OFF,
    NG_CMD_MONITOR_MASK_0,
    NG_CMD_MONITOR_MASK_7 = NG_CMD_MONITOR_MASK_0 + 7,
    NG_CMD_STREAM_MASK_0,
    NG_CMD_STREAM_MASK_7 = NG_CMD_STREAM_MASK_0 + 7
} TNgCommand;

/** @brief Owned controller snapshot; no live sample pointers or file handles. */
typedef struct {
    /** Current receiver/channel lifecycle state. */
    TNgRunState state;
    /** Disk capture lifecycle, independent of receiver run state. */
    TNgRecordState recordingState;
    /** Operational controls have taken ownership of this session. */
    int modular;
    /** Requested GNSS state and acknowledged existence of the live channel scheduler. */
    int receiverRequested;
    int receiverActive;
    /** Saved startup mode and frozen mode/source of the current RX run. */
    TNgStartMode configuredStartMode;
    TNgStartMode activeStartMode;
    int activeReplay;
    /** Requested monitoring state and selected analysis lanes. */
    int monitorRequested;
    unsigned monitorMask;
    /** Acknowledged workspace analysis lanes. */
    unsigned monitorActiveMask;
    /** Receiver activation failed while the source remained usable. */
    int receiverError;
    /** Configuration revision associated with this immutable snapshot. */
    uint64_t revision;
    /** Revision frozen when the current receiver run started. */
    uint64_t activeRevision;
    /** Latest accepted lifecycle command identifier. */
    uint64_t commandId;
    /** Latest completed lifecycle command identifier. */
    uint64_t completedCommandId;
    /** Identifier increased for each newly accepted receiver run. */
    uint64_t runId;
    /** Generation increased when a GNSS scheduler attaches to the stream. */
    uint64_t receiverGeneration;
    /** Nonzero if the completed command succeeded. */
    int commandOk;
    /** Copied common-engine counters. */
    TNgReceiverStats receiver;
    /** Copied disk-writer statistics; not a borrowed recorder handle. */
    TNgRecordingStats recording;
    /** Optional diagnostic settings or an owned diagnostic snapshot. */
    TNgAnalysisSnapshot analysis;
    /** Copied GPS search outcomes; not tracking locks or navigation observables. */
    TNgAcquisitionSnapshot acquisition;
    /** Independent Galileo E1-B telemetry. */
    TNgAcquisitionSnapshot galileoAcquisition;
    TNgAcquisitionSnapshot beidouAcquisition;
    TNgAcquisitionResult beidouResults[NG_SATELLITE_MAX_PRN];
    TNgTrackingSnapshot tracking[NG_TRACKING_EGNOS_CHANNEL]; /**< Copied completed integrations. */
    TNgPvtSnapshot pvt; /**< Copied common-epoch broadcast solution. */
    /** Cumulative written pairs including completed capture sessions. */
    uint64_t totalWrittenSamples;
    /** Baseband filter bandwidth applied by the source, in hertz. */
    uint32_t actualBandwidthHz;
    /** Complex sample rate reported by the opened frontend, in pairs per second. */
    uint32_t actualSampleRateHz;
    /** Native sample representation applied by the active frontend. */
    TNgSampleFormat sampleFormat;
    TNgSampleFormat nativeFormat;
    unsigned adcBits;
    /** Applied SDR tuning frequency in hertz. */
    uint64_t hardwareFrequencyHz;
    /** Requested signal centre in hertz; independent of SDR tuning. */
    uint64_t signalFrequencyHz;
    /** Signal frequency minus hardware frequency in hertz; samples are not shifted. */
    int64_t digitalIfHz;
    /** Bounded NUL-terminated diagnostic text; owned by this object. */
    char message[256];
    /** Active capture basename; empty when no recording session exists. */
    char recordingName[160];
    /** Absolute receiver-side capture directory for this session. */
    char outputDirectory[320];
} TNgControlStatus;

/**
 * @brief Validate a web-controllable receiver profile and capture label.
 *
 * @details
 * Adds safe recording-prefix restrictions to the core INI checks. No file or device operation
 * occurs.
 *
 * @param config Configuration to check.
 * @param error Optional error destination.
 *
 * @return NG_OK if valid; NG_ERROR otherwise.
 */
int NgControlValidate(const TNgConfig *config, TNgError *error);

/**
 * @brief Create a lifecycle controller and its manager thread.
 *
 * @details
 * Validates config, prepares/normalizes profile and capture directories, and starts the
 * manager. It does not start the receiver. The caller owns the controller and must destroy it
 * after the web/service layer stops.
 *
 * @param config Initial validated receiver settings.
 * @param outputDirectory Profile directory; parents must exist. Capture directory may be
 * separately configured.
 * @param out Receives owned controller on success.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR for validation, directory, allocation or synchronization
 * errors.
 */
int NgControlCreate(const TNgConfig *config, const char *outputDirectory, TNgControl **out,
                    TNgError *error);
/**
 * @brief Apply optional diagnostic parameters without restarting reception.
 *
 * @details
 * Uses revision checking and rejects start/stop transitions. Copies settings into
 * controller/worker and invalidates older analysis results. Persist the full profile separately.
 *
 * @param control Live controller.
 * @param config New diagnostic settings.
 * @param expectedRevision Expected current profile revision.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR for invalid settings, revision or transition.
 */
int NgControlAnalysisConfigure(TNgControl *control, const TNgAnalysisConfig *config,
                               uint64_t expectedRevision, TNgError *error);
/**
 * @brief Stop and join receiver/manager activity and free the controller.
 *
 * @details
 * The web layer and other control clients must have stopped calling the controller. Finishes
 * any recording and joins diagnostics before releasing resources. NULL is accepted.
 *
 * @param control Controller to destroy; invalid after return.
 */
void NgControlDestroy(TNgControl *control);
/**
 * @brief Queue one asynchronous lifecycle command.
 *
 * @details
 * Thread-safe with status readers. Uses a revision guard and rejects conflicting transitions
 * or pending commands. Completion is reported later through command IDs in snapshots; stop
 * completion includes writer flush.
 *
 * @param control Live controller.
 * @param command Start/stop receiver or start/stop recording command.
 * @param revision Expected current profile revision.
 * @param commandId Receives the accepted command identifier.
 * @param error Optional conflict/error destination.
 *
 * @return NG_OK when queued; NG_ERROR for stale revision, unsupported transition or an already
 * pending command.
 */
int NgControlRequest(TNgControl *control, TNgCommand command, uint64_t revision,
                     uint64_t *commandId, TNgError *error);
/** @brief Require consumer leases for workspace diagnostics served by the web UI.
 * @param control Live controller, before accepting operational commands.
 */
void NgControlUseDiagnosticLeases(TNgControl *control);
/**
 * @brief Renew a two-second consumer lease on optional diagnostics.
 *
 * @details
 * Thread-safe; subscriptions from independent clients combine. Does not stop receiver, channel
 * dispatch or recording when plots become dormant.
 *
 * @param control Live controller.
 * @param mask Mask bits: 1 PSD, 2 histogram, 4 wavelet.
 */
void NgControlDiagnosticInterest(TNgControl *control, unsigned mask);
/**
 * @brief Replace selected diagnostic deadlines after aggregating interested clients.
 * @details Thread-safe; callers aggregate independent subscriptions before replacing a lane.
 * Zero revokes selected lanes immediately without changing receiver dispatch or recording.
 * @param control Live controller.
 * @param mask Selected lanes: 1 PSD, 2 histogram, 4 wavelet.
 * @param expiresSeconds Absolute monotonic lease deadline; zero revokes selected lanes.
 */
void NgControlDiagnosticInterestUntil(TNgControl *control, unsigned mask, double expiresSeconds);
/**
 * @brief Copy coherent lifecycle status and owned diagnostic data.
 *
 * @details
 * No borrowed sample storage escapes. The caller may serialize the snapshot after return.
 * Protect controller lifetime; JSON/network I/O occurs outside its locks.
 *
 * @param control Live controller.
 * @param status Receives a by-value status snapshot.
 */
void NgControlSnapshot(TNgControl *control, TNgControlStatus *status);

/** @brief Compact snapshot for control commands and capture-file operations. */
typedef struct {
    TNgRunState state;             /**< Receiver lifecycle state. */
    TNgRecordState recordingState; /**< Recorder lifecycle state. */
    uint64_t revision;             /**< Current configuration revision. */
    uint64_t commandId;            /**< Most recently accepted command. */
    uint64_t completedCommandId;   /**< Most recently completed command. */
    uint64_t recordingStartCommandId; /**< Accepted command that opened this recording. */
    char recordingName[160];       /**< Active capture basename. */
    char outputDirectory[320];     /**< Receiver-side capture directory. */
    /** Active file input path, empty for an SDR. */
    char replayPath[512];
} TNgControlLifecycle;

/**
 * @brief Copy coherent lifecycle and capture-file status without copying telemetry.
 * @param control Live controller.
 * @param status Caller-owned destination.
 */
void NgControlReadLifecycle(TNgControl *control, TNgControlLifecycle *status);

/** Lease optional plots for one channel. Zero withdraws interest; engine owner applies it. */
void NgControlObserveChannel(TNgControl *control, unsigned channelId);
/** Copy an archived completed coarse map, retained after stop and reset on start. */
void NgControlAcquisitionSearchSpace(TNgControl *control, unsigned prn,
                                     TNgAcquisitionSearchSpace *space);
/** Copy the last confirmed BeiDou map under the controller mutex. */
void NgControlBeidouSearchSpace(TNgControl *control, unsigned prn,
                                TNgAcquisitionSearchSpace *space);
/** Copy the archived Galileo map under the controller mutex. */
void NgControlGalileoSearchSpace(TNgControl *control, unsigned prn,
                                 TNgAcquisitionSearchSpace *space);
/**
 * @brief Copy the current receiver configuration and revision.
 *
 * @details
 * Thread-safe read; changes are applied through configure APIs, not through this returned
 * copy.
 *
 * @param control Live controller.
 * @param config Receives owned configuration copy.
 * @param revision Receives current profile revision.
 */
void NgControlConfig(TNgControl *control, TNgConfig *config, uint64_t *revision);
/** @brief Copy the runtime analysis settings and profile revision under lock. */
void NgControlAnalysisSettings(TNgControl *control, TNgAnalysisConfig *config, uint64_t *revision);
/**
 * @brief Validate and atomically persist the profile for the next receiver run.
 *
 * @details
 * Accepted during stable streaming with no conflicting command and a matching revision.
 * A running receiver keeps its active settings. May perform filesystem I/O.
 *
 * @param control Live controller.
 * @param config Complete settings to copy and persist.
 * @param expectedRevision Expected current profile revision.
 * @param error Optional validation/file/conflict error destination.
 *
 * @return NG_OK on success; NG_ERROR otherwise.
 */
int NgControlConfigure(TNgControl *control, const TNgConfig *config, uint64_t expectedRevision,
                       TNgError *error);

/** @brief Read one bounded assistance document from the active receiver profile.
 * @param control Live controller with an immutable profile directory.
 * @param providers Nonzero for provider configuration, zero for diagnostics.
 * @param[out] content Buffer receiving a NUL-terminated JSON document on success.
 * @param capacity Buffer size in bytes including the terminator.
 * @return NG_OK, NG_END if the file is absent, or NG_ERROR on read/size failure.
 */
int NgControlReadAssistance(const TNgControl *control, int providers, char *content,
                            size_t capacity);
/** @brief Atomically save provider configuration in the active receiver profile.
 * @param control Live controller. Calling web service serializes writers.
 * @param content NUL-terminated validated JSON without credentials.
 * @param error Optional I/O diagnostic.
 * @return NG_OK on success or NG_ERROR if the old configuration could not be replaced.
 */
int NgControlWriteAssistance(const TNgControl *control, const char *content, TNgError *error);
/** Clear the profile-local startup navigation files while the receiver is stopped. */
int NgControlClearNavigation(TNgControl *control, uint64_t expectedRevision, TNgError *error);

/**
 * @brief Delete one confirmed closed capture file in the selected receiver directory.
 *
 * @details
 * Requires matching profile revision. Rejects traversal, unsupported suffixes,
 * symlinks/nonregular files and active capture names. Serializes directory/state checks with
 * configuration and recorder publication; sample dispatch does not acquire this mutex. Deletes
 * one file only, leaving related files untouched.
 *
 * @param control Live controller.
 * @param name Immediate filename with .cs8, .index.csv or .meta.ini suffix; no directories.
 * @param expectedRevision Revision returned by the capture-file list.
 * @param error Optional error destination.
 *
 * @return NG_OK if removed; NG_FULL for stale revision/active recording; NG_END if absent;
 * NG_ERROR for invalid name or filesystem failure.
 */
int NgControlDeleteFile(TNgControl *control, const char *name, uint64_t expectedRevision,
                        TNgError *error);
/** Enable raw snapshot history for the indicated streaming run. */
int NgControlWaterfallArm(TNgControl *control, uint64_t runId, int enabled, TNgError *error);

/** @brief Freeze raw history and compute the STFT outside the controller lock.
 * Monitoring stop waits for the computation to retire.
 * @param control Live controller.
 * @param runId Expected shared RX run identifier.
 * @param durationUs Length of the input window in microseconds.
 * @param fftSize Number of complex samples per FFT.
 * @param overlap FFT frame overlap, in percent.
 * @param capture Caller-owned output with the frozen samples.
 * @param image Caller-owned output with the display levels.
 * @param error Optional error destination.
 * @return NG_OK on success, NG_FULL when the run or window is unavailable, NG_ERROR on FFT failure.
 * The caller frees both output buffers, including any buffer allocated before a failure.
 */
int NgControlWaterfallCapture(TNgControl *control, uint64_t runId, unsigned durationUs,
                              unsigned fftSize, unsigned overlap, TNgWaterfallCapture *capture,
                              TNgWaterfallImage *image, TNgError *error);

#endif
