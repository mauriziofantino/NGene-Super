/** @file fft.c @brief Plan/permutation/stage scheduling for the NGene Q14 FFT. */
#include "ngene/dsp/fft.h"
#include "common/dsp/fft/round.h"
#include "common/dsp/sample_backend.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
#include "common/dsp/x86/avx2_available.h"
void NgFftQ14StageAvx2(int16_t *data, const int16_t *twiddles, size_t n, size_t width);
void NgFftQ14RoundedStageAvx2(int16_t *data, const int16_t *twiddles, size_t size, size_t width);
#endif

/** @brief Immutable integer FFT permutation and Q14 twiddle tables shared by disjoint executions.
 */
struct TNgFftPlan {
    /** Largest supported complex transform length allocated in this plan. */
    size_t maximum;
    /** Log2 of maximum; used to truncate the bit-reversal permutation. */
    unsigned bits;
    /** Owned immutable bit-reversal indices. */
    uint32_t *reverse;
    /** Owned immutable interleaved Q14 sine/cosine butterfly coefficients. */
    int16_t *twiddles;
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
    int avx2;
#endif
#ifdef NGENE_FFT_RUNTIME_SSE2
    /** ISA decision made once at creation; never execute SSE2 on unsupported CPUs. */
    int simd;
#endif
};

#if defined(NGENE_FFT_ASSEMBLY) || defined(NGENE_FFT_SIMD)
#include "common/dsp/fft/butterfly.h"
#define NG_FFT_HAVE_KERNEL 1
#endif

/**
 * @brief Check the supported integer FFT size.
 *
 * @details
 * Accepts powers of two from 8 through 65536. Does not allocate or mutate plans.
 *
 * @param n Candidate complex transform size.
 *
 * @return Nonzero if supported, zero otherwise.
 */
static int PowerTwo(size_t n)
{
    return n >= NG_FFT_MIN_SIZE && n <= NG_FFT_MAX_SIZE && (n & (n - 1)) == 0;
}

/**
 * @brief Compute defined signed floor division by a power of two.
 *
 * @details
 * Used by Q14 products and stage scaling to match SIMD rounding; arithmetic intermediates
 * remain in the FFT headroom contract.
 *
 * @param x Signed intermediate.
 * @param shift Small positive shift (1 or 14 in the butterflies).
 *
 * @return floor(x / 2^shift).
 */
static int32_t FloorShift(int32_t x, unsigned shift)
{
    return x >= 0 ? x / (int32_t)(1u << shift) : -1 - ((-1 - x) / (int32_t)(1u << shift));
}

/**
 * @brief Saturate a butterfly intermediate to signed int16.
 *
 * @details
 * Never wrap on narrowing; this defines the numerical contract for the SIMD kernels.
 *
 * @param x Signed32 butterfly intermediate.
 *
 * @return Value clamped to [-32768,32767].
 */
static int16_t Narrow(int32_t x)
{
    return (int16_t)(x < -32768 ? -32768 : x > 32767 ? 32767 : x);
}

/**
 * @brief Compute a group of scalar Q14 butterflies.
 *
 * @details
 * Reads four twiddle coefficients per complex pair, floors products, divides sum/difference by
 * two and saturates to int16. This is the bit-exact oracle for the SIMD kernels.
 *
 * @param u Read/write first butterfly half, 2*count int16 elements.
 * @param v Read/write second disjoint half.
 * @param tw Read-only Q14 table, 4*count coefficients.
 * @param count Number of complex butterflies.
 */
static void ReferenceButterflies(int16_t *u, int16_t *v, const int16_t *tw, size_t count)
{
    size_t j;
    for (j = 0; j < count; ++j) {
        int32_t r = FloorShift((int32_t)v[0] * tw[0] + (int32_t)v[1] * tw[1], 14);
        int32_t i = FloorShift((int32_t)v[0] * tw[2] + (int32_t)v[1] * tw[3], 14);
        int32_t a = u[0];
        int32_t b = u[1];
        u[0] = Narrow(FloorShift(a + r, 1));
        u[1] = Narrow(FloorShift(b + i, 1));
        v[0] = Narrow(FloorShift(a - r, 1));
        v[1] = Narrow(FloorShift(b - i, 1));
        u += 2;
        v += 2;
        tw += 4;
    }
}

#if NG_SSE2
/** @brief Round four signed Q15 values to nearest with even ties.
 * The floor quotient contributes one extra unit of bias only when it is odd.
 * All Q14 butterfly numerators, including this bias, fit in signed 32 bits.
 */
