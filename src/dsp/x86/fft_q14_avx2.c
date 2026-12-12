#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>

/* Each block has a power-of-two width of at least 16 complex samples. */
void NgFftQ14StageAvx2(int16_t *data, const int16_t *twiddles, size_t n, size_t width)
{
    for (size_t base = 0; base < n; base += width) {
        int16_t *u = data + 2 * base;
        int16_t *v = u + width;
        for (size_t j = 0; j < width / 2; j += 8) {
            const __m256i top = _mm256_loadu_si256((const __m256i *)(const void *)(u + 2 * j));
            const __m256i bot = _mm256_loadu_si256((const __m256i *)(const void *)(v + 2 * j));
            const __m256i w0 =
                _mm256_loadu_si256((const __m256i *)(const void *)(twiddles + 4 * j));
            const __m256i w1 =
                _mm256_loadu_si256((const __m256i *)(const void *)(twiddles + 4 * j + 16));
            const __m256i wrLow = _mm256_permute2x128_si256(w0, w1, 0x20);
            const __m256i wrHigh = _mm256_permute2x128_si256(w0, w1, 0x31);
            const __m256i prodLow =
                _mm256_srai_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi32(bot, bot), wrLow), 14);
            const __m256i prodHigh =
                _mm256_srai_epi32(_mm256_madd_epi16(_mm256_unpackhi_epi32(bot, bot), wrHigh), 14);
            const __m256i signs = _mm256_srai_epi16(top, 15);
            const __m256i low = _mm256_unpacklo_epi16(top, signs);
            const __m256i high = _mm256_unpackhi_epi16(top, signs);
            const __m256i sum =
                _mm256_packs_epi32(_mm256_srai_epi32(_mm256_add_epi32(low, prodLow), 1),
                                   _mm256_srai_epi32(_mm256_add_epi32(high, prodHigh), 1));
            const __m256i diff =
                _mm256_packs_epi32(_mm256_srai_epi32(_mm256_sub_epi32(low, prodLow), 1),
                                   _mm256_srai_epi32(_mm256_sub_epi32(high, prodHigh), 1));
            _mm256_storeu_si256((__m256i *)(void *)(u + 2 * j), sum);
            _mm256_storeu_si256((__m256i *)(void *)(v + 2 * j), diff);
        }
    }
}

/** @brief Round eight signed Q15 numerators to nearest with even ties. */
static inline __m256i RoundQ15Avx2(__m256i products)
{
    const __m256i parity = _mm256_and_si256(_mm256_srai_epi32(products, 15), _mm256_set1_epi32(1));
    return _mm256_srai_epi32(
        _mm256_add_epi32(products, _mm256_add_epi32(_mm256_set1_epi32(16383), parity)), 15);
}

/** @brief Execute the convergent stage with eight complex butterflies per iteration.
 * Width is at least 16. The product and the widened upper component are combined before
 * the shared Q15 rounding and saturation, matching the diagnostic scalar arithmetic.
 */
void NgFftQ14RoundedStageAvx2(int16_t *data, const int16_t *twiddles, size_t size, size_t width)
{
    for (size_t base = 0; base < size; base += width) {
        int16_t *upper = data + 2 * base;
        int16_t *lower = upper + width;
        for (size_t index = 0; index < width / 2; index += 8) {
            const __m256i top =
                _mm256_loadu_si256((const __m256i *)(const void *)(upper + 2 * index));
            const __m256i bottom =
                _mm256_loadu_si256((const __m256i *)(const void *)(lower + 2 * index));
            const __m256i twiddleFirst =
                _mm256_loadu_si256((const __m256i *)(const void *)(twiddles + 4 * index));
            const __m256i twiddleSecond =
                _mm256_loadu_si256((const __m256i *)(const void *)(twiddles + 4 * index + 16));
            const __m256i twiddleLow = _mm256_permute2x128_si256(twiddleFirst, twiddleSecond, 0x20);
            const __m256i twiddleHigh =
                _mm256_permute2x128_si256(twiddleFirst, twiddleSecond, 0x31);
            const __m256i productLow =
                _mm256_madd_epi16(_mm256_unpacklo_epi32(bottom, bottom), twiddleLow);
            const __m256i productHigh =
                _mm256_madd_epi16(_mm256_unpackhi_epi32(bottom, bottom), twiddleHigh);
            const __m256i signs = _mm256_srai_epi16(top, 15);
            const __m256i upperLow = _mm256_slli_epi32(_mm256_unpacklo_epi16(top, signs), 14);
            const __m256i upperHigh = _mm256_slli_epi32(_mm256_unpackhi_epi16(top, signs), 14);
            const __m256i sum =
                _mm256_packs_epi32(RoundQ15Avx2(_mm256_add_epi32(upperLow, productLow)),
                                   RoundQ15Avx2(_mm256_add_epi32(upperHigh, productHigh)));
            const __m256i difference =
                _mm256_packs_epi32(RoundQ15Avx2(_mm256_sub_epi32(upperLow, productLow)),
                                   RoundQ15Avx2(_mm256_sub_epi32(upperHigh, productHigh)));
            _mm256_storeu_si256((__m256i *)(void *)(upper + 2 * index), sum);
            _mm256_storeu_si256((__m256i *)(void *)(lower + 2 * index), difference);
        }
    }
}
