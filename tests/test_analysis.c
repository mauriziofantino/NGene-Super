/** @file test_analysis.c @brief DSP worker, power calibration, histograms and runtime changes. */
#include "ngene/analysis.h"
#include "common/platform/platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x);                                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
static TNgIq8 data[8192];
static TNgAnalysisSnapshot snapshot;

/**
 * @brief Verify wait result behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param a Caller-owned test fixture or output storage used by this helper.
 * @param revision Test parameter controlling this contract scenario.
 */
static void WaitResult(TNgAnalysis *a, uint64_t revision)
{
    unsigned i;
    for (i = 0; i < 2500; ++i) {
        NgAnalysisRead(a, &snapshot);
        if (snapshot.sequence != 0 && snapshot.revision == revision &&
            (snapshot.config.spectrumEnabled == 0 || snapshot.psdSequence != 0) &&
            (snapshot.config.histogramEnabled == 0 || snapshot.histogramSequence != 0)) {
            return;
        }
        NgSleepMs(2);
    }
    fprintf(stderr,
            "Waiting for revision %llu: revision %llu, sequence %llu, PSD %llu, "
            "histogram %llu, enabled %d/%d\n",
            (unsigned long long)revision, (unsigned long long)snapshot.revision,
            (unsigned long long)snapshot.sequence, (unsigned long long)snapshot.psdSequence,
            (unsigned long long)snapshot.histogramSequence, snapshot.config.spectrumEnabled,
            snapshot.config.histogramEnabled);
    CHECK(0);
}

/**
 * @brief Verify submit behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param a Caller-owned test fixture or output storage used by this helper.
 * @param v Read-only test input; retained by the fixture owner.
 * @param pre Test parameter controlling this contract scenario.
 */
static void Submit(TNgAnalysis *a, const TNgIqView *v, int pre)
{
    unsigned k;
    for (k = 0; k < 1000; ++k) {
        if (NgAnalysisSubmitAt(a, v, pre) == NG_OK) {
            return;
        }
        NgSleepMs(1);
    }
    CHECK(0);
}

/** @brief Compare the SIMD FFT-based wavelet result with direct complex correlation. */
static void WaveletCapture(void)
{
    const double tau = 6.28318530717958647692;
    TNgAnalysisConfig config;
    TNgError error = {{0}};
    TNgAnalysis *analysis;
    TNgIqView input = {data, {0}, NG_FORMAT_CI8};
    input.meta.count = NG_WAVELET_PAIRS;
    input.meta.firstSample = 5000;
    input.meta.epoch = 2;
    NgAnalysisDefaults(&config);
    config.spectrumEnabled = config.histogramEnabled = 0;
    CHECK(NgAnalysisCreate(2400000, &config, &analysis, &error) == NG_OK);
    for (int direction = -1; direction <= 1; direction += 2) {
        const double frequency = direction / 64.0;
        for (size_t pairIndex = 0; pairIndex < NG_WAVELET_PAIRS; ++pairIndex) {
            const double phase = tau * frequency * (double)pairIndex;
            data[pairIndex].i = (int8_t)lround(91.0 * cos(phase));
            data[pairIndex].q = (int8_t)lround(91.0 * sin(phase));
        }
        NgAnalysisInterest(analysis, 4, 0);
        Submit(analysis, &input, 0);
        NgAnalysisRead(analysis, &snapshot);
        CHECK(snapshot.waveletSequence == 0);
        NgAnalysisInterest(analysis, 4, NgMonotonicSeconds() + 3.0);
        Submit(analysis, &input, 1);
        NgAnalysisRead(analysis, &snapshot);
        CHECK(snapshot.waveletSequence == 0);
        Submit(analysis, &input, 0);
        for (unsigned pollIndex = 0; pollIndex < 1000; ++pollIndex) {
            NgAnalysisRead(analysis, &snapshot);
            if (snapshot.waveletSequence) {
                break;
            }
            NgSleepMs(1);
        }
        CHECK(snapshot.waveletSequence && snapshot.waveletFirst == input.meta.firstSample &&
              snapshot.waveletEpoch == input.meta.epoch);
        CHECK(snapshot.psdSequence == 0 && snapshot.histogramSequence == 0);
        const unsigned scale = direction < 0 ? 15 : 16;
        const unsigned opposite = direction < 0 ? 16 : 15;
        const double sigma = 6.0 / (tau * fabs(frequency));
        double real = 0, imaginary = 0, gain = 0;
        for (int lag = -NG_WAVELET_MARGIN; lag <= NG_WAVELET_MARGIN; ++lag) {
            const TNgIq8 iq = data[NG_WAVELET_MARGIN + lag];
            const double normalized = lag / sigma;
            const double envelope = exp(-0.5 * normalized * normalized);
            const double phase = -tau * frequency * lag;
            real += envelope * (iq.i * cos(phase) - iq.q * sin(phase));
            imaginary += envelope * (iq.i * sin(phase) + iq.q * cos(phase));
            gain += envelope;
        }
        const double reference = 20.0 * log10(hypot(real, imaginary) / (128.0 * gain));
        CHECK(fabs(snapshot.waveletDbfs[0][scale] - reference) < 0.002);
        CHECK(snapshot.waveletDbfs[0][opposite] < reference - 45);
        input.meta.firstSample += NG_WAVELET_PAIRS;
    }
    for (unsigned familyIndex = NG_WAVELET_MORSE; familyIndex <= NG_WAVELET_SHANNON;
         ++familyIndex) {
        config.waveletFamily = (TNgWavelet)familyIndex;
        config.waveletOrder = 8;
        CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
        NgAnalysisRead(analysis, &snapshot);
        CHECK(snapshot.waveletSequence == 0);
        Submit(analysis, &input, 0);
        for (unsigned pollIndex = 0; pollIndex < 1000; ++pollIndex) {
            NgAnalysisRead(analysis, &snapshot);
            if (snapshot.waveletSequence) {
                break;
            }
            NgSleepMs(1);
        }
        CHECK(snapshot.waveletSequence && snapshot.config.waveletFamily == config.waveletFamily);
        CHECK(fabs(snapshot.waveletDbfs[0][16] - 20.0 * log10(91.0 / 128.0)) < 0.1);
        CHECK(snapshot.waveletDbfs[0][15] < -40);
        CHECK(snapshot.psdSequence == 0 && snapshot.histogramSequence == 0);
        input.meta.firstSample += NG_WAVELET_PAIRS;
    }
    NgAnalysisSetLanes(analysis, 0);
    config.waveletFamily = NG_WAVELET_MORSE;
    CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
    Submit(analysis, &input, 0);
    NgSleepMs(30);
    NgAnalysisRead(analysis, &snapshot);
    CHECK(snapshot.sequence == 0 && snapshot.waveletSequence == 0);
    NgAnalysisDestroy(analysis);
}

