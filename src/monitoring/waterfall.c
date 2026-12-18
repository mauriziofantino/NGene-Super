/** @file waterfall.c @brief Freeze native IQ and compute an on-demand complex STFT. */
#include "ngene/waterfall.h"
#include "ngene/limits.h"
#include "ngene/dsp/search.h"
#include "common/platform/platform.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/** Circular byte buffer with immutable capacity and one producer. */
struct TNgWaterfallHistory {
    TNgMutex mutex;
    TNgAtomicInt armed;
    unsigned char *data;
    uint32_t rateHz;
    size_t capacity;
    size_t count;
    size_t head;
    uint64_t endSample;
    uint64_t epoch;
    TNgSampleFormat format;
};

int NgWaterfallHistoryCreate(TNgWaterfallHistory **out, TNgError *error)
{
    TNgWaterfallHistory *history = calloc(1, sizeof(*history));
    if (history == NULL || NgMutexInit(&history->mutex) != 0) {
        free(history);
        return NgFail(error, "Cannot allocate waterfall history");
    }
    *out = history;
    return NG_OK;
}

void NgWaterfallHistoryDestroy(TNgWaterfallHistory *history)
{
    if (history != NULL) {
        NgMutexDestroy(&history->mutex);
        free(history->data);
        free(history);
    }
}

int NgWaterfallHistoryArm(TNgWaterfallHistory *history, uint32_t rateHz, int enabled,
                          TNgError *error)
{
    int result = NG_OK;
    enabled = enabled != 0;
    NgMutexLock(&history->mutex);
    if (NgAtomicGet(&history->armed) != enabled) {
        if (enabled) {
            const size_t capacity = (size_t)((uint64_t)rateHz * NG_WATERFALL_MAX_US / 1000000u);
            if (capacity == 0 || rateHz > NG_FRONTEND_MAX_SAMPLE_RATE_HZ) {
                result = NgFail(error, "Waterfall snapshots support sample rates up to 20 Msps");
            } else {
                history->data = malloc(capacity * 4);
                if (history->data == NULL) {
                    result = NgFail(error, "Cannot allocate waterfall sample history");
                }
                history->capacity = capacity;
                history->rateHz = rateHz;
            }
        } else {
            free(history->data);
            history->data = NULL;
        }
        history->count = 0;
        history->head = 0;
        NgAtomicSet(&history->armed, enabled && result == NG_OK);
    }
    NgMutexUnlock(&history->mutex);
    return result;
}

void NgWaterfallHistoryOffer(TNgWaterfallHistory *history, const TNgIqView *view)
{
    if (!NgAtomicGet(&history->armed) || !NgMutexTryLock(&history->mutex)) {
        return;
    }
    if (!NgAtomicGet(&history->armed)) {
        NgMutexUnlock(&history->mutex);
        return;
    }
    size_t stride = NgSampleBytes(view->format);
    if ((stride != 2 && stride != 4) || view->samples == NULL || view->meta.count == 0 ||
        view->meta.firstSample > UINT64_MAX - view->meta.count) {
        history->count = 0;
        NgMutexUnlock(&history->mutex);
        return;
    }
    if ((view->meta.flags & NG_BLOCK_GAP) || view->meta.epoch != history->epoch ||
        view->meta.firstSample != history->endSample || view->format != history->format) {
        history->count = 0;
        history->head = 0;
    }
    size_t count = view->meta.count < history->capacity ? view->meta.count : history->capacity;
    const unsigned char *samples =
        (const unsigned char *)(const void *)view->samples + (view->meta.count - count) * stride;
    size_t first = history->capacity - history->head;
    if (first > count) {
        first = count;
    }
    memcpy(history->data + history->head * stride, samples, first * stride);
    memcpy(history->data, samples + first * stride, (count - first) * stride);
    history->head = (history->head + count) % history->capacity;
    history->count =
        history->count + count < history->capacity ? history->count + count : history->capacity;
    history->format = view->format;
    history->epoch = view->meta.epoch;
    history->endSample = view->meta.firstSample + view->meta.count;
    NgMutexUnlock(&history->mutex);
}

