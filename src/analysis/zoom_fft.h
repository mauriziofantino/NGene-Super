/** @file zoom_fft.h @brief Worker-local mixing and FIR decimation for spectrum analysis. */
#ifndef NGENE_ZOOM_FFT_H
#define NGENE_ZOOM_FFT_H
#include "ngene/dsp/search.h"
#include "ngene/limits.h"
#include <stdint.h>

#define NG_ZOOM_MAX_FACTOR 32u
#define NG_ZOOM_TAPS(factor) (24u * (factor) + 1u)
#define NG_ZOOM_MAX_PAIRS                                                                          \
    ((NG_FFT_MAX_SIZE - 1u) * NG_ZOOM_MAX_FACTOR + NG_ZOOM_TAPS(NG_ZOOM_MAX_FACTOR))

/** @brief Cached complex FIR and per-output phase advance for one spectrum band. */
typedef struct {
    double offsetHz, rateHz;
    unsigned factor;
    double stepI, stepQ;
    float real[2 * NG_ZOOM_TAPS(NG_ZOOM_MAX_FACTOR)];
    float imag[2 * NG_ZOOM_TAPS(NG_ZOOM_MAX_FACTOR)];
    void (*dot)(const int32_t *, const float *, const float *, size_t, float *);
} TNgZoomFft;

/** @brief Design a unity-DC-gain Blackman sinc FIR for the requested input offset and factor. */
void NgZoomPrepare(TNgZoomFft *zoom, double rateHz, double offsetHz, unsigned factor);

/** @brief Filter and decimate one output sample; caller provides a complete FIR input span. */
TNgComplex NgZoomSample(const TNgZoomFft *zoom, const int32_t *input, double phaseI, double phaseQ);

/** @brief Window contiguous complex pairs and scale them to the spectrum FFT input units. */
void NgZoomWindow(TNgComplex *output, const TNgComplex *input, const int32_t *window, size_t count,
                  float scale);

/** @brief Apply the window and quantize directly to interleaved Q14 FFT input. */
void NgZoomWindowQ14(int16_t *output, const TNgComplex *input, const int32_t *window, size_t count,
                     float scale);

#ifdef NGENE_ZOOM_AVX2
/** @brief Eight-lane dot products for the real and imaginary modulated FIR. */
void NgZoomDotAvx2(const int32_t *input, const float *real, const float *imag, size_t count,
                   float *output);
#endif
#endif
