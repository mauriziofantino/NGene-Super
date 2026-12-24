/** @file analysis.c @brief Selected contiguous bursts, integer FFT/power/histogram worker.
 *
 * @details The receiver copies selected native bursts into a bounded
 * worker queue. Each spectral burst is divided into overlapping
 * windowed segments. Form the FFT power spectrum of each segment and
 * average in linear power before logarithmic conversion. A spectrum in
 * dBFS per hertz also accounts for bin width. Histogram counts use
 * independent burst cadence and native ADC amplitudes.
 *
 * The producer owns input slots only until publication. The worker
 * owns the published burst until it releases the slot. Subscriber
 * interest and receiver load can suppress diagnostic work, leaving
 * sample continuity and navigation processing to the receiver.
 */
#include "ngene/analysis.h"
#include "monitoring/zoom_fft.h"
#include "common/dsp/fft/round.h"
#include "common/dsp/search_plan.h"
#include "ngene/dsp/fft.h"
#include "ngene/dsp/sample_ops.h"
#include "common/platform/platform.h"
#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/** @brief One copied diagnostic input slot; lifecycle serializes producer and worker ownership. */
typedef struct {
    /** Owned copied native IQ observation; immutable while the worker owns the slot. */
    union {
        /** Unchanged signed CI8 fast path. */
        TNgIq8 ci8[NG_ANALYSIS_PAIRS];
        /** Native IQ copy, large enough for SC16 Q11. */
        unsigned char native[NG_ANALYSIS_PAIRS * 4];
    } data; /**< Owned copied IQ payload, immutable while leased to the worker. */

    /** Native payload selected for this observation before publishing it. */
    unsigned char *samples;
    /** Native representation of this copied observation. */
    TNgSampleFormat format;
    /** Diagnostic producer selector: zero PSD, one histogram, two wavelet input. */
    int kind;
    /** Slot ownership state: free, filling, ready, or worker-owned. */
    int state;
    /** Number of populated complex pairs or response entries. */
    size_t count;
    /** Contiguous complex pairs needed before the observation becomes ready. */
    size_t required;
    /** Continuity generation; invalidates coherent history after a reset. */
    uint64_t epoch;
    /** First copied complex-pair sample index. */
    uint64_t first;
    /** Configuration revision associated with copied input or current settings. */
    uint64_t revision;
    /** Local discontinuity generation used to reject incoherent temporal history. */
    uint64_t continuity;
    /** Cancellation generation copied when this observation begins. */
    int generation;
    /** Copied validated configuration; owned by this instance. */
    TNgAnalysisConfig config;
    /** Monotonic timestamp at which this observation was copied. */
    double captured;
} TNgBurst;

/** @brief Extra native storage for Zoom FFT bursts larger than a standard diagnostic burst. */
typedef struct {
    unsigned char native[2][NG_ZOOM_MAX_PAIRS * 4]; /**< One payload per PSD slot. */
    int32_t centered[2 * NG_ZOOM_MAX_PAIRS];        /**< Worker-private widened samples. */
    TNgComplex retained[NG_ZOOM_MAX_PAIRS / 2];     /**< Worker-private decimated samples. */
} TNgLargeSpectrumWorkspace;

/** @brief Bounded diagnostic tap, worker and immutable published snapshot. */
struct TNgAnalysis {
    TNgWaterfallHistory
        *waterfallHistory; /**< Independent snapshot input; never used by live DSP. */
    /** Protects shared state; never perform transport or disk I/O while holding it. */
    TNgMutex mutex;
    /** Notification for a complete copied observation. */
    TNgCondition ready;
    /** Owned worker handle; join before destroying any accessed state. */
    TNgThread thread;
    /** Atomic request for the worker/engine to stop. */
    TNgAtomicInt stop;
    TNgAtomicInt interested; /**< At least one nonzero lane deadline, updated under mutex. */
    TNgAtomicInt paused;     /**< Portable foreground priority, independent of OS scheduling. */
    /** Atomic count of optional submissions skipped instead of waiting. */
    TNgAtomicInt contention;
    /** Copied validated configuration; owned by this instance. */
    TNgAnalysisConfig config;
    /** Configuration revision associated with copied input or current settings. */
    uint64_t revision;
    /** Next diagnostic publication identifier, protected by mutex. */
    uint64_t sequence;
    /** Bounded observations skipped when all eligible slots were occupied. */
    uint64_t skipped;
    /** Complex sample rate in pairs per second. */
    uint32_t sampleRate;
    /** Once set, prevents sample-rate changes racing with calculation. */
    int offered;
    /** Independent next capture deadlines for PSD and histogram, in monotonic seconds. */
    double nextCapture[3];
    /** Subscriber-interest expiry for each optional producer, in monotonic seconds. */
    double interestUntil[3];
    /** Atomic cancellation generations checked between optional calculation stages. */
    TNgAtomicInt generation[3];
    /** Slot index currently being filled by each producer; -1 means none. */
    int filling[3];
    /** Six owned input slots shared under mutex, two per diagnostic kind. */
    TNgBurst buffers[6];
    /** Lazily allocated under the configuration lock and kept until the worker has joined. */
    TNgLargeSpectrumWorkspace *largeSpectrum;
    /** Revision of the current temporal PSD history. */
    uint64_t temporalRevision;
    /** Input epoch of the current temporal PSD history. */
    uint64_t temporalEpoch;
    /** Local continuity generation of temporal PSD history. */
    uint64_t temporalContinuity;
    /** Local discontinuity generation used to reject incoherent temporal history. */
    uint64_t continuity[3];
    /** Number of populated linear-power temporal observations. */
    unsigned temporalCount;
    /** Next circular temporal-history insertion index. */
    unsigned temporalIndex;
    /** Worker-owned linear-power history; never shared with HTTP clients. */
    double history[NG_SPECTRUM_MAX_TEMPORAL_FRAMES][NG_FFT_MAX_SIZE];
    /** Worker-owned temporal power result before logarithmic conversion. */
    double smoothed[NG_FFT_MAX_SIZE];
    /** Owned published result, copied under mutex before telemetry. */
    TNgAnalysisSnapshot snapshot;
    /** Worker-owned startup estimates, separate for the legacy pre/post input taps. */
    int dcKnown[2], dcOffset[2][2];
    /** Format in which each cached offset is expressed; a format change re-estimates it. */
    TNgSampleFormat dcFormat[2];
    /** Number of pairs used for each initial estimate, shared by PSD and histogram. */
    uint32_t dcEstimatePairs[2];
    /** Owned immutable FFT plan; destroyed after worker join. */
    TNgFftPlan *plan;
    TNgSearchFft *searchPlan; /**< Worker-private float/int32 alternative FFT. */
    size_t searchPlanSize;
    /** Worker-only modulated FIR and retained complex output. */
    TNgZoomFft zoom;
    TNgComplex zoomOutput[NG_ANALYSIS_PAIRS / 2];
    /** Lazy, worker-owned FFT plan and cached wavelet spectra. */
    TNgSearchFft *waveletPlan;
    TNgComplex *waveletKernels; /**< Packed frequency responses, worker-owned. */
    TNgComplex *waveletScratch; /**< Input and inverse work arrays allocated together. */
    TNgAnalysisConfig cachedWavelet; /**< Configuration of the last complete filter bank. */
    /** FFT length associated with cached window coefficients. */
    size_t cachedSize;
    /** Window family associated with cached coefficients. */
    TNgWindow cachedWindow;
    /** Coherent amplitude gain of the cached window. */
    double cachedGain;
    /** Squared window-coefficient sum used for PSD calibration. */
    double cachedEnergy;
    /** Worker-private frame; copied to snapshot only after complete calculation. */
    TNgAnalysisSnapshot workResult;
    /** Owned input stream or workspace; no frontend pointer is retained. */
    int16_t input[2 * NG_FFT_MAX_SIZE];
    /** Widened ADC units after SIMD offset subtraction; native bursts stay immutable. */
    int32_t centered[2 * NG_ANALYSIS_PAIRS];
    /** Owned output workspace, reused only by this worker. */
    int16_t output[2 * NG_FFT_MAX_SIZE];
    /** Worker-owned fixed-point window coefficients. */
    int32_t window[NG_FFT_MAX_SIZE];
    /** Worker-owned uint64 FFT power accumulation buffer. */
    uint64_t power[NG_FFT_MAX_SIZE];
    double alternatePower[NG_FFT_MAX_SIZE];
    TNgComplex alternateInput[NG_FFT_MAX_SIZE];
};

/**
 * @brief Return the serialized diagnostic window name.
 *
 * @details
 * Static storage; no allocation and no caller ownership.
 *
 * Parameter window: Window enum.
 *
 * Result: Static window name, or invalid for an unknown enum.
 */
const char *NgWindowName(TNgWindow window)
{
    static const char *names[] = {"rectangular", "hann", "hamming", "blackman", "blackman_harris"};
    return (window >= NG_WINDOW_RECT) && (window <= NG_WINDOW_BLACKMAN_HARRIS) ? names[window]
                                                                               : "invalid";
}

