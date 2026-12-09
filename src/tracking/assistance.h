/** @file assistance.h @brief Receiver-owned broadcast navigation assistance. */
#ifndef NG_TRACKING_ASSISTANCE_H
#define NG_TRACKING_ASSISTANCE_H
#include "ngene/tracking.h"
#include "ngene/pvt.h"

typedef struct {
    TNgBroadcast broadcast; /**< Committed orbit and clock; no receive-sample anchor. */
    double unixSeconds;     /**< UTC Unix reference for native TOW. */
    double nativeTow;       /**< Nominal native transmit TOW at the reference. */
    double ionoUnix;        /**< Reception/reference UTC of the broadcast ionosphere model. */
} TNgAssistRecord;

typedef struct {
    TNgAssistRecord records[5][NG_SATELLITE_MAX_PRN]; /**< GPS C/A, Galileo, BeiDou, L1C P/D. */
    double position[3];                               /**< Last live receiver ECEF fix in metres. */
    double positionUnix;                              /**< UTC Unix time of that fix. */
    char path[384]; /**< Profile-local cache destination; empty for replay. */
    int dirty;      /**< A live observation changed the persisted state. */
} TNgAssistance;

/** Load the local cache and a separately imported navigation file from one profile. */
void NgAssistanceOpen(TNgAssistance *assistance, const char *directory);
/** Atomically replace the local cache after the receiver stops. */
int NgAssistanceSave(const TNgAssistance *assistance);
/** Update the cache from freshly decoded, sample-anchored broadcast observations. */
void NgAssistanceUpdate(TNgAssistance *assistance, const TNgTrackingSnapshot channels[64],
                        const TNgPvtSnapshot *solution, double now);
/** Return the compatible orbit/clock if both references are still within the reuse limit. */
const TNgBroadcast *NgAssistanceBroadcast(const TNgAssistance *assistance, unsigned system,
                                          unsigned prn, TNgGpsSignal signal, double now);
/** Predict visibility and range-rate Doppler from the cached live ECEF position. */
int NgAssistancePredict(const TNgAssistance *assistance, unsigned system, unsigned prn,
                        TNgGpsSignal signal, double now, double *doppler);
/** Resolve primary-code ambiguities relative to a same-system live TOW observation. */
int NgAssistanceAlign(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                      uint64_t epoch, uint64_t sample, double sampleRate, double now,
                      double positionBound);
/** Supply recent ionospheric coefficients without changing a channel's orbit or clock. */
void NgAssistanceApplyIono(const TNgAssistance *assistance, TNgTrackingSnapshot channels[64],
                           double now);
/** Predict code phases at a common sample from a live TOW and bounded prior position. */
void NgAssistanceCodeHints(const TNgAssistance *assistance, const TNgTrackingSnapshot channels[64],
                           unsigned system, uint64_t epoch, uint64_t sample, double sampleRate,
                           double now, double positionBound, double dopplerBound,
                           TNgAcquisitionCodeHint hints[NG_SATELLITE_MAX_PRN]);
#endif
