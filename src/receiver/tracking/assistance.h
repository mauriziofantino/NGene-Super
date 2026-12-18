/** @file assistance.h @brief Receiver-owned broadcast navigation assistance. */
#ifndef NG_TRACKING_ASSISTANCE_H
#define NG_TRACKING_ASSISTANCE_H
#include "ngene/tracking.h"
#include "ngene/pvt.h"
#include "receiver/acquisition/workspace.h"

typedef struct {
    TNgBroadcast broadcast; /**< Committed orbit and clock; no receive-sample anchor. */
    double unixSeconds;     /**< UTC Unix reference for native TOW. */
    double nativeTow;       /**< Nominal native transmit TOW at the reference. */
    double ionoUnix;        /**< Reception/reference UTC of the broadcast ionosphere model. */
} TNgAssistRecord;

/** Coarse UTC reference derived independently of RF sample timing. */
typedef struct {
    double measuredUnix;       /**< Host Unix time at measurement. */
    double offsetSeconds;      /**< Estimated UTC minus host clock in seconds. */
    double uncertaintySeconds; /**< Provider uncertainty estimate in seconds. */
    double validSeconds;       /**< Use interval following host measurement time. */
} TNgAssistTime;

/** Background provider worker, owned by a live receiver pool. */
typedef struct TNgAssistanceFeed TNgAssistanceFeed;

typedef struct {
    TNgAssistRecord records[5][NG_SATELLITE_MAX_PRN]; /**< GPS C/A, Galileo, BeiDou, L1C P/D. */
    double position[3];                               /**< Last live receiver ECEF fix in metres. */
    double positionUnix;                              /**< UTC Unix time of that fix. */
    double manualPosition[3];  /**< Optional configured WGS84 ECEF prior in metres. */
    double manualRadiusMetres; /**< Three-dimensional error bound; zero means unknown. */
    int useCachedPosition;     /**< Use the cached fix with an explicit position error bound. */
    int assistedStartup;       /**< Assisted may test the configured radius around an older fix. */
    int livePosition;          /**< Position has been refreshed by the current receiver session. */
    char importPath[384];      /**< Profile-local web/manual navigation input. */
    char path[384];            /**< Profile-local cache destination; empty for replay. */
    TNgAssistanceFeed *feed;   /**< Optional importer and bounded snapshot handoff. */
    TNgAssistTime clock;       /**< Most recently published coarse UTC reference. */
    int dirty;                 /**< A live observation changed the persisted state. */
} TNgAssistance;

/** Per-slot integer history for independent validation on arrival of measured TOW. */
typedef struct {
    uint64_t start;   /**< First sample for this assignment. */
    uint64_t periods; /**< Number of integrated primaries at the provisional epoch. */
    double boundary;  /**< GPST of the primary boundary, excluding fractional phase. */
    unsigned prn;     /**< One-based identity, zero when no decision is pending. */
    unsigned system;  /**< Constellation of the candidate. */
} TNgCodeDecision;

/** Bounded, receiver-owned state. Never persisted or shared with the navigation decoder. */
typedef struct {
    TNgCodeDecision pending[64];      /**< Decisions waiting for measured time. */
    TNgPvtSnapshot trusted;           /**< Latest redundant, conventional code and Doppler epoch. */
    uint64_t trialEpoch, trialSample; /**< Previous independent coarse-time trial. */
    double trialTime;                 /**< Coarse reception estimate [s of week]. */
    double trialPosition[3];          /**< Trial position [m ECEF], never used as a prior. */
    double trialVelocity[3];          /**< Trial velocity [m/s ECEF]. */
    double relativePeriod; /**< Common ambiguity [s] until a label anchors the pending cohort. */
    int blocked; /**< Contradiction inhibits further assistance until conventional recovery. */
} TNgCodeHistory;

/** @brief Check earlier integer decisions against independent decoded time.
 * @param history Receiver-local state cleared on gaps.
 * @param channels Original tracking snapshots, never assisted.
 * @param sampleRate Rate of contiguous complex samples in Hz.
 * @param solution Current conventional solution, receives validation counts.
 */
void NgAssistanceValidateCodes(TNgCodeHistory *history, const TNgTrackingSnapshot channels[64],
                               double sampleRate, TNgPvtSnapshot *solution);

/** @brief Attempt a provisional GPS C/A and Galileo E1 fix using measured code phase.
 * @param assistance Current profile-local broadcast data and position prior.
 * @param history Receiver-local validation and measured clock state.
 * @param channels Private copy with the conventional broadcast selection, modified in place.
 * @param config Receiver settings, including the selected epoch solver.
 * @param sampleRate Native samples per second.
 * @param now Coarse UTC for freshness and the initial orbit epoch.
 * @param corrections Borrowed optional augmentation state.
 * @param solution Conventional result, replaced only on successful validation.
 */
void NgAssistanceResolveCodes(const TNgAssistance *assistance, TNgCodeHistory *history,
                              TNgTrackingSnapshot channels[64], const TNgTrackingConfig *config,
                              double sampleRate, double now, const TNgSbasCorrections *corrections,
                              TNgPvtSnapshot *solution);

/** Predict first-attempt C/A and E1 windows from a conventional sample-anchored solution.
 * @param assistance Immutable current broadcast cache.
 * @param solution Qualified RF epoch with independent constellation clocks.
 * @param now Current assisted Unix seconds for cache expiry.
 * @param windows Two worker-owned output tables. Invalid anchors clear both masks.
 */