/** @brief Revocation and lease expiry must discard partial PSD observations before resuming. */
static void DormantCapture(void)
{
    unsigned expire;
    for (expire = 0; expire < 2; ++expire) {
        TNgAnalysisConfig c;
        TNgAnalysis *a;
        TNgError error = {{0}};
        TNgIqView v = {data, {0}, NG_FORMAT_CI8};
        NgAnalysisDefaults(&c);
        c.histogramEnabled = 0;
        c.fftSize = 1024;
        c.averages = 2;
        c.window = NG_WINDOW_RECT;
        c.updateHz = 30;
        CHECK(NgAnalysisCreate(65536, &c, &a, &error) == NG_OK);
        NgAnalysisRead(a, &snapshot);
        CHECK(snapshot.sequence == 0 && snapshot.revision == 1 &&
              snapshot.config.spectrumEnabled == 1 && snapshot.config.histogramEnabled == 0);
        if (expire != 0) {
            NgAnalysisInterest(a, 1, NgMonotonicSeconds() + 0.02);
        }
        v.meta.count = 512;
        Submit(a, &v, 0);
        if (expire != 0) {
            NgSleepMs(30);
        } else {
            NgAnalysisInterest(a, 1, 0);
            v.meta.firstSample = 512;
            v.meta.count = 4096;
            Submit(a, &v, 0);
            NgSleepMs(10);
            NgAnalysisRead(a, &snapshot);
            CHECK(snapshot.sequence == 0);
        }
        NgAnalysisInterest(a, 1, NgMonotonicSeconds() + 2.0);
        v.meta.firstSample = 512;
        v.meta.count = 512;
        Submit(a, &v, 0);
        v.meta.firstSample = 1024;
        v.meta.count = 1024;
        Submit(a, &v, 0);
        WaitResult(a, 1);
        CHECK(snapshot.firstSample == 512 && snapshot.observedPairs == 1536);
        /* Both configured producers disabled: no capture or publication, even with interest. */
        c.spectrumEnabled = 0;
        CHECK(NgAnalysisConfigure(a, &c, &error) == NG_OK);
        NgAnalysisInterest(a, 3, NgMonotonicSeconds() + 2.0);
        v.meta.firstSample = 2048;
        v.meta.count = 4096;
        Submit(a, &v, 0);
        NgSleepMs(10);
        NgAnalysisRead(a, &snapshot);
        CHECK(snapshot.sequence == 0 && snapshot.spectrumBins == 0 && snapshot.histogramBins == 0);
        NgAnalysisDestroy(a);
    }
}

