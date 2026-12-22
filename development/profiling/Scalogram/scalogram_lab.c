/** @file scalogram_lab.c @brief Offline wavelet display arithmetic and FFT start-stage measurements. */
#include "ngene/analysis.h"
#include "ngene/dsp/search.h"
#include "common/platform/platform.h"
#include "common/dsp/sample_backend.h"
#include "common/dsp/search_plan.h"
#ifndef NG_SSE2
#define NG_SSE2 0
#endif
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NG_LAB_CELLS (NG_WAVELET_SCALES * NG_WAVELET_TIMES)
#define NG_LAB_CASES 6
#define NG_LAB_TRIALS 9
#define NG_LAB_LOG_REPEATS 20000
#define NG_LAB_FRAME_REPEATS 4000

typedef struct {
    TNgSearchFft *plan; /**< Read-only FFT tables after initialization. */
    TNgComplex kernels[NG_WAVELET_SCALES][NG_WAVELET_PAIRS]; /**< Cached Morlet spectra. */
    TNgComplex inputs[NG_LAB_CASES]
                     [NG_WAVELET_PAIRS];   /**< Deterministic and optional replay I/Q. */
    TNgComplex spectrum[NG_WAVELET_PAIRS]; /**< Forward frame spectrum. */
    TNgComplex work[NG_WAVELET_PAIRS];     /**< Per-scale inverse workspace. */
    double powers[NG_LAB_CASES]
                 [NG_LAB_CELLS];          /**< Identical clamped linear inputs for both logs. */
    float display[NG_LAB_CELLS];          /**< Time-major dBFS output. */
    unsigned centers[NG_WAVELET_TIMES];   /**< Interior sample indices. */
    unsigned reverse[NG_WAVELET_PAIRS];   /**< 1024-point bit reversal table. */
    TNgComplex scratch[NG_WAVELET_PAIRS]; /**< Out-of-place buffer for the fused start. */
} TNgScalogramLab;

/** @brief Continue the shared FFT after the fused radix-4 start (1024-point lab only). */
void NgLabFftTail(const TNgSearchFft *plan, TNgComplex *values, int inverse);

static volatile float sink;

/** @brief Select the lab candidates without changing the receiver configuration. */
typedef enum {
    NG_LAB_FLOAT,
    NG_LAB_FUSED,
    NG_LAB_PRECISE,
    NG_LAB_SCALED,
    NG_LAB_VARIANTS
} TNgLabVariant;

static const char *const variantNames[] = {"float", "float-fused", "int32-precise", "q14-scaled"};
static const TNgSearchFftMode variantModes[] = {NG_SEARCH_FFT_FLOAT, NG_SEARCH_FFT_FLOAT,
                                                NG_SEARCH_FFT_INTEGER_PRECISE,
                                                NG_SEARCH_FFT_INTEGER_SCALED};

/** @brief Evaluate the current scalar display conversion on positive, already clamped powers. */
static void Reference(const double *power, float *dbfs, size_t count)
{
    for (size_t index = 0; index < count; ++index) {
        dbfs[index] = (float)(10.0 * log10(power[index]));
    }
}

/** @brief Approximate dBFS in double lanes using log(m) = 2 atanh((m - 1)/(m + 1)).
 * For positive normal binary64 x, x = 2^e * m and 1 <= m < 2. Thus |t| <= 1/3.
 * Degree 13 bounds the exact polynomial truncation below 4.6e-8 dB.
 * The benchmark separately measures total error after rounding to float.
 */
