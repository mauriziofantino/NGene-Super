/** @file pvt.h @brief Common-epoch broadcast position/velocity/time, double precision C API. */
#ifndef NGENE_PVT_H
#define NGENE_PVT_H
#include "ngene/tracking.h"
#include "ngene/sbas.h"

/** Real line of sight at the solution epoch; all entries participated in the solve. */
typedef struct {
    unsigned prn;           /**< Broadcast satellite PRN. */
    unsigned constellation; /**< Broadcast satellite identity. */
    TNgGpsSignal gpsSignal; /**< GPS observation selected for this PRN. */
    double azimuth;         /**< Azimuth clockwise from north in radians. */
    double elevation;       /**< Elevation above the local horizon in radians. */
    double codeResidual;    /**< Post-fit code residual in metres before temporal filtering. */
    double ionosphere;      /**< Slant code delay subtracted in the final iteration [m]. */
    double
        troposphere;   /**< Slant neutral atmosphere delay subtracted in the final iteration [m]. */
    int assistedOrbit; /**< This row used a cached orbit, including provisional code solutions. */
} TNgPvtSatelliteView;

/** Copied solution; availability is an estimation result, not an integrity guarantee. */
typedef struct {
    TNgPvtMethod method;        /**< Selected position estimator. */
    unsigned graphEpochs;       /**< Number of measured epochs in the current FGO window. */
    int available;              /**< Position/clock iteration converged with full rank. */
    int motionInconsistent;     /**< Code displacement disagrees with recent Doppler velocity. */
    int coarseTime;             /**< Provisional epoch fitted from code phases before RF time. */
    unsigned provisionalCodes;  /**< Used code periods still awaiting full RF TOW validation. */
    unsigned confirmedCodes;    /**< Earlier provisional code periods confirmed by RF this epoch. */
    unsigned rejectedCodes;     /**< Previous ambiguous periods contradicted by measured RF time. */
    unsigned startupAssistance; /**< 1 when cached broadcast data assists the fix. */
    int velocityAvailable;      /**< Doppler velocity/drift solve has full rank. */
    unsigned satellites;        /**< Total admitted observations. */
    unsigned gps;               /**< Admitted GPS observations. */
    unsigned galileo;           /**< Admitted Galileo observations. */
    uint64_t epoch;             /**< Receiver continuity generation. */
    uint64_t sample;            /**< Receiver observation index within the stream. */
    double towSeconds;          /**< Nominal receiver TOW before constellation bias. */
    double ecef[3];             /**< Receiver ECEF position in metres. */
    double velocity[3];         /**< Receiver ECEF velocity in metres per second. */
    double latitude;            /**< WGS84 geodetic latitude in radians. */
    double longitude;           /**< WGS84 longitude in radians. */
    double height;              /**< WGS84 ellipsoidal height in metres. */
    double clockGps;            /**< GPS code clock bias in metres. */
    double clockGalileo;        /**< Galileo code clock bias in metres. */
    double clockDrift;          /**< Common receiver drift in metres per second. */
    unsigned codeDegreesOfFreedom;     /**< Redundant code rows in the accepted position fit. */
    double residualRms;                /**< Post-fit code residual RMS [m]. */
    int dopAvailable;                  /**< Geometry has full rank. */
    double gdop;                       /**< Geometric dilution of precision. */
    double hdop;                       /**< Horizontal dilution of precision. */
    double vdop;                       /**< Vertical dilution of precision. */
    unsigned skyCount;                 /**< Number of real solved lines of sight. */
    TNgPvtSatelliteView sky[64];       /**< Solution-epoch satellite sky geometry. */
    unsigned egnosPrn;                 /**< Current auxiliary GEO PRN. */
    unsigned egnosFrames;              /**< CRC-valid frames in the current GEO assignment. */
    unsigned egnosCorrected;           /**< GPS observations using differential corrections. */
    unsigned egnosIonosphereCorrected; /**< GPS observations using the SBAS ionosphere grid. */
    unsigned ionosphereCorrected[3];   /**< Applied delays for GPS, Galileo and BeiDou. */
    unsigned beidou;                   /**< Admitted B1C measurements. */
    double clockBeidou;                /**< Independent B1C receiver code bias [m]. */
    unsigned lockedChannels, timedChannels; /**< PLL and PLL with RF time at submission. */
    double publishedSeconds;  /**< Monotonic result publication instant, zero until first result. */
    double signalAge;         /**< Sample time elapsed since the computed epoch in seconds. */
    uint64_t submittedSample; /**< Latest submission, including pending work. */
    uint64_t qualifiedSample; /**< Last conventional code-qualified solution, zero if absent. */
    double qualifiedPosition[3]; /**< Last qualified latitude/longitude [rad] and height [m]. */
    double qualifiedAge;         /**< Elapsed signal seconds since the last qualified position. */
    unsigned searchOnlyCache[3]; /**< Historical orbits excluded from PVT. */
    unsigned validCache[3];      /**< Reusable C/A, E1 and B1C orbits at this epoch. */
    double utcMeasured, utcUncertainty; /**< Applied host UTC measurement and uncertainty [s]. */
    int boundedPosition;        /**< Active assistance has a position and a valid error radius. */
    int haveSearchOffset;       /**< Search oscillator correction available. */
    double searchOffsetHz;      /**< L1/E1 search-centre shift in Hz. */
    double assistanceDopplerHz; /**< Configured oscillator and dynamics bound [Hz]. */
} TNgPvtSnapshot;

