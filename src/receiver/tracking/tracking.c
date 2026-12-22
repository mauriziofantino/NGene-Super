/** @file tracking.c @brief Classic discriminators/second-order loops with private multi-tap DSP.
 * Algorithm basis: NGene Classic tracking/trackingDiscriminatorsLoops.c,
 * Mario Nicola, 2014. Adapted to native complex samples and shared window epochs.
 *
 * @details The tracker propagates carrier and code NCOs on the native
 * sample timeline and forms complex early, prompt and late sums over
 * the current primary-code period. The normalized power discriminator is
 * \f[
 * \epsilon_{\mathrm{DLL}}=K_d
 * \frac{|E|^2-|L|^2}{|E|^2+|L|^2},
 * \f]
 * with zero output for zero total power. GPS, Galileo and EGNOS use the
 * legacy second-order recurrence. For bandwidth \f$B\f$, effective gain
 * \f$g\f$ and update interval \f$T\f$, this implementation evaluates
 * \f[
 * \omega_n=B/0.53,\qquad \tau_1=g/\omega_n^2,\qquad
 * \tau_2=\sqrt{2}/\omega_n,\qquad
 * u_k=u_{k-1}+\frac{\tau_2}{\tau_1}(e_k-e_{k-1})
 *                 +\frac{T}{\tau_1}e_k .
 * \f]
 * The PLL uses gain scaled by the update interval in milliseconds.
 * BeiDou B1C retains its separate 10-ms loop law.
 *
 * A confirmed acquisition supplies the code phase and Doppler at its
 * capture origin. FLL pull-in precedes the PLL decision. Once GPS bit
 * timing is stable, its optional longer PLL/DLL update combines aligned
 * prompt groups within one LNAV bit. The native 1-ms prompt and bit timing
 * continue to feed navigation. Loss of continuity invalidates the assignment.
 */
#include "receiver/tracking/egnos.h"
#include "common/dsp/egnos_code.h"
#include "common/dsp/sample_backend.h"
#include "ngene/beidou_observation.h"
#include "ngene/dsp/gps_ca.h"
#include "ngene/dsp/gps_l1c.h"
#include "ngene/dsp/tracking_replica.h"
#include "ngene/gps_cnav2.h"
#include "receiver/acquisition/galileo_codes.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define NG_TRACKING_CHUNK 2048u
#define NG_HOLDOVER_CHECK_MS 100u
#define NG_HOLDOVER_MAX_DOPPLER_HZ 40.0
#define NG_HOLDOVER_DOPPLER_STEP_HZ 2.5
#define NG_GPS_CARRIER_STEP_MAX_HZ 175.0

/** Private NCOs, integration accumulators and reusable block kernels. */
struct TNgTracking {
    void (*egnosPrompt)(void *, double, uint64_t); /**< Receiver-owned prompt sink. */
    void *egnosContext;                            /**< Lifetime of the separate GEO tracker. */
    int observeRequested,
        observeIntegration;               /**< Optional tap interest, latched per integration. */
    double offsets[NG_TRACKING_MAX_TAPS]; /**< Configured tap delays, never telemetry-compacted. */
    TNgNavigation navigation; /**< Per-integration data demodulator; never fed from telemetry. */
    TNgBcnv1Stream bcnv1;
    TNgBcnv1Cache bdt;
    unsigned bdtPeriods, beidouStable;
    uint64_t bcnv1Frames;
    double transmitBoundary;       /**< Transmit time of latest code boundary. */
    uint64_t transmitMilliseconds; /**< Exact elapsed code time since decoded anchor. */
    int transmitTimeValid;         /**< A decoded TOW anchored the code counter. */
    TNgTrackingConfig config;      /**< Frozen arithmetic choices. */
    TNgStreamInfo stream;          /**< Actual opened source geometry. */
    TNgTrackingSnapshot snapshot;  /**< Latest completed integration. */
    TNgAcquisitionResult seed;     /**< Capture-referenced initialization. */
    double startPhase;             /**< Code phase at the integration start. */
    double m2, m4, cn0Smooth;      /**< Classic moment-method exponential memories. */
    unsigned cn0Samples;           /**< Valid prompt moments accumulated since seed. */
    double lockI, lockQ;           /**< Classic length-100 PLL power means. */
    unsigned lockAge, failureMs;   /**< Signal-time acquisition/relock deadlines. */
    unsigned cn0FailureMs;         /**< Separate duration below the configured signal cutoff. */
    unsigned carrierProbeCount;    /**< GPS prompts in the current carrier-step test. */
    uint64_t carrierProbeStart;    /**< Sample origin of the frozen probe oscillator. */
    double carrierProbePhase;      /**< Frozen probe oscillator phase at that origin. */
    int qualified;                 /**< High PLL metric was established after the transient. */
    double trustedCarrierHz, trustedCodeRateHz; /**< Rates at the last qualified quality check. */
    unsigned holdoverMs; /**< Signal milliseconds elapsed in open-loop recovery. */
    double holdoverReal[NG_HOLDOVER_CHECK_MS]; /**< Real squared prompts within one check. */
    double holdoverImag[NG_HOLDOVER_CHECK_MS]; /**< Imaginary squared prompts within one check. */
    double holdoverPromptPower, holdoverEarlyPower, holdoverLatePower; /**< Code peak test. */
    double sideI[2], sideQ[2]; /**< Half-chip BOC qualification coherent sums. */
    double peakPower[3];       /**< 100-ms accumulated left/prompt/right powers. */
    int b1cSide;               /**< Signed B1C phase correction supported by the first 100 ms. */
    unsigned peakMs;           /**< Signal-time age of the qualification sums. */
    unsigned system;           /**< Constellation. */
    unsigned period;           /**< Code length in chips. */
    int started;               /**< At least one window accepted after seed. */
    uint64_t expected;         /**< Next contiguous sample. */
    uint64_t start;            /**< Current integration origin. */
    size_t accumulated;        /**< Samples accumulated so far. */
    size_t target;             /**< Samples in current coherent integration. */
    int discardFirst;          /**< Discard the first partial primary-code period. */
    double codePhase;          /**< Local code phase in chips. */
    double carrierPhase;       /**< Local carrier phase in cycles. */
    double carrierHz;          /**< IF plus estimated Doppler. */
    double smoothedDopplerHz;  /**< Filtered output; carrier NCO stays untouched. */
    double initialCarrier;     /**< Carrier anchor for Classic loop. */
    double initialCode;        /**< Code-rate anchor for Classic loop. */
    double coherentI[3], coherentQ[3];
    unsigned coherentPrompts;
    double loopStep[NG_LOOP_COUNT], loopIntegral[NG_LOOP_COUNT];
    double carrierNco, codeNco, oldCarrierError, oldDllError;      /**< Loop memories. */
    double oldI, oldQ;                                             /**< Previous prompt for FLL. */
    double meanFrequency, oldMean;                                 /**< FLL transition smoothing. */
    double sumI[NG_TRACKING_MAX_TAPS], sumQ[NG_TRACKING_MAX_TAPS]; /**< Coherent sums. */
    double cn0PromptI, cn0PromptQ; /**< Full-precision prompt sums for reduced-precision mixers. */
    int8_t beidouData[2 * NG_BEIDOU_B1C_LENGTH];
    double beidouDataI;
    TNgGpsCnav2Stream cnav2;
    int8_t l1cPilot[NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS];
    int8_t l1cData[NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS];
    double l1cDataI, l1cDataQ;
    int8_t chips[2 * NG_BEIDOU_B1C_LENGTH];                           /**< Primary code. */
    TNgComplex values[NG_TRACKING_CHUNK], carrier[NG_TRACKING_CHUNK]; /**< Block scratch. */
    double prefix[2 * (NG_TRACKING_CHUNK + 1)]; /**< Running (I, Q) sums of mixed samples. */
};

/** Recalculate the legacy filters at assignment for the signal's coherent period. */
static void CalculateLoopCoefficients(TNgTracking *tracking, unsigned milliseconds)
{
    const double delta = (double)milliseconds / 1000.0;
    tracking->snapshot.loopCoherentMs = milliseconds;
    const TNgLoopSettings *settings = tracking->config.loops[tracking->system - 1];
    for (unsigned loop = 0; loop < NG_LOOP_COUNT; ++loop) {
        const double bw = settings[loop].bandwidthHz;
        const double gain = settings[loop].gain;
        if (tracking->system == NG_CONSTELLATION_BEIDOU) {
            /* Keep the B1C 10-ms first-order frequency/code and PI carrier laws.
             * Scale their existing gains relative to the configured nominal bandwidth. */
            const double ratio = bw / (loop == NG_LOOP_DLL ? 2.0 : 15.0);
            tracking->loopStep[loop] = (loop == NG_LOOP_DLL   ? 0.075
                                        : loop == NG_LOOP_FLL ? 0.55
                                                              : 0.48) *
                                       ratio / gain;
            tracking->loopIntegral[loop] = 0.12 * ratio * ratio / gain;
        } else {
            const double wn = bw / 0.53;
            const double t1 = (gain * (loop == NG_LOOP_PLL ? delta * 1000.0 : 1.0)) / (wn * wn);
            const double t2 = sqrt(2.0) / wn;
            tracking->loopStep[loop] = t2 / t1;
            tracking->loopIntegral[loop] = delta / t1;
        }
    }
}