static void Vector(const double *power, float *dbfs, size_t count)
{
    size_t index = 0;
#if NG_SSE2
    const __m128i mantissaMask = _mm_set1_epi64x(INT64_C(0x000fffffffffffff));
    const __m128i oneBits = _mm_set1_epi64x(INT64_C(0x3ff0000000000000));
    const __m128d one = _mm_set1_pd(1.0);
    for (; index + 2 <= count; index += 2) {
        const __m128i bits = _mm_castpd_si128(_mm_loadu_pd(power + index));
        const __m128i exponentBits = _mm_srli_epi64(bits, 52);
        const __m128d exponent = _mm_cvtepi32_pd(_mm_sub_epi32(
            _mm_shuffle_epi32(exponentBits, _MM_SHUFFLE(2, 0, 2, 0)), _mm_set1_epi32(1023)));
        const __m128d mantissa =
            _mm_castsi128_pd(_mm_or_si128(_mm_and_si128(bits, mantissaMask), oneBits));
        const __m128d t = _mm_div_pd(_mm_sub_pd(mantissa, one), _mm_add_pd(mantissa, one));
        const __m128d tSquared = _mm_mul_pd(t, t);
        __m128d polynomial = _mm_set1_pd(1.0 / 13.0);
        polynomial = _mm_add_pd(_mm_set1_pd(1.0 / 11.0), _mm_mul_pd(tSquared, polynomial));
        polynomial = _mm_add_pd(_mm_set1_pd(1.0 / 9.0), _mm_mul_pd(tSquared, polynomial));
        polynomial = _mm_add_pd(_mm_set1_pd(1.0 / 7.0), _mm_mul_pd(tSquared, polynomial));
        polynomial = _mm_add_pd(_mm_set1_pd(1.0 / 5.0), _mm_mul_pd(tSquared, polynomial));
        polynomial = _mm_add_pd(_mm_set1_pd(1.0 / 3.0), _mm_mul_pd(tSquared, polynomial));
        polynomial = _mm_add_pd(one, _mm_mul_pd(tSquared, polynomial));
        const __m128d db =
            _mm_add_pd(_mm_mul_pd(exponent, _mm_set1_pd(3.010299956639812)),
                       _mm_mul_pd(_mm_mul_pd(t, polynomial), _mm_set1_pd(8.685889638065037)));
        const __m128 result = _mm_cvtpd_ps(db);
        _mm_store_ss(dbfs + index, result);
        _mm_store_ss(dbfs + index + 1, _mm_shuffle_ps(result, result, _MM_SHUFFLE(1, 1, 1, 1)));
    }
#endif
    Reference(power + index, dbfs + index, count - index);
}

/** @brief Populate the cached Morlet bank using the production support and signed centers. */
static void Prepare(TNgScalogramLab *lab, TNgSearchFft *plan, TNgSearchFftMode mode)
{
    const double tau = 6.28318530717958647692;
    memset(lab->kernels, 0, sizeof(lab->kernels));
    for (unsigned scale = 0; scale < NG_WAVELET_SCALES; ++scale) {
        const int signedScale = (int)scale - NG_WAVELET_SCALES / 2;
        const int band = signedScale < 0 ? -1 - signedScale : signedScale;
        const double magnitude = exp2(4.0 * band / (NG_WAVELET_SCALES / 2 - 1)) / 64;
        const double frequency = signedScale < 0 ? -magnitude : magnitude;
        const double sigma = 6 / (tau * magnitude);
        const int radius = (int)ceil(3 * sigma);
        double gain = 0;
        for (int lag = -radius; lag <= radius; ++lag) {
            const double distance = lag / sigma;
            const double weight = exp(-0.5 * distance * distance);
            const int index = (lag + NG_WAVELET_PAIRS) % NG_WAVELET_PAIRS;
            lab->kernels[scale][index].i = (float)(weight * cos(tau * frequency * lag));
            lab->kernels[scale][index].q = (float)(weight * sin(tau * frequency * lag));
            gain += weight;
        }
        for (int lag = -radius; lag <= radius; ++lag) {
            const int index = (lag + NG_WAVELET_PAIRS) % NG_WAVELET_PAIRS;
            lab->kernels[scale][index].i /= (float)gain;
            lab->kernels[scale][index].q /= (float)gain;
        }
        NgSearchFftExecuteMode(plan, lab->kernels[scale], 0, mode);
    }
    const unsigned intervals = NG_WAVELET_TIMES - 1;
    const unsigned span = NG_WAVELET_PAIRS - 1 - 2 * NG_WAVELET_MARGIN;
    for (unsigned timeIndex = 0; timeIndex < NG_WAVELET_TIMES; ++timeIndex) {
        lab->centers[timeIndex] =
            NG_WAVELET_MARGIN + (timeIndex * span + intervals / 2) / intervals;
    }
}

