/** @file zoom_fft_avx2.c @brief AVX2 FIR dot products, dispatched after CPU/OS detection. */
#include "monitoring/zoom_fft.h"
#include <immintrin.h>

void NgZoomDotAvx2(const int32_t *input, const float *real, const float *imag, size_t count,
                   float *output)
{
    __m256 sumI = _mm256_setzero_ps(), sumQ = _mm256_setzero_ps();
    size_t index = 0;
    for (; index + 8 <= count; index += 8) {
        __m256 samples = _mm256_cvtepi32_ps(_mm256_loadu_si256((const __m256i *)(input + index)));
        sumI = _mm256_add_ps(sumI, _mm256_mul_ps(samples, _mm256_loadu_ps(real + index)));
        sumQ = _mm256_add_ps(sumQ, _mm256_mul_ps(samples, _mm256_loadu_ps(imag + index)));
    }
    float lanesI[8], lanesQ[8];
    _mm256_storeu_ps(lanesI, sumI);
    _mm256_storeu_ps(lanesQ, sumQ);
    float resultI = 0, resultQ = 0;
    for (size_t lane = 0; lane < 8; ++lane) {
        resultI += lanesI[lane];
        resultQ += lanesQ[lane];
    }
    for (; index < count; ++index) {
        const float sample = (float)input[index];
        resultI += sample * real[index];
        resultQ += sample * imag[index];
    }
    output[0] = resultI;
    output[1] = resultQ;
}