/** Set independent precise defaults. */
void NgTrackingDefaults(TNgTrackingConfig *config)
{
    memset(config, 0, sizeof(*config));
    for (unsigned signal = 0; signal < NG_TRACKING_EGNOS_SIGNAL; ++signal) {
        for (unsigned loop = 0; loop < NG_LOOP_COUNT; ++loop) {
            config->loops[signal][loop] = (TNgLoopSettings){loop == NG_LOOP_DLL ? 2.0 : 15.0, 1.0};
        }
    }
    config->fllDecisionUpdates = 20;
    config->fllDecisionIntervalMs = 100;
    config->fllTransitionHz = 1.0;
    config->channelCount = 16;
    config->gpsCoherentMs = 1;
    config->galileoCoherentMs = 4;
    config->beidouCoherentMs = 10;
    config->gpsTransitionChecks = 5;
    config->galileoSpacingChips = 0.2;
    config->gpsChannels = 0;
    config->galileoChannels = 0;
    config->autoPriority = 0;
    config->workers = 4;
    config->enabled = 1;
    config->tapCount = 3;
    config->spacingChips = 0.4;
    config->egnosSpacingChips = 0.4;
    config->broadcastIonosphere = 1;
    config->dopplerSmoothingMs = 200;
}

/** Validate all configurable arithmetic boundaries. */
int NgTrackingValidate(const TNgTrackingConfig *config, TNgError *error)
{
    if (!config || !config->channelCount || config->channelCount > 64 ||
        config->gpsChannels + config->galileoChannels + config->beidouChannels >
            config->channelCount ||
        !isfinite(config->galileoSpacingChips) || config->galileoSpacingChips <= 0 ||
        config->galileoSpacingChips >= 1.0 / 3.0 || config->gpsChannels > 32 ||
        !(config->egnosSpacingChips > 0 && config->egnosSpacingChips <= 1) ||
        !(config->cn0CutoffDbHz >= 0 && config->cn0CutoffDbHz <= 60) ||
        !isfinite(config->beidouSpacingChips) || config->beidouSpacingChips < 0 ||
        config->beidouSpacingChips >= 1.0 / 3.0 || config->galileoChannels > 32 ||
        config->beidouChannels > NG_SATELLITE_MAX_PRN ||
        config->autoPriority > NG_CONSTELLATION_COUNT || !config->gpsCoherentMs ||
        !config->galileoCoherentMs || config->galileoCoherentMs > 20 ||
        config->galileoCoherentMs % 4 || !config->beidouCoherentMs ||
        config->beidouCoherentMs > 40 || config->beidouCoherentMs % 10 ||
        20u % config->gpsCoherentMs != 0 || config->gpsTransitionChecks < 1 ||
        config->gpsTransitionChecks > 100 || config->fllDecisionUpdates < 1 ||
        config->fllDecisionUpdates > 1000 || config->fllDecisionIntervalMs < 4 ||
        config->fllDecisionIntervalMs > 2000 ||
        !(config->fllTransitionHz >= 0.01 && config->fllTransitionHz <= 100) || !config->workers ||
        config->workers > 16 || (config->enabled != 0 && config->enabled != 1) ||
        (config->squareCarrier != 0 && config->squareCarrier != 1) ||
        (config->xorCorrelation != 0 && config->xorCorrelation != 1) ||
        (config->fastCarrier != 0 && config->fastCarrier != 1) ||
        (config->mixerBits != 0 && config->mixerBits != 4 && config->mixerBits != 8 &&
         config->mixerBits != 16) ||
        config->dopplerSmoothingMs > 10000 || config->tapCount < 3 ||
        config->tapCount > NG_TRACKING_MAX_TAPS || !(config->tapCount & 1u) ||
        !isfinite(config->spacingChips) || config->spacingChips <= 0 || config->spacingChips > 1) {
        return NgFail(error, "Invalid tracking modes or multi-correlator geometry");
    }
    for (unsigned signal = 0; signal < NG_TRACKING_EGNOS_SIGNAL; ++signal) {
        for (unsigned loop = 0; loop < NG_LOOP_COUNT; ++loop) {
            const TNgLoopSettings settings = config->loops[signal][loop];
            if (!(settings.bandwidthHz >= 0.1 && settings.bandwidthHz <= 50) ||
                !(settings.gain >= 0.1 && settings.gain <= 20)) {
                return NgFail(error, "Invalid tracking filter bandwidth or gain");
            }
        }
    }
    return NG_OK;
}