/** @brief Build contrasting tone, burst, noise and chirp inputs in full-scale units. */
static void Fixtures(TNgScalogramLab *lab)
{
    const double tau = 6.28318530717958647692;
    uint32_t random = 815u;
    for (unsigned index = 0; index < NG_WAVELET_PAIRS; ++index) {
        const double tone = tau * index / 32.0;
        const double burst = -tau * index / 16.0;
        const double chirp = tau * index * (0.02 + 0.18 * index / NG_WAVELET_PAIRS);
        lab->inputs[0][index] = (TNgComplex){(float)(0.7 * cos(tone)), (float)(0.7 * sin(tone))};
        if (index >= 370 && index < 560) {
            lab->inputs[1][index] =
                (TNgComplex){(float)(0.12 * cos(burst)), (float)(0.12 * sin(burst))};
        }
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        lab->inputs[2][index].i = (float)((double)(random >> 8) / 16777216.0 - 0.5) * 0.0625f;
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        lab->inputs[2][index].q = (float)((double)(random >> 8) / 16777216.0 - 0.5) * 0.0625f;
        lab->inputs[3][index] =
            (TNgComplex){(float)(0.005 * cos(chirp)), (float)(0.005 * sin(chirp))};
        const double weak = -tau * index / 4.0;
        lab->inputs[4][index] = (TNgComplex){(float)(0.85 * cos(tone) + 1e-4 * cos(weak)),
                                             (float)(0.85 * sin(tone) + 1e-4 * sin(weak))};
        unsigned value = index;
        for (unsigned bits = 1; bits < NG_WAVELET_PAIRS; bits <<= 1) {
            lab->reverse[index] = (lab->reverse[index] << 1) | (value & 1);
            value >>= 1;
        }
    }
}

/** @brief Read one ordinary CI8 frame from an optional raw recording. */
static int Replay(TNgScalogramLab *lab, const char *path)
{
    FILE *input = fopen(path, "rb");
    if (!input) {
        return 0;
    }
    TNgIq8 samples[NG_WAVELET_PAIRS];
    const size_t count = fread(samples, sizeof(samples[0]), NG_WAVELET_PAIRS, input);
    fclose(input);
    if (count != NG_WAVELET_PAIRS) {
        return 0;
    }
    for (size_t index = 0; index < count; ++index) {
        lab->inputs[5][index] = (TNgComplex){samples[index].i / 128.0f, samples[index].q / 128.0f};
    }
    return 1;
}

#if NG_SSE2
/** @brief Load two indexed complex values into independent halves of a vector. */
static __m128 GatherPair(const TNgComplex *input, unsigned first, unsigned second)
{
    const __m128i low = _mm_loadl_epi64((const __m128i *)(const void *)(input + first));
    const __m128i high = _mm_loadl_epi64((const __m128i *)(const void *)(input + second));
    return _mm_castsi128_ps(_mm_unpacklo_epi64(low, high));
}
#endif