static inline __m128i RoundQ15Sse2(__m128i products)
{
    const __m128i parity = _mm_and_si128(_mm_srai_epi32(products, 15), _mm_set1_epi32(1));
    return _mm_srai_epi32(_mm_add_epi32(products, _mm_add_epi32(_mm_set1_epi32(16383), parity)),
                          15);
}

/** @brief Apply four complex rounded butterflies and saturate each stage result to int16. */
static inline void RoundedVector(__m128i upper, __m128i lower, __m128i twiddleLo, __m128i twiddleHi,
                                 __m128i *sum, __m128i *difference)
{
    const __m128i sign = _mm_srai_epi16(upper, 15);
    const __m128i upperLo = _mm_slli_epi32(_mm_unpacklo_epi16(upper, sign), 14);
    const __m128i upperHi = _mm_slli_epi32(_mm_unpackhi_epi16(upper, sign), 14);
    const __m128i productLo = _mm_madd_epi16(_mm_unpacklo_epi32(lower, lower), twiddleLo);
    const __m128i productHi = _mm_madd_epi16(_mm_unpackhi_epi32(lower, lower), twiddleHi);
    *sum = _mm_packs_epi32(RoundQ15Sse2(_mm_add_epi32(upperLo, productLo)),
                           RoundQ15Sse2(_mm_add_epi32(upperHi, productHi)));
    *difference = _mm_packs_epi32(RoundQ15Sse2(_mm_sub_epi32(upperLo, productLo)),
                                  RoundQ15Sse2(_mm_sub_epi32(upperHi, productHi)));
}

/** @brief Complete the first two rounded stages of two adjacent radix-4 groups in registers.
 * The stage widths are two and four. Their only twiddles are 1 and -j. Stage two consumes
 * the saturated nearest-even outputs of stage one, as in the unfused transform.
 */
static void RoundedFirstStages(int16_t *data, size_t size)
{
    const __m128i unity = _mm_setr_epi16(16384, 0, 0, 16384, 16384, 0, 0, 16384);
    const __m128i quarter = _mm_setr_epi16(16384, 0, 0, 16384, 0, 16384, -16384, 0);
    for (size_t base = 0; base < size; base += 8) {
        int16_t *block = data + 2 * base;
        const __m128i first = _mm_loadu_si128((const __m128i *)(const void *)block);
        const __m128i second = _mm_loadu_si128((const __m128i *)(const void *)(block + 8));
        const __m128i even = _mm_unpacklo_epi64(_mm_shuffle_epi32(first, _MM_SHUFFLE(2, 0, 2, 0)),
                                                _mm_shuffle_epi32(second, _MM_SHUFFLE(2, 0, 2, 0)));
        const __m128i odd = _mm_unpacklo_epi64(_mm_shuffle_epi32(first, _MM_SHUFFLE(3, 1, 3, 1)),
                                               _mm_shuffle_epi32(second, _MM_SHUFFLE(3, 1, 3, 1)));
        __m128i sum, difference;
        RoundedVector(even, odd, unity, unity, &sum, &difference);
        const __m128i firstGroup = _mm_unpacklo_epi32(sum, difference);
        const __m128i secondGroup = _mm_unpackhi_epi32(sum, difference);
        RoundedVector(_mm_unpacklo_epi64(firstGroup, secondGroup),
                      _mm_unpackhi_epi64(firstGroup, secondGroup), quarter, quarter, &sum,
                      &difference);
        _mm_storeu_si128((__m128i *)(void *)block, _mm_unpacklo_epi64(sum, difference));
        _mm_storeu_si128((__m128i *)(void *)(block + 8), _mm_unpackhi_epi64(sum, difference));
    }
}
#endif