/**
 * @brief Return the serialized temporal averaging name.
 *
 * @details
 * Static storage; no allocation and no caller ownership.
 *
 * Parameter mode: Temporal averaging enum.
 *
 * Result: Static mode name, or invalid for an unknown enum.
 */
const char *NgTemporalName(TNgTemporal mode)
{
    static const char *names[] = {"none", "mean", "ema"};
    return (mode >= NG_TEMPORAL_NONE) && (mode <= NG_TEMPORAL_EMA) ? names[mode] : "invalid";
}

/**
 * @brief Initialize optional spectrum/histogram settings.
 *
 * @details
 * Overwrites the structure with supported defaults; no workers or FFT plans are allocated.
 *
 * Parameter config: Writable diagnostic configuration.
 */
void NgAnalysisDefaults(TNgAnalysisConfig *config)
{
    memset(config, 0, sizeof(*config));
    config->spectrumEnabled = 1;
    config->histogramEnabled = 1;
    config->fftSize = NG_DEFAULT_SPECTRUM_FFT_SIZE;
    config->zoomFactor = 1;
    config->waveletFftMode = NG_SEARCH_FFT_FLOAT;
    config->waveletOrder = 4;
    config->waveletPairs = NG_WAVELET_PAIRS;
    config->waveletScales = NG_WAVELET_SCALES;
    config->waveletTimes = NG_WAVELET_TIMES;
    config->waveletLow = 100.0 / 64;
    config->waveletHigh = 25.0;
    config->waveletRate = 4.0;
    config->waveletShape = 6.0;
    config->waveletGamma = 3.0;
    config->fftMode = NG_SEARCH_FFT_INTEGER_SCALED;
    config->window = NG_WINDOW_HANN;
    config->overlapPercent = NG_DEFAULT_OVERLAP_PERCENT;
    config->averages = NG_DEFAULT_WELCH_SEGMENTS;
    config->updateHz = NG_DEFAULT_DIAGNOSTIC_UPDATE_HZ;
    config->histogramUpdateHz = NG_DEFAULT_DIAGNOSTIC_UPDATE_HZ;
    config->temporalFrames = NG_DEFAULT_TEMPORAL_FRAMES;
    config->smoothingAlpha = NG_DEFAULT_SMOOTHING_ALPHA;
    config->histogramPairs = NG_DEFAULT_HISTOGRAM_PAIRS;
    config->histogramBins = NG_DEFAULT_HISTOGRAM_BINS;
}

static const char *const waveletNames[] = {"morlet", "morse", "paul", "shannon"};

/** @brief Map a validated wavelet family to its stable wire name. */
const char *NgWaveletName(TNgWavelet family)
{
    return family >= NG_WAVELET_MORLET && family <= NG_WAVELET_SHANNON ? waveletNames[family]
                                                                       : "unknown";
}

/** @brief Resolve a stable wire name without silently choosing a default. */
TNgWavelet NgWaveletParse(const char *name)
{
    for (unsigned familyIndex = NG_WAVELET_MORLET; familyIndex <= NG_WAVELET_SHANNON;
         ++familyIndex) {
        if (strcmp(name, waveletNames[familyIndex]) == 0) {
            return (TNgWavelet)familyIndex;
        }
    }
    return NG_WAVELET_SHANNON + 1;
}

/** @brief Largest finite wavelet half-support in native samples. */
static unsigned WaveletMargin(const TNgAnalysisConfig *config)
{
    const double shape = config->waveletFamily == NG_WAVELET_MORLET ? config->waveletShape : 6.0;
    return (unsigned)ceil(300.0 * shape / (6.28318530717958647692 * config->waveletLow));
}

/** @brief Contiguous native pairs for the selected Welch and decimation settings. */
static size_t SpectrumInputPairs(const TNgAnalysisConfig *config)
{
    const size_t span =
        config->fftSize +
        (config->averages - 1) * (config->fftSize * (100 - config->overlapPercent) / 100);
    return config->zoomFactor == 1
               ? span
               : (span - 1) * config->zoomFactor + NG_ZOOM_TAPS(config->zoomFactor);
}

/** @brief Reserve the extended workspace before accepting a large Zoom FFT configuration. */
static int ReserveSpectrum(TNgAnalysis *analysis, const TNgAnalysisConfig *config, TNgError *error)
{
    if (SpectrumInputPairs(config) > NG_ANALYSIS_PAIRS && analysis->largeSpectrum == NULL) {
        analysis->largeSpectrum = malloc(sizeof(*analysis->largeSpectrum));
        if (analysis->largeSpectrum == NULL) {
            return NgFail(error, "Cannot allocate large Zoom FFT workspace");
        }
    }
    return NG_OK;
}

/**
 * @brief Validate diagnostic dimensions, rates and enum selections.
 *
 * @details
 * Also checks the full Welch burst span against the bounded diagnostic capacity. Does not
 * mutate the profile.
 *
 * Parameter config: Configuration to check.
 * Parameter error: Optional validation error destination.
 *
 * Result: NG_OK for supported settings; NG_ERROR otherwise.
 */
int NgAnalysisValidate(const TNgAnalysisConfig *config, TNgError *error)
{
    if (config == NULL || config->fftSize < NG_SPECTRUM_MIN_FFT_SIZE ||
        config->fftSize > NG_FFT_MAX_SIZE || ((config->fftSize) & (config->fftSize - 1)) != 0 ||
        config->fftMode < NG_SEARCH_FFT_FLOAT || config->fftMode > NG_SEARCH_FFT_INTEGER_SCALED ||
        config->window < NG_WINDOW_RECT || config->window > NG_WINDOW_BLACKMAN_HARRIS ||
        config->overlapPercent > NG_SPECTRUM_MAX_OVERLAP_PERCENT || config->averages < 1 ||
        config->averages > NG_SPECTRUM_MAX_AVERAGES || isfinite(config->updateHz) == 0 ||
        config->updateHz < NG_DIAGNOSTIC_MIN_UPDATE_HZ ||
        config->updateHz > NG_DIAGNOSTIC_MAX_UPDATE_HZ ||
        isfinite(config->histogramUpdateHz) == 0 ||
        config->histogramUpdateHz < NG_DIAGNOSTIC_MIN_UPDATE_HZ ||
        config->histogramUpdateHz > NG_DIAGNOSTIC_MAX_UPDATE_HZ ||
        config->temporal < NG_TEMPORAL_NONE || config->temporal > NG_TEMPORAL_EMA ||
        config->temporalFrames < 1 || config->temporalFrames > NG_SPECTRUM_MAX_TEMPORAL_FRAMES ||
        isfinite(config->smoothingAlpha) == 0 || config->smoothingAlpha <= 0 ||
        config->smoothingAlpha > 1 || (config->spectrumPre != 0 && config->spectrumPre != 1) ||
        (config->histogramPre != 0 && config->histogramPre != 1) ||
        (config->density != 0 && config->density != 1) ||
        config->histogramPairs < NG_HISTOGRAM_MIN_PAIRS ||
        config->histogramPairs > NG_ANALYSIS_PAIRS ||
        config->histogramBins < NG_HISTOGRAM_MIN_BINS ||
        config->histogramBins > NG_HISTOGRAM_BINS ||
        ((config->histogramBins) & (config->histogramBins - 1)) != 0 ||
        (config->spectrumEnabled != 0 && config->spectrumEnabled != 1) ||
        (config->histogramEnabled != 0 && config->histogramEnabled != 1)) {
        return NgFail(error,
                      "Analysis: FFT power of two 256..65536, overlap 0..99%%, averages 1..64, "
                      "rates 0.1..30 Hz, temporal frames 1..16, alpha (0,1], histogram "
                      "1024..262144 pairs and 16/32/64/128/256 bins");
    }
    if (!isfinite(config->zoomOffsetHz) || config->zoomFactor < 1 ||
        config->zoomFactor > NG_ZOOM_MAX_FACTOR ||
        (config->zoomFactor & (config->zoomFactor - 1u)) != 0) {
        return NgFail(error,
                      "Zoom FFT requires a finite offset and a supported power-of-two decimation");
    }
    if (config->waveletFamily < NG_WAVELET_MORLET || config->waveletFamily > NG_WAVELET_SHANNON ||
        config->waveletOrder < 2 || config->waveletOrder > 16) {
        return NgFail(error, "Scalogram requires a supported wavelet and an order from 2 to 16");
    }
    if (config->waveletPairs < 512 || config->waveletPairs > NG_FFT_MAX_SIZE ||
        (config->waveletPairs & (config->waveletPairs - 1u)) != 0 ||
        config->waveletScales < 8 || config->waveletScales > NG_WAVELET_MAX_SCALES ||
        config->waveletScales % 2 != 0 || config->waveletTimes < 16 ||
        config->waveletTimes > NG_WAVELET_MAX_TIMES ||
        !(config->waveletLow >= 0.1 && config->waveletHigh <= 37.5 &&
          config->waveletLow < config->waveletHigh) ||
        !(config->waveletRate >= 0.1 && config->waveletRate <= 30) ||
        !(config->waveletShape >= 3 && config->waveletShape <= 12) ||
        !(config->waveletGamma >= 1 && config->waveletGamma <= 8) ||
        config->waveletFftMode < NG_SEARCH_FFT_FLOAT ||
        config->waveletFftMode > NG_SEARCH_FFT_INTEGER_SCALED) {
        return NgFail(error, "Invalid scalogram FFT, resolution, rate, frequency band or shape");
    }
    if (2 * WaveletMargin(config) + config->waveletTimes > config->waveletPairs) {
        return NgFail(error, "Scalogram capture too short: increase FFT size or minimum frequency, "
                             "or reduce Morlet shape or time points");
    }
    const size_t spectrumLimit = config->zoomFactor > 1 ? NG_ZOOM_MAX_PAIRS : NG_ANALYSIS_PAIRS;
    if (SpectrumInputPairs(config) > spectrumLimit) {
        return NgFail(
            error,
            "Spectrum burst exceeds %zu input pairs: reduce FFT size, Welch segments or zoom decimation",
            spectrumLimit);
    }
    return NG_OK;
}