/** @brief Gather the bit-reversed operands and perform the initial radix-4 butterfly. */
static void FusedStart(const TNgComplex *input, TNgComplex *output, const unsigned *reverse,
                       int inverse)
{
#if NG_SSE2
    const __m128 rotationSign = inverse ? _mm_setr_ps(-0.0f, 0, 0, 0) : _mm_setr_ps(0, -0.0f, 0, 0);
#endif
    for (unsigned index = 0; index < NG_WAVELET_PAIRS; index += 4) {
#if NG_SSE2
        const __m128 even = GatherPair(input, reverse[index], reverse[index + 2]);
        const __m128 odd = GatherPair(input, reverse[index + 1], reverse[index + 3]);
        const __m128 sum = _mm_add_ps(even, odd);
        const __m128 difference = _mm_sub_ps(even, odd);
        const __m128 highSum = _mm_movehl_ps(sum, sum);
        const __m128 highDifference =
            _mm_shuffle_ps(difference, difference, _MM_SHUFFLE(0, 0, 2, 3));
        const __m128 turn = _mm_xor_ps(highDifference, rotationSign);
        const __m128 first = _mm_add_ps(sum, highSum);
        const __m128 second = _mm_add_ps(difference, turn);
        const __m128 third = _mm_sub_ps(sum, highSum);
        const __m128 fourth = _mm_sub_ps(difference, turn);
        _mm_storeu_ps((float *)(void *)(output + index), _mm_movelh_ps(first, second));
        _mm_storeu_ps((float *)(void *)(output + index + 2), _mm_movelh_ps(third, fourth));
#else
        const TNgComplex first = input[reverse[index]], second = input[reverse[index + 1]];
        const TNgComplex third = input[reverse[index + 2]], fourth = input[reverse[index + 3]];
        const TNgComplex sumA = {first.i + second.i, first.q + second.q};
        const TNgComplex sumB = {third.i + fourth.i, third.q + fourth.q};
        const TNgComplex diffA = {first.i - second.i, first.q - second.q};
        const TNgComplex diffB = {third.i - fourth.i, third.q - fourth.q};
        const TNgComplex turn = {inverse ? -diffB.q : diffB.q, inverse ? diffB.i : -diffB.i};
        output[index] = (TNgComplex){sumA.i + sumB.i, sumA.q + sumB.q};
        output[index + 1] = (TNgComplex){diffA.i + turn.i, diffA.q + turn.q};
        output[index + 2] = (TNgComplex){sumA.i - sumB.i, sumA.q - sumB.q};
        output[index + 3] = (TNgComplex){diffA.i - turn.i, diffA.q - turn.q};
#endif
    }
}

/** @brief Run the fused start followed by the unmodified shared FFT continuation. */
static void FusedTransform(const TNgScalogramLab *lab, const TNgComplex *input, TNgComplex *output,
                           int inverse)
{
    FusedStart(input, output, lab->reverse, inverse);
    NgLabFftTail(lab->plan, output, inverse);
}

/** @brief Run the same transform and power extraction for both display paths. */
static void Frame(TNgScalogramLab *lab, unsigned fixture, double *powers, int scalarDisplay,
                  TNgLabVariant variant, TNgSearchFft *plan)
{
    const TNgSearchFftMode mode = variantModes[variant];
    if (variant == NG_LAB_FUSED) {
        FusedTransform(lab, lab->inputs[fixture], lab->spectrum, 0);
    } else {
        memcpy(lab->spectrum, lab->inputs[fixture], sizeof(lab->spectrum));
        NgSearchFftExecuteMode(plan, lab->spectrum, 0, mode);
    }
    for (unsigned scale = 0; scale < NG_WAVELET_SCALES; ++scale) {
        if (variant == NG_LAB_FUSED) {
            NgSearchMultiply(lab->scratch, lab->spectrum, lab->kernels[scale], NG_WAVELET_PAIRS);
            FusedTransform(lab, lab->scratch, lab->work, 1);
        } else {
            NgSearchMultiply(lab->work, lab->spectrum, lab->kernels[scale], NG_WAVELET_PAIRS);
            NgSearchFftExecuteMode(plan, lab->work, 1, mode);
        }
        for (unsigned timeIndex = 0; timeIndex < NG_WAVELET_TIMES; ++timeIndex) {
            const TNgComplex value = lab->work[lab->centers[timeIndex]];
            const size_t index = timeIndex * NG_WAVELET_SCALES + scale;
            const double power = fmax(1e-10, (double)value.i * value.i + (double)value.q * value.q);
            if (scalarDisplay) {
                lab->display[index] = (float)(10.0 * log10(power));
            } else {
                powers[index] = power;
            }
        }
    }
}

