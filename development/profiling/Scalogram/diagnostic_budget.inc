/** @file diagnostic_budget.inc @brief Offline same-thread PSD and CWT time and CPU budgets. */
#define main NgScalogramLabMain
#include "scalogram_lab.c"
#undef main

#define NG_BUDGET_CASES 13
#define NG_BUDGET_ROUNDS 7

typedef struct {
    const char *name;                 /**< Human-readable diagnostic and arithmetic. */
    TNgAnalysis *analysis;            /**< Worker-initialized production workspace. */
    TNgBurst *burst;                  /**< Borrowed immutable recorded window. */
    TNgSearchFft *plan;               /**< Candidate FFT plan for wavelets. */
    TNgLabVariant variant;            /**< Candidate selected for wavelets. */
    size_t pairs;                     /**< Native complex samples per capture. */
    unsigned repeats;                 /**< Same sample count for each repeat batch. */
    double cpu[NG_BUDGET_ROUNDS];     /**< Thread CPU microseconds per frame. */
    double elapsed[NG_BUDGET_ROUNDS]; /**< Monotonic microseconds per frame. */
} TNgBudgetCase;

static TNgScalogramLab budgetWavelet[NG_LAB_VARIANTS];
static TNgAnalysisSnapshot budgetResult;
static TNgIq8 budgetRecording[NG_ANALYSIS_PAIRS];
static TNgBudgetCase budgetCases[NG_BUDGET_CASES];

/** @brief Run the operational calculation or the designated isolated wavelet prototype. */
static int BudgetFrame(const TNgBudgetCase *test, unsigned fixture)
{
    if (test->analysis) {
        if (!Calculate(test->analysis, test->burst, &budgetResult)) {
            return 0;
        }
        sink = test->burst->kind == 2 ? budgetResult.waveletDbfs[0][0]
                                      : (float)budgetResult.spectrumDbfs[0];
    } else {
        TNgScalogramLab *lab = &budgetWavelet[test->variant];
        Frame(lab, fixture % 4, NULL, 1, test->variant, test->plan);
        sink = lab->display[0];
    }
    return 1;
}

/** @brief Create a production PSD or Morlet case with fixed replay input and warmed state. */
static int BudgetProduction(TNgBudgetCase *test, const char *name, size_t fft, unsigned zoom,
                            TNgSearchFftMode mode, int kind, uint32_t rate)
{
    TNgAnalysisConfig config;
    TNgError error = {{0}};
    NgAnalysisDefaults(&config);
    config.fftSize = fft;
    config.zoomFactor = zoom;
    config.fftMode = mode;
    config.histogramEnabled = 0;
    test->name = name;
    test->pairs = Required(&config, kind);
    if (NgAnalysisCreate(rate, &config, &test->analysis, &error) != NG_OK) {
        fprintf(stderr, "%s: %s\n", name, error.message);
        return 0;
    }
    test->burst = calloc(1, sizeof(*test->burst));
    if (!test->burst) {
        return 0;
    }
    test->burst->config = config;
    test->burst->count = test->pairs;
    test->burst->required = test->pairs;
    test->burst->revision = 1;
    test->burst->epoch = 1;
    test->burst->format = NG_FORMAT_CI8;
    test->burst->kind = kind;
    memcpy(test->burst->data.ci8, budgetRecording, test->pairs * sizeof(budgetRecording[0]));
    return BudgetFrame(test, 0);
}

/** @brief Create an offline candidate on the exact CI8 block used by production Morlet. */
static int BudgetCandidate(TNgBudgetCase *test, TNgLabVariant variant)
{
    const TNgSearchFftMode mode = variantModes[variant];
    TNgScalogramLab *lab = &budgetWavelet[variant];
    test->name = variantNames[variant];
    test->variant = variant;
    test->pairs = NG_WAVELET_PAIRS;
    if (NgSearchFftCreateForMode(test->pairs, mode, &test->plan, NULL) != NG_OK) {
        return 0;
    }
    lab->plan = test->plan;
    Fixtures(lab);
    for (unsigned fixture = 0; fixture < 4; ++fixture) {
        for (unsigned index = 0; index < NG_WAVELET_PAIRS; ++index) {
            /* The same fixed window as the production case. Use the equivalent power-of-two normalization. */
            lab->inputs[fixture][index].i = budgetRecording[index].i / 128.0f;
            lab->inputs[fixture][index].q = budgetRecording[index].q / 128.0f;
        }
    }
    Prepare(lab, test->plan, mode);
    return 1;
}