/** Construct private, bounded native-rate tracking. */
int NgTrackingCreate(const TNgTrackingConfig *config, const TNgStreamInfo *stream,
                     unsigned constellation, TNgTracking **out, TNgError *error)
{
    TNgTracking *tracking;
    if (!out) {
        return NgFail(error, "Missing tracking destination");
    }
    *out = NULL;
    if (NgTrackingValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    if (!stream || stream->sampleRateHz < 2048000 || stream->sampleRateHz > 20000000 ||
        (constellation < 1 || constellation > NG_CONSTELLATION_COUNT)) {
        return NgFail(error, "Unsupported tracking stream or constellation");
    }
    if (config->mixerBits != 0 && stream->format != NG_FORMAT_CI8) {
        return NgFail(error, "Byte arithmetic requires a CI8 common stream");
    }
    tracking = calloc(1, sizeof(*tracking));
    if (!tracking) {
        return NgFail(error, "Cannot allocate tracking workspace");
    }
    tracking->config = *config;
    tracking->observeRequested = 1;
    tracking->stream = *stream;
    tracking->system = constellation;
    tracking->period = constellation == 1   ? 1023u
                       : constellation == 2 ? 4092u
                                            : NG_BEIDOU_B1C_LENGTH;
    *out = tracking;
    return NG_OK;
}

/** Reuse a slot's private workspace for a supported primary code without allocating. */
int NgTrackingSetSignal(TNgTracking *tracking, unsigned constellation, TNgError *error)
{
    if (!tracking || (constellation < 1 || constellation > NG_CONSTELLATION_COUNT)) {
        return NgFail(error, "Invalid tracking signal assignment");
    }
    tracking->system = constellation;
    tracking->period = constellation == 1   ? 1023u
                       : constellation == 2 ? 4092u
                                            : NG_BEIDOU_B1C_LENGTH;
    return NG_OK;
}

/** Reset every integration and loop memory when a new acquisition is accepted. */
int NgTrackingSeed(TNgTracking *tracking, const TNgAcquisitionResult *result, TNgError *error)
{
    unsigned k;
    if (!tracking || !result || !result->confirmed ||
        !NgSatellitePrnValid((TNgConstellation)tracking->system, result->prn) ||
        !isfinite(result->dopplerHz) || !isfinite(result->codePhaseChips)) {
        return NgFail(error, "Tracking requires a finite confirmed acquisition seed");
    }
    memset(&tracking->snapshot, 0, sizeof(tracking->snapshot));
    tracking->m2 = tracking->m4 = tracking->cn0Smooth = 0;
    tracking->cn0Samples = 0;
    tracking->lockI = tracking->lockQ = 0;
    tracking->lockAge = tracking->failureMs = tracking->cn0FailureMs = 0;
    tracking->carrierProbeCount = 0;
    tracking->qualified = 0;
    tracking->peakMs = 0;
    memset(tracking->peakPower, 0, sizeof(tracking->peakPower));
    memset(tracking->sideI, 0, sizeof(tracking->sideI));
    memset(tracking->sideQ, 0, sizeof(tracking->sideQ));
    tracking->egnosPrompt = NULL;
    tracking->seed = *result;
    if (tracking->system == NG_CONSTELLATION_GPS) {
        tracking->period =
            result->gpsSignal == NG_GPS_L1C_PILOT ? NG_GPS_L1C_PRIMARY_LENGTH : 1023u;
    }
    NgNavigationReset(&tracking->navigation);
    memset(&tracking->bcnv1, 0, sizeof(tracking->bcnv1));
    memset(&tracking->bdt, 0, sizeof(tracking->bdt));
    tracking->bdtPeriods = tracking->beidouStable = 0;
    tracking->b1cSide = 0;
    tracking->beidouDataI = 0;
    tracking->bcnv1Frames = 0;
    tracking->transmitTimeValid = 0;
    tracking->started = 0;
    tracking->accumulated = 0;
    tracking->cn0PromptI = tracking->cn0PromptQ = 0;
    tracking->discardFirst = 1;
    tracking->carrierNco = tracking->codeNco = 0;
    tracking->oldCarrierError = tracking->oldDllError = 0;
    tracking->oldI = tracking->oldQ = 0;
    tracking->carrierPhase = 0;
    tracking->initialCarrier = (double)tracking->stream.digitalIfHz + result->dopplerHz;
    tracking->carrierHz = tracking->initialCarrier;
    tracking->smoothedDopplerHz = result->dopplerHz;
    tracking->meanFrequency = tracking->initialCarrier;
    tracking->oldMean = 0;
    tracking->initialCode = 1023000.0 * (1.0 + result->dopplerHz / 1575420000.0);
    tracking->coherentPrompts = 0;
    CalculateLoopCoefficients(tracking, tracking->period / 1023u);
    tracking->snapshot.codeRateHz = tracking->initialCode;
    tracking->snapshot.active = 1;
    tracking->snapshot.prn = result->prn;
    tracking->snapshot.constellation = tracking->system;
    tracking->snapshot.gpsSignal = result->gpsSignal;
    tracking->snapshot.epoch = result->epoch;
    tracking->snapshot.acquisitionSeed = *result;
    tracking->snapshot.tapCount = tracking->config.tapCount;
    double spacing = tracking->system == NG_CONSTELLATION_GPS
                         ? tracking->config.spacingChips
                         : tracking->config.galileoSpacingChips;
    if (tracking->system == NG_CONSTELLATION_BEIDOU && tracking->config.beidouSpacingChips > 0) {
        spacing = tracking->config.beidouSpacingChips;
    }
    if (result->gpsSignal == NG_GPS_L1C_PILOT) {
        spacing = 1.0 / 6.0;
    }
    for (k = 0; k < tracking->config.tapCount; ++k) {
        tracking->snapshot.offset[k] = tracking->offsets[k] =
            ((double)k - tracking->config.tapCount / 2u) * spacing;
    }
    memset(tracking->sumI, 0, sizeof(tracking->sumI));
    memset(tracking->sumQ, 0, sizeof(tracking->sumQ));
    if (tracking->system == NG_CONSTELLATION_GPS && result->gpsSignal == NG_GPS_L1C_PILOT) {
        int8_t pilot[NG_GPS_L1C_PRIMARY_LENGTH], data[NG_GPS_L1C_PRIMARY_LENGTH];
        int8_t overlay[NG_GPS_L1C_OVERLAY_LENGTH];
        if (NgGpsL1cGenerate(result->prn, pilot, data, overlay, error) != NG_OK) {
            return NG_ERROR;
        }
        for (unsigned subchip = 0; subchip < sizeof(tracking->l1cPilot); ++subchip) {
            tracking->l1cPilot[subchip] = NgGpsL1cPilotAt(pilot, subchip);
            tracking->l1cData[subchip] = NgGpsL1cDataAt(data, subchip);
        }
        memset(&tracking->cnav2, 0, sizeof(tracking->cnav2));
        tracking->l1cDataI = tracking->l1cDataQ = 0;
        return NG_OK;
    }
    if (tracking->system == 1) {
        return NgGpsCaGenerate(result->prn, tracking->chips, error);
    }
    if (tracking->system == NG_CONSTELLATION_BEIDOU) {
        int8_t primary[NG_BEIDOU_B1C_LENGTH];
        if (NgBeidouB1cGenerate(result->prn, NG_BEIDOU_B1C_DATA, primary, error) != NG_OK) {
            return NG_ERROR;
        }
        for (k = 0; k < NG_BEIDOU_B1C_LENGTH; ++k) {
            tracking->beidouData[2 * k] = primary[k];
            tracking->beidouData[2 * k + 1] = (int8_t)-primary[k];
        }
        if (NgBeidouB1cGenerate(result->prn, NG_BEIDOU_B1C_PILOT, primary, error) != NG_OK) {
            return NG_ERROR;
        }
        for (k = 0; k < NG_BEIDOU_B1C_LENGTH; ++k) {
            tracking->chips[2 * k] = primary[k];
            tracking->chips[2 * k + 1] = (int8_t)-primary[k];
        }
        return NG_OK;
    }
    for (k = 0; k < 4092; ++k) {
        int8_t sign = (ngGalileoCodes[result->prn - 1][k / 8] & (1u << (7u - k % 8u))) ? -1 : 1;
        tracking->chips[2 * k] = sign;
        tracking->chips[2 * k + 1] = (int8_t)-sign;
    }
    return NG_OK;
}

static double Loop(const TNgTracking *tracking, unsigned loop, double previous, double error,
                   double oldError)
{
    return previous + tracking->loopStep[loop] * (error - oldError) +
           tracking->loopIntegral[loop] * error;
}

/** Classic M2/M4 moment estimator, adapted to a full precision complex carrier.
 * Unlike the packed IF path, no fixed carrier quantization correction is added.
 * This observation never changes acquisition thresholds or certifies navigation lock. */
static void EstimateCn0(TNgTracking *tracking, double promptInPhase, double promptQuadrature,
                        double duration)
{
    double power = promptInPhase * promptInPhase + promptQuadrature * promptQuadrature;
    tracking->snapshot.cn0Valid = 0;
    if (!tracking->cn0Samples) {
        tracking->m2 = power;
        tracking->m4 = power * power;
    } else {
        tracking->m2 += (power - tracking->m2) / 100.0;
        tracking->m4 += (power * power - tracking->m4) / 100.0;
    }
    ++tracking->cn0Samples;
    double squareSignal = 2 * tracking->m2 * tracking->m2 - tracking->m4;
    if (tracking->cn0Samples >= 100 && squareSignal > 0 && duration > 0) {
        double signal = sqrt(squareSignal), noise = tracking->m2 - signal;
        if (noise > 0 && signal > 0) {
            double estimate = 10 * log10(signal / noise / duration);
            if (isfinite(estimate)) {
                tracking->cn0Smooth =
                    tracking->cn0Smooth == 0
                        ? estimate
                        : tracking->cn0Smooth + (estimate - tracking->cn0Smooth) / 100.0;
                tracking->snapshot.cn0DbHz = tracking->cn0Smooth;
                tracking->snapshot.cn0Valid = 1;
            }
        }
    }
}

/** Observe half-chip BOC probes over 100 ms. Classic's side-peak correction
 * helper is not called by its active tracking path. These observations therefore
 * qualify the acquisition handoff without changing code phase or search decisions. */
static void QualifyGalileoPeak(TNgTracking *tracking, double promptInPhase, double promptQuadrature)
{
    unsigned side;
    for (side = 0; side < 2; ++side) {
        tracking->peakPower[side == 0 ? 0 : 2] += tracking->sideI[side] * tracking->sideI[side] +
                                                  tracking->sideQ[side] * tracking->sideQ[side];
    }
    tracking->peakPower[1] += promptInPhase * promptInPhase + promptQuadrature * promptQuadrature;
    tracking->peakMs += 4;
    memset(tracking->sideI, 0, sizeof(tracking->sideI));
    memset(tracking->sideQ, 0, sizeof(tracking->sideQ));
    if (tracking->peakMs < 100) {
        return;
    }
    double left = tracking->peakPower[0], prompt = tracking->peakPower[1],
           right = tracking->peakPower[2];
    tracking->snapshot.mainPeakVerified = prompt > left && prompt > right;
    memset(tracking->peakPower, 0, sizeof(tracking->peakPower));
    tracking->peakMs = 0;
}

/**
 * @brief Disambiguate BOC(1,1) at handover, before the first navigation frame.
 * @details A stable side lock can pass the carrier test. Compare independent
 * 100 ms sums of coherent pilot powers at the prompt and +/- 2/3 chip, where
 * the alternate DLL equilibrium was observed. Require the same probe to beat
 * both alternatives by 3 dB twice. Slew the replica over one primary period
 * so no sample, symbol boundary or code period is skipped. The normal DLL
 * resumes at the following integration. Never steer from a position residual.
 */
static void CheckB1cHandover(TNgTracking *tracking, double promptI, double promptQ)
{
    const unsigned periods = (unsigned)tracking->snapshot.integrations;
    for (unsigned side = 0; side < 2; ++side) {
        tracking->peakPower[2 * side] += tracking->sideI[side] * tracking->sideI[side] +
                                         tracking->sideQ[side] * tracking->sideQ[side];
        tracking->sideI[side] = tracking->sideQ[side] = 0;
    }
    tracking->peakPower[1] += promptI * promptI + promptQ * promptQ;
    if (periods % 10 != 0) {
        return;
    }
    const double plus = tracking->peakPower[0];
    const double prompt = tracking->peakPower[1];
    const double minus = tracking->peakPower[2];
    const int side = plus > 2 * fmax(prompt, minus) ? 1 : minus > 2 * fmax(prompt, plus) ? -1 : 0;
    memset(tracking->peakPower, 0, sizeof(tracking->peakPower));
    tracking->snapshot.mainPeakVerified = prompt > fmax(plus, minus);
    if (periods == 10) {
        tracking->b1cSide = side;
    } else if (periods == 20 && side && side == tracking->b1cSide) {
        tracking->snapshot.codeRateHz += (double)side * (2.0 / 3.0) / 0.010;
    }
}

/** Convert a complete B1C data prompt to a symbol and update BDT observations. */
static void BeidouPrompt(TNgTracking *tracking, double prompt)
{
    TNgBcnv1Frame frame;
    uint64_t firstSample;
    double scale = tracking->m2 > 0 ? 32.0 / sqrt(tracking->m2) : 0;
    int8_t symbol = (int8_t)lround(fmax(-127, fmin(127, scale * prompt)));
    if (!tracking->snapshot.pll) {
        return;
    }
    if (tracking->bdt.prn) {
        ++tracking->bdtPeriods;
    }
    if (NgBcnv1Push(&tracking->bcnv1, tracking->seed.prn, tracking->seed.epoch, tracking->start,
                    tracking->expected, symbol, &frame, &firstSample) == NG_OK &&
        NgBcnv1Accept(&tracking->bdt, &frame, tracking->seed.epoch, firstSample) == NG_OK) {
        tracking->bdtPeriods = tracking->bcnv1.elapsedSymbols;
        ++tracking->bcnv1Frames;
    }
    tracking->snapshot.navigation.towValid = 0;
    if (tracking->bdt.prn) {
        double chips = (double)tracking->bdtPeriods * NG_BEIDOU_B1C_LENGTH + tracking->codePhase;
        NgBcnv1Navigation(&tracking->bdt, tracking->seed.epoch, tracking->expected, chips,
                          NG_BEIDOU_B1C_PILOT, &tracking->snapshot.navigation);
    }
    tracking->snapshot.navigation.validSubframes = tracking->bcnv1Frames;
}

/** B3 loop gains for 10-ms prompts. The Costas phase and frequency errors
 * remove the unknown sign of the pilot's secondary-code symbol. */
static void BeidouLoops(TNgTracking *tracking, double promptInPhase, double promptQuadrature,
                        double codeError, double earlyPower, double latePower,
                        double *reportedError)
{
    const double tau = 6.2831853071795864769;
    const double duration = tracking->snapshot.loopCoherentMs / 1000.0;
    const double phase =
        0.5 *
        atan2(2 * promptInPhase * promptQuadrature,
              promptInPhase * promptInPhase - promptQuadrature * promptQuadrature) /
        tau;
    const double dot = tracking->oldI * promptInPhase + tracking->oldQ * promptQuadrature;
    const double cross = tracking->oldI * promptQuadrature - tracking->oldQ * promptInPhase;
    const double residual =
        0.5 * atan2(2 * dot * cross, dot * dot - cross * cross) / (tau * duration);
    const double power = promptInPhase * promptInPhase + promptQuadrature * promptQuadrature;
    const int centered = power > 1.3 * fmax(earlyPower, latePower);
    if (!tracking->snapshot.pll && tracking->snapshot.integrations) {
        tracking->carrierHz += tracking->loopStep[NG_LOOP_FLL] * residual;
        if (centered && fabs(residual) < 3) {
            ++tracking->beidouStable;
        } else {
            tracking->beidouStable = 0;
        }
        if (tracking->beidouStable >= 4) {
            tracking->snapshot.pll = 1;
        }
    }
    if (tracking->snapshot.pll) {
        tracking->carrierHz += tracking->loopIntegral[NG_LOOP_PLL] * phase / duration;
        tracking->carrierPhase =
            fmod(tracking->carrierPhase + tracking->loopStep[NG_LOOP_PLL] * phase + 1.0, 1.0);
    }
    const double doppler = tracking->carrierHz - (double)tracking->stream.digitalIfHz;
    /* Apply the code phase correction over the next period so that the decoder
     * sees exactly one coherent prompt for every primary-code boundary. */
    tracking->snapshot.codeRateHz = 1023000 * (1 + doppler / 1575420000.0) +
                                    tracking->loopStep[NG_LOOP_DLL] * codeError / duration;
    *reportedError = phase;
}

/** Extend GPS PLL/DLL integration only over aligned, same-bit prompt groups.
 * One-ms navigation prompts, measurements and lock supervision continue independently. */
static int GpsLoopPrompt(TNgTracking *tracking, unsigned promptTap, double *loopInPhase,
                         double *loopQuadrature, double *codeError)
{
    const unsigned wanted = tracking->config.gpsCoherentMs;
    if (wanted == 1 || tracking->system != NG_CONSTELLATION_GPS || tracking->egnosPrompt ||
        tracking->snapshot.gpsSignal == NG_GPS_L1C_PILOT) {
        return 1;
    }
    const int synchronized =
        tracking->snapshot.pll && tracking->navigation.snapshot.bitSynchronized;
    if (!synchronized) {
        tracking->coherentPrompts = 0;
        if (tracking->snapshot.loopCoherentMs != 1) {
            CalculateLoopCoefficients(tracking, 1);
        }
        return 1;
    }
    if (!tracking->coherentPrompts) {
        if (tracking->navigation.bitMs % wanted != 0) {
            return 1;
        }
        memset(tracking->coherentI, 0, sizeof(tracking->coherentI));
        memset(tracking->coherentQ, 0, sizeof(tracking->coherentQ));
    }
    for (unsigned tapIndex = 0; tapIndex < 3; ++tapIndex) {
        tracking->coherentI[tapIndex] += tracking->sumI[promptTap - 1 + tapIndex];
        tracking->coherentQ[tapIndex] += tracking->sumQ[promptTap - 1 + tapIndex];
    }
    if (++tracking->coherentPrompts < wanted) {
        return 0;
    }
    tracking->coherentPrompts = 0;
    if (tracking->snapshot.loopCoherentMs != wanted) {
        CalculateLoopCoefficients(tracking, wanted);
    }
    *loopInPhase = tracking->coherentI[1];
    *loopQuadrature = tracking->coherentQ[1];
    const double early = tracking->coherentI[0] * tracking->coherentI[0] +
                         tracking->coherentQ[0] * tracking->coherentQ[0];
    const double late = tracking->coherentI[2] * tracking->coherentI[2] +
                        tracking->coherentQ[2] * tracking->coherentQ[2];
    *codeError = early + late > 0 ? 0.5 * (early - late) / (early + late) : 0;
    return 1;
}

/** Commit one coherent integration and update the channel loops. */
/** Correlate the full TMBOC or BOC replica using twelfths of a chip as code units. */
static void L1cCorrelate(const TNgTracking *tracking, size_t count, const int8_t *replica,
                         double offset, double *inPhase, double *quadrature)
{
    NgTrackingCorrelateRuns(tracking->prefix, count, tracking->codePhase * NG_GPS_L1C_SUBCHIPS,
                            tracking->snapshot.codeRateHz * NG_GPS_L1C_SUBCHIPS,
                            tracking->stream.sampleRateHz, replica,
                            tracking->period * NG_GPS_L1C_SUBCHIPS, offset * NG_GPS_L1C_SUBCHIPS, 0,
                            inPhase, quadrature);
}

/** Accumulate pilot taps and the data prompt in one pass over the mixed samples.
 * Tap offsets are integer multiples of two subchips at L1C's 1/6-chip spacing.
 */
static void L1cTaps(TNgTracking *tracking, size_t count)
{
    const int period = NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS;
    const double base = tracking->codePhase * NG_GPS_L1C_SUBCHIPS;
    const double step =
        tracking->snapshot.codeRateHz * NG_GPS_L1C_SUBCHIPS / tracking->stream.sampleRateHz;
    const unsigned prompt = tracking->config.tapCount / 2;
    const unsigned first = tracking->observeIntegration ? 0 : prompt - 1;
    const unsigned last = tracking->observeIntegration ? tracking->config.tapCount : prompt + 2;
#if NG_SSE2
    __m128d pilot[NG_TRACKING_MAX_TAPS];
    for (unsigned tap = first; tap < last; ++tap) {
        pilot[tap] = _mm_setzero_pd();
    }
#elif NG_NEON
    float64x2_t pilot[NG_TRACKING_MAX_TAPS];
    for (unsigned tap = first; tap < last; ++tap) {
        pilot[tap] = vdupq_n_f64(0);
    }
#else
    double pilotI[NG_TRACKING_MAX_TAPS] = {0}, pilotQ[NG_TRACKING_MAX_TAPS] = {0};
#endif
    double dataI = 0, dataQ = 0;
    for (size_t sample = 0; sample < count; ++sample) {
        int index = (int)(base + (double)sample * step);
        if (index >= period) {
            index -= period;
        }
        const double inPhase = tracking->prefix[2 * sample + 2] - tracking->prefix[2 * sample];
        const double quadrature =
            tracking->prefix[2 * sample + 3] - tracking->prefix[2 * sample + 1];
        dataI += inPhase * tracking->l1cData[index];
        dataQ += quadrature * tracking->l1cData[index];
#if NG_SSE2
        const __m128d mixed = _mm_set_pd(quadrature, inPhase);
#elif NG_NEON
        const float64x2_t mixed = vsubq_f64(vld1q_f64(tracking->prefix + 2 * sample + 2),
                                            vld1q_f64(tracking->prefix + 2 * sample));
#endif
        for (unsigned tap = first; tap < last; ++tap) {
            int shifted = index + 2 * ((int)tap - (int)prompt);
            if (shifted < 0) {
                shifted += period;
            } else if (shifted >= period) {
                shifted -= period;
            }
            const double sign = tracking->l1cPilot[shifted];
#if NG_SSE2
            pilot[tap] = _mm_add_pd(pilot[tap], _mm_mul_pd(mixed, _mm_set1_pd(sign)));
#elif NG_NEON
            pilot[tap] = vaddq_f64(pilot[tap], vmulq_n_f64(mixed, sign));
#else
            pilotI[tap] += inPhase * sign;
            pilotQ[tap] += quadrature * sign;
#endif
        }
    }
    tracking->l1cDataI += dataI;
    tracking->l1cDataQ += dataQ;
    for (unsigned tap = first; tap < last; ++tap) {
#if NG_SSE2
        tracking->sumI[tap] += _mm_cvtsd_f64(pilot[tap]);
        tracking->sumQ[tap] += _mm_cvtsd_f64(_mm_unpackhi_pd(pilot[tap], pilot[tap]));
#elif NG_NEON
        tracking->sumI[tap] += vgetq_lane_f64(pilot[tap], 0);
        tracking->sumQ[tap] += vgetq_lane_f64(pilot[tap], 1);
#else
        tracking->sumI[tap] += pilotI[tap];
        tracking->sumQ[tap] += pilotQ[tap];
#endif
    }
}

/** Feed complete data symbols to CNAV-2 and transport its delayed time anchor to this epoch. */
static void L1cNavigation(TNgTracking *tracking, double pilotI, double pilotQ)
{
    TNgNavigationSnapshot *navigation = &tracking->snapshot.navigation;
    if (!tracking->snapshot.pll) {
        return;
    }
    TNgGpsCnav2Frame frame;
    uint64_t boundary;
    /* Choose the pilot axis nearest the carrier NCO, modulo pi, so that
     * an overlay bit does not invert the data symbol. */
    const double pilotMagnitude = hypot(pilotI, pilotQ);
    const double dataPrompt =
        pilotMagnitude > 0
            ? (pilotI < 0 ? -1.0 : 1.0) *
                  (tracking->l1cDataI * pilotI + tracking->l1cDataQ * pilotQ) / pilotMagnitude
            : 0;
    ++navigation->symbols;
    if (NgGpsCnav2Push(&tracking->cnav2, (float)(dataPrompt / (double)tracking->accumulated),
                       tracking->start, &frame, &boundary) == NG_OK &&
        NgGpsCnav2Navigation(&frame, tracking->snapshot.prn, NG_GPS_L1C_PILOT, boundary,
                             navigation) == NG_OK &&
        frame.sf2Valid) {
        tracking->transmitBoundary = navigation->towSeconds;
        tracking->transmitMilliseconds = 10u * NG_GPS_CNAV2_TOI_SYMBOLS;
        tracking->transmitTimeValid = 1;
    } else if (tracking->transmitTimeValid) {
        tracking->transmitMilliseconds += 10u;
    }
    if (tracking->transmitTimeValid) {
        navigation->transmitTimeSeconds =
            fmod(tracking->transmitBoundary + (double)tracking->transmitMilliseconds / 1000.0 +
                     tracking->codePhase / 1023000.0,
                 604800.0);
    }
}

/** Drive the 10 ms TMBOC pilot with a sign-independent carrier discriminator.
 * Carrier-aided code rate transports Doppler changes to the code NCO.
 */
static double L1cLoops(TNgTracking *tracking, double promptInPhase, double promptQuadrature,
                       double earlyPower, double latePower)
{
    const double tau = 6.2831853071795864769;
    const double duration = (double)tracking->accumulated / tracking->stream.sampleRateHz;
    const double phase =
        atan2(promptInPhase < 0 ? -promptQuadrature : promptQuadrature, fabs(promptInPhase)) / tau;
    const double power = promptInPhase * promptInPhase + promptQuadrature * promptQuadrature;
    if (!tracking->snapshot.pll && tracking->snapshot.integrations) {
        const double dot = tracking->oldI * promptInPhase + tracking->oldQ * promptQuadrature;
        const double cross = tracking->oldI * promptQuadrature - tracking->oldQ * promptInPhase;
        const double frequency =
            0.5 * atan2(2 * dot * cross, dot * dot - cross * cross) / (tau * duration);
        tracking->carrierHz += 0.55 * frequency;
        if (power > fmax(earlyPower, latePower) && fabs(frequency) < 5) {
            ++tracking->coherentPrompts;
        } else {
            tracking->coherentPrompts = 0;
        }
        tracking->snapshot.pll = tracking->coherentPrompts >= 4;
    }
    if (tracking->snapshot.pll) {
        tracking->carrierPhase = fmod(tracking->carrierPhase + 0.65 * phase + 1.0, 1.0);
        tracking->carrierHz += 0.08 * phase / duration;
    }
    const double early = sqrt(earlyPower), late = sqrt(latePower);
    const double correction = early + late > 0 ? 0.025 * (late - early) / (late + early) : 0;
    const double doppler = tracking->carrierHz - (double)tracking->stream.digitalIfHz;
    tracking->snapshot.codeRateHz =
        1023000.0 * (1 + doppler / 1575420000.0) + correction / duration;
    return phase;
}

/** Clear one integration before the next code period. */
static void ClearIntegration(TNgTracking *tracking)
{
    memset(tracking->sumI, 0, sizeof(tracking->sumI));
    memset(tracking->sumQ, 0, sizeof(tracking->sumQ));
    tracking->beidouDataI = 0;
    tracking->l1cDataI = tracking->l1cDataQ = 0;
    tracking->cn0PromptI = tracking->cn0PromptQ = 0;
    tracking->accumulated = 0;
}

/** Clear phase-dependent navigation state while retaining decoded broadcast data. */
static void ResetCarrierNavigation(TNgTracking *tracking)
{
    const TNgBroadcast broadcast = tracking->navigation.snapshot.broadcast;
    NgNavigationReset(&tracking->navigation);
    NgTrackingRestoreBroadcast(tracking, &broadcast);
    tracking->snapshot.navigation = tracking->navigation.snapshot;
    tracking->transmitTimeValid = 0;
    tracking->coherentPrompts = 0;
    /* FLL and the first PLL updates run at the primary-code cadence. */
    CalculateLoopCoefficients(tracking, tracking->period / 1023u);
}

/** Preserve the NCO phases and propagate the last trusted rates without feedback. */
static void BeginHoldover(TNgTracking *tracking)
{
    ResetCarrierNavigation(tracking);
    tracking->carrierProbeCount = 0;
    tracking->cn0Samples = 0;
    tracking->m2 = tracking->m4 = tracking->cn0Smooth = 0;
    tracking->carrierHz = tracking->trustedCarrierHz;
    tracking->snapshot.codeRateHz = tracking->trustedCodeRateHz;
    tracking->snapshot.pll = 0;
    tracking->snapshot.holdover = 1;
    tracking->snapshot.cn0Valid = 0;
    tracking->snapshot.mainPeakVerified = 0;
    tracking->snapshot.tapCount = 0;
    tracking->holdoverMs = 0;
    tracking->holdoverPromptPower = tracking->holdoverEarlyPower = tracking->holdoverLatePower = 0;
    memset(tracking->peakPower, 0, sizeof(tracking->peakPower));
    tracking->peakMs = 0;
}

/**
 * Estimate residual Doppler and phase from squared prompts near the predicted NCO.
 * The product of oscillator phasors is evaluated at integration midpoints.
 */
static double HoldoverCarrier(const TNgTracking *tracking, unsigned periodMs, double maxOffsetHz,
                              double *frequencyHz, double *phaseCycles)
{
    const unsigned promptCount = NG_HOLDOVER_CHECK_MS / periodMs;
    const double twoTurns = 12.566370614359173;
    double bestPower = 0;
    for (double offsetHz = -maxOffsetHz; offsetHz <= maxOffsetHz;
         offsetHz += NG_HOLDOVER_DOPPLER_STEP_HZ) {
        const double step = twoTurns * offsetHz * periodMs / 1000.0;
        const double rotationI = cos(step);
        const double rotationQ = -sin(step);
        double carrierI = 1;
        double carrierQ = 0;
        double sumI = 0;
        double sumQ = 0;
        for (unsigned promptIndex = 0; promptIndex < promptCount; ++promptIndex) {
            const double inPhase = tracking->holdoverReal[promptIndex];
            const double quadrature = tracking->holdoverImag[promptIndex];
            sumI += inPhase * carrierI - quadrature * carrierQ;
            sumQ += inPhase * carrierQ + quadrature * carrierI;
            const double nextI = carrierI * rotationI - carrierQ * rotationQ;
            carrierQ = carrierI * rotationQ + carrierQ * rotationI;
            carrierI = nextI;
        }
        const double power = sumI * sumI + sumQ * sumQ;
        if (power > bestPower) {
            bestPower = power;
            *frequencyHz = offsetHz;
            *phaseCycles = (atan2(sumQ, sumI) + (promptCount - 0.5) * step) / twoTurns;
        }
    }
    return sqrt(bestPower);
}

/**
 * Test 100 ms of open-loop prompts. Squaring z = I + jQ removes data polarity.
 * The magnitude of sum(z?) / sum(|z|?) is the existing high PLL metric
 * in the frame aligned to the estimated carrier phase. A centered code peak
 * is required before applying half the argument as a carrier phase correction.
 */
static void CompleteHoldover(TNgTracking *tracking, double promptI, double promptQ,
                             double earlyPower, double latePower)
{
    const double scale = 1.0 / (double)tracking->accumulated;
    const double inPhase = promptI * scale;
    const double quadrature = promptQ * scale;
    const unsigned periodMs = tracking->period / 1023u;
    const unsigned promptIndex = (tracking->holdoverMs % NG_HOLDOVER_CHECK_MS) / periodMs;
    tracking->holdoverMs += periodMs;
    const int referencePrompt = tracking->config.squareCarrier || tracking->config.mixerBits;
    EstimateCn0(tracking, referencePrompt ? tracking->cn0PromptI * scale : inPhase,
                referencePrompt ? tracking->cn0PromptQ * scale : quadrature,
                (double)tracking->accumulated / tracking->stream.sampleRateHz);
    tracking->holdoverReal[promptIndex] = inPhase * inPhase - quadrature * quadrature;
    tracking->holdoverImag[promptIndex] = 2 * inPhase * quadrature;
    tracking->holdoverPromptPower += inPhase * inPhase + quadrature * quadrature;
    tracking->holdoverEarlyPower += earlyPower * scale * scale;
    tracking->holdoverLatePower += latePower * scale * scale;
    tracking->snapshot.firstSample = tracking->start;
    tracking->snapshot.endSample = tracking->expected;
    memset(tracking->sideI, 0, sizeof(tracking->sideI));
    memset(tracking->sideQ, 0, sizeof(tracking->sideQ));
    if (tracking->holdoverMs % NG_HOLDOVER_CHECK_MS == 0) {
        double frequencyHz = 0;
        double phaseCorrection = 0;
        const double coherentPower = HoldoverCarrier(tracking, periodMs, NG_HOLDOVER_MAX_DOPPLER_HZ,
                                                     &frequencyHz, &phaseCorrection);
        const int belowCutoff = tracking->config.cn0CutoffDbHz > 0 &&
                                (!tracking->snapshot.cn0Valid ||
                                 tracking->snapshot.cn0DbHz < tracking->config.cn0CutoffDbHz);
        if (!belowCutoff && coherentPower > 0.8 * tracking->holdoverPromptPower &&
            tracking->holdoverPromptPower > tracking->holdoverEarlyPower &&
            tracking->holdoverPromptPower > tracking->holdoverLatePower) {
            tracking->carrierPhase =
                fmod(tracking->carrierPhase + fmod(phaseCorrection, 1.0) + 1.0, 1.0);
            tracking->carrierHz += frequencyHz;
            tracking->initialCarrier = tracking->carrierHz;
            tracking->initialCode = tracking->snapshot.codeRateHz;
            tracking->trustedCarrierHz = tracking->carrierHz;
            tracking->trustedCodeRateHz = tracking->initialCode;
            tracking->carrierNco = tracking->codeNco = 0;
            tracking->oldCarrierError = tracking->oldDllError = 0;
            tracking->failureMs = tracking->cn0FailureMs = 0;
            const double momentScale = periodMs / (2.0 * NG_HOLDOVER_CHECK_MS);
            tracking->lockI = (tracking->holdoverPromptPower + coherentPower) * momentScale;
            tracking->lockQ = (tracking->holdoverPromptPower - coherentPower) * momentScale;
            tracking->snapshot.holdover = 0;
            tracking->snapshot.pll = 1;
        }
        tracking->holdoverPromptPower = tracking->holdoverEarlyPower = tracking->holdoverLatePower =
            0;
    }
    if (tracking->snapshot.holdover && tracking->holdoverMs >= NG_TRACKING_HOLDOVER_MS) {
        tracking->snapshot.holdover = 0;
        tracking->snapshot.active = 0;
    }
    ClearIntegration(tracking);
}

/**
 * Recover a GPS carrier step while the same spreading code still correlates.
 * Each squared complex prompt is re-referenced from the running PLL oscillator
 * to the last trusted frequency. The 100-ms fit therefore measures residual
 * input frequency rather than PLL motion. Only strong, centered code peaks
 * and a coherent residual outside the narrow holdover range can move the NCO.
 */
static int RecoverGpsCarrierStep(TNgTracking *tracking, double promptI, double promptQ,
                                 double earlyPower, double latePower)
{
    if (!tracking->failureMs || !tracking->snapshot.cn0Valid ||
        (tracking->config.cn0CutoffDbHz > 0 &&
         tracking->snapshot.cn0DbHz < tracking->config.cn0CutoffDbHz)) {
        tracking->carrierProbeCount = 0;
        return 0;
    }
    const double sampleRate = tracking->stream.sampleRateHz;
    const double duration = (double)tracking->accumulated / sampleRate;
    const double actualMidpoint = tracking->carrierPhase - 0.5 * duration * tracking->carrierHz;
    if (!tracking->carrierProbeCount) {
        tracking->carrierProbeStart = tracking->start;
        tracking->carrierProbePhase = actualMidpoint - 0.5 * duration * tracking->trustedCarrierHz;
        tracking->holdoverPromptPower = tracking->holdoverEarlyPower = tracking->holdoverLatePower =
            0;
    }
    const double elapsed = (double)(tracking->expected - tracking->carrierProbeStart) / sampleRate;
    const double predictedEnd = tracking->carrierProbePhase + elapsed * tracking->trustedCarrierHz;
    const double referenceMidpoint = predictedEnd - 0.5 * duration * tracking->trustedCarrierHz;
    const double angle = 6.2831853071795864769 * (actualMidpoint - referenceMidpoint);
    const double cosine = cos(angle);
    const double sine = sin(angle);
    const double scale = 1.0 / (double)tracking->accumulated;
    const double inPhase = (promptI * cosine - promptQ * sine) * scale;
    const double quadrature = (promptI * sine + promptQ * cosine) * scale;
    const unsigned promptIndex = tracking->carrierProbeCount++;
    tracking->holdoverReal[promptIndex] = inPhase * inPhase - quadrature * quadrature;
    tracking->holdoverImag[promptIndex] = 2 * inPhase * quadrature;
    tracking->holdoverPromptPower += inPhase * inPhase + quadrature * quadrature;
    tracking->holdoverEarlyPower += earlyPower * scale * scale;
    tracking->holdoverLatePower += latePower * scale * scale;
    if (tracking->carrierProbeCount < NG_HOLDOVER_CHECK_MS) {
        return 0;
    }
    tracking->carrierProbeCount = 0;
    if (tracking->holdoverPromptPower <= tracking->holdoverEarlyPower ||
        tracking->holdoverPromptPower <= tracking->holdoverLatePower) {
        return 0;
    }
    double residualHz = 0;
    double phaseCycles = 0;
    const double coherentPower =
        HoldoverCarrier(tracking, 1, NG_GPS_CARRIER_STEP_MAX_HZ, &residualHz, &phaseCycles);
    if (coherentPower <= 0.8 * tracking->holdoverPromptPower ||
        fabs(residualHz) <= NG_HOLDOVER_MAX_DOPPLER_HZ) {
        return 0;
    }
    tracking->carrierPhase = fmod(fmod(predictedEnd + phaseCycles, 1.0) + 1.0, 1.0);
    tracking->carrierHz = tracking->trustedCarrierHz + residualHz;
    tracking->initialCarrier = tracking->trustedCarrierHz = tracking->carrierHz;
    tracking->carrierNco = tracking->oldCarrierError = 0;
    tracking->oldI = tracking->oldQ = 0;
    tracking->oldMean = tracking->meanFrequency = tracking->carrierHz;
    tracking->snapshot.pll = 0;
    tracking->qualified = 0;
    tracking->lockAge = tracking->failureMs = tracking->cn0FailureMs = 0;
    tracking->lockI = tracking->lockQ = 0;
    ResetCarrierNavigation(tracking);
    ClearIntegration(tracking);
    return 1;
}

/** Accumulate primary prompts after PLL lock. Use the Costas polarity decision
 * on each primary to wipe the data or secondary-code sign before summing I/Q.
 * Navigation, lock supervision and the handover tests retain the raw prompts. */
static int MultiPeriodLoop(TNgTracking *tracking, unsigned promptTap, unsigned interval,
                           double *promptI, double *promptQ, double *early, double *late)
{
    const unsigned primary = tracking->period / 1023u;
    if (!tracking->snapshot.pll || interval == primary ||
        (tracking->system == NG_CONSTELLATION_BEIDOU && tracking->snapshot.integrations < 30)) {
        tracking->coherentPrompts = 0;
        if (tracking->snapshot.loopCoherentMs != primary) {
            CalculateLoopCoefficients(tracking, primary);
        }
        return 1;
    }
    const double sign = *promptI < 0 ? -1 : 1;
    if (!tracking->coherentPrompts) {
        memset(tracking->coherentI, 0, sizeof(tracking->coherentI));
        memset(tracking->coherentQ, 0, sizeof(tracking->coherentQ));
    }
    for (unsigned tap = 0; tap < 3; ++tap) {
        tracking->coherentI[tap] += sign * tracking->sumI[promptTap + tap - 1];
        tracking->coherentQ[tap] += sign * tracking->sumQ[promptTap + tap - 1];
    }
    if (++tracking->coherentPrompts < interval / primary) {
        return 0;
    }
    tracking->coherentPrompts = 0;
    if (tracking->snapshot.loopCoherentMs != interval) {
        CalculateLoopCoefficients(tracking, interval);
    }
    const int beidou = tracking->system == NG_CONSTELLATION_BEIDOU;
    *promptI = beidou ? tracking->coherentQ[1] : tracking->coherentI[1];
    *promptQ = beidou ? -tracking->coherentI[1] : tracking->coherentQ[1];
    *early = tracking->coherentI[0] * tracking->coherentI[0] +
             tracking->coherentQ[0] * tracking->coherentQ[0];
    *late = tracking->coherentI[2] * tracking->coherentI[2] +
            tracking->coherentQ[2] * tracking->coherentQ[2];
    return 1;
}

/** Update tracking loops and supervision after a coherent integration. */
static void Complete(TNgTracking *tracking)
{
    unsigned tapIndex;
    unsigned promptTap = tracking->config.tapCount / 2;
    double earlyPower = tracking->sumI[promptTap - 1] * tracking->sumI[promptTap - 1] +
                        tracking->sumQ[promptTap - 1] * tracking->sumQ[promptTap - 1];
    double latePower = tracking->sumI[promptTap + 1] * tracking->sumI[promptTap + 1] +
                       tracking->sumQ[promptTap + 1] * tracking->sumQ[promptTap + 1];
    const int beidou = tracking->system == NG_CONSTELLATION_BEIDOU;
    const int l1c = tracking->snapshot.gpsSignal == NG_GPS_L1C_PILOT;
    const int gpsCa = tracking->system == NG_CONSTELLATION_GPS && !l1c && !tracking->egnosPrompt;
    double promptInPhase = beidou ? tracking->sumQ[promptTap] : tracking->sumI[promptTap];
    double promptQuadrature = beidou ? -tracking->sumI[promptTap] : tracking->sumQ[promptTap];
    if (tracking->snapshot.holdover) {
        CompleteHoldover(tracking, promptInPhase, promptQuadrature, earlyPower, latePower);
        return;
    }
    if (gpsCa && tracking->snapshot.pll &&
        RecoverGpsCarrierStep(tracking, promptInPhase, promptQuadrature, earlyPower, latePower)) {
        return;
    }
    double error = 0;
    double dll = earlyPower + latePower > 0
                     ? (tracking->system == 1 ? 0.5 : 1.0 / 6.0) * (earlyPower - latePower) /
                           (earlyPower + latePower)
                     : 0;
    double loopI = promptInPhase, loopQ = promptQuadrature;
    const int galileo = tracking->system == NG_CONSTELLATION_GALILEO;
    double loopEarly = earlyPower, loopLate = latePower;
    const int updateLoop =
        (!beidou && !galileo) || MultiPeriodLoop(tracking, promptTap,
                                                 beidou ? tracking->config.beidouCoherentMs
                                                        : tracking->config.galileoCoherentMs,
                                                 &loopI, &loopQ, &loopEarly, &loopLate);
    if ((beidou || galileo) && updateLoop &&
        tracking->snapshot.loopCoherentMs > tracking->period / 1023u && loopEarly + loopLate > 0) {
        dll = (loopEarly - loopLate) / (6 * (loopEarly + loopLate));
    }
    if (beidou) {
        if (updateLoop) {
            BeidouLoops(tracking, loopI, loopQ, dll * 6, loopEarly, loopLate, &error);
        }
    } else if (l1c) {
        error = L1cLoops(tracking, promptInPhase, promptQuadrature, earlyPower, latePower);
    } else if (updateLoop && GpsLoopPrompt(tracking, promptTap, &loopI, &loopQ, &dll)) {
        if (tracking->snapshot.pll) {
            if (loopI != 0) {
                error = -atan(loopQ / loopI) / 6.2831853071795864769;
            }
        } else if (tracking->snapshot.integrations) {
            double dot = tracking->oldI * promptInPhase + tracking->oldQ * promptQuadrature;
            double cross = tracking->oldI * promptQuadrature - promptInPhase * tracking->oldQ;
            if (dot != 0) {
                error = -atan(cross / dot) / 6.2831853071795864769;
            }
        }
        /* Complex exp(-j phase) reverses the Classic IF Q convention. */
        tracking->carrierNco = Loop(tracking, tracking->snapshot.pll ? NG_LOOP_PLL : NG_LOOP_FLL,
                                    tracking->carrierNco, error, tracking->oldCarrierError);
        tracking->codeNco =
            Loop(tracking, NG_LOOP_DLL, tracking->codeNco, dll, tracking->oldDllError);
        tracking->carrierHz = tracking->initialCarrier - tracking->carrierNco;
        tracking->snapshot.codeRateHz = tracking->initialCode + tracking->codeNco;
        tracking->oldCarrierError = error;
        tracking->oldDllError = dll;
    }
    tracking->oldI = promptInPhase;
    tracking->oldQ = promptQuadrature;
    tracking->snapshot.integrations++;
    tracking->meanFrequency +=
        (tracking->carrierHz - tracking->meanFrequency) / tracking->config.fllDecisionUpdates;
    const unsigned periodMs = tracking->period / 1023u;
    const unsigned decisionUpdates =
        (tracking->config.fllDecisionIntervalMs + periodMs - 1) / periodMs;
    if (!beidou && !l1c && !tracking->snapshot.pll &&
        ((tracking->lockAge + periodMs) / periodMs) % decisionUpdates == 0) {
        if (fabs(tracking->meanFrequency - tracking->oldMean) < tracking->config.fllTransitionHz) {
            tracking->snapshot.pll = 1;
            tracking->initialCarrier = tracking->carrierHz;
            tracking->carrierNco = tracking->oldCarrierError = 0;
        }
        tracking->oldMean = tracking->meanFrequency;
    }
    const int referencePrompt = tracking->config.squareCarrier || tracking->config.mixerBits;
    EstimateCn0(
        tracking,
        (referencePrompt ? tracking->cn0PromptI : promptInPhase) / (double)tracking->accumulated,
        (referencePrompt ? tracking->cn0PromptQ : promptQuadrature) / (double)tracking->accumulated,
        (double)tracking->accumulated / tracking->stream.sampleRateHz);
    tracking->cn0PromptI = tracking->cn0PromptQ = 0;
    if (tracking->system == 2) {
        QualifyGalileoPeak(tracking, promptInPhase, promptQuadrature);
    } else if (beidou) {
        if (tracking->snapshot.integrations <= 30) {
            CheckB1cHandover(tracking, promptInPhase, promptQuadrature);
        }
    } else if (!l1c) {
        tracking->snapshot.mainPeakVerified = 1;
    }
    /* Classic PLL power qualification and bounded relock. FLL convergence alone
       must never occupy a receiver slot indefinitely on noise or a lost signal.
       Full false-lock correction and NCO holdover remain separate supervision. */
    tracking->lockAge += tracking->period / 1023u;
    if (tracking->snapshot.pll) {
        double ni = promptInPhase / (double)tracking->accumulated,
               nq = promptQuadrature / (double)tracking->accumulated;
        tracking->lockI = 0.99 * tracking->lockI + 0.01 * ni * ni;
        tracking->lockQ = 0.99 * tracking->lockQ + 0.01 * nq * nq;
        if (tracking->lockAge % 100u == 0) {
            double total = tracking->lockI + tracking->lockQ;
            double ratio = total > 0 ? (tracking->lockI - tracking->lockQ) / total : 0;
            if (!tracking->qualified && ratio > 0.8) {
                tracking->qualified = 1;
                tracking->trustedCarrierHz = tracking->carrierHz;
                tracking->trustedCodeRateHz = tracking->snapshot.codeRateHz;
            }
            if (tracking->qualified) {
                const int belowCutoff = tracking->config.cn0CutoffDbHz > 0 &&
                                        tracking->snapshot.cn0Valid &&
                                        tracking->snapshot.cn0DbHz < tracking->config.cn0CutoffDbHz;
                if (belowCutoff) {
                    tracking->cn0FailureMs += 100;
                } else {
                    tracking->cn0FailureMs = 0;
                }
                if (ratio < 0.4) {
                    tracking->failureMs += 100;
                } else if (ratio > 0.8) {
                    tracking->failureMs = 0;
                    if (!belowCutoff) {
                        tracking->trustedCarrierHz = tracking->carrierHz;
                        tracking->trustedCodeRateHz = tracking->snapshot.codeRateHz;
                    }
                }
                if (tracking->failureMs > 1000 || tracking->cn0FailureMs > 1000) {
                    if (gpsCa || tracking->system == NG_CONSTELLATION_GALILEO) {
                        BeginHoldover(tracking);
                        ClearIntegration(tracking);
                        return;
                    }
                    tracking->snapshot.active = 0;
                }
            }
        }
    }
    if ((!tracking->snapshot.pll && tracking->lockAge >= 4000) ||
        (!tracking->qualified && tracking->lockAge >= 8000)) {
        tracking->snapshot.active = 0;
    }
    if (l1c) {
        tracking->snapshot.mainPeakVerified = tracking->qualified;
    }
    if (!tracking->snapshot.active) {
        tracking->snapshot.navigation.towValid = 0;
        return;
    }
    if (tracking->egnosPrompt) {
        if (tracking->snapshot.pll) {
            tracking->egnosPrompt(tracking->egnosContext,
                                  promptInPhase / (double)tracking->accumulated,
                                  tracking->expected);
        }
    } else if (tracking->snapshot.gpsSignal == NG_GPS_L1C_PILOT) {
        L1cNavigation(tracking, promptInPhase, promptQuadrature);
    } else if (tracking->system == 1) {
        NgNavigationGpsPromptWithChecks(&tracking->navigation, promptInPhase, promptQuadrature,
                                        tracking->snapshot.pll, tracking->expected,
                                        tracking->config.gpsTransitionChecks);
        tracking->snapshot.navigation = tracking->navigation.snapshot;
    } else if (tracking->system == NG_CONSTELLATION_GALILEO) {
        NgNavigationGalileoPrompt(&tracking->navigation, promptInPhase, tracking->snapshot.pll,
                                  tracking->expected);
        tracking->snapshot.navigation = tracking->navigation.snapshot;
    }
    if (tracking->system == NG_CONSTELLATION_BEIDOU) {
        BeidouPrompt(tracking, tracking->beidouDataI / (double)tracking->accumulated);
    } else if (tracking->navigation.snapshot.towValid) {
        if (tracking->navigation.snapshot.boundarySample == tracking->expected) {
            tracking->transmitBoundary = tracking->navigation.snapshot.towSeconds;
            tracking->transmitMilliseconds = 0;
            tracking->transmitTimeValid = 1;
        } else if (tracking->transmitTimeValid) {
            tracking->transmitMilliseconds += tracking->period / 1023u;
        }
        tracking->snapshot.navigation.transmitTimeSeconds =
            fmod(tracking->transmitBoundary + (double)tracking->transmitMilliseconds / 1000.0 +
                     tracking->codePhase / 1023000.0,
                 604800.0);
        if (!tracking->transmitTimeValid) {
            tracking->snapshot.navigation.towValid = 0;
        }
    } else {
        tracking->transmitTimeValid = 0;
    }
    double elapsed =
        (double)(tracking->start - tracking->seed.firstSample) / tracking->stream.sampleRateHz;
    tracking->snapshot.codePhaseChips = tracking->codePhase;
    double reference =
        fmod(tracking->seed.codePhaseChips +
                 elapsed * 1023000.0 * (1.0 + tracking->seed.dopplerHz / 1575420000.0),
             tracking->period);
    double delay = reference - tracking->startPhase;
    if (delay > tracking->period / 2.0) {
        delay -= tracking->period;
    }
    if (delay < -(double)tracking->period / 2.0) {
        delay += tracking->period;
    }
    tracking->snapshot.codeDelayChips = delay;
    tracking->snapshot.firstSample = tracking->start;
    tracking->snapshot.endSample = tracking->expected;
    {
        double rawDoppler = tracking->carrierHz - (double)tracking->stream.digitalIfHz;
        double dt = (double)tracking->accumulated / tracking->stream.sampleRateHz;
        double tau = (double)tracking->config.dopplerSmoothingMs / 1000.0;
        tracking->smoothedDopplerHz =
            tau > 0 ? tracking->smoothedDopplerHz +
                          dt / (tau + dt) * (rawDoppler - tracking->smoothedDopplerHz)
                    : rawDoppler;
        tracking->snapshot.dopplerHz = tracking->smoothedDopplerHz;
    }
    tracking->snapshot.dllError = dll;
    tracking->snapshot.carrierError = error;
    tracking->snapshot.tapCount = tracking->observeIntegration ? tracking->config.tapCount : 3u;
    for (tapIndex = 0; tapIndex < tracking->snapshot.tapCount; ++tapIndex) {
        unsigned source = tracking->observeIntegration ? tapIndex : promptTap + tapIndex - 1;
        tracking->snapshot.i[tapIndex] = tracking->sumI[source] / (double)tracking->accumulated;
        tracking->snapshot.q[tapIndex] = tracking->sumQ[source] / (double)tracking->accumulated;
        tracking->snapshot.offset[tapIndex] = tracking->offsets[source];
    }
    ClearIntegration(tracking);
}

/** Mix one chunk with the sinusoidal reference or the selected unquantized carrier. */
static void MixTrackingChunk(TNgTracking *tracking, const TNgIqView *window, size_t position,
                             size_t count, int squareCarrier)
{
    if (window->format == 0 || window->format == NG_FORMAT_CI8) {
        (tracking->config.fastCarrier ? NgSearchMixPrefixCi8Lanes : NgSearchMixPrefixCi8)(
            tracking->prefix, window->samples + position, count, tracking->stream.sampleRateHz,
            tracking->carrierHz, tracking->carrierPhase, squareCarrier,
            tracking->stream.spectrumInverted);
    } else {
        NgSearchCarrier(tracking->carrier, count, tracking->stream.sampleRateHz,
                        tracking->carrierHz, tracking->carrierPhase, squareCarrier);
        NgSearchLoadNative(tracking->values, window, position, count,
                           tracking->stream.spectrumInverted);
        NgSearchMix(tracking->values, tracking->carrier, count);
        NgSearchPrefix(tracking->prefix, tracking->values, count);
    }
}

/** Stream across arbitrary window splits and invalidate rather than integrate across gaps. */
int NgTrackingProcess(TNgTracking *tracking, const TNgIqView *window, TNgError *error)
{
    size_t position = 0;
    if (!tracking || !window) {
        return NgFail(error, "Missing tracking input");
    }
    if (!tracking->snapshot.active || !window->meta.count) {
        return NG_OK;
    }
    if (window->meta.epoch != tracking->seed.epoch || (window->meta.flags & NG_BLOCK_GAP) ||
        (tracking->started && window->meta.firstSample != tracking->expected) ||
        window->meta.firstSample < tracking->seed.firstSample) {
        tracking->snapshot.active = 0;
        tracking->snapshot.holdover = 0;
        return NG_OK;
    }
    if (!tracking->started) {
        double elapsed = (double)(window->meta.firstSample - tracking->seed.firstSample) /
                         tracking->stream.sampleRateHz;
        tracking->codePhase =
            fmod(tracking->seed.codePhaseChips + elapsed * tracking->initialCode, tracking->period);
        tracking->expected = window->meta.firstSample;
        tracking->snapshot.trackingStartSample = window->meta.firstSample;
        tracking->started = 1;
    }
    while (position < window->meta.count) {
        size_t count;
        unsigned tap;
        if (!tracking->accumulated) {
            tracking->observeIntegration = tracking->observeRequested;
            double remaining = (double)tracking->period - tracking->codePhase;
            tracking->target = (size_t)ceil(remaining * tracking->stream.sampleRateHz /
                                            tracking->snapshot.codeRateHz);
            if (!tracking->target) {
                tracking->target = 1;
            }
            tracking->start = tracking->expected;
            tracking->startPhase = tracking->codePhase;
        }
        count = tracking->target - tracking->accumulated;
        if (count > NG_TRACKING_CHUNK) {
            count = NG_TRACKING_CHUNK;
        }
        if (count > window->meta.count - position) {
            count = window->meta.count - position;
        }
        if (tracking->config.mixerBits != 0 &&
            (window->format == 0 || window->format == NG_FORMAT_CI8)) {
            NgSearchMixPrefixCi8Arithmetic(
                tracking->prefix, window->samples + position, count, tracking->stream.sampleRateHz,
                tracking->carrierHz, tracking->carrierPhase, tracking->stream.spectrumInverted,
                tracking->config.mixerBits);
        } else {
            MixTrackingChunk(tracking, window, position, count, tracking->config.squareCarrier);
        }
        /* Each tap and Galileo half-chip probe sums whole chip runs of the mixed samples.
         * Runs follow the exact NgTrackingReplica sample-to-chip assignment. */
        if (tracking->snapshot.gpsSignal == NG_GPS_L1C_PILOT) {
            L1cTaps(tracking, count);
        } else {
            for (tap = 0; tap < tracking->config.tapCount; ++tap) {
                double inPhase;
                double quadrature;
                unsigned prompt = tracking->config.tapCount / 2;
                if (!tracking->observeIntegration && (tap + 1 < prompt || tap > prompt + 1)) {
                    continue;
                }
                NgTrackingCorrelateRuns(
                    tracking->prefix, count, tracking->codePhase, tracking->snapshot.codeRateHz,
                    tracking->stream.sampleRateHz, tracking->chips, tracking->period,
                    tracking->offsets[tap], tracking->system != 1, &inPhase, &quadrature);
                tracking->sumI[tap] += inPhase;
                tracking->sumQ[tap] += quadrature;
            }
        }
        if (tracking->system == NG_CONSTELLATION_BEIDOU) {
            double inPhase, quadrature;
            NgTrackingCorrelateRuns(tracking->prefix, count, tracking->codePhase,
                                    tracking->snapshot.codeRateHz, tracking->stream.sampleRateHz,
                                    tracking->beidouData, tracking->period, 0, 1, &inPhase,
                                    &quadrature);
            tracking->beidouDataI += inPhase;
        }
        const int checkB1c =
            tracking->system == NG_CONSTELLATION_BEIDOU && tracking->snapshot.integrations < 30;
        if (tracking->system == NG_CONSTELLATION_GALILEO || checkB1c) {
            const double probe = checkB1c ? 2.0 / 3.0 : 0.5;
            for (unsigned side = 0; side < 2; ++side) {
                double inPhase, quadrature;
                NgTrackingCorrelateRuns(
                    tracking->prefix, count, tracking->codePhase, tracking->snapshot.codeRateHz,
                    tracking->stream.sampleRateHz, tracking->chips, tracking->period,
                    side == 0 ? -probe : probe, 1, &inPhase, &quadrature);
                tracking->sideI[side] += inPhase;
                tracking->sideQ[side] += quadrature;
            }
        }
        /* Reuse the scratch after all loop taps have consumed the selected mixer output. */
        if ((tracking->config.squareCarrier || tracking->config.mixerBits) &&
            !tracking->discardFirst) {
            double referenceI, referenceQ;
            MixTrackingChunk(tracking, window, position, count, 0);
            if (tracking->snapshot.gpsSignal == NG_GPS_L1C_PILOT) {
                L1cCorrelate(tracking, count, tracking->l1cPilot, 0, &referenceI, &referenceQ);
            } else {
                NgTrackingCorrelateRuns(
                    tracking->prefix, count, tracking->codePhase, tracking->snapshot.codeRateHz,
                    tracking->stream.sampleRateHz, tracking->chips, tracking->period,
                    tracking->offsets[tracking->config.tapCount / 2], tracking->system != 1,
                    &referenceI, &referenceQ);
            }
            tracking->cn0PromptI += referenceI;
            tracking->cn0PromptQ += referenceQ;
        }
        tracking->codePhase =
            fmod(tracking->codePhase +
                     (double)count * tracking->snapshot.codeRateHz / tracking->stream.sampleRateHz,
                 tracking->period);
        tracking->carrierPhase = fmod(tracking->carrierPhase + (double)count * tracking->carrierHz /
                                                                   tracking->stream.sampleRateHz,
                                      1.0);
        tracking->accumulated += count;
        tracking->expected += count;
        position += count;
        if (tracking->accumulated == tracking->target) {
            if (tracking->discardFirst) {
                tracking->discardFirst = 0;
                ClearIntegration(tracking);
                memset(tracking->sideI, 0, sizeof(tracking->sideI));
                memset(tracking->sideQ, 0, sizeof(tracking->sideQ));
            } else {
                Complete(tracking);
            }
            if (!tracking->snapshot.active) {
                return NG_OK;
            }
        }
        if (!isfinite(tracking->carrierHz) || !isfinite(tracking->snapshot.codeRateHz) ||
            tracking->snapshot.codeRateHz < 1000000 || tracking->snapshot.codeRateHz > 1050000) {
            return NgFail(error, "Tracking loop left the supported L1 code-rate range");
        }
    }
    return NG_OK;
}

/** Copy a completed integration on the owning thread. */
void NgTrackingRead(const TNgTracking *tracking, TNgTrackingSnapshot *snapshot)
{
    *snapshot = tracking->snapshot;
}

/** Change interest only outside jobs; an in-flight integration retains its geometry. */
void NgTrackingRestoreBroadcast(TNgTracking *tracking, const TNgBroadcast *broadcast)
{
    tracking->navigation.snapshot.broadcast = *broadcast;
    tracking->navigation.snapshot.broadcast.towValid = 0;
    tracking->snapshot.navigation.broadcast = tracking->navigation.snapshot.broadcast;
}

/** Change interest only outside jobs; an in-flight integration retains its geometry. */
void NgTrackingObserve(TNgTracking *tracking, int observed)
{
    tracking->observeRequested = observed != 0;
}

/** Release private channel workspace. */
void NgTrackingDestroy(TNgTracking *tracking)
{
    free(tracking);
}

int NgTrackingSeedEgnos(TNgTracking *tracking, const TNgAcquisitionResult *result,
                        void (*prompt)(void *, double, uint64_t), void *context, TNgError *error)
{
    if (!result || result->prn < 1 || result->prn > 2 || !prompt ||
        NgTrackingSetSignal(tracking, NG_CONSTELLATION_GPS, error) != NG_OK ||
        NgTrackingSeed(tracking, result, error) != NG_OK) {
        return NgFail(error, "Cannot initialize EGNOS C/A tracking");
    }
    NgEgnosCode(result->prn - 1, tracking->chips);
    tracking->egnosPrompt = prompt;
    tracking->egnosContext = context;
    return NG_OK;
}