/** @brief Combine the Q14 product and the stage /2 before one convergent rounding. */
static void RoundedButterflies(int16_t *upper, int16_t *lower, const int16_t *twiddles,
                               size_t count)
{
    size_t pair = 0;
#if NG_SSE2
    for (; pair + 4 <= count; pair += 4) {
        __m128i sum, difference;
        RoundedVector(_mm_loadu_si128((const __m128i *)(const void *)upper),
                      _mm_loadu_si128((const __m128i *)(const void *)lower),
                      _mm_loadu_si128((const __m128i *)(const void *)twiddles),
                      _mm_loadu_si128((const __m128i *)(const void *)(twiddles + 8)), &sum,
                      &difference);
        _mm_storeu_si128((__m128i *)(void *)upper, sum);
        _mm_storeu_si128((__m128i *)(void *)lower, difference);
        upper += 8;
        lower += 8;
        twiddles += 16;
    }
#endif
    for (; pair < count; ++pair) {
        const int32_t real = (int32_t)lower[0] * twiddles[0] + (int32_t)lower[1] * twiddles[1];
        const int32_t imag = (int32_t)lower[0] * twiddles[2] + (int32_t)lower[1] * twiddles[3];
        const int32_t scaledI = (int32_t)upper[0] * 16384;
        const int32_t scaledQ = (int32_t)upper[1] * 16384;
        upper[0] = Narrow(NgRoundPowerOfTwo(scaledI + real, 15));
        upper[1] = Narrow(NgRoundPowerOfTwo(scaledQ + imag, 15));
        lower[0] = Narrow(NgRoundPowerOfTwo(scaledI - real, 15));
        lower[1] = Narrow(NgRoundPowerOfTwo(scaledQ - imag, 15));
        upper += 2;
        lower += 2;
        twiddles += 4;
    }
}

/** @brief Apply one rounded stage to independent power-of-two groups. */
static void RoundedStage(const TNgFftPlan *plan, int16_t *data, size_t size, size_t width,
                         const int16_t *twiddles)
{
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
    if (width >= 16 && plan->avx2) {
        NgFftQ14RoundedStageAvx2(data, twiddles, size, width);
        return;
    }
#else
    (void)plan;
#endif
    for (size_t base = 0; base < size; base += width) {
        RoundedButterflies(data + 2 * base, data + 2 * base + width, twiddles, width / 2);
    }
}

typedef enum { NG_FFT_NATIVE, NG_FFT_REFERENCE, NG_FFT_ROUNDED } TNgFftExecution;

/**
 * @brief Create immutable bit-reversal and Q14 twiddle tables.
 *
 * @details
 * Table generation may use floating point before reception. Execution uses integer butterfly
 * operations only. Concurrent calls may share the plan with disjoint workspaces; destroy only
 * after all calls finish.
 *
 * Parameter maximumSize: Largest supported transform, a power of two in 8..65536.
 * Parameter out: Receives caller-owned plan, or NULL on creation failure.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for dimensions or allocation failure.
 */
int NgFftCreate(size_t maximumSize, TNgFftPlan **out, TNgError *error)
{
    TNgFftPlan *p;
    size_t i;
    size_t m;
    size_t offset = 0;
    if (out == NULL || PowerTwo(maximumSize) == 0) {
        return NgFail(error, "FFT size must be a power of two from 8 to 65536");
    }
    *out = NULL;
    p = calloc(1, sizeof(*p));
    if (p == NULL) {
        return NgFail(error, "Cannot allocate FFT plan");
    }
    p->maximum = maximumSize;
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
    p->avx2 = NgDspAvx2Available();
#endif
#ifdef NGENE_FFT_RUNTIME_SSE2
    p->simd = NgFftSimdAvailable();
#endif
    for (i = maximumSize; i > 1; i >>= 1) {
        ++p->bits;
    }
    p->reverse = malloc(maximumSize * sizeof(*p->reverse));
    p->twiddles = malloc((maximumSize - 1) * 4 * sizeof(int16_t));
    if (p->reverse == NULL || p->twiddles == NULL) {
        NgFftDestroy(p);
        return NgFail(error, "Cannot allocate FFT tables");
    }
    for (i = 0; i < maximumSize; ++i) {
        unsigned b;
        size_t x = i;
        size_t r = 0;
        for (b = 0; b < p->bits; ++b) {
            r = (r << 1) | (x & 1);
            x >>= 1;
        }
        p->reverse[i] = (uint32_t)r;
    }
    /* Table generation may use FP, exactly as the historical NGene plan did.
     * Every sample-path butterfly and coefficient thereafter is integer. */
    for (m = 2; m <= maximumSize; m *= 2) {
        for (i = 0; i < m / 2; ++i) {
            double phase = 6.2831853071795864769 * (double)i / (double)m;
            int16_t c = (int16_t)lround(16384 * cos(phase));
            int16_t s = (int16_t)lround(-16384 * sin(phase));
            int16_t *t = p->twiddles + offset;
            t[0] = c;
            t[1] = (int16_t)-s;
            t[2] = s;
            t[3] = c;
            offset += 4;
        }
    }
    *out = p;
    return NG_OK;
}