/** @brief Histograms use a fixed initial offset across revisions, gaps and later bursts. */
static void FixedDcHistograms(void)
{
    unsigned char raw[4096 * 4];
    unsigned char retained[sizeof(raw)];
    TNgSampleFormat format;
    int pre;
    for (format = NG_FORMAT_CI8; format <= NG_FORMAT_CI16; format = (TNgSampleFormat)(format + 1)) {
        for (pre = 0; pre <= 1; ++pre) {
            TNgAnalysisConfig config;
            TNgAnalysis *analysis;
            TNgError error = {{0}};
            TNgIqView view = {0};
            size_t k;
            int limit = format == NG_FORMAT_CI16       ? 32768
                        : format == NG_FORMAT_SC16_Q11 ? 2048
                                                       : 128;
            int step = limit / 128;
            int offset = limit / 4;
            int paddedLimit = limit == 128 ? 256 : limit + offset;
            NgAnalysisDefaults(&config);
            config.spectrumEnabled = 0;
            config.histogramPairs = 4096;
            config.histogramBins = 256;
            config.histogramPre = pre;
            view.samples = (const TNgIq8 *)(const void *)raw;
            view.format = format;
            view.meta.count = 4096;
            for (k = 0; k < view.meta.count; ++k) {
                NgIqStore(raw, format, k, 0, offset + (k % 2 ? step : -step));
                NgIqStore(raw, format, k, 1, -offset);
            }
            memcpy(retained, raw, sizeof(raw));
            CHECK(NgAnalysisCreate(65536, &config, &analysis, &error) == NG_OK);
            Submit(analysis, &view, pre);
            WaitResult(analysis, 1);
            CHECK(snapshot.removedDcI == offset && snapshot.removedDcQ == -offset);
            CHECK(snapshot.dcEstimatePairs == 4096);
            CHECK(snapshot.statsI.mean == 0 && snapshot.statsQ.mean == 0);
            CHECK(snapshot.histogramMin == -paddedLimit);
            CHECK(snapshot.histogramMax == paddedLimit - 1);
            CHECK(snapshot.histogramI[127] == 2048 && snapshot.histogramI[128] == 2048);
            CHECK(snapshot.histogramQ[128] == 4096);
            CHECK(!memcmp(retained, raw, sizeof(raw)));

            /* A changed observed mean must remain visible. A display setting change
         * and a sample gap do not represent a new hardware DC calibration. */
            config.fftSize = 256;
            CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
            for (k = 0; k < view.meta.count; ++k) {
                NgIqStore(raw, format, k, 0, offset + 3 * step);
                NgIqStore(raw, format, k, 1, -offset - 2 * step);
            }
            view.meta.firstSample = 9000;
            view.meta.flags = NG_BLOCK_GAP;
            Submit(analysis, &view, pre);
            WaitResult(analysis, 2);
            CHECK(snapshot.removedDcI == offset && snapshot.removedDcQ == -offset);
            CHECK(snapshot.statsI.mean == 3 * step && snapshot.statsQ.mean == -2 * step);
            CHECK(snapshot.histogramMin == -paddedLimit);
            CHECK(snapshot.histogramMax == paddedLimit - 1);
            CHECK(snapshot.histogramI[limit == 128 ? 129 : 130] == 4096);
            CHECK(snapshot.histogramQ[limit == 128 ? 127 : 126] == 4096);
            config.spectrumEnabled = 1;
            config.window = NG_WINDOW_RECT;
            config.averages = 1;
            config.spectrumPre = pre;
            CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
            view.meta.firstSample += view.meta.count;
            view.meta.flags = 0;
            Submit(analysis, &view, pre);
            WaitResult(analysis, 3);
            CHECK(snapshot.removedDcI == offset && snapshot.removedDcQ == -offset);
            CHECK(snapshot.peakHz == 0);
            CHECK(fabs(snapshot.peakDbfs - 10 * log10(13.0 / (128.0 * 128.0))) < 0.02);
            NgAnalysisDestroy(analysis);

            /* A new session estimates again. Widened histograms preserve opposite
         * rail excursions and show the initial integer-rounding residual. */
            for (k = 0; k < view.meta.count; ++k) {
                NgIqStore(raw, format, k, 0, k % 4 ? limit - 1 : -limit);
                NgIqStore(raw, format, k, 1, k % 4 ? -limit : limit - 1);
            }
            CHECK(NgAnalysisCreate(65536, &config, &analysis, &error) == NG_OK);
            Submit(analysis, &view, pre);
            WaitResult(analysis, 1);
            CHECK(snapshot.removedDcI == limit / 2 - 1 && snapshot.removedDcQ == -limit / 2);
            CHECK(snapshot.statsI.mean == 0.25 && snapshot.statsQ.mean == -0.25);
            paddedLimit = limit == 128 ? 256 : 3 * limit / 2;
            CHECK(snapshot.histogramMin == -paddedLimit);
            CHECK(snapshot.histogramMax == paddedLimit - 1);
            CHECK(snapshot.histogramI[limit == 128 ? 32 : 0] == 1024);
            CHECK(snapshot.histogramI[limit == 128 ? 160 : 170] == 3072);
            CHECK(snapshot.histogramQ[limit == 128 ? 223 : 255] == 1024);
            CHECK(snapshot.histogramQ[limit == 128 ? 96 : 85] == 3072);
            CHECK(snapshot.clippedI == 4096 && snapshot.clippedQ == 4096);
            CHECK(fabs(snapshot.peakDbfs - 10 * log10(2 * pow(0.5 - 0.25 / limit, 2))) < 0.03);

            /* A quiet burst after the rails must keep the same axis and bin width. */
            config.spectrumEnabled = 0;
            CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
            for (k = 0; k < view.meta.count; ++k) {
                NgIqStore(raw, format, k, 0, limit / 2 - 1);
                NgIqStore(raw, format, k, 1, -limit / 2);
            }
            view.meta.firstSample += view.meta.count;
            Submit(analysis, &view, pre);
            WaitResult(analysis, 2);
            CHECK(snapshot.histogramMin == -paddedLimit);
            CHECK(snapshot.histogramMax == paddedLimit - 1);
            CHECK(snapshot.histogramI[128] == 4096 && snapshot.histogramQ[128] == 4096);
            CHECK(snapshot.clippedI == 0 && snapshot.clippedQ == 0);
            NgAnalysisDestroy(analysis);
        }
    }
}