/** @brief Measure a batch without shares of other processes' CPU counters. */
static int BudgetBatch(TNgBudgetCase *test, unsigned count, double *wall, double *cpu)
{
    const double startWall = NgMonotonicSeconds();
    const double startCpu = NgThreadCpuSeconds();
    for (unsigned index = 0; index < count; ++index) {
        if (!BudgetFrame(test, index)) {
            return 0;
        }
    }
    *cpu = NgThreadCpuSeconds() - startCpu;
    *wall = NgMonotonicSeconds() - startWall;
    return *wall > 0;
}

/** @brief Run warm calibration and rotated same-thread trials for all configurations. */
static int BudgetMeasure(void)
{
    for (unsigned index = 0; index < NG_BUDGET_CASES; ++index) {
        double wall, cpu;
        TNgBudgetCase *test = &budgetCases[index];
        const unsigned warm = 160;
        if (!BudgetBatch(test, warm, &wall, &cpu)) {
            return 0;
        }
        /* At least 250 ms per typical batch limits Windows CPU-counter quantization. */
        test->repeats = (unsigned)fmin(20000, fmax(80, ceil(0.30 * warm / wall)));
    }
    for (unsigned round = 0; round < NG_BUDGET_ROUNDS; ++round) {
        for (unsigned step = 0; step < NG_BUDGET_CASES; ++step) {
            const unsigned index = round % 2 == 0
                                       ? (step + round) % NG_BUDGET_CASES
                                       : (NG_BUDGET_CASES - 1 - step + round) % NG_BUDGET_CASES;
            TNgBudgetCase *test = &budgetCases[index];
            double wall, cpu;
            if (!BudgetBatch(test, test->repeats, &wall, &cpu)) {
                return 0;
            }
            test->elapsed[round] = wall * 1e6 / test->repeats;
            test->cpu[round] = cpu * 1e6 / test->repeats;
        }
        fprintf(stderr, "Completed budget round %u/%d\n", round + 1, NG_BUDGET_ROUNDS);
    }
    return 1;
}

/** @brief Convert the measured per-frame CPU cost and configured cadence to a core fraction. */
static void BudgetPrint(uint32_t rate)
{
    const unsigned median = NG_BUDGET_ROUNDS / 2;
    const unsigned last = NG_BUDGET_ROUNDS - 1;
    printf("case,pairs,capture_ms,wall_med_us,wall_min_us,wall_max_us,cpu_med_us,cpu_min_us,"
           "cpu_max_us,cpu_ms_per_s_4Hz,core_pct_4Hz,core_pct_30Hz\n");
    for (unsigned index = 0; index < NG_BUDGET_CASES; ++index) {
        TNgBudgetCase *test = &budgetCases[index];
        qsort(test->cpu, NG_BUDGET_ROUNDS, sizeof(test->cpu[0]), Compare);
        qsort(test->elapsed, NG_BUDGET_ROUNDS, sizeof(test->elapsed[0]), Compare);
        const double cpu = test->cpu[median];
        printf("%s,%zu,%.4f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.4f,%.4f,", test->name, test->pairs,
               1000.0 * test->pairs / rate, test->elapsed[median], test->elapsed[0],
               test->elapsed[last], cpu, test->cpu[0], test->cpu[last], cpu * 0.004, cpu * 0.0004);
        if (index < 9) {
            printf("%.4f", cpu * 0.003);
        }
        putchar('\n');
    }
}

