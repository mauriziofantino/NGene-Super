/** @file psd_rounding_ab.inc @brief Same-input Q14 PSD numerical contract comparison. */
#include <stdio.h>
#include <stdlib.h>

#ifdef NGENE_PSD_AB_PREVIOUS
/** @brief Round with a separately built copy of the previous FFT implementation. */
int NgPreviousFftExecuteRounded(const TNgFftPlan *plan, size_t points, const int16_t *input,
                                int16_t *output, TNgError *error);
#define NG_PSD_AB_MODES 5
#else
#define NG_PSD_AB_MODES 4
#endif
#define NG_PSD_AB_TRIALS 7
#define NG_PSD_AB_REPEATS 80

static int nativeKernel; /**< 0 rounded, 1 native SIMD, 2 native reference, 3 previous rounded. */
static int verifyInput;
static unsigned fftIndex;
static unsigned expectedCalls;
static int inputMismatch;
static int16_t expectedInput[NG_SPECTRUM_MAX_AVERAGES][2 * NG_FFT_MAX_SIZE];

/** @brief Dispatch only the FFT call and verify byte-identical short input outside timing. */
static int NgPsdAbKernel(const TNgFftPlan *plan, size_t points, const int16_t *input,
                         int16_t *output, TNgError *error)
{
    if (verifyInput) {
        if (fftIndex >= NG_SPECTRUM_MAX_AVERAGES) {
            inputMismatch = 1;
            return NG_ERROR;
        }
        const size_t bytes = 2 * points * sizeof(input[0]);
        if (nativeKernel) {
            if (fftIndex >= expectedCalls || memcmp(expectedInput[fftIndex], input, bytes) != 0) {
                inputMismatch = 1;
            }
        } else {
            memcpy(expectedInput[fftIndex], input, bytes);
        }
        ++fftIndex;
    }
#ifdef NGENE_PSD_AB_PREVIOUS
    if (nativeKernel == 3) {
        return NgPreviousFftExecuteRounded(plan, points, input, output, error);
    }
#endif
    if (nativeKernel == 2) {
        return NgFftReference(plan, points, input, output, error);
    }
    return nativeKernel ? NgFftExecute(plan, points, input, output, error)
                        : NgFftExecuteRounded(plan, points, input, output, error);
}

static TNgBurst burst;
static TNgAnalysisSnapshot output[NG_PSD_AB_MODES];
static TNgIq8 replay[NG_ANALYSIS_PAIRS];
static TNgIq8 noise[NG_ANALYSIS_PAIRS];
static TNgIq8 tones[NG_ANALYSIS_PAIRS];

/** @brief Generate equal-and-opposite CI8 noise and a two-tone fixture at native bin centers. */
static void Fixtures(void)
{
    uint32_t randomState = 127;
    const double tau = 6.28318530717958647692;
    for (size_t index = 0; index < NG_ANALYSIS_PAIRS; index += 2) {
        randomState = randomState * UINT32_C(1664525) + UINT32_C(1013904223);
        const int inPhase = (int)(randomState >> 24) % 7 - 3;
        const int quadrature = (int)((randomState >> 16) & 255) % 7 - 3;
        noise[index] = (TNgIq8){(int8_t)inPhase, (int8_t)quadrature};
        noise[index + 1] = (TNgIq8){(int8_t)-inPhase, (int8_t)-quadrature};
    }
    for (size_t index = 0; index < NG_ANALYSIS_PAIRS; ++index) {
        const double strong = tau * 384 * (double)index / 16384;
        const double weak = -tau * 813 * (double)index / 16384;
        tones[index].i = (int8_t)lround(47 * cos(strong) + 1.5 * cos(weak));
        tones[index].q = (int8_t)lround(47 * sin(strong) + 1.5 * sin(weak));
    }
}