int NgAnalysisValidateBand(const TNgAnalysisConfig *config, uint32_t rateHz, TNgError *error)
{
    if (config->zoomFactor > 1 &&
        fabs(config->zoomOffsetHz) + 0.4 * rateHz / config->zoomFactor > 0.5 * rateHz) {
        return NgFail(error, "Zoom FFT passband must fit inside the complex input band");
    }
    return NG_OK;
}

/**
 * @brief Compute the contiguous sample span needed for one diagnostic lane.
 *
 * @details
 * PSD span is NFFT plus Welch hops; histogram length is independently configured.
 * Configuration has already passed validation.
 *
 * @param c Validated diagnostic settings.
 * @param kind 0 for PSD, 1 for histogram, 2 for wavelet input.
 *
 * @return Required number of complex pairs.
 */
static size_t Required(const TNgAnalysisConfig *c, int kind)
{
    if (kind == 2) {
        return c->waveletPairs;
    }
    if (kind == 1) {
        return c->histogramPairs;
    }
    return SpectrumInputPairs(c);
}

/**
 * @brief Calculate PSD range, mean, finite-value counts and a lightweight checksum.
 *
 * @details
 * FNV-1a hashes little-endian signed milli-dB values. Producer quantization must match
 * telemetry/browser checks. Nonfinite values are counted, not repaired. This is an integrity
 * diagnostic, not a cryptographic signature.
 *
 * Parameter bins: Read-only PSD bins in dBFS units.
 * Parameter n: Number of bins.
 * Parameter out: Receives min/max/mean, NaN/Inf counts and checksum.
 */
void NgPsdCheck(const double *bins, size_t n, TNgPsdIntegrity *out)
{
    size_t k;
    size_t finite = 0;
    memset(out, 0, sizeof(*out));
    out->checksum = UINT32_C(2166136261);
    for (k = 0; k < n; ++k) {
        double x = bins[k];
        uint32_t word;
        unsigned j;
        if (isnan(x) != 0) {
            ++out->nanCount;
            continue;
        }
        if (isfinite(x) == 0) {
            ++out->infCount;
            continue;
        }
        if (finite == 0 || x < out->min) {
            out->min = x;
        }
        if (finite == 0 || x > out->max) {
            out->max = x;
        }
        out->mean += x;
        ++finite;
        /* Producer bounds diagnostic values before hashing; avoid invalid float casts. */
        if (x < -1000 || x > 1000) {
            ++out->infCount;
            continue;
        }
        word = (uint32_t)(int32_t)floor(x * 1000 + 0.5);
        for (j = 0; j < 4; ++j) {
            out->checksum = (out->checksum ^ (word & 255)) * UINT32_C(16777619);
            word >>= 8;
        }
    }
    if (finite != 0) {
        out->mean /= (double)finite;
    }
}

/** @brief Return whether a leased observation still has an interested consumer. */
static int BurstCurrent(TNgAnalysis *a, const TNgBurst *b)
{
    return NgAtomicGet(&a->stop) == 0 && !NgAtomicGet(&a->paused) &&
           NgAtomicGet(&a->generation[b->kind]) == b->generation;
}

/** @brief Build a finite-support analytic wavelet from its signed frequency response.
 * @details For frequency ratio r > 0, the Morse/Paul amplitude is
 * exp(order * (log(r) + (1 - r^gamma)/gamma)), peaking at r = 1.
 * Morse uses gamma = 3 and Paul uses gamma = 1. Shannon uses a rectangular band
 * over 2/3 <= r <= 4/3. Convert to an impulse response and taper the outer
 * quarter of its support to avoid hard truncation. Normalize the resulting
 * response at the selected center frequency so a unit complex tone is 0 dBFS.
 */
static void PrepareAnalyticWavelet(TNgSearchFft *plan, TNgComplex *kernel, double frequency,
                                   const TNgAnalysisConfig *config, unsigned margin)
{
    const double tau = 6.28318530717958647692;
    const double gamma = config->waveletFamily == NG_WAVELET_MORSE ? config->waveletGamma : 1.0;
    const int points = (int)config->waveletPairs;
    for (int bin = 0; bin < points; ++bin) {
        const int signedBin = bin < points / 2 ? bin : bin - points;
        const double ratio = signedBin / (points * frequency);
        if (ratio > 0 && bin != points / 2) {
            kernel[bin].i =
                config->waveletFamily == NG_WAVELET_SHANNON
                    ? (float)(ratio >= 2.0 / 3.0 && ratio <= 4.0 / 3.0)
                    : (float)exp(config->waveletOrder * (log(ratio) + (1 - pow(ratio, gamma)) / gamma));
        }
    }
    NgSearchFftExecuteMode(plan, kernel, 1, config->waveletFftMode);
    double gain = 0;
    for (int bin = 0; bin < points; ++bin) {
        const int lag = bin < points / 2 ? bin : bin - points;
        const double relativeLag = (double)abs(lag) / margin;
        if (relativeLag >= 1.0) {
            kernel[bin] = (TNgComplex){0};
        } else {
            const float taper = relativeLag <= 0.75
                                    ? 1.0f
                                    : (float)(0.5 + 0.5 * cos(tau * 2 * (relativeLag - 0.75)));
            kernel[bin].i *= taper;
            kernel[bin].q *= taper;
            const double phase = tau * frequency * lag;
            gain += kernel[bin].i * cos(phase) + kernel[bin].q * sin(phase);
        }
    }
    for (int bin = 0; bin < points; ++bin) {
        kernel[bin].i /= (float)gain;
        kernel[bin].q /= (float)gain;
    }
    NgSearchFftExecuteMode(plan, kernel, 0, config->waveletFftMode);
}

/** @brief Build and cache unit-gain spectra with finite support at the displayed time centers. */
static int PrepareWavelet(TNgAnalysis *analysis, const TNgBurst *burst, unsigned margin)
{
    const double tau = 6.28318530717958647692;
    const TNgAnalysisConfig *config = &burst->config;
    const TNgAnalysisConfig *cached = &analysis->cachedWavelet;
    if (analysis->waveletKernels != NULL && cached->waveletFamily == config->waveletFamily &&
        cached->waveletOrder == config->waveletOrder && cached->waveletPairs == config->waveletPairs &&
        cached->waveletScales == config->waveletScales && cached->waveletLow == config->waveletLow &&
        cached->waveletHigh == config->waveletHigh && cached->waveletShape == config->waveletShape &&
        cached->waveletGamma == config->waveletGamma &&
        cached->waveletFftMode == config->waveletFftMode) {
        return 1;
    }
    const size_t points = config->waveletPairs;
    TNgComplex *kernels = calloc((size_t)config->waveletScales * points, sizeof(*kernels));
    TNgComplex *scratch = malloc(2 * points * sizeof(*scratch));
    TNgSearchFft *plan = NULL;
    if (!kernels || !scratch ||
        NgSearchFftCreateForMode(points, config->waveletFftMode, &plan, NULL) != NG_OK) {
        free(kernels);
        free(scratch);
        return 0;
    }
    const int halfScales = (int)(config->waveletScales / 2);
    for (unsigned scaleIndex = 0; scaleIndex < config->waveletScales; ++scaleIndex) {
        if (!BurstCurrent(analysis, burst)) {
            NgSearchFftDestroy(plan);
            free(kernels);
            free(scratch);
            return 0;
        }
        TNgComplex *kernel = kernels + scaleIndex * points;
        const int signedScale = (int)scaleIndex - halfScales;
        const int band = signedScale >= 0 ? signedScale : -1 - signedScale;
        const double magnitude = config->waveletLow / 100 *
                                 exp2(log2(config->waveletHigh / config->waveletLow) * band /
                                      (halfScales - 1));
        const double frequency = signedScale >= 0 ? magnitude : -magnitude;
        if (config->waveletFamily != NG_WAVELET_MORLET) {
            PrepareAnalyticWavelet(plan, kernel, frequency, config, margin);
            continue;
        }
        const double sigma = config->waveletShape / (tau * magnitude);
        const int radius = (int)ceil(3.0 * sigma);
        double gain = 0;
        for (int lag = -radius; lag <= radius; ++lag) {
            const double normalizedLag = lag / sigma;
            const double envelope = exp(-0.5 * normalizedLag * normalizedLag);
            const double phase = tau * frequency * lag;
            const size_t index = (size_t)((int)points + lag) % points;
            kernel[index].i = (float)(envelope * cos(phase));
            kernel[index].q = (float)(envelope * sin(phase));
            gain += envelope;
        }
        for (int lag = -radius; lag <= radius; ++lag) {
            const size_t index = (size_t)((int)points + lag) % points;
            kernel[index].i /= (float)gain;
            kernel[index].q /= (float)gain;
        }
        NgSearchFftExecuteMode(plan, kernel, 0, config->waveletFftMode);
    }
    NgSearchFftDestroy(analysis->waveletPlan);
    free(analysis->waveletKernels);
    free(analysis->waveletScratch);
    analysis->waveletPlan = plan;
    analysis->waveletKernels = kernels;
    analysis->waveletScratch = scratch;
    analysis->cachedWavelet = *config;
    return 1;
}