/** @brief Measure one optional host-wide idle window without changing system settings. */
static void BudgetIdle(const char *label)
{
#ifdef _WIN32
    FILETIME idle[2], kernel[2], user[2];
    if (GetSystemTimes(&idle[0], &kernel[0], &user[0])) {
        NgSleepMs(2000);
        if (GetSystemTimes(&idle[1], &kernel[1], &user[1])) {
            const uint64_t idleDelta =
                ((uint64_t)idle[1].dwHighDateTime << 32 | idle[1].dwLowDateTime) -
                ((uint64_t)idle[0].dwHighDateTime << 32 | idle[0].dwLowDateTime);
            const uint64_t kernelDelta =
                ((uint64_t)kernel[1].dwHighDateTime << 32 | kernel[1].dwLowDateTime) -
                ((uint64_t)kernel[0].dwHighDateTime << 32 | kernel[0].dwLowDateTime);
            const uint64_t userDelta =
                ((uint64_t)user[1].dwHighDateTime << 32 | user[1].dwLowDateTime) -
                ((uint64_t)user[0].dwHighDateTime << 32 | user[0].dwLowDateTime);
            if (kernelDelta + userDelta) {
                fprintf(stderr, "%s host busy %.2f%% over 2 s\n", label,
                        100 * (1 - (double)idleDelta / (double)(kernelDelta + userDelta)));
            }
        }
    }
#else
    (void)label;
#endif
}

/** @brief Accept raw CI8 input and its actual sample rate, then run all diagnostic budgets. */
int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: diagnostic_budget <raw CI8 path> <sample rate Hz>\n");
        return EXIT_FAILURE;
    }
    char *end;
    const unsigned long rate = strtoul(argv[2], &end, 10);
    if (*end || rate == 0 || rate > UINT32_MAX) {
        return EXIT_FAILURE;
    }
    FILE *source = fopen(argv[1], "rb");
    if (!source) {
        perror("Cannot open IQ fixture");
        return EXIT_FAILURE;
    }
    const size_t pairs =
        fread(budgetRecording, sizeof(budgetRecording[0]), NG_ANALYSIS_PAIRS, source);
    fclose(source);
    if (pairs != NG_ANALYSIS_PAIRS) {
        fprintf(stderr, "Require at least %u CI8 pairs\n", NG_ANALYSIS_PAIRS);
        return EXIT_FAILURE;
    }
    static const char *const names[] = {
        "PSD 2K full float",   "PSD 2K full precise",   "PSD 2K full scaled",
        "PSD 16K full float",  "PSD 16K full precise",  "PSD 16K full scaled",
        "PSD 16K zoom4 float", "PSD 16K zoom4 precise", "PSD 16K zoom4 scaled"};
    int valid = 1;
    for (unsigned index = 0; index < 9 && valid; ++index) {
        valid =
            BudgetProduction(&budgetCases[index], names[index], index < 3 ? 2048 : 16384,
                             index < 6 ? 1u : 4u, (TNgSearchFftMode)(index % 3), 0, (uint32_t)rate);
    }
    if (valid) {
        valid = BudgetProduction(&budgetCases[9], "Wavelet float production", 2048, 1,
                                 NG_SEARCH_FFT_FLOAT, 2, (uint32_t)rate);
    }
    for (unsigned index = NG_LAB_FUSED; index < NG_LAB_VARIANTS && valid; ++index) {
        valid = BudgetCandidate(&budgetCases[9 + index], (TNgLabVariant)index);
    }
    if (valid) {
        fprintf(stderr, "Q14 backend: %s; logical CPUs: %u\n", NgFftBackend(),
                NgLogicalProcessorCount());
        BudgetIdle("Before");
        valid = BudgetMeasure();
        BudgetIdle("After");
    }
    if (valid) {
        BudgetPrint((uint32_t)rate);
    }
    for (unsigned index = 0; index < NG_BUDGET_CASES; ++index) {
        NgAnalysisDestroy(budgetCases[index].analysis);
        NgSearchFftDestroy(budgetCases[index].plan);
        free(budgetCases[index].burst);
    }
    return valid ? EXIT_SUCCESS : EXIT_FAILURE;
}