/** @brief Verify complex offset, resolution, amplitude and anti-alias filtering end to end. */
static void ZoomCapture(void)
{
    const double twoPi = 6.283185307179586;
    TNgAnalysisConfig config;
    TNgError error = {{0}};
    TNgAnalysis *analysis;
    TNgIqView input = {data, {0}, NG_FORMAT_CI8};
    NgAnalysisDefaults(&config);
    config.fftSize = 512;
    config.averages = 1;
    config.histogramEnabled = 0;
    config.zoomFactor = 8;
    config.zoomOffsetHz = -4096;
    config.window = NG_WINDOW_RECT;
    for (size_t sampleIndex = 0; sampleIndex < 8192; ++sampleIndex) {
        const double wanted = twoPi * -3584 * (double)sampleIndex / 65536;
        const double blocker = twoPi * 5120 * (double)sampleIndex / 65536;
        data[sampleIndex].i = (int8_t)lround(32 * cos(wanted) + 80 * cos(blocker));
        data[sampleIndex].q = (int8_t)lround(32 * sin(wanted) + 80 * sin(blocker));
    }
    input.meta.count = 8192;
    const TNgSearchFftMode modes[] = {NG_SEARCH_FFT_FLOAT, NG_SEARCH_FFT_INTEGER_PRECISE,
                                      NG_SEARCH_FFT_INTEGER_SCALED};
    for (size_t modeIndex = 0; modeIndex < sizeof(modes) / sizeof(modes[0]); ++modeIndex) {
        config.fftMode = modes[modeIndex];
        CHECK(NgAnalysisCreate(65536, &config, &analysis, &error) == NG_OK);
        NgAnalysisInterest(analysis, 1, NgMonotonicSeconds() + 2);
        Submit(analysis, &input, 0);
        WaitResult(analysis, 1);
        CHECK(snapshot.config.fftMode == modes[modeIndex]);
        CHECK(snapshot.observedPairs == (512 - 1) * 8 + 193);
        CHECK(fabs(snapshot.binHz - 16) < 0.001);
        CHECK(fabs(snapshot.peakHz + 3584) < 0.001);
        CHECK(fabs(snapshot.peakDbfs + 12.04) < 0.15);
        CHECK(snapshot.spectrumDbfs[256 + 1024 / 16] < -55);
        NgAnalysisDestroy(analysis);
    }
}

/** @brief Reconfigure a live worker for 65536 points at the maximum decimation. */
static void LargeZoomCapture(void)
{
    enum { RATE = 2097152, FFT_SIZE = 65536, FACTOR = 32, PAIRS = (FFT_SIZE + 23) * FACTOR + 1 };

    TNgAnalysisConfig config;
    TNgError error = {{0}};
    TNgAnalysis *analysis;
    void *samples = malloc((size_t)PAIRS * NgSampleBytes(NG_FORMAT_CI16));
    CHECK(samples != NULL);
    for (size_t sampleIndex = 0; sampleIndex < PAIRS; ++sampleIndex) {
        const double phase = 6.283185307179586 * (double)(sampleIndex % 256u) / 256.0;
        NgIqStore(samples, NG_FORMAT_CI16, sampleIndex, 0, -28672 + (int)lround(4096 * cos(phase)));
        NgIqStore(samples, NG_FORMAT_CI16, sampleIndex, 1, 1024 + (int)lround(4096 * sin(phase)));
    }
    TNgIqView input = {samples, {0}, NG_FORMAT_CI16};
    input.meta.count = PAIRS;
    NgAnalysisDefaults(&config);
    config.histogramEnabled = 0;
    CHECK(NgAnalysisCreate(RATE, &config, &analysis, &error) == NG_OK);
    config.fftSize = FFT_SIZE;
    config.averages = 1;
    config.zoomFactor = FACTOR;
    config.zoomOffsetHz = 4096;
    CHECK(NgAnalysisConfigure(analysis, &config, &error) == NG_OK);
    Submit(analysis, &input, 0);
    WaitResult(analysis, 2);
    CHECK(snapshot.fftSize == FFT_SIZE && snapshot.observedPairs == PAIRS && snapshot.binHz == 1);
    CHECK(fabs(snapshot.peakHz - 8192) < 0.01 && fabs(snapshot.peakDbfs + 18.06) < 0.2);
    NgAnalysisDestroy(analysis);
    free(samples);
}

/** @brief Average linear power across a fixed interval on the input frequency axis. */
static double BandPower(const TNgAnalysisSnapshot *frame, double lowHz, double highHz)
{
    double power = 0;
    size_t bins = 0;
    for (size_t binIndex = 0; binIndex < frame->spectrumBins; ++binIndex) {
        const double frequency =
            frame->config.zoomOffsetHz +
            ((double)binIndex - (double)frame->spectrumBins / 2.0) * frame->binHz;
        if (frequency >= lowHz && frequency < highHz) {
            power += pow(10, frame->spectrumDbfs[binIndex] / 10);
            ++bins;
        }
    }
    CHECK(bins > 0);
    return 10 * log10(power / (double)bins);
}