/** @brief Evaluate the CWT with one forward FFT and one inverse per selected scale. */
static int CalculateWavelet(TNgAnalysis *analysis, const TNgBurst *burst, const TNgIqView *input,
                            TNgAnalysisSnapshot *snapshot, int adcLimit)
{
    const TNgAnalysisConfig *config = &burst->config;
    const unsigned margin = WaveletMargin(config);
    if (!PrepareWavelet(analysis, burst, margin)) {
        return 0;
    }
    snapshot->waveletMargin = margin;
    const unsigned points = config->waveletPairs;
    const TNgSearchFftMode mode = config->waveletFftMode;
    const double inverseFullScaleSquared = 1.0 / ((double)adcLimit * adcLimit);
    TNgComplex *spectrum = analysis->waveletScratch;
    TNgComplex *work = spectrum + points;
    NgSearchLoadNative(spectrum, input, 0, points, 0);
    NgSearchFftExecuteMode(analysis->waveletPlan, spectrum, 0, mode);
    const unsigned intervals = config->waveletTimes - 1;
    const unsigned span = points - 1 - 2 * margin;
    for (unsigned scaleIndex = 0; scaleIndex < config->waveletScales; ++scaleIndex) {
        if (!BurstCurrent(analysis, burst)) {
            return 0;
        }
        NgSearchMultiply(work, spectrum, analysis->waveletKernels + (size_t)scaleIndex * points, points);
        NgSearchFftExecuteMode(analysis->waveletPlan, work, 1, mode);
        for (unsigned timeIndex = 0; timeIndex < config->waveletTimes; ++timeIndex) {
            const unsigned center = margin + (timeIndex * span + intervals / 2) / intervals;
            const TNgComplex value = work[center];
            const double power =
                ((double)value.i * value.i + (double)value.q * value.q) * inverseFullScaleSquared;
            snapshot->waveletDbfs[timeIndex][scaleIndex] =
                (float)(10.0 * log10(fmax(1e-10, power)));
        }
    }
    return 1;
}

/** Publish the sample-side fast path while holding the analysis mutex. */
static void UpdateInterestHint(TNgAnalysis *analysis)
{
    NgAtomicSet(&analysis->interested, analysis->interestUntil[0] != 0 ||
                                           analysis->interestUntil[1] != 0 ||
                                           analysis->interestUntil[2] != 0);
}

/** @brief Cancel queued/partial work for one lane while holding its publication mutex. */
static void CancelLane(TNgAnalysis *a, unsigned kind)
{
    int k;
    int generation = NgAtomicGet(&a->generation[kind]);
    NgAtomicSet(&a->generation[kind], generation == INT_MAX ? 0 : generation + 1);
    a->filling[kind] = -1;
    a->nextCapture[kind] = 0;
    ++a->continuity[kind];
    if (kind == 2) {
        a->snapshot.waveletSequence = 0;
    }
    for (k = (int)kind * 2; k < (int)kind * 2 + 2; ++k) {
        if (a->buffers[k].state != 3) {
            a->buffers[k].state = 0;
        }
    }
}

/**
 * @brief Calculate one worker-owned diagnostic burst.
 *
 * @details
 * Uses private FFT/window/power workspaces for PSD or exact statistics/histogram for the
 * independent histogram lane. Linear temporal averaging precedes dB conversion. Caller owns
 * Burst until calculation ends and discards results of stale revisions.
 *
 * @param a Diagnostic instance with worker-only DSP workspace.
 * @param b Immutable complete burst leased to the worker.
 * @param s Receives this calculation result for later locked publication.
 * @return Nonzero for a complete current observation; zero for cancellation or invalid input.
 */
