/** @file waterfall.h @brief User-triggered STFT of a frozen shared-stream observation. */
#ifndef NGENE_WATERFALL_H
#define NGENE_WATERFALL_H

#include "ngene/types.h"

#define NG_WATERFALL_MIN_US 10u
#define NG_WATERFALL_MAX_US 500u
#define NG_WATERFALL_MAX_FRAMES 1024u
#define NG_WATERFALL_MAX_BINS 512u

/** Continuous input history, allocated only when requested by an operator. */
typedef struct TNgWaterfallHistory TNgWaterfallHistory;

/** Immutable raw copy established before scheduling the independent transform. */
typedef struct {
    unsigned char *samples;
    TNgSampleFormat format;
    size_t pairs;
    uint64_t firstSample;
    uint64_t epoch;
    uint32_t rateHz;
    unsigned fftSize;
    unsigned hop;
} TNgWaterfallCapture;

/** Chronological STFT rows, each ordered in ascending signed baseband frequency. */
typedef struct {
    /** Linear byte encoding of the range [-160, 0] dBFS/bin. */
    unsigned char *levels;
    unsigned frames;
    unsigned bins;
} TNgWaterfallImage;

/** Allocate the history lock and metadata. */
int NgWaterfallHistoryCreate(TNgWaterfallHistory **out, TNgError *error);

/** Release history after the source producer has stopped. */
void NgWaterfallHistoryDestroy(TNgWaterfallHistory *history);

/** Arm/disarm retention and discard any previous contiguous span. */
int NgWaterfallHistoryArm(TNgWaterfallHistory *history, uint32_t rateHz, int enabled,
                          TNgError *error);

/** Copy a stream window without waiting for the snapshot reader. */
void NgWaterfallHistoryOffer(TNgWaterfallHistory *history, const TNgIqView *view);

/** @brief Freeze a complete interval of 10..500 microseconds.
 * Reduce the requested FFT size to fit two complete frames at the input rate and overlap.
 * Caller frees capture->samples on success.
 */
int NgWaterfallHistoryFreeze(TNgWaterfallHistory *history, unsigned durationUs, unsigned fftSize,
                             unsigned overlap, TNgWaterfallCapture *capture, TNgError *error);

/** Compute on a low-priority worker and join it. Caller frees image->levels. */
int NgWaterfallCompute(const TNgWaterfallCapture *capture, TNgWaterfallImage *image,
                       TNgError *error);

#endif