/** @brief Check low-level full-band noise for a false peak around DC. */
static void FullBandScaledNoise(size_t pairs)
{
    enum { PAIRS = 65536 };

    static TNgIq8 samples[PAIRS];
    uint32_t randomState = 127;
    for (size_t sampleIndex = 0; sampleIndex < pairs; sampleIndex += 2) {
        randomState = randomState * UINT32_C(1664525) + UINT32_C(1013904223);
        const int inPhase = (int)(randomState >> 24) % 7 - 3;
        const int quadrature = (int)((randomState >> 16) & 255) % 7 - 3;
        samples[sampleIndex].i = (int8_t)inPhase;
        samples[sampleIndex].q = (int8_t)quadrature;
        samples[sampleIndex + 1].i = (int8_t)-inPhase;
        samples[sampleIndex + 1].q = (int8_t)-quadrature;
    }

    TNgAnalysisConfig config;
    TNgError error = {{0}};
    TNgAnalysis *analysis;
    TNgIqView input = {samples, {0}, NG_FORMAT_CI8};
    input.meta.count = pairs;
    NgAnalysisDefaults(&config);
    config.fftSize = pairs;
    config.averages = 1;
    config.window = NG_WINDOW_HANN;
    config.histogramEnabled = 0;
    const TNgSearchFftMode modes[] = {NG_SEARCH_FFT_FLOAT, NG_SEARCH_FFT_INTEGER_PRECISE,
                                      NG_SEARCH_FFT_INTEGER_SCALED};
    double referencePeak = 0;
    for (size_t modeIndex = 0; modeIndex < sizeof(modes) / sizeof(modes[0]); ++modeIndex) {
        config.fftMode = modes[modeIndex];
        CHECK(NgAnalysisCreate(2097152, &config, &analysis, &error) == NG_OK);
        NgAnalysisInterest(analysis, 1, NgMonotonicSeconds() + 2);
        Submit(analysis, &input, 0);
        WaitResult(analysis, 1);
        const size_t centerGroup = snapshot.spectrumBins / 2;
        CHECK(snapshot.spectrumDbfs[centerGroup - 1] < -105);
        CHECK(snapshot.spectrumDbfs[centerGroup] < -105);
        if (modeIndex == 0) {
            referencePeak = snapshot.peakDbfs;
        }
        CHECK(fabs(snapshot.peakDbfs - referencePeak) < 0.1);
        NgAnalysisDestroy(analysis);
    }
}

/** @brief Compare both sides of a broadband spectral edge at equal frequency resolution. */
static void ZoomBroadbandCapture(void)
{
    enum { PAIRS = 16384, MARGIN = 127 };

    static TNgIq8 samples[PAIRS];
    static double noise[PAIRS + 2 * MARGIN];
    double hilbert[2 * MARGIN + 1] = {0};
    const double pi = 3.14159265358979323846;
    uint32_t randomState = 78521;
    for (size_t sampleIndex = 0; sampleIndex < PAIRS + 2 * MARGIN; ++sampleIndex) {
        randomState = randomState * UINT32_C(1664525) + UINT32_C(1013904223);
        noise[sampleIndex] = (double)(randomState >> 24) / 128.0 - 1.0;
    }
    for (int tap = -MARGIN; tap <= MARGIN; tap += 2) {
        hilbert[tap + MARGIN] = (2 / (pi * tap)) * (0.5 + 0.5 * cos(pi * tap / (double)MARGIN));
    }
    for (size_t sampleIndex = 0; sampleIndex < PAIRS; ++sampleIndex) {
        double quadrature = 0;
        for (size_t tapIndex = 0; tapIndex <= 2 * MARGIN; ++tapIndex) {
            quadrature += hilbert[tapIndex] * noise[sampleIndex + 2 * MARGIN - tapIndex];
        }
        samples[sampleIndex].i = (int8_t)lround(36 * noise[sampleIndex + MARGIN]);
        samples[sampleIndex].q = (int8_t)lround(24 * quadrature);
    }

    TNgAnalysisConfig config;
    TNgError error = {{0}};
    TNgAnalysis *analysis;
    TNgIqView input = {samples, {0}, NG_FORMAT_CI8};
    input.meta.count = PAIRS;
    NgAnalysisDefaults(&config);
    config.averages = 24;
    config.overlapPercent = 50;
    config.histogramEnabled = 0;
    config.density = 1;
    const TNgSearchFftMode modes[] = {NG_SEARCH_FFT_FLOAT, NG_SEARCH_FFT_INTEGER_PRECISE,
                                      NG_SEARCH_FFT_INTEGER_SCALED};
    for (size_t modeIndex = 0; modeIndex < sizeof(modes) / sizeof(modes[0]); ++modeIndex) {
        double leftPower[2], rightPower[2];
        config.fftMode = modes[modeIndex];
        for (size_t observation = 0; observation < 2; ++observation) {
            config.zoomFactor = observation == 0 ? 1 : 4;
            config.zoomOffsetHz = observation == 0 ? 0 : 256;
            config.fftSize = 1024 / config.zoomFactor;
            CHECK(NgAnalysisCreate(65536, &config, &analysis, &error) == NG_OK);
            NgAnalysisInterest(analysis, 1, NgMonotonicSeconds() + 2);
            Submit(analysis, &input, 0);
            WaitResult(analysis, 1);
            CHECK(fabs(snapshot.binHz - 64) < 0.001);
            CHECK(fabs(snapshot.enbwHz - 96) < 0.01);
            leftPower[observation] = BandPower(&snapshot, -5000, -1800);
            rightPower[observation] = BandPower(&snapshot, 1800, 5000);
            CHECK(rightPower[observation] - leftPower[observation] > 12);
            NgAnalysisDestroy(analysis);
        }
        CHECK(fabs(leftPower[0] - leftPower[1]) < 0.75);
        CHECK(fabs(rightPower[0] - rightPower[1]) < 0.75);
    }
}