/** @brief Check code redundancy, geometry and residuals for reuse of a conventional fix.
 * @param[in] solution Current epoch result, including any ambiguity decisions.
 * @return One if suitable for aiding. This check is not a protection level.
 */
int NgPvtCodeQualified(const TNgPvtSnapshot *solution);

/** @brief Estimate the common epoch error before broadcast time is decoded.
 * @param[in] channels Private GPS C/A or Galileo E1 integer candidates.
 * @param[in] selected Slot mask of the candidate code measurements.
 * @param[in] epoch Stream continuity generation.
 * @param[in] sample Common measurement sample.
 * @param[in] sampleRate Complex sample rate in Hz.
 * @param[in] receiver Coarse ECEF reference in metres.
 * @param[in] reception Approximate common reception TOW in seconds.
 * @param[out] offset Estimated common shift in seconds, before primary rounding.
 * @return Number of rows for a redundant, bounded fit, or zero.
 */
unsigned NgPvtRefineCodeEpoch(const TNgTrackingSnapshot channels[64], uint64_t selected,
                              uint64_t epoch, uint64_t sample, double sampleRate,
                              const double receiver[3], double reception, double *offset);

/** Raw common-epoch code and Doppler observables, before broadcast corrections. */
typedef struct {
    uint64_t epoch;           /**< Receiver continuity generation. */
    uint64_t sample;          /**< Receiver observation index within the stream. */
    unsigned prn;             /**< Broadcast satellite PRN. */
    unsigned constellation;   /**< Satellite identity. */
    double nativeTransmitTow; /**< Native code-time TOW [s]. */
    double commonTransmitTow; /**< Nominal GPST-equivalent code-time TOW [s]. */
    double pseudorange; /**< Code range from supplied receiver TOW, including clock biases [m]. */
    double dopplerHz;   /**< Measured carrier Doppler with IF removed [Hz]. */
    double rangeRate;   /**< Doppler-derived range rate, positive away [m/s]. */
} TNgPvtObservation;

/** @brief Form a broadcast observation at a receiver sample.
 * @param[in] channel Completed tracking and navigation snapshot.
 * @param[in] epoch Receiver continuity generation.
 * @param[in] sample Observation sample index in that generation.
 * @param[in] sampleRate Native sample rate in hertz.
 * @param[in] receiverTow Nominal receiver time in GPS week seconds.
 * @param[out] observation Caller-provided result.
 * @retval NG_OK The observation was written.
 * @retval NG_END The channel lacks usable data or belongs to another epoch.
 * @retval NG_ERROR The caller supplied invalid input.
 */
int NgPvtObserve(const TNgTrackingSnapshot *channel, uint64_t epoch, uint64_t sample,
                 double sampleRate, double receiverTow, TNgPvtObservation *observation);

/** @brief Propagate broadcast ephemeris at the native transmit time.
 * @param[in] broadcast Validated clock and ephemeris data.
 * @param[in] constellation GNSS signal identifier.
 * @param[in] transmitTime Satellite transmit time in the constellation time scale, in seconds of week.
 * @param[out] position Satellite ECEF coordinates in metres.
 * @param[out] velocity Satellite ECEF velocity in metres per second.
 * @param[out] clock Satellite clock correction in seconds.
 * @param[out] drift Satellite clock drift in seconds per second.
 * @return One for a valid propagated state, zero otherwise.
 */
int NgPvtSatellite(const TNgBroadcast *broadcast, unsigned constellation, double transmitTime,
                   double position[3], double velocity[3], double *clock, double *drift);
/** Maximum extrapolation for GPS/Galileo acquisition hypotheses only [s]. */
#define NG_ACQUISITION_ORBIT_AGE (72.0 * 3600.0)

/** @brief Extrapolate GPS or Galileo geometry for a first search, never for observations.
 * @param[in] broadcast Previously healthy broadcast with externally checked absolute age.
 * @param[in] constellation GPS or Galileo.
 * @param[in] transmitTime Approximate time of week [s].
 * @param[out] position Predicted satellite ECEF coordinates [m].
 * @param[out] velocity Predicted ECEF velocity [m/s].
 * @return One if usable for search. No satellite clock is exported.
 */