/** @brief Compare timing samples for median selection. */
static int Compare(const void *left, const void *right)
{
    const double first = *(const double *)left, second = *(const double *)right;
    return (first > second) - (first < second);
}

/** @brief Measure the complete PSD calculation in rotating batches, excluding audit copies. */
static int TimePsd(TNgAnalysis *const instances[NG_PSD_AB_MODES], const TNgAnalysisConfig *settings)
{
    static const unsigned modes[] = {0, 1, 2,
#ifdef NGENE_PSD_AB_PREVIOUS
                                     4
#endif
    };
    const unsigned count = sizeof(modes) / sizeof(modes[0]);
    double wall[NG_PSD_AB_MODES][NG_PSD_AB_TRIALS];
    for (unsigned trial = 0; trial < NG_PSD_AB_TRIALS; ++trial) {
        for (unsigned step = 0; step < count; ++step) {
            const unsigned mode = modes[(trial + step) % count];
            burst.config = settings[mode];
            nativeKernel = mode >= 2 ? (int)mode - 1 : 0;
            const double start = NgMonotonicSeconds();
            for (unsigned iteration = 0; iteration < NG_PSD_AB_REPEATS; ++iteration) {
                if (!Calculate(instances[mode], &burst, &output[mode])) {
                    return 0;
                }
            }
            wall[mode][trial] = (NgMonotonicSeconds() - start) * 1e6 / NG_PSD_AB_REPEATS;
        }
    }
    for (unsigned index = 0; index < count; ++index) {
        const unsigned mode = modes[index];
        qsort(wall[mode], NG_PSD_AB_TRIALS, sizeof(wall[mode][0]), Compare);
    }
    printf("timing wall us median float=%.2f rounded=%.2f native=%.2f\n", wall[0][3], wall[1][3],
           wall[2][3]);
#ifdef NGENE_PSD_AB_PREVIOUS
    printf("timing wall us median previous-rounded=%.2f current-rounded=%.2f\n", wall[4][3],
           wall[1][3]);
#endif
    return 1;
}

/** @brief Compute the spectral discrepancy relative to float, including both DC groups. */
static void Comparison(size_t mode)
{
    const size_t count = output[0].spectrumBins;
    const size_t center = count / 2;
    double sum = 0, maximum = 0;
    for (size_t index = 0; index < count; ++index) {
        const double delta = output[mode].spectrumDbfs[index] - output[0].spectrumDbfs[index];
        sum += delta * delta;
        maximum = fmax(maximum, fabs(delta));
    }
    const size_t weakGroup = (16384 / 2 - 813) / (16384 / count);
    printf("%s leftDC=%.3f centerDC=%.3f peak=%.3f weakGroup=%.3f rms=%.3f max=%.3f dB\n",
           mode == 0   ? "float"
           : mode == 1 ? "rounded"
           : mode == 2 ? "native"
           : mode == 3 ? "native-reference"
                       : "previous-rounded",
           output[mode].spectrumDbfs[center - 1], output[mode].spectrumDbfs[center],
           output[mode].peakDbfs, output[mode].spectrumDbfs[weakGroup], sqrt(sum / (double)count),
           maximum);
}

