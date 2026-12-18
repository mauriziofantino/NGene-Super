/** @file zoom_fft.c @brief Fused complex downconversion and anti-alias decimation. */
#include "monitoring/zoom_fft.h"
#include "common/dsp/sample_backend.h"
#ifdef NGENE_ZOOM_AVX2
#include "common/dsp/x86/avx2_available.h"
#endif
#include <math.h>

/** @brief Accumulate retained FIR outputs, with scalar handling of the final tap. */
static void Dot(const int32_t *input, const float *real, const float *imag, size_t count,
                float *output)
{
    size_t index = 0;
    float sumI = 0, sumQ = 0;
#if NG_SSE2 || NG_NEON
    float lanesI[4], lanesQ[4];
#if NG_SSE2
    __m128 accI = _mm_setzero_ps(), accQ = _mm_setzero_ps();
    for (; index + 4 <= count; index += 4) {
        __m128 samples = _mm_cvtepi32_ps(_mm_loadu_si128((const __m128i *)(input + index)));
        accI = _mm_add_ps(accI, _mm_mul_ps(samples, _mm_loadu_ps(real + index)));
        accQ = _mm_add_ps(accQ, _mm_mul_ps(samples, _mm_loadu_ps(imag + index)));
    }
    _mm_storeu_ps(lanesI, accI);
    _mm_storeu_ps(lanesQ, accQ);
#else
    float32x4_t accI = vdupq_n_f32(0), accQ = vdupq_n_f32(0);
    for (; index + 4 <= count; index += 4) {
        float32x4_t samples = vcvtq_f32_s32(vld1q_s32(input + index));
        accI = vmlaq_f32(accI, samples, vld1q_f32(real + index));
        accQ = vmlaq_f32(accQ, samples, vld1q_f32(imag + index));
    }
    vst1q_f32(lanesI, accI);
    vst1q_f32(lanesQ, accQ);
#endif
    for (size_t lane = 0; lane < 4; ++lane) {
        sumI += lanesI[lane];
        sumQ += lanesQ[lane];
    }
#endif
    for (; index < count; ++index) {
        const float sample = (float)input[index];
        sumI += sample * real[index];
        sumQ += sample * imag[index];
    }
    output[0] = sumI;
    output[1] = sumQ;
}

void NgZoomPrepare(TNgZoomFft *zoom, double rateHz, double offsetHz, unsigned factor)
{
    if (zoom->factor == factor && zoom->offsetHz == offsetHz && zoom->rateHz == rateHz) {
        return;
    }
    const double twoPi = 6.2831853071795864769;
    const double omega = -twoPi * offsetHz / rateHz;
    const unsigned taps = NG_ZOOM_TAPS(factor);
    const double cutoff = 0.45 / factor;
    double gain = 0;
    double tapsReal[NG_ZOOM_TAPS(NG_ZOOM_MAX_FACTOR)];
    for (unsigned tap = 0; tap < taps; ++tap) {
        const double position = (double)tap - (taps - 1) / 2.0;
        const double angle = twoPi * tap / (taps - 1);
        const double window = 0.42 - 0.5 * cos(angle) + 0.08 * cos(2 * angle);
        tapsReal[tap] =
            window * (position == 0 ? 2 * cutoff
                                    : sin(twoPi * cutoff * position) / (0.5 * twoPi * position));
        gain += tapsReal[tap];
    }
    /* Factor exp(j*omega*(m*D + tap)) into the tap coefficients and
     * the output-rate oscillator. No work is spent on discarded outputs. */
    for (unsigned tap = 0; tap < taps; ++tap) {
        const float cosine = (float)(tapsReal[tap] / gain * cos(omega * tap));
        const float sine = (float)(tapsReal[tap] / gain * sin(omega * tap));
        zoom->real[2 * tap] = cosine;
        zoom->real[2 * tap + 1] = -sine;
        zoom->imag[2 * tap] = sine;
        zoom->imag[2 * tap + 1] = cosine;
    }
    zoom->factor = factor;
    zoom->offsetHz = offsetHz;
    zoom->rateHz = rateHz;
    zoom->stepI = cos(omega * factor);
    zoom->stepQ = sin(omega * factor);
    zoom->dot = Dot;
#ifdef NGENE_ZOOM_AVX2
    if (NgDspAvx2Available()) {
        zoom->dot = NgZoomDotAvx2;
    }
#endif
}