static int Calculate(TNgAnalysis *a, const TNgBurst *b, TNgAnalysisSnapshot *s)
{
    const TNgAnalysisConfig *c = &b->config;
    size_t n = c->fftSize;
    const unsigned zoomFactor = b->kind == 0 ? c->zoomFactor : 1;
    const double spectrumRate = (double)a->sampleRate / zoomFactor;
    const TNgSearchFftMode fftMode = c->fftMode;
    const int zoomed = zoomFactor > 1;
    const int scaled = fftMode == NG_SEARCH_FFT_INTEGER_SCALED;
    size_t k;
    size_t j;
    unsigned f;
    double gain = 0;
    double energy = 0;
    double start = NgMonotonicSeconds();
    TNgError error = {{0}};
    TNgIqView native = {0};
    int removedDc[2];
    int source = b->kind ? c->histogramPre : c->spectrumPre;
    int fftAttenuated = 0;
    unsigned scaledWindowShift = 15;
    int adcLimit = b->format == NG_FORMAT_CI16       ? 32768
                   : b->format == NG_FORMAT_SC16_Q11 ? 2048
                                                     : 128;
    int fftScale = b->format == NG_FORMAT_CI16 ? 1 : b->format == NG_FORMAT_SC16_Q11 ? 8 : 128;
    if (BurstCurrent(a, b) == 0) {
        return 0;
    }
    native.samples = (const TNgIq8 *)(const void *)b->samples;
    const int large = b->required > NG_ANALYSIS_PAIRS;
    int32_t *centered = large ? a->largeSpectrum->centered : a->centered;
    TNgComplex *zoomOutput = large ? a->largeSpectrum->retained : a->zoomOutput;
    native.format = b->format;
    native.meta.count = b->count;
    if (b->kind == 2) {
        s->waveletEpoch = b->epoch;
        s->waveletFirst = b->first;
        s->sampleRateHz = a->sampleRate;
        s->revision = b->revision;
        return CalculateWavelet(a, b, &native, s, adcLimit);
    }
    if (!a->dcKnown[source] || a->dcFormat[source] != b->format) {
        if (NgIqCenterBlock(&native, centered, removedDc, &error) != NG_OK ||
            BurstCurrent(a, b) == 0) {
            return 0;
        }
        a->dcOffset[source][0] = removedDc[0];
        a->dcOffset[source][1] = removedDc[1];
        a->dcFormat[source] = b->format;
        a->dcEstimatePairs[source] = (uint32_t)b->count;
        a->dcKnown[source] = 1;
    } else {
        removedDc[0] = a->dcOffset[source][0];
        removedDc[1] = a->dcOffset[source][1];
        if (NgIqSubtractDc(&native, centered, removedDc, &error) != NG_OK ||
            BurstCurrent(a, b) == 0) {
            return 0;
        }
    }
    memset(s, 0, sizeof(*s));
    s->histogramMin = -adcLimit;
    s->histogramMax = adcLimit - 1;
    s->sampleFormat = b->format;
    s->revision = b->revision;
    s->epoch = b->epoch;
    s->firstSample = b->first;
    s->observedPairs = b->count;
    s->sampleRateHz = a->sampleRate;
    s->fftSize = n;
    s->config = *c;
    s->capturedSeconds = b->captured;
    if (b->kind == 1) {
        int64_t sums[2] = {0, 0};
        uint64_t squares[2] = {0, 0};
        unsigned rawClipping[2] = {0, 0};
        const int offsetMagnitudeI = abs(removedDc[0]);
        const int offsetMagnitudeQ = abs(removedDc[1]);
        /* The ADC limit is positive and each offset magnitude is nonnegative. */
        const unsigned adcLimitWithDc =
            (unsigned)(adcLimit +
                       (offsetMagnitudeI > offsetMagnitudeQ ? offsetMagnitudeI : offsetMagnitudeQ));
        /* Pad the fixed ADC range so each bin contains the same number of integer levels. */
        const unsigned halfBins = c->histogramBins / 2;
        const unsigned levelsPerBin = (adcLimitWithDc + halfBins - 1) / halfBins;
        const int histogramLimit = (int)(levelsPerBin * halfBins);
        TNgComponentStats *stats[2] = {&s->statsI, &s->statsQ};
        s->histogramBins = c->histogramBins;
        s->histogramCount = (uint32_t)c->histogramPairs;
        s->histogramFirst = b->first;
        s->histogramEpoch = b->epoch;
        s->statsI.min = s->statsQ.min = 2 * adcLimit;
        s->statsI.max = s->statsQ.max = -2 * adcLimit;
        for (k = 0; k < c->histogramPairs; ++k) {
            if (k % 1024 == 0 && BurstCurrent(a, b) == 0) {
                return 0;
            }
            for (j = 0; j < 2; ++j) {
                int v = a->centered[2 * k + j];
                int raw = v + removedDc[j];
                sums[j] += v;
                squares[j] += (uint64_t)((int64_t)v * v);
                if (v < stats[j]->min) {
                    stats[j]->min = v;
                }
                if (v > stats[j]->max) {
                    stats[j]->max = v;
                }
                stats[j]->zeros += v == 0;
                rawClipping[j] += (unsigned)(raw == -adcLimit || raw == adcLimit - 1);
            }
        }
        s->histogramMin = -histogramLimit;
        s->histogramMax = histogramLimit - 1;
        for (k = 0; k < c->histogramPairs; ++k) {
            if (k % 1024 == 0 && BurstCurrent(a, b) == 0) {
                return 0;
            }
            ++s->histogramI[(unsigned)(a->centered[2 * k] + histogramLimit) / levelsPerBin];
            ++s->histogramQ[(unsigned)(a->centered[2 * k + 1] + histogramLimit) / levelsPerBin];
        }
        for (j = 0; j < 2; ++j) {
            double power = (double)squares[j] / (double)c->histogramPairs;
            stats[j]->mean = (double)sums[j] / (double)c->histogramPairs;
            stats[j]->rms = sqrt(power);
            stats[j]->std = sqrt(fmax(0, power - stats[j]->mean * stats[j]->mean));
            stats[j]->clipping = rawClipping[j];
        }
        s->dcMagnitude = hypot(s->statsI.mean, s->statsQ.mean);
        s->removedDcI = removedDc[0];
        s->removedDcQ = removedDc[1];
        s->dcEstimatePairs = a->dcEstimatePairs[source];
        s->clippedI = s->statsI.clipping;
        s->clippedQ = s->statsQ.clipping;
        s->histogramSeconds = NgMonotonicSeconds();
    }
    if (b->kind == 0) {
        if (scaled && a->plan == NULL && NgFftCreate(NG_FFT_MAX_SIZE, &a->plan, &error) != NG_OK) {
            return 0;
        }
        if (!scaled && a->searchPlanSize != n) {
            NgSearchFftDestroy(a->searchPlan);
            a->searchPlan = NULL;
            a->searchPlanSize = 0;
            if (NgSearchFftCreate(n, &a->searchPlan, &error) != NG_OK) {
                return 0;
            }
            a->searchPlanSize = n;
        }
        if (!zoomed) {
            int32_t peakComponent = 0;
            for (size_t componentIndex = 0; componentIndex < 2 * b->count; ++componentIndex) {
                if (componentIndex % 2048 == 0 && BurstCurrent(a, b) == 0) {
                    return 0;
                }
                const int32_t magnitude = abs(a->centered[componentIndex]);
                if (magnitude > peakComponent) {
                    peakComponent = magnitude;
                }
                if (!scaled && peakComponent > adcLimit) {
                    fftAttenuated = 1;
                    break;
                }
            }
            /* Choose one binary gain for all Welch segments. The largest centered
             * component sets Q14 headroom, including excursions beyond ADC full scale. */
            if (scaled && peakComponent > 0) {
                while (peakComponent > 16384) {
                    peakComponent = (peakComponent + 1) / 2;
                    ++scaledWindowShift;
                }
                while (peakComponent <= 8192) {
                    peakComponent *= 2;
                    --scaledWindowShift;
                }
            }
        }
        /* Window/twiddle initialization is outside the FFT sample arithmetic.
         * Recomputed per burst here only if its shape/size changes (worker cache). */
        static const double pi2 = 6.2831853071795864769;
        if (a->cachedSize != n || a->cachedWindow != c->window) {
            /* Cancellation can leave coefficients partially overwritten. */
            a->cachedSize = 0;
            for (k = 0; k < n; ++k) {
                double x = pi2 * (double)k / (double)n;
                double w = 1;
                if (k % 1024 == 0 && BurstCurrent(a, b) == 0) {
                    return 0;
                }
                if (c->window == NG_WINDOW_HANN) {
                    w = 0.5 - 0.5 * cos(x);
                } else if (c->window == NG_WINDOW_HAMMING) {
                    w = 0.54 - 0.46 * cos(x);
                } else if (c->window == NG_WINDOW_BLACKMAN) {
                    w = 0.42 - 0.5 * cos(x) + 0.08 * cos(2 * x);
                } else if (c->window == NG_WINDOW_BLACKMAN_HARRIS) {
                    w = 0.35875 - 0.48829 * cos(x) + 0.14128 * cos(2 * x) - 0.01168 * cos(3 * x);
                }
                a->window[k] = (int32_t)lround(w * 32768);
                gain += a->window[k];
                energy += (double)a->window[k] * a->window[k] / (32768.0 * 32768.0);
            }
            a->cachedGain = gain / (32768 * (double)n);
            a->cachedEnergy = energy;
            a->cachedSize = n;
            a->cachedWindow = c->window;
        }
        float zoomQ14Gain = 1;
        if (zoomed) {
            float peakComponent = 0;
            NgZoomPrepare(&a->zoom, a->sampleRate, c->zoomOffsetHz, zoomFactor);
            const size_t retained = (b->count - NG_ZOOM_TAPS(zoomFactor)) / zoomFactor + 1;
            double phaseI = 1, phaseQ = 0;
            for (size_t sampleIndex = 0; sampleIndex < retained; ++sampleIndex) {
                if (sampleIndex % 128 == 0 && !BurstCurrent(a, b)) {
                    return 0;
                }
                zoomOutput[sampleIndex] =
                    NgZoomSample(&a->zoom, centered + 2 * sampleIndex * zoomFactor, phaseI, phaseQ);
                if (scaled) {
                    const TNgComplex sample = zoomOutput[sampleIndex];
                    const float inPhase = fabsf(sample.i), quadrature = fabsf(sample.q);
                    if (inPhase > peakComponent) {
                        peakComponent = inPhase;
                    }
                    if (quadrature > peakComponent) {
                        peakComponent = quadrature;
                    }
                }
                double nextI = phaseI * a->zoom.stepI - phaseQ * a->zoom.stepQ;
                phaseQ = phaseQ * a->zoom.stepI + phaseI * a->zoom.stepQ;
                phaseI = nextI;
            }
            if (scaled && peakComponent > 0) {
                zoomQ14Gain = 16384.0f / fmaxf(peakComponent, 1.0f / 32768.0f);
            }
        }
        gain = a->cachedGain;
        if (scaled) {
            memset(a->power, 0, n * sizeof(a->power[0]));
        } else {
            memset(a->alternatePower, 0, n * sizeof(a->alternatePower[0]));
        }
        for (f = 0; f < c->averages; ++f) {
            size_t offset = f * (n * (100 - c->overlapPercent) / 100);
            if (BurstCurrent(a, b) == 0) {
                return 0;
            }
            if (scaled && zoomed) {
                NgZoomWindowQ14(a->input, zoomOutput + offset, a->window, n,
                                zoomQ14Gain / 32768.0f);
            } else if (scaled) {
                for (size_t sampleIndex = 0; sampleIndex < n; ++sampleIndex) {
                    const size_t componentIndex = 2 * (offset + sampleIndex);
                    const int32_t weight = a->window[sampleIndex];
                    a->input[2 * sampleIndex] = (int16_t)NgRoundPowerOfTwo(
                        a->centered[componentIndex] * weight, scaledWindowShift);
                    a->input[2 * sampleIndex + 1] = (int16_t)NgRoundPowerOfTwo(
                        a->centered[componentIndex + 1] * weight, scaledWindowShift);
                }
            }
            if (BurstCurrent(a, b) == 0) {
                return 0;
            }
            if (scaled) {
                if (NgFftExecuteRounded(a->plan, n, a->input, a->output, &error) != NG_OK) {
                    return 0;
                }
                NgPowerAccumulate(a->output, a->power, n);
            } else {
                /* Preserve the centered/windowed input before int16 narrowing. */
                double scale = (double)fftScale * (b->format == NG_FORMAT_CI16 ? 0.5 : 1.0) *
                               (fftAttenuated ? 0.5 : 1.0) / 32768.0;
                if (zoomed) {
                    NgZoomWindow(a->alternateInput, zoomOutput + offset, a->window, n,
                                 1.0f / 32768.0f);
                } else {
                    for (k = 0; k < n; ++k) {
                        a->alternateInput[k].i =
                            (float)((double)a->centered[2 * (offset + k)] * scale * a->window[k]);
                        a->alternateInput[k].q = (float)((double)a->centered[2 * (offset + k) + 1] *
                                                         scale * a->window[k]);
                    }
                }
                NgSearchFftExecuteMode(a->searchPlan, a->alternateInput, 0, fftMode);
                if (zoomed) {
                    NgSearchAccumulatePower(a->alternatePower, a->alternateInput, n);
                } else {
                    for (k = 0; k < n; ++k) {
                        double i = a->alternateInput[k].i, q = a->alternateInput[k].q;
                        a->alternatePower[k] += (i * i + q * q) / ((double)n * (double)n);
                    }
                }
            }
        }
        s->enbwHz = spectrumRate * a->cachedEnergy / ((double)n * (double)n * gain * gain);
        if (a->temporalRevision != b->revision || a->temporalEpoch != b->epoch ||
            a->temporalContinuity != b->continuity) {
            a->temporalCount = a->temporalIndex = 0;
            a->temporalRevision = b->revision;
            a->temporalEpoch = b->epoch;
            a->temporalContinuity = b->continuity;
        }
        /* Q14 butterflies already divide by N. Float and precise return unscaled bins.
         * Undo the zoom input gain in power and retain the same ADC full-scale reference. */
        const double zoomFullScale = scaled ? (double)zoomQ14Gain * adcLimit : (double)n * adcLimit;
        const double normalization = (double)c->averages * gain * gain;
        const double fullBandFullScale = scaled
                                             ? ldexp((double)adcLimit, 15 - (int)scaledWindowShift)
                                             : (fftAttenuated ? 8192.0 : 16384.0);
        double zoomPowerScale = zoomed ? 1.0 / (normalization * zoomFullScale * zoomFullScale) : 0;
        if (zoomed && c->density != 0) {
            zoomPowerScale /= s->enbwHz;
        }
        for (k = 0; k < n; ++k) {
            const double power = scaled ? (double)a->power[k] : a->alternatePower[k];
            double value;
            if (zoomed) {
                value = power * zoomPowerScale;
            } else {
                value = power / (normalization * fullBandFullScale * fullBandFullScale);
                if (c->density != 0) {
                    value /= s->enbwHz;
                }
            }
            if (c->temporal == NG_TEMPORAL_MEAN) {
                a->history[a->temporalIndex][k] = value;
                value = 0;
                for (j = 0; j < c->temporalFrames && j <= a->temporalCount; ++j) {
                    value += a->history[j][k];
                }
                value /=
                    a->temporalCount < c->temporalFrames ? a->temporalCount + 1 : c->temporalFrames;
            } else if (c->temporal == NG_TEMPORAL_EMA && a->temporalCount != 0) {
                value = c->smoothingAlpha * value + (1 - c->smoothingAlpha) * a->smoothed[k];
            }
            a->smoothed[k] = value;
        }
        if (a->temporalCount < c->temporalFrames) {
            ++a->temporalCount;
        }
        a->temporalIndex = (a->temporalIndex + 1) % c->temporalFrames;
        s->spectrumRemovedDcI = removedDc[0];
        s->spectrumRemovedDcQ = removedDc[1];
        s->spectrumDcEstimatePairs = a->dcEstimatePairs[source];
        s->spectrumBins = n < NG_ANALYSIS_BINS ? n : NG_ANALYSIS_BINS;
        s->binHz = spectrumRate / (double)n;
        s->peakHz = zoomFactor > 1 ? c->zoomOffsetHz : 0;
        s->peakDbfs = -200;
        for (k = 0; k < s->spectrumBins; ++k) {
            double peak = 0;
            size_t peakIndex = 0;
            size_t group = n / s->spectrumBins;
            for (j = 0; j < group; ++j) {
                size_t shifted = k * group + j;
                size_t index = (shifted + n / 2) % n;
                if (a->smoothed[index] >= peak) {
                    peak = a->smoothed[index];
                    peakIndex = shifted;
                }
            }
            s->spectrumDbfs[k] = peak > 0 ? fmax(-200, 10 * log10(peak)) : -200;
            /* Quantize once, before publication; telemetry must not alter the payload. */
            s->spectrumDbfs[k] = floor(s->spectrumDbfs[k] * 1000 + 0.5) / 1000;
            if (s->spectrumDbfs[k] > s->peakDbfs) {
                s->peakDbfs = s->spectrumDbfs[k];
                s->peakHz = ((double)peakIndex - (double)n / 2) * s->binHz +
                            (zoomFactor > 1 ? c->zoomOffsetHz : 0);
            }
        }
    }
    s->producedSeconds = NgMonotonicSeconds();
    NgPsdCheck(s->spectrumDbfs, s->spectrumBins, &s->integrity);
    s->computeMs = (NgMonotonicSeconds() - start) * 1000;
    return BurstCurrent(a, b);
}