/**
 * @brief Run the C contract test executable.
 *
 * @details
 * Assertions abort with a nonzero process status on contract failures. This executable is
 * development tooling, not receiver runtime.
 *
 * @return Zero if every contract assertion passes.
 */
/** @brief Verify ring wrap, gaps and frequency direction for a 250 microsecond chirp. */
static void WaterfallSnapshot(void)
{
    enum { RATE = 20000000, PAIRS = 5000, PREFIX = 9728 };

    TNgWaterfallHistory *history = NULL;
    TNgWaterfallCapture capture = {0};
    TNgWaterfallImage image = {0};
    TNgError error = {{0}};
    TNgIqView view = {0};
    void *samples = calloc(PREFIX, sizeof(TNgIq8));
    CHECK(samples != NULL && NgWaterfallHistoryCreate(&history, &error) == NG_OK);
    CHECK(NgWaterfallHistoryArm(history, RATE, 1, &error) == NG_OK);
    CHECK(NgWaterfallHistoryFreeze(history, 250, 256, 50, &capture, &error) == NG_ERROR);
    view.samples = samples;
    view.format = NG_FORMAT_CI8;
    view.meta.count = PREFIX;
    view.meta.epoch = 7;
    NgWaterfallHistoryOffer(history, &view);
    for (size_t sampleIndex = 0; sampleIndex < PAIRS; ++sampleIndex) {
        const double seconds = (double)sampleIndex / RATE;
        const double phase = 6.283185307179586 * seconds * (-5000000.0 + 20000000000.0 * seconds);
        NgIqStore(samples, NG_FORMAT_CI8, sampleIndex, 0, (int)lround(50 * cos(phase)));
        NgIqStore(samples, NG_FORMAT_CI8, sampleIndex, 1, (int)lround(50 * sin(phase)));
    }
    view.meta.count = PAIRS;
    view.meta.firstSample = PREFIX;
    NgWaterfallHistoryOffer(history, &view);
    CHECK(NgWaterfallHistoryFreeze(history, 250, 256, 50, &capture, &error) == NG_OK);
    CHECK(capture.pairs == PAIRS && capture.firstSample == PREFIX && capture.epoch == 7 &&
          capture.hop == 128);
    CHECK(memcmp(samples, capture.samples, PAIRS * sizeof(TNgIq8)) == 0);
    CHECK(NgWaterfallCompute(&capture, &image, &error) == NG_OK);
    CHECK(image.frames == 38 && image.bins == 256);
    const size_t firstFrame = PAIRS - capture.fftSize - (image.frames - 1) * capture.hop;
    for (unsigned frame = 0; frame < image.frames; ++frame) {
        unsigned peak = 0;
        const unsigned char *levels = image.levels + frame * image.bins;
        for (unsigned bin = 1; bin < image.bins; ++bin) {
            if (levels[bin] > levels[peak]) {
                peak = bin;
            }
        }
        double expected = 64 + 128.0 * (double)(firstFrame + frame * capture.hop + 128) / PAIRS;
        CHECK(fabs((double)peak - expected) < 3);
    }
    free(image.levels);
    free(capture.samples);
    view.meta.firstSample += PAIRS;
    view.meta.flags |= NG_BLOCK_GAP;
    view.meta.count = 512;
    NgWaterfallHistoryOffer(history, &view);
    CHECK(NgWaterfallHistoryFreeze(history, 250, 256, 50, &capture, &error) == NG_ERROR);
    CHECK(NgWaterfallHistoryArm(history, RATE, 0, &error) == NG_OK);
    NgWaterfallHistoryDestroy(history);
    free(samples);
}

/** @brief Clamp to the largest complete FFTs across durations and overlaps. */
static void LargeWaterfallSnapshot(void)
{
    enum { RATE = 20000000, PAIRS = 10000 };

    static TNgIq8 samples[PAIRS];
    static const TNgIq8 tone[] = {{64, 0}, {0, 64}, {-64, 0}, {0, -64}};
    TNgWaterfallHistory *history = NULL;
    TNgError error = {{0}};
    TNgIqView view = {samples, {0}, NG_FORMAT_CI8};
    view.meta.count = PAIRS;
    for (size_t pair = 0; pair < PAIRS; ++pair) {
        samples[pair] = tone[pair % 4];
    }
    CHECK(NgWaterfallHistoryCreate(&history, &error) == NG_OK);
    CHECK(NgWaterfallHistoryArm(history, RATE, 1, &error) == NG_OK);
    NgWaterfallHistoryOffer(history, &view);
    const unsigned cases[][4] = {
        {500, 90, 8192, 819}, {500, 0, 4096, 4096}, {10, 90, 128, 12}, {10, 50, 128, 64}};
    for (size_t caseIndex = 0; caseIndex < sizeof(cases) / sizeof(cases[0]); ++caseIndex) {
        const unsigned *expected = cases[caseIndex];
        TNgWaterfallCapture capture = {0};
        TNgWaterfallImage image = {0};
        CHECK(NgWaterfallHistoryFreeze(history, expected[0], 65536, expected[1], &capture,
                                       &error) == NG_OK);
        CHECK(capture.pairs == expected[0] * (RATE / 1000000u));
        CHECK(capture.fftSize == expected[2] && capture.hop == expected[3]);
        CHECK(NgWaterfallCompute(&capture, &image, &error) == NG_OK);
        CHECK(image.frames == 1 + (capture.pairs - capture.fftSize) / capture.hop);
        unsigned peak = 0;
        for (unsigned bin = 1; bin < image.bins; ++bin) {
            if (image.levels[bin] > image.levels[peak]) {
                peak = bin;
            }
        }
        CHECK(abs((int)peak - (int)(3 * image.bins / 4)) <= 1);
        free(image.levels);
        free(capture.samples);
    }
    NgWaterfallHistoryDestroy(history);
}