/**
 * @brief Free the immutable integer FFT plan.
 *
 * @details
 * All execution calls using this plan must have returned. A NULL plan is accepted.
 *
 * Parameter plan: Plan to destroy; invalid after return.
 */
void NgFftDestroy(TNgFftPlan *plan)
{
    if (plan != NULL) {
        free(plan->reverse);
        free(plan->twiddles);
        free(plan);
    }
}

/**
 * @brief Validate buffers and execute all integer FFT stages.
 *
 * @details
 * Checks Q14 headroom and disjoint storage, performs bit reversal, then uses immutable plan
 * twiddles with either SIMD or scalar butterflies. Output is natural order and scaled 1/N.
 *
 * @param p Immutable FFT plan.
 * @param n Complex transform size.
 * @param a Read-only interleaved int16 input.
 * @param b Disjoint read/write interleaved output workspace.
 * @param mode Native backend, bit-exact reference or convergent diagnostic scaling.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR for plan/dimension/overlap/range errors.
 */
static int Execute(const TNgFftPlan *p, size_t n, const int16_t *a, int16_t *b, TNgFftExecution mode,
                   TNgError *error)
{
    size_t i;
    size_t m;
    size_t base;
    size_t offset = 0;
    if (p == NULL || a == NULL || b == NULL || a == b || PowerTwo(n) == 0 || n > p->maximum) {
        return NgFail(error, "Invalid FFT plan, size or disjoint arrays");
    }
#ifdef NGENE_FFT_RUNTIME_SSE2
    if (p->simd == 0 && mode == NG_FFT_NATIVE) {
        mode = NG_FFT_REFERENCE;
    }
#endif
    {
        uintptr_t source = (uintptr_t)a;
        uintptr_t destination = (uintptr_t)b;
        uintptr_t separation = source > destination ? source - destination : destination - source;
        if (separation < 2 * n * sizeof(int16_t)) {
            return NgFail(error, "FFT input/output arrays overlap");
        }
    }
#ifdef NG_FFT_HAVE_KERNEL
    if (mode == NG_FFT_NATIVE) {
        if (NgFftInputInRange(a, n) == 0) {
            return NgFail(error, "FFT input exceeds signed Q14 headroom");
        }
    } else
#endif
    {
        for (i = 0; i < 2 * n; ++i) {
            if (a[i] < -16384 || a[i] > 16384) {
                return NgFail(error, "FFT input exceeds signed Q14 headroom");
            }
        }
    }
#ifdef NG_FFT_HAVE_KERNEL
    if (mode == NG_FFT_NATIVE) {
        const size_t quarter = n / 4;
        const size_t stride = p->maximum / n;
        const size_t block = n < 512 ? n : 512;
        size_t chunk;
        /* Bit reversal is an involution. Gather four reversed inputs and write a
         * contiguous output quartet, sharing one reverse-table entry. */
        for (i = 0; i < n; i += 4) {
            size_t r = p->reverse[i * stride];
            memcpy(b + 2 * i, a + 2 * r, 2 * sizeof(*a));
            memcpy(b + 2 * (i + 1), a + 2 * (r + 2 * quarter), 2 * sizeof(*a));
            memcpy(b + 2 * (i + 2), a + 2 * (r + quarter), 2 * sizeof(*a));
            memcpy(b + 2 * (i + 3), a + 2 * (r + 3 * quarter), 2 * sizeof(*a));
        }
        /* Butterfly groups below block are independent. Complete each small
         * subtree while its workspace is hot, retaining every Q14 /2 rounding. */
        for (chunk = 0; chunk < n; chunk += block) {
            NgFftFirstStages(b + 2 * chunk, block);
            offset = 28;
            for (m = 16; m <= block; m *= 2) {
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
                if (p->avx2) {
                    NgFftQ14StageAvx2(b + 2 * chunk, p->twiddles + offset, block, m);
                    offset += 2 * m;
                    continue;
                }
#endif
                for (base = chunk; base < chunk + block; base += m) {
                    NgFftButterflies(b + 2 * base, b + 2 * base + m, p->twiddles + offset, m / 2);
                }
                offset += 2 * m;
            }
        }
        m = 2 * block;
        offset = 4 * block - 4;
    } else
#endif
    {
        for (i = 0; i < n; ++i) {
            size_t r = p->reverse[i * (p->maximum / n)];
            /* The oracle retains the independent scatter permutation and stage schedule. */
            memcpy(b + 2 * r, a + 2 * i, 2 * sizeof(*a));
        }
        m = 2;
    }
#if NG_SSE2
    if (mode == NG_FFT_ROUNDED) {
        const size_t block = n < 512 ? n : 512;
        for (size_t chunk = 0; chunk < n; chunk += block) {
            RoundedFirstStages(b + 2 * chunk, block);
            offset = 12;
            for (m = 8; m <= block; m *= 2) {
                RoundedStage(p, b + 2 * chunk, block, m, p->twiddles + offset);
                offset += 2 * m;
            }
        }
        m = 2 * block;
        offset = 4 * block - 4;
    }
#endif
    for (; m <= n; m *= 2) {
        if (mode == NG_FFT_ROUNDED) {
            RoundedStage(p, b, n, m, p->twiddles + offset);
            offset += 2 * m;
            continue;
        }
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
        if (mode == NG_FFT_NATIVE && m >= 16 && p->avx2) {
            NgFftQ14StageAvx2(b, p->twiddles + offset, n, m);
            offset += 2 * m;
            continue;
        }
#endif
        for (base = 0; base < n; base += m) {
#ifdef NG_FFT_HAVE_KERNEL
            if (mode == NG_FFT_NATIVE) {
                NgFftButterflies(b + 2 * base, b + 2 * base + m, p->twiddles + offset, m / 2);
            } else
#endif
                ReferenceButterflies(b + 2 * base, b + 2 * base + m, p->twiddles + offset, m / 2);
        }
        offset += 2 * m;
    }
    return NG_OK;
}