/**
 * @brief Process newest ready diagnostic bursts and publish copied snapshots.
 *
 * @details
 * Waits on the ready predicate under mutex; calculation runs outside that mutex. Ready slots
 * become worker-owned until completion. Discards obsolete revisions and stops when requested.
 *
 * @param context Diagnostic instance valid until this thread is joined.
 */
static void Worker(void *context)
{
    NgThreadSchedulingPriority(-1);
    TNgAnalysis *a = context;
    TNgAnalysisSnapshot *s = &a->workResult;
    while (NgAtomicGet(&a->stop) == 0) {
        int index = -1;
        int k;
        int calculated;
        double now;
        NgMutexLock(&a->mutex);
        now = NgMonotonicSeconds();
        for (k = 0; k < 3; ++k) {
            if (a->interestUntil[k] != 0 && now > a->interestUntil[k]) {
                a->interestUntil[k] = 0;
                CancelLane(a, (unsigned)k);
                UpdateInterestHint(a);
            }
        }
        for (k = 0; k < 6; ++k) {
            if (a->buffers[k].state == 2 &&
                (NgAtomicGet(&a->paused) || a->buffers[k].revision != a->revision ||
                 now > a->interestUntil[a->buffers[k].kind])) {
                a->buffers[k].state = 0;
            }
            if (a->buffers[k].state == 2 &&
                (index < 0 || a->buffers[k].captured > a->buffers[index].captured)) {
                index = k;
            }
        }
        /* Latest-ready wins; stale diagnostics never form a producer backlog. */
        if (index >= 0) {
            for (k = 0; k < 6; ++k) {
                if (k != index && a->buffers[k].state == 2 &&
                    a->buffers[k].kind == a->buffers[index].kind) {
                    a->buffers[k].state = 0;
                    ++a->skipped;
                }
            }
        }
        if (index >= 0) {
            a->buffers[index].state = 3;
        }
        if (index < 0 && NgAtomicGet(&a->stop) == 0) {
            /* Producers and shutdown signal this condition; dormant plots need no polling. */
            NgConditionWait(&a->ready, &a->mutex, UINT_MAX);
        }
        NgMutexUnlock(&a->mutex);
        if (index < 0) {
            continue;
        }
        calculated = Calculate(a, &a->buffers[index], s);
        NgMutexLock(&a->mutex);
        if (calculated != 0 && BurstCurrent(a, &a->buffers[index]) != 0 &&
            s->revision == a->revision &&
            NgMonotonicSeconds() <= a->interestUntil[a->buffers[index].kind]) {
            s->sequence = ++a->sequence;
            s->skippedBursts = a->skipped;
            TNgAnalysisSnapshot *d = &a->snapshot;
            if (a->buffers[index].kind == 0) {
                d->psdSequence++;
                d->spectrumBins = s->spectrumBins;
                memcpy(d->spectrumDbfs, s->spectrumDbfs, sizeof(d->spectrumDbfs));
                d->integrity = s->integrity;
                d->producedSeconds = s->producedSeconds;
                d->epoch = s->epoch;
                d->firstSample = s->firstSample;
                d->observedPairs = s->observedPairs;
                d->spectrumRemovedDcI = s->spectrumRemovedDcI;
                d->spectrumRemovedDcQ = s->spectrumRemovedDcQ;
                d->spectrumDcEstimatePairs = s->spectrumDcEstimatePairs;
                d->fftSize = s->fftSize;
                d->binHz = s->binHz;
                d->enbwHz = s->enbwHz;
                d->peakHz = s->peakHz;
                d->peakDbfs = s->peakDbfs;
                d->capturedSeconds = s->capturedSeconds;
            } else if (a->buffers[index].kind == 2) {
                d->waveletSequence = s->sequence;
                d->waveletFirst = s->waveletFirst;
                d->waveletEpoch = s->waveletEpoch;
                d->waveletMargin = s->waveletMargin;
                d->sampleRateHz = s->sampleRateHz;
                memcpy(d->waveletDbfs, s->waveletDbfs, sizeof(d->waveletDbfs));
                a->buffers[index].state = 0;
                NgConditionSignal(&a->ready);
                NgMutexUnlock(&a->mutex);
                continue;
            } else {
                d->histogramSequence++;
                d->histogramFirst = s->histogramFirst;
                d->histogramEpoch = s->histogramEpoch;
                d->histogramSeconds = s->histogramSeconds;
                d->histogramBins = s->histogramBins;
                d->histogramMin = s->histogramMin;
                d->histogramMax = s->histogramMax;
                d->histogramCount = s->histogramCount;
                memcpy(d->histogramI, s->histogramI, sizeof(d->histogramI));
                memcpy(d->histogramQ, s->histogramQ, sizeof(d->histogramQ));
                d->statsI = s->statsI;
                d->statsQ = s->statsQ;
                d->dcMagnitude = s->dcMagnitude;
                d->removedDcI = s->removedDcI;
                d->removedDcQ = s->removedDcQ;
                d->dcEstimatePairs = s->dcEstimatePairs;
                d->clippedI = s->clippedI;
                d->clippedQ = s->clippedQ;
            }
            d->sequence = s->sequence;
            d->revision = s->revision;
            d->config = s->config;
            d->sampleRateHz = s->sampleRateHz;
            d->sampleFormat = s->sampleFormat;
            d->computeMs = s->computeMs;
            d->skippedBursts = s->skippedBursts;
        }
        a->buffers[index].state = 0;
        NgConditionSignal(&a->ready);
        NgMutexUnlock(&a->mutex);
    }
}