int main(void)
{
    ZoomCapture();
    LargeZoomCapture();
    FullBandScaledNoise(16384);
    FullBandScaledNoise(32768);
    FullBandScaledNoise(65536);
    ZoomBroadbandCapture();
    TNgAnalysisConfig c;
    TNgAnalysis *a;
    TNgError e = {{0}};
    size_t i;
    uint64_t sum;
    TNgIqView v = {data, {0}, NG_FORMAT_CI8};
    NgAnalysisDefaults(&c);
    c.fftSize = 1024;
    c.window = NG_WINDOW_RECT;
    c.averages = 4;
    c.overlapPercent = 50;
    c.histogramPairs = 4096;
    c.histogramBins = 256;
    CHECK(NgAnalysisCreate(65536, &c, &a, &e) == NG_OK);
    for (i = 0; i < 8192; ++i) {
        double phase = 6.283185307179586 * (double)i / 16;
        data[i].i = (int8_t)lround(64 * cos(phase));
        data[i].q = (int8_t)lround(64 * sin(phase));
    }
    v.meta.count = 2048;
    Submit(a, &v, 0);
    /* Gap must discard the partial TNgBurst; never FFT over disconnected data. */
    v.meta.firstSample = 5000;
    v.meta.count = 4096;
    Submit(a, &v, 0);
    WaitResult(a, 1);
    CHECK(snapshot.firstSample == 5000 && snapshot.skippedBursts == 2);
    CHECK(fabs(snapshot.peakHz - 4096) < 0.01);
    CHECK(fabs(snapshot.peakDbfs + 6.02) < 0.15);
    sum = 0;
    for (i = 0; i < 256; ++i) {
        sum += snapshot.histogramI[i];
    }
    CHECK(sum == 4096);
    sum = 0;
    for (i = 0; i < 256; ++i) {
        sum += snapshot.histogramQ[i];
    }
    CHECK(sum == 4096);
    /* The int32 adapter must restore the same tone frequency and level. */
    c.fftSize = 2048;
    c.averages = 2;
    c.fftMode = NG_SEARCH_FFT_INTEGER_PRECISE;
    CHECK(NgAnalysisConfigure(a, &c, &e) == NG_OK);
    v.meta.firstSample = 10000;
    Submit(a, &v, 0);
    WaitResult(a, 2);
    CHECK(snapshot.firstSample == 10000 && snapshot.binHz == 32);
    CHECK(fabs(snapshot.peakHz - 4096) < 0.01);
    CHECK(fabs(snapshot.peakDbfs + 6.02) < 0.15);
    c.spectrumEnabled = 0;
    c.histogramBins = 16;
    c.histogramPairs = 1024;
    CHECK(NgAnalysisConfigure(a, &c, &e) == NG_OK);
    for (i = 0; i < 1024; ++i) {
        data[i].i = -128;
        data[i].q = 127;
    }
    v.meta.firstSample = 12000;
    v.meta.count = 1024;
    Submit(a, &v, 0);
    WaitResult(a, 3);
    CHECK(snapshot.spectrumBins == 0 && snapshot.histogramI[0] == 1024 &&
          snapshot.histogramQ[15] == 1024);
    CHECK(snapshot.removedDcI == 0 && snapshot.removedDcQ == 0);
    CHECK(snapshot.clippedI == 1024 && snapshot.clippedQ == 1024);
    c.histogramBins = 63;
    CHECK(NgAnalysisConfigure(a, &c, &e) == NG_ERROR);
    NgAnalysisDestroy(a);
    /* Independent pre/post paths and statistics must not depend on NFFT. */
    NgAnalysisDefaults(&c);
    c.averages = 1;
    c.fftSize = 256;
    c.window = NG_WINDOW_RECT;
    c.histogramPairs = 4096;
    c.histogramBins = 256;
    c.spectrumPre = 0;
    c.histogramPre = 1;
    CHECK(NgAnalysisCreate(65536, &c, &a, &e) == NG_OK);
    for (i = 0; i < 8192; ++i) {
        data[i].i = (int8_t)(20 + (int)(i % 2) * 2);
        data[i].q = 12;
    }
    v.meta.firstSample = 0;
    v.meta.count = 4096;
    Submit(a, &v, 1);
    for (i = 0; i < 8192; ++i) {
        data[i].i = (int8_t)(i % 2 ? 4 : -4);
        data[i].q = 0;
    }
    Submit(a, &v, 0);
    WaitResult(a, 1);
    CHECK(snapshot.statsI.mean == 0 && snapshot.statsI.std == 1 && snapshot.statsI.min == -1 &&
          snapshot.statsI.max == 1);
    CHECK(snapshot.statsQ.mean == 0 && snapshot.statsQ.std == 0 && snapshot.statsQ.rms == 0);
    CHECK(snapshot.statsI.rms == 1 && snapshot.dcMagnitude == 0);
    CHECK(snapshot.removedDcI == 21 && snapshot.removedDcQ == 12);
    CHECK(snapshot.histogramMin == -256 && snapshot.histogramMax == 255);
    CHECK(snapshot.histogramI[127] == 2048 && snapshot.histogramI[128] == 2048);
    CHECK(fabs(snapshot.peakDbfs - 20 * log10(4.0 / 128)) < 0.01 && snapshot.peakHz == -32768);
    {
        TNgAnalysisSnapshot retained = snapshot;
        TNgPsdIntegrity integrity;
        c.fftSize = 4096;
        c.density = 1;
        c.overlapPercent = 37;
        c.averages = 1;
        CHECK(NgAnalysisConfigure(a, &c, &e) == NG_OK);
        for (i = 0; i < 8192; ++i) {
            data[i].i = (int8_t)(20 + (int)(i % 2) * 2);
            data[i].q = 12;
        }
        Submit(a, &v, 1);
        for (i = 0; i < 8192; ++i) {
            data[i].i = (int8_t)(i % 2 ? 4 : -4);
            data[i].q = 0;
        }
        Submit(a, &v, 0);
        WaitResult(a, 2);
        CHECK(snapshot.histogramCount == retained.histogramCount);
        CHECK(!memcmp(snapshot.histogramI, retained.histogramI, sizeof(snapshot.histogramI)));
        CHECK(snapshot.statsI.mean == retained.statsI.mean);
        CHECK(fabs(snapshot.enbwHz - 16) < 1e-9);
        CHECK(fabs(snapshot.peakDbfs - (retained.peakDbfs - 10 * log10(16))) < 0.01);
        NgPsdCheck(retained.spectrumDbfs, retained.spectrumBins, &integrity);
        CHECK(integrity.checksum == retained.integrity.checksum && !integrity.nanCount &&
              !integrity.infCount);
        retained.spectrumDbfs[2] = NAN;
        retained.spectrumDbfs[3] = INFINITY;
        NgPsdCheck(retained.spectrumDbfs, retained.spectrumBins, &integrity);
        CHECK(integrity.nanCount == 1 && integrity.infCount == 1);
    }
    NgAnalysisDestroy(a);
    /* Temporal smoothing operates on linear power, never directly on dB. */
    {
        int mode;
        for (mode = NG_TEMPORAL_MEAN; mode <= NG_TEMPORAL_EMA; ++mode) {
            uint64_t firstSequence;
            NgAnalysisDefaults(&c);
            c.histogramEnabled = 0;
            c.fftSize = 256;
            c.averages = 1;
            c.window = NG_WINDOW_RECT;
            c.temporal = (TNgTemporal)mode;
            c.temporalFrames = 2;
            c.smoothingAlpha = 0.25;
            c.updateHz = 30;
            CHECK(NgAnalysisCreate(65536, &c, &a, &e) == NG_OK);
            for (i = 0; i < 8192; ++i) {
                data[i].i = (int8_t)(i % 2 ? 4 : -4);
                data[i].q = 0;
            }
            v.meta.count = 256;
            v.meta.firstSample = 0;
            Submit(a, &v, 0);
            WaitResult(a, 1);
            firstSequence = snapshot.psdSequence;
            NgSleepMs(40);
            for (i = 0; i < 8192; ++i) {
                data[i].i = (int8_t)(i % 2 ? 8 : -8);
            }
            v.meta.firstSample = 256;
            Submit(a, &v, 0);
            for (i = 0; i < 1000; ++i) {
                NgAnalysisRead(a, &snapshot);
                if (snapshot.psdSequence > firstSequence) {
                    break;
                }
                NgSleepMs(1);
            }
            CHECK(snapshot.psdSequence > firstSequence);
            CHECK(fabs(snapshot.peakDbfs -
                       10 * log10((mode == NG_TEMPORAL_MEAN ? 40.0 : 28.0) / (128 * 128))) < 0.002);
            if (mode == NG_TEMPORAL_MEAN) {
                NgAnalysisDestroy(a);
            }
        }
    }
    /* Foreground overload pauses optional work without withdrawing its consumer lease. */
    NgAnalysisPause(a, 1);
    NgSleepMs(10);
    NgAnalysisRead(a, &snapshot);
    {
        uint64_t previous = snapshot.sequence;
        Submit(a, &v, 0);
        NgSleepMs(20);
        NgAnalysisRead(a, &snapshot);
        CHECK(snapshot.sequence == previous);
        NgAnalysisPause(a, 0);
        Submit(a, &v, 0);
        for (i = 0; i < 1000; i++) {
            NgAnalysisRead(a, &snapshot);
            if (snapshot.sequence > previous) {
                break;
            }
            NgSleepMs(1);
        }
        CHECK(snapshot.sequence > previous);
    }
    /* No consumer interest: production stops, while submissions remain nonblocking. */
    NgAnalysisInterest(a, 3, 0);
    {
        uint64_t previous = snapshot.sequence;
        NgSleepMs(40);
        Submit(a, &v, 0);
        NgSleepMs(10);
        NgAnalysisRead(a, &snapshot);
        CHECK(snapshot.sequence == previous);
    }
    NgAnalysisDestroy(a);
    DormantCapture();
    FixedDcHistograms();
    WaveletCapture();
    WaterfallSnapshot();
    LargeWaterfallSnapshot();
    puts("PASS: tone frequency/level, histogram totals/rails, gap reset and runtime "
         "reconfiguration, dormant capture cancellation");
    return 0;
}