TNgComplex NgZoomSample(const TNgZoomFft *zoom, const int32_t *input, double phaseI, double phaseQ)
{
    float filtered[2];
    zoom->dot(input, zoom->real, zoom->imag, 2 * NG_ZOOM_TAPS(zoom->factor), filtered);
    TNgComplex sample = {(float)(filtered[0] * phaseI - filtered[1] * phaseQ),
                         (float)(filtered[1] * phaseI + filtered[0] * phaseQ)};
    return sample;
}

void NgZoomWindow(TNgComplex *output, const TNgComplex *input, const int32_t *window, size_t count,
                  float scale)
{
    size_t index = 0;
#if NG_SSE2
    const __m128 factor = _mm_set1_ps(scale);
    for (; index + 2 <= count; index += 2) {
        __m128 coefficients = _mm_setr_ps((float)window[index], (float)window[index],
                                          (float)window[index + 1], (float)window[index + 1]);
        __m128 samples =
            _mm_setr_ps(input[index].i, input[index].q, input[index + 1].i, input[index + 1].q);
        float values[4];
        _mm_storeu_ps(values, _mm_mul_ps(samples, _mm_mul_ps(coefficients, factor)));
        output[index] = (TNgComplex){values[0], values[1]};
        output[index + 1] = (TNgComplex){values[2], values[3]};
    }
#elif NG_NEON
    for (; index + 2 <= count; index += 2) {
        const float coefficients[4] = {(float)window[index], (float)window[index],
                                       (float)window[index + 1], (float)window[index + 1]};
        const float samples[4] = {input[index].i, input[index].q, input[index + 1].i,
                                  input[index + 1].q};
        float values[4];
        vst1q_f32(values,
                  vmulq_f32(vld1q_f32(samples), vmulq_n_f32(vld1q_f32(coefficients), scale)));
        output[index] = (TNgComplex){values[0], values[1]};
        output[index + 1] = (TNgComplex){values[2], values[3]};
    }
#endif
    for (; index < count; ++index) {
        float weight = (float)window[index] * scale;
        output[index] = (TNgComplex){input[index].i * weight, input[index].q * weight};
    }
}

/** @brief Window and quantize directly to the shared Q14 FFT input buffer. */
void NgZoomWindowQ14(int16_t *output, const TNgComplex *input, const int32_t *window, size_t count,
                     float scale)
{
    size_t index = 0;
#if NG_SSE2
    const __m128 factor = _mm_set1_ps(scale);
    for (; index + 4 <= count; index += 4) {
        const __m128 weights =
            _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128((const __m128i *)(window + index))), factor);
        const __m128 first = _mm_mul_ps(_mm_loadu_ps((const float *)(input + index)),
                                        _mm_unpacklo_ps(weights, weights));
        const __m128 second = _mm_mul_ps(_mm_loadu_ps((const float *)(input + index + 2)),
                                         _mm_unpackhi_ps(weights, weights));
        const __m128i low = _mm_cvtps_epi32(first);
        const __m128i high = _mm_cvtps_epi32(second);
        _mm_storeu_si128((__m128i *)(output + 2 * index), _mm_packs_epi32(low, high));
    }
#elif NG_NEON
    for (; index + 4 <= count; index += 4) {
        const float32x4_t weights = vmulq_n_f32(vcvtq_f32_s32(vld1q_s32(window + index)), scale);
        const float32x4x2_t samples = vld2q_f32((const float *)(input + index));
        const int16x4x2_t quantized = {
            {vmovn_s32(vcvtnq_s32_f32(vmulq_f32(samples.val[0], weights))),
             vmovn_s32(vcvtnq_s32_f32(vmulq_f32(samples.val[1], weights)))}};
        vst2_s16(output + 2 * index, quantized);
    }
#endif
    for (; index < count; ++index) {
        const float weight = (float)window[index] * scale;
        output[2 * index] = (int16_t)nearbyintf(input[index].i * weight);
        output[2 * index + 1] = (int16_t)nearbyintf(input[index].q * weight);
    }
}