/** @brief Report maximum and RMS error in the actual float display contract. */
static int Error(const char *label, const double *powers, size_t count)
{
    float first[NG_LAB_CELLS], second[NG_LAB_CELLS];
    Reference(powers, first, count);
    Vector(powers, second, count);
    double maximum = 0, squared = 0;
    for (size_t index = 0; index < count; ++index) {
        const double error = fabs((double)first[index] - second[index]);
        maximum = fmax(maximum, error);
        squared += error * error;
    }
    const double rms = sqrt(squared / (double)count);
    printf("error %s max=%.9g dB rms=%.9g dB values=%zu\n", label, maximum, rms, count);
    return maximum <= 0.01 && rms <= 0.001;
}

/** @brief Compare two samples for a median. */
static int Compare(const void *left, const void *right)
{
    const double first = *(const double *)left, second = *(const double *)right;
    return (first > second) - (first < second);
}

/** @brief Measure conversion alone or complete steady-state frames under alternating order. */
static double Measure(TNgScalogramLab *lab, unsigned count, int vector, int complete)
{
    const unsigned repeats = complete ? NG_LAB_FRAME_REPEATS : NG_LAB_LOG_REPEATS;
    const double started = NgThreadCpuSeconds();
    for (unsigned iteration = 0; iteration < repeats; ++iteration) {
        const unsigned fixture = iteration % count;
        double *power = lab->powers[fixture];
        if (complete) {
            Frame(lab, fixture, power, !vector, NG_LAB_FLOAT, lab->plan);
        }
        if (vector) {
            Vector(power, lab->display, NG_LAB_CELLS);
        } else if (!complete) {
            Reference(power, lab->display, NG_LAB_CELLS);
        }
        sink = lab->display[iteration % NG_LAB_CELLS];
    }
    return 1e6 * (NgThreadCpuSeconds() - started) / repeats;
}

/** @brief Print medians and ranges from interleaved runs. */
static void Timings(TNgScalogramLab *lab, unsigned count, int complete)
{
    double scalar[NG_LAB_TRIALS], vector[NG_LAB_TRIALS];
    for (unsigned trial = 0; trial < NG_LAB_TRIALS; ++trial) {
        if (trial % 2 == 0) {
            scalar[trial] = Measure(lab, count, 0, complete);
            vector[trial] = Measure(lab, count, 1, complete);
        } else {
            vector[trial] = Measure(lab, count, 1, complete);
            scalar[trial] = Measure(lab, count, 0, complete);
        }
    }
    qsort(scalar, NG_LAB_TRIALS, sizeof(scalar[0]), Compare);
    qsort(vector, NG_LAB_TRIALS, sizeof(vector[0]), Compare);
    printf("%s scalar=%.3f us [%.3f,%.3f] SIMD=%.3f us [%.3f,%.3f]\n", complete ? "frame" : "log",
           scalar[4], scalar[0], scalar[8], vector[4], vector[0], vector[8]);
}