/** @brief Evaluate a fixed CI8 capture with all other PSD settings held fixed. */
static int Scenario(const char *label, const TNgIq8 *samples, unsigned zoom, unsigned averages,
                    int timed)
{
    TNgAnalysisConfig settings[NG_PSD_AB_MODES];
    TNgAnalysis *instances[NG_PSD_AB_MODES] = {NULL};
    TNgError error = {{0}};
    int passed = 1;
    printf("%s FFT=16384 zoom=%u Welch=%u\n", label, zoom, averages);
    for (unsigned mode = 0; mode < NG_PSD_AB_MODES; ++mode) {
        NgAnalysisDefaults(&settings[mode]);
        settings[mode].fftSize = 16384;
        settings[mode].zoomFactor = zoom;
        settings[mode].averages = averages;
        settings[mode].histogramEnabled = 0;
        settings[mode].fftMode = mode == 0 ? NG_SEARCH_FFT_FLOAT : NG_SEARCH_FFT_INTEGER_SCALED;
        if (NgAnalysisCreate(8183800, &settings[mode], &instances[mode], &error) != NG_OK) {
            fprintf(stderr, "%s\n", error.message);
            passed = 0;
            break;
        }
    }
    expectedCalls = 0;
    inputMismatch = 0;
    for (unsigned mode = 0; mode < NG_PSD_AB_MODES && passed; ++mode) {
        burst.config = settings[mode];
        burst.count = Required(&burst.config, 0);
        burst.required = burst.count;
        burst.format = NG_FORMAT_CI8;
        burst.kind = 0;
        burst.revision = 1;
        burst.epoch = 1;
        memcpy(burst.data.ci8, samples, burst.count * sizeof(samples[0]));
        nativeKernel = mode >= 2 ? (int)mode - 1 : 0;
        verifyInput = mode != 0;
        fftIndex = 0;
        passed = Calculate(instances[mode], &burst, &output[mode]) && !inputMismatch;
        if (mode == 1) {
            expectedCalls = fftIndex;
        }
        if (mode != 0) {
            passed = passed && fftIndex == averages;
        }
        if (passed) {
            Comparison(mode);
        }
    }
    verifyInput = 0;
    if (passed) {
        const size_t bytes = output[2].spectrumBins * sizeof(output[2].spectrumDbfs[0]);
        passed = output[2].spectrumBins == output[3].spectrumBins &&
                 memcmp(output[2].spectrumDbfs, output[3].spectrumDbfs, bytes) == 0 &&
                 output[2].peakHz == output[3].peakHz;
        if (!passed) {
            fprintf(stderr, "Native SIMD PSD differs from its scalar arithmetic reference\n");
        }
    }
#ifdef NGENE_PSD_AB_PREVIOUS
    if (passed) {
        const size_t bytes = output[1].spectrumBins * sizeof(output[1].spectrumDbfs[0]);
        passed = output[1].spectrumBins == output[4].spectrumBins &&
                 memcmp(output[1].spectrumDbfs, output[4].spectrumDbfs, bytes) == 0 &&
                 output[1].peakHz == output[4].peakHz;
        if (!passed) {
            fprintf(stderr, "Optimized Rounded PSD differs from its previous implementation\n");
        }
    }
#endif
    if (passed && timed) {
        passed = TimePsd(instances, settings);
    }
    for (unsigned mode = 0; mode < NG_PSD_AB_MODES; ++mode) {
        NgAnalysisDestroy(instances[mode]);
    }
    return passed;
}

/** @brief Run the same-input A/B on the relevant SiGe capture and deterministic fixtures. */
int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: psd_rounding_ab <8.1838 Msps raw CI8 recording>\n");
        return EXIT_FAILURE;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file) {
        return EXIT_FAILURE;
    }
    const size_t pairs = fread(replay, sizeof(replay[0]), NG_ANALYSIS_PAIRS, file);
    fclose(file);
    if (pairs != NG_ANALYSIS_PAIRS) {
        return EXIT_FAILURE;
    }
    Fixtures();
    printf("Q14 native backend: %s\n", NgFftBackend());
    const int passed = Scenario("SiGe replay", replay, 1, 1, 0) &&
                       Scenario("SiGe replay", replay, 1, 4, 1) &&
                       Scenario("SiGe replay", replay, 4, 4, 1) &&
                       Scenario("paired low-level noise", noise, 1, 1, 0) &&
                       Scenario("paired low-level noise", noise, 1, 4, 0) &&
                       Scenario("strong and weak on-bin tones", tones, 1, 4, 0);
    puts(passed ? "All Rounded/native short buffers matched byte-for-byte"
                : "A/B calculation or short-input equality failed");
    return passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