/**
 * @brief Execute the forward complex integer FFT.
 *
 * @details
 * Forward exp(-j*2*pi*k*size/N), natural-order output scaled by 1/N. Components must be in
 * [-16384,16384]; Q14 twiddles and arithmetic-floor scaling are used. Arrays must be disjoint,
 * have 2*N int16 elements and natural int16 alignment. Execution allocates no memory. Uses the
 * selected architecture SIMD backend, or explicitly configured reference.
 *
 * Parameter plan: Immutable plan created by NgFftCreate.
 * Parameter size: Transform size, power of two in 8..plan maximum.
 * Parameter input: Borrowed interleaved I,Q input; not modified.
 * Parameter output: Caller-owned interleaved output/workspace, disjoint from input.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for invalid plan, size, overlap or input range.
 */
int NgFftExecute(const TNgFftPlan *plan, size_t size, const int16_t *input, int16_t *output,
                 TNgError *error)
{
    return Execute(plan, size, input, output, NG_FFT_NATIVE, error);
}

int NgFftExecuteRounded(const TNgFftPlan *plan, size_t size, const int16_t *input,
                        int16_t *output, TNgError *error)
{
    return Execute(plan, size, input, output, NG_FFT_ROUNDED, error);
}

/**
 * @brief Execute the bit-exact scalar reference FFT.
 *
 * @details
 * Forward exp(-j*2*pi*k*size/N), natural-order output scaled by 1/N. Components must be in
 * [-16384,16384]; Q14 twiddles and arithmetic-floor scaling are used. Arrays must be disjoint,
 * have 2*N int16 elements and natural int16 alignment. Execution allocates no memory. Uses
 * scalar butterflies for validation against the architecture backend.
 *
 * Parameter plan: Immutable plan created by NgFftCreate.
 * Parameter size: Transform size, power of two in 8..plan maximum.
 * Parameter input: Borrowed interleaved I,Q input; not modified.
 * Parameter output: Caller-owned interleaved output/workspace, disjoint from input.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for invalid plan, size, overlap or input range.
 */
int NgFftReference(const TNgFftPlan *plan, size_t size, const int16_t *input, int16_t *output,
                   TNgError *error)
{
    return Execute(plan, size, input, output, NG_FFT_REFERENCE, error);
}

/**
 * @brief Report the available Q14 FFT backend.
 *
 * @details
 * The returned string has static storage; do not free it. On 32-bit x86, SSE2 capability
 * is checked and older CPUs report the scalar fallback. Experimental x86-64 builds
 * also check runtime AVX2 support. Plans cache these decisions.
 *
 * Result: Static name of the available AVX2/SSE2, SSE2, NEON or C-reference backend.
 */
const char *NgFftBackend(void)
{
#ifdef NGENE_EXPERIMENTAL_Q14_AVX2
    if (NgDspAvx2Available()) {
        return "AVX2/SSE2";
    }
#endif
#ifdef NGENE_FFT_RUNTIME_SSE2
    if (NgFftSimdAvailable() == 0) {
        return "C-reference";
    }
#endif
    return NGENE_FFT_BACKEND;
}