/**
 * @brief Create the bounded diagnostic worker and its private workspaces.
 *
 * @details
 * One sample producer may submit pre/post views. A worker processes independent PSD and
 * histogram bursts; it never retains frontend/ring pointers. The caller owns the instance
 * until NgAnalysisDestroy.
 *
 * Parameter sampleRate: Nominal complex sample rate in pairs per second; positive.
 * Parameter config: Validated diagnostic settings.
 * Parameter out: Receives caller-owned worker instance on success.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for settings, allocation or thread errors.
 */
int NgAnalysisCreate(uint32_t sampleRate, const TNgAnalysisConfig *config, TNgAnalysis **out,
                     TNgError *error)
{
    TNgAnalysis *a;
    if (out == NULL || sampleRate == 0 || NgAnalysisValidate(config, error) != NG_OK ||
        NgAnalysisValidateBand(config, sampleRate, error) != NG_OK) {
        return NG_ERROR;
    }
    *out = NULL;
    a = calloc(1, sizeof(*a));
    if (a == NULL) {
        return NgFail(error, "Cannot allocate analysis workspaces");
    }
    if (NgMutexInit(&a->mutex) != 0) {
        free(a);
        return NgFail(error, "Cannot initialize analysis lock");
    }
    if (NgConditionInit(&a->ready) != 0) {
        NgMutexDestroy(&a->mutex);
        free(a);
        return NgFail(error, "Cannot initialize analysis wakeup");
    }
    if (NgWaterfallHistoryCreate(&a->waterfallHistory, error) != NG_OK) {
        NgConditionDestroy(&a->ready);
        NgMutexDestroy(&a->mutex);
        free(a);
        return NG_ERROR;
    }
    if (ReserveSpectrum(a, config, error) != NG_OK) {
        NgWaterfallHistoryDestroy(a->waterfallHistory);
        NgConditionDestroy(&a->ready);
        NgMutexDestroy(&a->mutex);
        free(a);
        return NG_ERROR;
    }
    a->interestUntil[0] = a->interestUntil[1] = 1e100; /* Library consumers default active. */
    UpdateInterestHint(a);
    a->sampleRate = sampleRate;
    a->config = *config;
    a->revision = 1;
    a->snapshot.revision = a->revision;
    a->snapshot.config = *config;
    a->filling[0] = a->filling[1] = a->filling[2] = -1;
    if (NgThreadStart(&a->thread, Worker, a) != 0) {
        NgWaterfallHistoryDestroy(a->waterfallHistory);
        NgFftDestroy(a->plan);
        NgSearchFftDestroy(a->searchPlan);
        free(a->largeSpectrum);
        NgConditionDestroy(&a->ready);
        NgMutexDestroy(&a->mutex);
        free(a);
        return NgFail(error, "Cannot start analysis thread");
    }
    *out = a;
    return NG_OK;
}

/**
 * @brief Stop, join and release the diagnostic worker.
 *
 * @details
 * The sample producer must stop submitting first. May wait for the current calculation to
 * complete. A NULL worker is accepted.
 *
 * Parameter analysis: Diagnostic instance to destroy.
 */
void NgAnalysisDestroy(TNgAnalysis *analysis)
{
    if (analysis != NULL) {
        NgAtomicSet(&analysis->stop, 1);
        NgMutexLock(&analysis->mutex);
        NgConditionSignal(&analysis->ready);
        NgMutexUnlock(&analysis->mutex);
        NgThreadJoin(analysis->thread);
        NgWaterfallHistoryDestroy(analysis->waterfallHistory);
        NgFftDestroy(analysis->plan);
        NgSearchFftDestroy(analysis->searchPlan);
        NgSearchFftDestroy(analysis->waveletPlan);
        free(analysis->waveletKernels);
        free(analysis->waveletScratch);
        free(analysis->largeSpectrum);
        NgConditionDestroy(&analysis->ready);
        NgMutexDestroy(&analysis->mutex);
        free(analysis);
    }
}

/**
 * @brief Publish new diagnostic settings and invalidate older results.
 *
 * @details
 * Thread-safe with the producer and worker. A new revision discards partial/obsolete bursts
 * and resets temporal accumulation when the worker observes it. Config is copied; the caller
 * need not retain it.
 *
 * Parameter analysis: Live diagnostic worker.
 * Parameter config: New validated settings.
 * Parameter error: Optional error destination.
 *
 * Result: NG_OK on success; NG_ERROR for invalid settings.
 */