int NgPredictSearchOrbit(const TNgBroadcast *broadcast, unsigned constellation, double transmitTime,
                         double position[3], double velocity[3]);

/** @brief Solve common-epoch code/Doppler with broadcast ionosphere enabled and no SBAS.
 * @param[in] channels Array of 64 tracking snapshots.
 * @param[in] epoch Receiver continuity generation.
 * @param[in] sample Solution sample index.
 * @param[in] sampleRate Native sample rate in hertz.
 * @param[out] solution Caller-owned result with availability flags.
 */
void NgPvtCompute(const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                  double sampleRate, TNgPvtSnapshot *solution);
/** @brief Solve common-epoch code/Doppler without SBAS.
 * @param[in] channels Array of 64 tracking snapshots.
 * @param[in] epoch Receiver continuity generation.
 * @param[in] sample Solution sample index.
 * @param[in] sampleRate Native sample rate in hertz.
 * @param[in] broadcastIonosphere Nonzero to use eligible broadcast delays.
 * @param[out] solution Caller-owned result with availability flags.
 */
void NgPvtComputeWithIonosphere(const TNgTrackingSnapshot channels[64], uint64_t epoch,
                                uint64_t sample, double sampleRate, int broadcastIonosphere,
                                TNgPvtSnapshot *solution);
/** @brief Solve common-epoch position, velocity and clock with optional SBAS.
 * @param[in] channels Array of 64 snapshots, including unused receiver slots.
 * @param[in] epoch Receiver continuity generation.
 * @param[in] sample Epoch sample index in the receiver timeline.
 * @param[in] sampleRate Native sample rate in hertz.
 * @param[in] broadcastIonosphere Nonzero to apply eligible broadcast delays.
 * @param[in] sbas Optional GEO correction bank, borrowed for this call. A valid
 * SBAS grid delay takes precedence over the GPS broadcast delay.
 * @param[out] solution Caller-owned result. Check availability flags before use.
 * The caller must keep all inputs stable for the duration of the call.
 */
void NgPvtComputeAugmented(const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                           double sampleRate, int broadcastIonosphere,
                           const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution);

/** Solve using at most one eligible GPS code per PRN, with the requested preference. */
void NgPvtComputePreferredGps(const TNgTrackingSnapshot channels[64], uint64_t epoch,
                              uint64_t sample, double sampleRate, int broadcastIonosphere,
                              int preferGpsL1c, const TNgSbasCorrections *sbas,
                              TNgPvtSnapshot *solution);
/** Bounded GNSS factor graph, with one node per accepted epoch. */
#define NG_PVT_GRAPH_EPOCHS 5

/** One accepted weighted epoch estimate and its marginal ECEF variances. */
typedef struct {
    double position[3], velocity[3];
    double positionVariance[3], velocityVariance[3];
    double interval; /**< Seconds from the preceding graph node. */
    int velocityAvailable;
} TNgPvtEpochFix;

/** Receiver-owned temporal state. Initialise to zero before first use. */
typedef struct {
    TNgPvtMethod method;
    uint64_t epoch, sample;
    unsigned count;
    TNgPvtEpochFix fixes[NG_PVT_GRAPH_EPOCHS];
    int graphPriorAvailable;      /**< Oldest active node has a marginal prior. */
    double graphPrior[3][2];      /**< Predicted boundary position [m] and velocity [m/s]. */
    double graphCovariance[3][3]; /**< Boundary position variance, cross term, velocity variance. */
    double graphOldestVelocityWeight; /**< Doppler factor weight used in the latest solved graph. */
    double processDensity;            /**< Effective process spectral density for this estimator. */
    double graphOldestWeight;         /**< Code factor weight used in the latest solved graph. */
    double state[3][2];               /**< Per axis: ECEF position [m] and velocity [m/s]. */
    double covariance[3][2][2];       /**< Per-axis covariance of position and velocity. */
} TNgPvtEstimator;

/** Solve an epoch and, for temporal methods, update the caller-owned estimator. */
void NgPvtComputeEstimated(TNgPvtEstimator *estimator, TNgPvtMethod method,
                           const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                           double sampleRate, int broadcastIonosphere, int preferGpsL1c,
                           const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution);
/** Solve with optional process noise settings. A NULL pointer uses built-in defaults. */
void NgPvtComputeConfigured(TNgPvtEstimator *estimator, TNgPvtMethod method,
                            const TNgPvtProcessNoise *noise, const TNgTrackingSnapshot channels[64],
                            uint64_t epoch, uint64_t sample, double sampleRate,
                            int broadcastIonosphere, int preferGpsL1c,
                            const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution);
#endif