/** @brief Verify fused FFT/IFFT parity before using the candidate in the scalogram. */
static int FusedParity(TNgScalogramLab *lab, unsigned count)
{
    size_t differences = 0;
    for (unsigned fixture = 0; fixture < count; ++fixture) {
        for (int inverse = 0; inverse <= 1; ++inverse) {
            memcpy(lab->work, lab->inputs[fixture], sizeof(lab->work));
            NgSearchFftExecute(lab->plan, lab->work, inverse);
            FusedTransform(lab, lab->inputs[fixture], lab->scratch, inverse);
            for (unsigned index = 0; index < NG_WAVELET_PAIRS; ++index) {
                differences +=
                    memcmp(&lab->work[index], &lab->scratch[index], sizeof(lab->work[index])) != 0;
            }
        }
    }
    printf("fused FFT/IFFT bit mismatches=%zu/%u complex bins\n", differences,
           count * 2 * NG_WAVELET_PAIRS);
    return differences == 0;
}

/** @brief Report dB error and newly visible cells relative to float. */
static int CandidateError(const TNgScalogramLab *lab, TNgLabVariant variant, unsigned fixture,
                          const char *label)
{
    unsigned visible = 0, newVisible = 0, ridgeChanges = 0;
    double max = 0, square = 0, allMax = 0;
    const double *reference = lab->powers[fixture];
    for (unsigned timeIndex = 0; timeIndex < NG_WAVELET_TIMES; ++timeIndex) {
        const unsigned base = timeIndex * NG_WAVELET_SCALES;
        unsigned referenceRidge = 0, candidateRidge = 0;
        for (unsigned scale = 0; scale < NG_WAVELET_SCALES; ++scale) {
            const unsigned index = base + scale;
            const double expected = (float)(10.0 * log10(reference[index]));
            const double actual = lab->display[index];
            if (!isfinite(actual)) {
                return 0;
            }
            const double error = fabs(actual - expected);
            allMax = fmax(allMax, error);
            if (expected >= -80) {
                ++visible;
                max = fmax(max, error);
                square += error * error;
            } else if (actual >= -80) {
                ++newVisible;
            }
            if (reference[index] > reference[base + referenceRidge]) {
                referenceRidge = scale;
            }
            if (lab->display[index] > lab->display[base + candidateRidge]) {
                candidateRidge = scale;
            }
        }
        if (reference[base + referenceRidge] >= 1e-8 && candidateRidge != referenceRidge) {
            ++ridgeChanges;
        }
    }
    printf(
        "%s %s visible=%u max=%.7g dB rms=%.7g dB all-max=%.7g dB new-visible=%u ridge-changes=%u",
        variantNames[variant], label, visible, max, visible ? sqrt(square / visible) : 0, allMax,
        newVisible, ridgeChanges);
    if (fixture == 4) {
        const unsigned weakIndex = (NG_WAVELET_TIMES / 2) * NG_WAVELET_SCALES;
        printf(" weak-ref=%.7g dBFS weak-test=%.7g dBFS", 10 * log10(reference[weakIndex]),
               (double)lab->display[weakIndex]);
    }
    putchar('\n');
    return variant != NG_LAB_FUSED || allMax == 0;
}

/** @brief Time one complete stride-through-fixtures run, excluding filter-bank setup. */
static double MeasureCandidate(TNgScalogramLab *lab, unsigned count, TNgLabVariant variant,
                               TNgSearchFft *plan)
{
    const unsigned repeats = 1800;
    const double started = NgThreadCpuSeconds();
    for (unsigned iteration = 0; iteration < repeats; ++iteration) {
        Frame(lab, iteration % count, NULL, 1, variant, plan);
        sink = lab->display[iteration % NG_LAB_CELLS];
    }
    return 1e6 * (NgThreadCpuSeconds() - started) / repeats;
}