/** @brief Copy the requested native samples and resolve the actual FFT dimensions. */
int NgWaterfallHistoryFreeze(TNgWaterfallHistory *history, unsigned durationUs, unsigned fftSize,
                             unsigned overlap, TNgWaterfallCapture *capture, TNgError *error)
{
    if (durationUs < NG_WATERFALL_MIN_US || durationUs > NG_WATERFALL_MAX_US ||
        fftSize < NG_FFT_MIN_SIZE || fftSize > NG_FFT_MAX_SIZE || (fftSize & (fftSize - 1)) ||
        overlap > 90) {
        return NgFail(error, "Use 10..500 us, a power-of-two FFT of 8..65536, and 0..90%% overlap");
    }
    if (history == NULL) {
        return NgFail(error, "Enable waterfall snapshots and wait for input samples");
    }
    NgMutexLock(&history->mutex);
    const uint32_t rateHz = history->rateHz;
    const int armed = NgAtomicGet(&history->armed);
    NgMutexUnlock(&history->mutex);
    if (!armed) {
        return NgFail(error, "Enable waterfall snapshots and wait for input samples");
    }
    const size_t pairs = (size_t)((uint64_t)rateHz * durationUs / 1000000u);
    unsigned hop = 0;
    for (; fftSize >= NG_FFT_MIN_SIZE; fftSize /= 2u) {
        hop = fftSize * (100u - overlap) / 100u;
        if (hop == 0) {
            hop = 1;
        }
        if (pairs >= fftSize + hop) {
            break;
        }
    }
    if (fftSize < NG_FFT_MIN_SIZE) {
        return NgFail(error, "Window too short for two FFT frames: increase duration or overlap");
    }
    if (1 + (pairs - fftSize) / hop > NG_WATERFALL_MAX_FRAMES) {
        return NgFail(
            error,
            "More than 1024 FFT frames: shorten duration or reduce overlap, or increase FFT");
    }
    unsigned char *samples = malloc(pairs * 4);
    if (samples == NULL) {
        return NgFail(error, "Cannot allocate frozen waterfall capture");
    }

    NgMutexLock(&history->mutex);
    if (!NgAtomicGet(&history->armed) || rateHz != history->rateHz || history->count < pairs) {
        NgMutexUnlock(&history->mutex);
        free(samples);
        return NgFail(error, "Waiting for a full contiguous sample window");
    }
    size_t start = (history->head + history->capacity - pairs) % history->capacity;
    size_t first = history->capacity - start;
    if (first > pairs) {
        first = pairs;
    }
    size_t stride = NgSampleBytes(history->format);
    memcpy(samples, history->data + start * stride, first * stride);
    memcpy(samples + first * stride, history->data, (pairs - first) * stride);
    *capture =
        (TNgWaterfallCapture){samples,        history->format, pairs,   history->endSample - pairs,
                              history->epoch, history->rateHz, fftSize, hop};
    NgMutexUnlock(&history->mutex);
    return NG_OK;
}

/** Borrowed request data, valid until the HTTP caller joins the worker. */
typedef struct {
    const TNgWaterfallCapture *capture;
    TNgWaterfallImage *image;
    TNgError *error;
    int result;
} TNgWaterfallWork;

/** Process complete periodic-Hann windows, aligned to the newest captured sample. */
static void Compute(void *context)
{
    NgThreadSchedulingPriority(-1);
    TNgWaterfallWork *work = context;
    const TNgWaterfallCapture *capture = work->capture;
    const unsigned fftSize = capture->fftSize;
    const unsigned hop = capture->hop;
    const unsigned frames = (unsigned)(1 + (capture->pairs - fftSize) / hop);
    const unsigned bins = fftSize < NG_WATERFALL_MAX_BINS ? fftSize : NG_WATERFALL_MAX_BINS;
    const unsigned group = fftSize / bins;
    TNgSearchFft *plan = NULL;
    TNgComplex *values = malloc(fftSize * sizeof(*values));
    float *window = malloc(fftSize * sizeof(*window));
    unsigned char *levels = malloc((size_t)frames * bins);
    if (!values || !window || !levels || NgSearchFftCreate(fftSize, &plan, work->error) != NG_OK) {
        work->result = NgFail(work->error, "Cannot allocate snapshot FFT workspaces");
        free(levels);
        goto done;
    }
    TNgIqView input = {0};
    input.samples = (const TNgIq8 *)(const void *)capture->samples;
    input.meta.count = capture->pairs;
    input.format = capture->format;
    const double fullScale = NgSampleBytes(capture->format) == 4 ? 32768.0 : 128.0;
    size_t start = capture->pairs - fftSize - (size_t)(frames - 1) * hop;
    for (unsigned tap = 0; tap < fftSize; ++tap) {
        window[tap] =
            (float)((1.0 - cos(6.283185307179586 * tap / fftSize)) / (fftSize * fullScale));
    }
    for (unsigned frame = 0; frame < frames; ++frame, start += hop) {
        for (unsigned tap = 0; tap < fftSize; ++tap) {
            values[tap].i = window[tap] * (float)NgIqComponent(&input, start + tap, 0);
            values[tap].q = window[tap] * (float)NgIqComponent(&input, start + tap, 1);
        }
        NgSearchFftExecute(plan, values, 0);
        for (unsigned bin = 0; bin < bins; ++bin) {
            double peak = 0;
            for (unsigned tap = 0; tap < group; ++tap) {
                unsigned index = (bin * group + tap + fftSize / 2) % fftSize;
                double powerI = values[index].i;
                double powerQ = values[index].q;
                peak = fmax(peak, powerI * powerI + powerQ * powerQ);
            }
            double db = peak > 0 ? 10 * log10(peak) : -160.0;
            levels[(size_t)frame * bins + bin] =
                (unsigned char)lround((fmax(-160.0, fmin(0.0, db)) + 160.0) * (255.0 / 160.0));
        }
    }
    *work->image = (TNgWaterfallImage){levels, frames, bins};
    work->result = NG_OK;
done:
    NgSearchFftDestroy(plan);
    free(window);
    free(values);
}

int NgWaterfallCompute(const TNgWaterfallCapture *capture, TNgWaterfallImage *image,
                       TNgError *error)
{
    TNgThread thread;
    TNgWaterfallWork work = {capture, image, error, NG_ERROR};
    if (NgThreadStart(&thread, Compute, &work) != 0) {
        return NgFail(error, "Cannot start snapshot worker");
    }
    NgThreadJoin(thread);
    return work.result;
}
