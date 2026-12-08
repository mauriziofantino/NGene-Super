/** @file round.h @brief Shared Q15 round-to-nearest-even for diagnostic fixed point. */
#ifndef NGENE_FFT_ROUND_H
#define NGENE_FFT_ROUND_H
#include <stdint.h>

/** @brief Round a signed Q15 product without imposing a negative or positive bias. */
static inline int32_t NgRoundPowerOfTwo(int32_t value, unsigned shift)
{
    const int32_t divisor = (int32_t)(1u << shift);
    const int32_t lower = value >= 0 ? value / divisor : -1 - ((-1 - value) / divisor);
    const uint32_t remainder = (uint32_t)value & ((uint32_t)divisor - 1u);
    const uint32_t half = (uint32_t)divisor / 2u;
    return lower + (remainder > half || (remainder == half && ((uint32_t)lower & 1u)));
}

#endif