/** @brief Compare existing FFT arithmetic independently of the experimental SIMD logarithm. */
static int Candidates(TNgScalogramLab *lab, unsigned count, const char *const *labels)
{
    int valid = FusedParity(lab, count);
    TNgSearchFft *plans[NG_LAB_VARIANTS] = {lab->plan, lab->plan, NULL, NULL};
    for (unsigned index = NG_LAB_PRECISE; index <= NG_LAB_SCALED; ++index) {
        if (NgSearchFftCreateForMode(NG_WAVELET_PAIRS, variantModes[index], &plans[index], NULL) !=
            NG_OK) {
            fprintf(stderr, "Cannot create lab plan for %s\n", variantNames[index]);
            valid = 0;
        }
    }
    if (plans[NG_LAB_PRECISE] && plans[NG_LAB_SCALED]) {
        for (unsigned index = NG_LAB_FUSED; index < NG_LAB_VARIANTS; ++index) {
            const TNgLabVariant variant = (TNgLabVariant)index;
            Prepare(lab, plans[index], variantModes[index]);
            for (unsigned fixture = 0; fixture < count; ++fixture) {
                Frame(lab, fixture, NULL, 1, variant, plans[index]);
                valid &= CandidateError(lab, variant, fixture, labels[fixture]);
            }
        }
        double timing[NG_LAB_VARIANTS][NG_LAB_TRIALS];
        for (unsigned trial = 0; trial < NG_LAB_TRIALS; ++trial) {
            for (unsigned step = 0; step < NG_LAB_VARIANTS; ++step) {
                const TNgLabVariant variant = (TNgLabVariant)((step + trial) % NG_LAB_VARIANTS);
                Prepare(lab, plans[variant], variantModes[variant]);
                timing[variant][trial] = MeasureCandidate(lab, count, variant, plans[variant]);
            }
        }
        for (unsigned index = 0; index < NG_LAB_VARIANTS; ++index) {
            qsort(timing[index], NG_LAB_TRIALS, sizeof(timing[index][0]), Compare);
            printf("FFT mode %s frame CPU=%.3f us [%.3f,%.3f]\n", variantNames[index],
                   timing[index][4], timing[index][0], timing[index][8]);
        }
    }
    NgSearchFftDestroy(plans[NG_LAB_PRECISE]);
    NgSearchFftDestroy(plans[NG_LAB_SCALED]);
    return valid;
}

/** @brief Measure in-place bit reversal and the first radix-4 stage at 1024 points.
 * This standalone timing is a diagnostic baseline, not a split of the production FFT timer.
 */
static void FftBaseline(TNgScalogramLab *lab)
{
    unsigned reverse[NG_WAVELET_PAIRS];
    for (unsigned index = 0; index < NG_WAVELET_PAIRS; ++index) {
        unsigned value = index;
        reverse[index] = 0;
        for (unsigned bits = 1; bits < NG_WAVELET_PAIRS; bits <<= 1) {
            reverse[index] = (reverse[index] << 1) | (value & 1);
            value >>= 1;
        }
    }
    const unsigned repeats = 120000;
    double timings[6][NG_LAB_TRIALS];
    for (unsigned trial = 0; trial < NG_LAB_TRIALS; ++trial) {
        for (unsigned mode = 0; mode < 6; ++mode) {
            const double start = NgMonotonicSeconds();
            for (unsigned iteration = 0; iteration < repeats; ++iteration) {
                if (mode >= 4) {
                    if (mode == 4) {
                        FusedStart(lab->inputs[iteration % 4], lab->work, lab->reverse, 1);
                    } else {
                        FusedTransform(lab, lab->inputs[iteration % 4], lab->work, 1);
                    }
                    sink = lab->work[iteration % NG_WAVELET_PAIRS].i;
                    continue;
                }
                memcpy(lab->work, lab->inputs[iteration % 4], sizeof(lab->work));
                if (mode == 3) {
                    NgSearchFftExecute(lab->plan, lab->work, 1);
                } else if (mode > 0) {
                    for (unsigned index = 0; index < NG_WAVELET_PAIRS; ++index) {
                        if (index < reverse[index]) {
                            const TNgComplex saved = lab->work[index];
                            lab->work[index] = lab->work[reverse[index]];
                            lab->work[reverse[index]] = saved;
                        }
                    }
                    if (mode == 2) {
                        for (unsigned index = 0; index < NG_WAVELET_PAIRS; index += 4) {
                            TNgComplex *x = lab->work + index;
                            const TNgComplex sumA = {x[0].i + x[1].i, x[0].q + x[1].q};
                            const TNgComplex sumB = {x[2].i + x[3].i, x[2].q + x[3].q};
                            const TNgComplex diffA = {x[0].i - x[1].i, x[0].q - x[1].q};
                            const TNgComplex diffB = {x[2].i - x[3].i, x[2].q - x[3].q};
                            x[0] = (TNgComplex){sumA.i + sumB.i, sumA.q + sumB.q};
                            x[2] = (TNgComplex){sumA.i - sumB.i, sumA.q - sumB.q};
                            x[1] = (TNgComplex){diffA.i - diffB.q, diffA.q + diffB.i};
                            x[3] = (TNgComplex){diffA.i + diffB.q, diffA.q - diffB.i};
                        }
                    }
                }
                sink = lab->work[iteration % NG_WAVELET_PAIRS].i;
            }
            timings[mode][trial] = 1e6 * (NgMonotonicSeconds() - start) / repeats;
        }
    }
    for (unsigned mode = 0; mode < 6; ++mode) {
        qsort(timings[mode], NG_LAB_TRIALS, sizeof(timings[mode][0]), Compare);
    }
    printf(
        "FFT 1024 copy=%.3f us copy+permute=%.3f us copy+permute+radix4=%.3f us copy+IFFT=%.3f us\n",
        timings[0][4], timings[1][4], timings[2][4], timings[3][4]);
    printf("FFT 1024 fused-start=%.3f us fused-IFFT=%.3f us\n", timings[4][4], timings[5][4]);
}