void NgAssistanceCodeWindows(const TNgAssistance *assistance, const TNgPvtSnapshot *solution,
                             double now, TNgCodeWindows windows[2]);

/** Load the local cache and a separately imported navigation file from one profile. */
void NgAssistanceOpen(TNgAssistance *assistance, const char *directory, int usePrevious);
/** Merge persisted RF data at cold shutdown, preserving any fresher generations. */
void NgAssistanceKeepDiskCache(TNgAssistance *assistance);
/** @brief Start the profile provider worker before live processing begins.
 * @param assistance Receiver-owned cache, retained until the worker is stopped.
 * @param directory Absolute directory containing the profile provider configuration.
 * @param mode Warm and Assisted enable native providers, and Cold only reads files.
 */
void NgAssistanceStartFeed(TNgAssistance *assistance, const char *directory, TNgStartMode mode);
/** @brief Merge the newest validated import if immediately available without I/O or waiting.
 * @param assistance Cache owned exclusively by the receiver thread.
 * @return Nonzero if the snapshot changes the working records or time reference.
 */
int NgAssistancePollFeed(TNgAssistance *assistance);
/** @brief Stop and join the background worker.
 * @param assistance Receiver-owned cache after sample processing has stopped.
 */
void NgAssistanceStopFeed(TNgAssistance *assistance);
/** @brief Read host Unix UTC with subsecond resolution, or zero on failure. */
double NgAssistanceHostTime(void);

/** @brief Select UTC for orbit age and coarse prediction from an independently checked clock.
 * @param assistance Receiver cache with an optional coarse provider time reference.
 * @param hostUnix Host time in Unix seconds.
 * @return Estimated Unix UTC in seconds. This is not a time tag for samples.
 */
double NgAssistanceNow(const TNgAssistance *assistance, double hostUnix);
/** Atomically replace the local cache after the receiver stops. */
int NgAssistanceSave(const TNgAssistance *assistance);
/** Update from live observations and/or a fix. Either input may be NULL. */
void NgAssistanceUpdate(TNgAssistance *assistance, const TNgTrackingSnapshot channels[64],
                        const TNgPvtSnapshot *solution, double now);
/** Return the compatible orbit/clock if both references are still within the reuse limit. */
const TNgBroadcast *NgAssistanceBroadcast(const TNgAssistance *assistance, unsigned system,
                                          unsigned prn, TNgGpsSignal signal, double now);
/** @brief Set the optional manual WGS84 position used by startup predictions.
 * @param assistance Receiver cache before live processing.
 * @param config Valid receiver profile; zero position radius disables the manual position.
 */
void NgAssistanceSetPosition(TNgAssistance *assistance, const TNgTrackingConfig *config);

/** Return the selected ECEF prior for the user-specified bound, or NULL when unavailable. */
const double *NgAssistanceBoundedPosition(const TNgAssistance *assistance, double now);
/** Return one for a healthy historical GPS or Galileo orbit usable only for acquisition. */
int NgAssistanceSearchOnly(const TNgAssistance *assistance, unsigned system, unsigned prn,
                           double now);

/** @brief Compute a coarse Doppler prediction and propagate a position error bound if available.
 * @param assistance Receiver cache and current UTC reference.
 * @param system Tracked constellation.
 * @param prn Satellite identity within its constellation.
 * @param signal Signal whose broadcast clock is eligible.
 * @param hostUnix Current uncorrected host Unix seconds.
 * @param unmodelledHz User bound for receiver speed and RF oscillator error; zero disables clipping.
 * @param[out] doppler Predicted signed Doppler in Hz.
 * @param[out] range Predicted range in metres.
 * @param[out] halfWidth Propagated first-attempt bound in Hz; zero means full grid.
 * @return Nonzero when an orbit predicts a satellite above the approximate horizon.
 */
int NgAssistancePredictWindow(const TNgAssistance *assistance, unsigned system, unsigned prn,
                              TNgGpsSignal signal, double hostUnix, double unmodelledHz,
                              double *doppler, double *range, double *halfWidth);
/** @brief Estimate a common L1/E1 oscillator offset from independent tracked PRNs.
 * @param[in] assistance Receiver-local model and bounded position.
 * @param[in] channels Original tracking snapshots.
 * @param[in] epoch Stream continuity generation.
 * @param[in] sample Current common sample index.
 * @param[in] sampleRate Sample rate in Hz.
 * @param[in] hostUnix Uncorrected host UTC seconds.
 * @param[out] offset Median measured minus predicted frequency [Hz] for search only.
 * @return One if three or more independent channels agree and form a majority.
 */
int NgAssistanceCarrierOffset(const TNgAssistance *assistance,
                              const TNgTrackingSnapshot channels[64], uint64_t epoch,
                              uint64_t sample, double sampleRate, double hostUnix, double *offset);
/** Predict visibility and range-rate Doppler from the cached live ECEF position. */
int NgAssistancePredict(const TNgAssistance *assistance, unsigned system, unsigned prn,
                        TNgGpsSignal signal, double now, double *doppler, double *range);
/**
 * @brief Select the newest usable orbit and clock for channels with live transmit time.
 * @param assistance Profile-local navigation records.
 * @param channels Copies of current tracking observations, updated in place.
 * @param epoch Current receiver stream epoch.
 * @param now Current UTC Unix time in seconds.
 * @return Nonzero if at least one channel received broadcast data.
 */
int NgAssistanceApplyBroadcast(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                               uint64_t epoch, double now);
/** Supply recent ionospheric coefficients without changing a channel's orbit or clock. */
void NgAssistanceApplyIono(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                           double now);
#endif