int NgAnalysisConfigure(TNgAnalysis *analysis, const TNgAnalysisConfig *config, TNgError *error)
{
    if (NgAnalysisValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    NgMutexLock(&analysis->mutex);
    if (ReserveSpectrum(analysis, config, error) != NG_OK) {
        NgMutexUnlock(&analysis->mutex);
        return NG_ERROR;
    }
    analysis->config = *config;
    ++analysis->revision;
    CancelLane(analysis, 0);
    CancelLane(analysis, 1);
    CancelLane(analysis, 2);
    memset(&analysis->snapshot, 0, sizeof(analysis->snapshot));
    analysis->snapshot.revision = analysis->revision;
    analysis->snapshot.config = *config;
    NgMutexUnlock(&analysis->mutex);
    return NG_OK;
}

/**
 * @brief Renew independent diagnostic consumer-interest deadlines.
 *
 * @details
 * Updates selected lane deadlines under the observer mutex. Mask bit 1 selects PSD and bit 2
 * histogram; expired/zero deadlines discard pending observations and cancel active work
 * between bounded calculation stages. Renewing an expired lane starts a fresh observation.
 * Does not alter receiver dispatch.
 *
 * Parameter analysis: Live diagnostic worker.
 * Parameter mask: Interest mask: 1 PSD, 2 histogram, 4 wavelet input.
 * Parameter expiresSeconds: Absolute monotonic deadline in seconds; zero deactivates selected
 * lanes.
 */
void NgAnalysisInterest(TNgAnalysis *analysis, unsigned mask, double expiresSeconds)
{
    unsigned kind;
    double now;
    if (analysis == NULL) {
        return;
    }
    NgMutexLock(&analysis->mutex);
    now = NgMonotonicSeconds();
    const double deadline = expiresSeconds > now ? expiresSeconds : 0;
    for (kind = 0; kind < 3; ++kind) {
        const double previous = analysis->interestUntil[kind];
        if ((mask & (1u << kind)) && deadline != previous) {
            if (deadline == 0 || previous <= now) {
                CancelLane(analysis, kind);
            }
            analysis->interestUntil[kind] = deadline;
        }
    }
    UpdateInterestHint(analysis);
    NgMutexUnlock(&analysis->mutex);
}

/** Apply the lane selection and the consumer deadlines in one locked operation. */
void NgAnalysisSetLeasedLanes(TNgAnalysis *analysis, unsigned mask, const double deadlines[3])
{
    if (analysis == NULL) {
        return;
    }
    NgMutexLock(&analysis->mutex);
    const double now = NgMonotonicSeconds();
    for (unsigned kind = 0; kind < 3; ++kind) {
        const double deadline = (mask & (1u << kind)) ? (deadlines ? deadlines[kind] : 1e100) : 0;
        if (deadline <= now || analysis->interestUntil[kind] <= now) {
            CancelLane(analysis, kind);
        }
        analysis->interestUntil[kind] = deadline > now ? deadline : 0;
    }
    UpdateInterestHint(analysis);
    for (unsigned index = 0; index < 6; ++index) {
        while ((mask & (1u << (index / 2))) == 0 && analysis->buffers[index].state == 3) {
            NgConditionWait(&analysis->ready, &analysis->mutex, UINT_MAX);
        }
    }
    if ((mask & 1u) == 0) {
        analysis->snapshot.spectrumBins = 0;
    }
    if ((mask & 2u) == 0) {
        analysis->snapshot.histogramBins = 0;
    }
    NgMutexUnlock(&analysis->mutex);
}

/**
 * @brief Offer pre- or post-conditioning samples without waiting for diagnostics.
 *
 * @details
 * Single producer only. A try-lock protects bounded copies into private bursts; analysis busy
 * observer skips this block. No FFT or I/O runs here. Indices detect any later discontinuity.
 * Never retain the sample pointer.
 *
 * Parameter analysis: Live diagnostic worker; NULL disables the tap.
 * Parameter view: Borrowed nonempty native integer IQ view valid for the duration of this call.
 * Parameter preConditioning: 1 for pre-conditioning, 0 for post-conditioning.
 *
 * Result: NG_OK for an offered/inactive/null/empty tap; NG_FULL when the try-lock is
 * contended. Valid nonempty views must provide sample storage.
 */
void NgAnalysisPause(TNgAnalysis *analysis, int paused)
{
    if (!analysis || NgAtomicGet(&analysis->paused) == (paused != 0)) {
        return;
    }
    if (paused) {
        NgAtomicSet(&analysis->paused, 1);
    }
    if (NgMutexTryLock(&analysis->mutex)) {
        CancelLane(analysis, 0);
        CancelLane(analysis, 1);
        CancelLane(analysis, 2);
        NgAtomicSet(&analysis->paused, paused != 0);
        NgConditionSignal(&analysis->ready);
        NgMutexUnlock(&analysis->mutex);
    }
}

/** Apply explicit lanes for callers without consumer leases. */
void NgAnalysisSetLanes(TNgAnalysis *analysis, unsigned mask)
{
    NgAnalysisSetLeasedLanes(analysis, mask, NULL);
}

/** Read the interest hint through the atomic sample-side fast path. */
int NgAnalysisHasInterest(TNgAnalysis *analysis)
{
    return analysis && NgAtomicGet(&analysis->interested);
}

int NgAnalysisSubmitAt(TNgAnalysis *analysis, const TNgIqView *view, int preConditioning)
{
    int kind;
    double now;
    if (analysis == NULL || view == NULL || view->meta.count == 0) {
        return NG_OK;
    }
    if (NgAtomicGet(&analysis->paused)) {
        return NG_OK;
    }
    if (view->samples == NULL || NgSampleBytes(view->format) == 0) {
        return NG_ERROR;
    }
    if (NgMutexTryLock(&analysis->mutex) == 0) {
        int count = NgAtomicGet(&analysis->contention);
        if (count < INT_MAX) {
            NgAtomicSet(&analysis->contention, count + 1);
        }
        return NG_FULL;
    }
    analysis->offered = 1;
    now = NgMonotonicSeconds();
    for (kind = 0; kind < 3; ++kind) {
        TNgBurst *b;
        size_t copy;
        int k;
        int start = kind * 2;
        int enabled = kind == 2   ? 1
                      : kind == 1 ? analysis->config.histogramEnabled
                                  : analysis->config.spectrumEnabled;
        int source = kind == 2   ? 0
                     : kind == 1 ? analysis->config.histogramPre
                                 : analysis->config.spectrumPre;
        if (analysis->interestUntil[kind] != 0 && now > analysis->interestUntil[kind]) {
            analysis->interestUntil[kind] = 0;
            CancelLane(analysis, (unsigned)kind);
            UpdateInterestHint(analysis);
        }
        if (enabled == 0 || source != preConditioning || analysis->interestUntil[kind] == 0) {
            continue;
        }
        if (((view->meta.flags) & (NG_BLOCK_GAP)) != 0) {
            ++analysis->continuity[kind];
        }
        if (analysis->filling[kind] >= 0) {
            b = &analysis->buffers[analysis->filling[kind]];
            if (((view->meta.flags) & (NG_BLOCK_GAP)) != 0 || b->epoch != view->meta.epoch ||
                b->first + b->count != view->meta.firstSample || b->format != view->format) {
                b->state = 0;
                analysis->filling[kind] = -1;
                ++analysis->continuity[kind];
                ++analysis->skipped;
                analysis->nextCapture[kind] = 0;
            }
        }
        if (analysis->filling[kind] < 0) {
            if (now < analysis->nextCapture[kind]) {
                continue;
            }
            for (k = start; k < start + 2; ++k) {
                if (analysis->buffers[k].state == 0) {
                    analysis->filling[kind] = k;
                    break;
                }
            }
            analysis->nextCapture[kind] =
                now + 1.0 / (kind == 2   ? analysis->config.waveletRate
                             : kind == 1 ? analysis->config.histogramUpdateHz
                                         : analysis->config.updateHz);
            if (analysis->filling[kind] < 0) {
                ++analysis->skipped;
                continue;
            }
            b = &analysis->buffers[analysis->filling[kind]];
            b->state = 1;
            b->kind = kind;
            b->format = view->format;
            b->count = 0;
            b->required = Required(&analysis->config, kind);
            b->samples = b->required > NG_ANALYSIS_PAIRS
                             ? analysis->largeSpectrum->native[analysis->filling[kind]]
                             : b->data.native;
            b->config = analysis->config;
            b->revision = analysis->revision;
            b->first = view->meta.firstSample;
            b->epoch = view->meta.epoch;
            b->captured = now;
            b->continuity = analysis->continuity[kind];
            b->generation = NgAtomicGet(&analysis->generation[kind]);
        }
        b = &analysis->buffers[analysis->filling[kind]];
        copy = b->required - b->count;
        if (copy > view->meta.count) {
            copy = view->meta.count;
        }
        memcpy(b->samples + b->count * NgSampleBytes(view->format), view->samples,
               copy * NgSampleBytes(view->format));
        b->count += copy;
        if (b->count == b->required) {
            b->state = 2;
            analysis->filling[kind] = -1;
            NgConditionSignal(&analysis->ready);
        }
    }
    NgMutexUnlock(&analysis->mutex);
    return NG_OK;
}

/**
 * @brief Offer post-conditioning samples using the compatibility convenience wrapper.
 *
 * @details
 * Calls NgAnalysisSubmitAt with post-conditioning and ignores its status. Use the status-
 * returning entry point when contention needs to be observed.
 *
 * Parameter analysis: Live diagnostic worker, or NULL for analysis disabled tap.
 * Parameter view: Borrowed native integer IQ input view.
 */
void NgAnalysisSubmit(TNgAnalysis *analysis, const TNgIqView *view)
{
    NgAnalysisSubmitAt(analysis, view, 0);
}

/**
 * @brief Copy analysis coherent diagnostic snapshot by value.
 *
 * @details
 * Takes the publication mutex briefly. Caller-owned arrays are filled; no borrowed PSD or
 * Burst storage escapes and the result may outlive subsequent publications.
 *
 * Parameter analysis: Live diagnostic worker.
 * Parameter out: Receives complete snapshot including owned PSD and histogram arrays.
 */
void NgAnalysisRead(TNgAnalysis *analysis, TNgAnalysisSnapshot *out)
{
    NgMutexLock(&analysis->mutex);
    *out = analysis->snapshot;
    out->skippedBursts = analysis->skipped;
    out->contentionBlocks = (unsigned)NgAtomicGet(&analysis->contention);
    NgMutexUnlock(&analysis->mutex);
}

/** @brief Set the device-applied nominal sample rate before the first IQ submission.
 * @details Configuration-time operation only; refuses changes after any burst was offered.
 * This is a library-reported nominal rate, not a measured oscillator frequency.
 * Parameter analysis Live newly created diagnostic worker.
 * Parameter sampleRateHz Applied complex pairs/s, positive.
 * Result: NG_OK on update or NG_ERROR if capture has already started.
 */
int NgAnalysisSetSampleRate(TNgAnalysis *analysis, uint32_t sampleRateHz)
{
    int result = NG_OK;
    if (analysis == NULL || sampleRateHz == 0) {
        return NG_ERROR;
    }
    NgMutexLock(&analysis->mutex);
    if (analysis->offered != 0) {
        result = NG_ERROR;
    } else {
        analysis->sampleRate = sampleRateHz;
    }
    NgMutexUnlock(&analysis->mutex);
    return result;
}

int NgAnalysisWaterfallArm(TNgAnalysis *analysis, int enabled, TNgError *error)
{
    return NgWaterfallHistoryArm(analysis->waterfallHistory, analysis->sampleRate, enabled, error);
}

void NgAnalysisWaterfallOffer(TNgAnalysis *analysis, const TNgIqView *view)
{
    if (analysis != NULL) {
        NgWaterfallHistoryOffer(analysis->waterfallHistory, view);
    }
}

int NgAnalysisWaterfallFreeze(TNgAnalysis *analysis, unsigned durationUs, unsigned fftSize,
                              unsigned overlap, TNgWaterfallCapture *capture, TNgError *error)
{
    return NgWaterfallHistoryFreeze(analysis->waterfallHistory, durationUs, fftSize, overlap,
                                    capture, error);
}