/** @brief Run the characterization outside the service and return failure on tolerance violation. */
int main(int argc, char **argv)
{
    static TNgScalogramLab lab;
    if (argc > 2 || DBL_MANT_DIG != 53 ||
        NgSearchFftCreate(NG_WAVELET_PAIRS, &lab.plan, NULL) != NG_OK) {
        return EXIT_FAILURE;
    }
    unsigned count = 5;
    Fixtures(&lab);
    if (argc == 2) {
        if (!Replay(&lab, argv[1])) {
            fprintf(stderr, "Cannot read one CI8 replay frame\n");
            NgSearchFftDestroy(lab.plan);
            return EXIT_FAILURE;
        }
        ++count;
    }
    printf("backend=%s fixtures=%u trials=%d\n",
           NG_SSE2 ? "SSE2 binary64 polynomial" : "scalar only", count, NG_LAB_TRIALS);
    Prepare(&lab, lab.plan, NG_SEARCH_FFT_FLOAT);
    const char *const labels[] = {"tone",        "burst", "noise", "chirp", "strong-and-weak-tone",
                                  "recorded-CI8"};
    int valid = 1;
    for (unsigned fixture = 0; fixture < count; ++fixture) {
        Frame(&lab, fixture, lab.powers[fixture], 0, NG_LAB_FLOAT, lab.plan);
        valid &= Error(labels[fixture], lab.powers[fixture], NG_LAB_CELLS);
    }
    double sweep[NG_LAB_CELLS];
    for (unsigned index = 0; index < NG_LAB_CELLS; ++index) {
        sweep[index] = pow(10.0, -10.0 + 11.0 * index / (NG_LAB_CELLS - 1));
    }
    sweep[1] = nextafter(1e-10, 1);
    sweep[2] = 1;
    valid &= Error("floor-to-plus-10-dB", sweep, NG_LAB_CELLS);
    Timings(&lab, count, 0);
    Timings(&lab, count, 1);
    FftBaseline(&lab);
    valid &= Candidates(&lab, count, labels);
    NgSearchFftDestroy(lab.plan);
    return valid ? EXIT_SUCCESS : EXIT_FAILURE;
}
