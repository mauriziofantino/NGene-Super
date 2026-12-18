/** @file fft_kernel_budget.c @brief Offline FFT comparison with prepacked input. */
#include "ngene/dsp/fft.h"
#include "ngene/dsp/search.h"
#include "common/platform/platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NG_KERNEL_MAX 16384
#define NG_KERNEL_TRIALS 5

typedef enum {
    NG_KERNEL_FLOAT,
    NG_KERNEL_Q14_NATIVE,
    NG_KERNEL_Q14_ROUNDED,
    NG_KERNEL_INT32,
    NG_KERNEL_Q14_WRAPPED,
    NG_KERNEL_INT32_WRAPPED,
    NG_KERNEL_COUNT
} TNgKernelMode;

static TNgComplex floatingInput[NG_KERNEL_MAX], floatingOutput[NG_KERNEL_MAX];
static int16_t shortInput[2 * NG_KERNEL_MAX], shortOutput[2 * NG_KERNEL_MAX];
static int32_t wideInput[2 * NG_KERNEL_MAX], wideOutput[2 * NG_KERNEL_MAX];
static volatile float sink;

/** @brief Use identical prepacked inputs for the raw and wrapped arithmetic paths. */
static void Input(size_t points)
{
    uint32_t random = 53;
    for (size_t index = 0; index < 2 * points; ++index) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        wideInput[index] = (int32_t)(random >> 18) - 8192;
        shortInput[index] = (int16_t)wideInput[index];
    }
    for (size_t index = 0; index < points; ++index) {
        floatingInput[index] =
            (TNgComplex){(float)wideInput[2 * index], (float)wideInput[2 * index + 1]};
    }
}

/** @brief Run one forward FFT, keeping in-place float copies inside the timed boundary. */
static int Run(TNgKernelMode mode, size_t points, TNgFftPlan *shortPlan, TNgSearchFft *search)
{
    if (mode == NG_KERNEL_Q14_NATIVE || mode == NG_KERNEL_Q14_ROUNDED) {
        const int result =
            mode == NG_KERNEL_Q14_NATIVE
                ? NgFftExecute(shortPlan, points, shortInput, shortOutput, NULL)
                : NgFftExecuteRounded(shortPlan, points, shortInput, shortOutput, NULL);
        sink = shortOutput[10];
        return result == NG_OK;
    }
    if (mode == NG_KERNEL_INT32) {
        const int result = NgSearchFftExecuteInt32(search, wideInput, wideOutput, 0, NULL);
        sink = (float)wideOutput[10];
        return result == NG_OK;
    }
    memcpy(floatingOutput, floatingInput, points * sizeof(floatingOutput[0]));
    const TNgSearchFftMode arithmetic = mode == NG_KERNEL_FLOAT ? NG_SEARCH_FFT_FLOAT
                                        : mode == NG_KERNEL_INT32_WRAPPED
                                            ? NG_SEARCH_FFT_INTEGER_PRECISE
                                            : NG_SEARCH_FFT_INTEGER_SCALED;
    NgSearchFftExecuteMode(search, floatingOutput, 0, arithmetic);
    sink = floatingOutput[10].i;
    return 1;
}

/** @brief Compare timing samples for median selection. */
static int CompareTimes(const void *left, const void *right)
{
    const double first = *(const double *)left, second = *(const double *)right;
    return (first > second) - (first < second);
}

/** @brief Time rotating variants over five batches and print their medians. */
static int Budget(size_t points)
{
    TNgSearchFft *search = NULL;
    TNgFftPlan *shortPlan = NULL;
    int valid = NgSearchFftCreate(points, &search, NULL) == NG_OK &&
                NgFftCreate(points, &shortPlan, NULL) == NG_OK;
    Input(points);
    const unsigned repeats = points >= 16384 ? 1400 : points >= 2048 ? 14000 : 28000;
    double wall[NG_KERNEL_COUNT][NG_KERNEL_TRIALS] = {{0}};
    double cpu[NG_KERNEL_COUNT][NG_KERNEL_TRIALS] = {{0}};
    for (unsigned trial = 0; trial < NG_KERNEL_TRIALS && valid; ++trial) {
        for (unsigned step = 0; step < NG_KERNEL_COUNT && valid; ++step) {
            const TNgKernelMode mode = (TNgKernelMode)((step + trial) % NG_KERNEL_COUNT);
            const double wallStart = NgMonotonicSeconds();
            const double cpuStart = NgThreadCpuSeconds();
            for (unsigned repeat = 0; repeat < repeats; ++repeat) {
                if (!Run(mode, points, shortPlan, search)) {
                    valid = 0;
                    break;
                }
            }
            cpu[mode][trial] = 1e6 * (NgThreadCpuSeconds() - cpuStart) / repeats;
            wall[mode][trial] = 1e6 * (NgMonotonicSeconds() - wallStart) / repeats;
        }
    }
    if (valid) {
        static const char *const names[] = {"float-copy", "q14-native",  "q14-rounded",
                                            "int32-raw",  "q14-wrapper", "int32-wrapper"};
        for (unsigned mode = 0; mode < NG_KERNEL_COUNT; ++mode) {
            qsort(wall[mode], NG_KERNEL_TRIALS, sizeof(wall[mode][0]), CompareTimes);
            qsort(cpu[mode], NG_KERNEL_TRIALS, sizeof(cpu[mode][0]), CompareTimes);
            printf("%zu,%s,%.3f,%.3f,%.3f,%.3f\n", points, names[mode], wall[mode][2], cpu[mode][2],
                   wall[mode][0], wall[mode][4]);
        }
    }
    NgFftDestroy(shortPlan);
    NgSearchFftDestroy(search);
    return valid;
}

/** @brief Run the same prepacked experiment for both diagnostic FFT sizes and 2048. */
int main(void)
{
    printf("backend,%s\n", NgFftBackend());
    puts("points,mode,wall_median_us,cpu_median_us,wall_min_us,wall_max_us");
    return Budget(1024) && Budget(2048) && Budget(16384) ? EXIT_SUCCESS : EXIT_FAILURE;
}
