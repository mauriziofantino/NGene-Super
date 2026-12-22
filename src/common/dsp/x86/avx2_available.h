#ifndef NGENE_DSP_X86_AVX2_AVAILABLE_H
#define NGENE_DSP_X86_AVX2_AVAILABLE_H

#ifdef _MSC_VER
#include <intrin.h>
#endif

/** Check SSE2 on the running x86 CPU. The x86-64 ABI requires it. */
static inline int NgDspSse2Available(void)
{
#if defined(__x86_64__) || defined(_M_X64)
    return 1;
#elif defined(_MSC_VER)
    int registers[4];
    __cpuid(registers, 1);
    return (registers[3] & (1 << 26)) != 0;
#else
    return __builtin_cpu_supports("sse2") != 0;
#endif
}

/** Check AVX2 along with the OS support needed to preserve vector state. */
static inline int NgDspAvx2Available(void)
{
#ifdef _MSC_VER
    int info[4];
    __cpuid(info, 0);
    if (info[0] < 7) {
        return 0;
    }
    __cpuid(info, 1);
    if ((info[2] & (3 << 27)) != (3 << 27) || (_xgetbv(0) & 6) != 6) {
        return 0;
    }
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;
#else
    return __builtin_cpu_supports("avx2") != 0;
#endif
}
#endif
