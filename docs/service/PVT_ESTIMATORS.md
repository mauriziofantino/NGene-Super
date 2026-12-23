# Receiver position estimators

Select **Receiver > Navigation & PVT > Position estimator** before starting
the receiver. Profiles store the selection as `navigation.pvt_method`. Older
profiles default to unweighted LMS. All methods use the existing observation,
satellite, clock, ionosphere, troposphere, SBAS and constellation admission path.

| Profile value | Estimation method |
| --- | --- |
| `lms` | Iterative unweighted least squares for position and code clocks, with a separate Doppler solve. Column-pivoted Householder QR checks numerical rank relative to the leading pivot, retaining the existing absolute floor. |
| `weighted_lms` | Start from the unweighted position iteration. Whiten code and Doppler rows using a bounded elevation and tracking C/N0 weight. |
| `kalman_static` | Position-only random walk with fixed zero velocity and process power of 0.0004 m²/s per ECEF axis. |
| `kalman_dynamic` | ECEF position and velocity with constant-velocity transition and continuous white acceleration of 4 m²/s³ per axis. The prediction and new epoch measurements are combined by whitened least squares. |
| `factor_graph` | Jointly optimize position and velocity over up to five accepted GNSS epochs, using unary code position and Doppler velocity factors and binary constant-velocity motion factors. |

The profile and web configuration expose these process spectral densities.
A value of zero selects the built-in default.

| Profile key in `[navigation]` | Default | Applies to |
| --- | ---: | --- |
| `kalman_static_position_density` | 0.0004 m²/s | Static Kalman ECEF position random walk |
| `kalman_dynamic_acceleration_density` | 4 m²/s³ | Dynamic Kalman white acceleration |
| `fgo_acceleration_density` | 4 m²/s³ | Graph white acceleration, including the boundary prior |

LMS and weighted LMS solve each epoch independently, so they have no motion
process parameter. Their solver stopping and rank tolerances are internal.

The relative WLS weight is `10^((clamp(C/N0,30,46)-40)/10) *
max(0.25,sin(elevation))^2`. Missing C/N0 uses 40 dB-Hz. This is a
working noise model for comparing estimators. It has not been calibrated
against measurements from each front end. Temporal methods use the weighted
QR covariance diagonals and nominal code/range-rate standard deviations of
3 m and 0.3 m/s, with variance floors of 1 m² and 0.01 (m/s)².
With redundant code observations, the weighted post-fit residual power per
degree of freedom can raise the nominal code variance. This accounts for
excess residual noise beyond what the geometry and C/N0 weights predict. Measurement
covariances between ECEF axes are approximated as zero. Per-system code
clocks and common Doppler drift are estimated and reported at each epoch.
DOP, code residual RMS and sky geometry describe the accepted epoch fit.

Temporal state is private to the receiver and is reset on a continuity
change, sample regression, or a gap greater than five seconds since the last
accepted epoch. There is no position output without an accepted current fix.
The dynamic modes use sample-derived elapsed time. The graph uses the same
double-precision QR as LMS, with separate Huber weights for the normalized
3-D code-position and Doppler-velocity factors (cutoff 3, at most four QR
passes). The two weights also carry through elimination of the outgoing node. When the
window fills, a Gaussian boundary prior transfers the outgoing node's
information to its successor. QR incorporates the outgoing observations at
their final weights. The transition propagates their mean and covariance,
including the position/velocity cross term. The retained node's own
measurements are included only in the active graph.

Kalman updates normalize position and Doppler innovations separately against
predicted plus measurement variance. A 3-D norm above four inflates only the
corresponding observation covariance by norm/4. These thresholds are working
settings, with validation on truth-referenced recordings still pending.

The graph and filters still use epoch solutions as measurement factors.
Satellite-level factors and propagation of the per-system clock biases and
common drift require an explicit continuous receiver-clock reference.

The local thesis describes GNSS factors, motion factors and QR elimination in
chapter 3, including a separate tightly coupled GNSS/INS formulation.
EVO adapts the GNSS-only model to its existing epoch estimator. [Pighini thesis](../PVT/Tesi_Pighini_FactorGraph_GNSS_INS.md#33-factor-graphs-for-gnss)

ROS robot_localization illustrates prediction and selective correction.
PX4 EKF2 illustrates fusion of GNSS position and velocity with inertial
prediction. EVO uses the existing C QR and a GNSS-only motion model.
[ROS EKF](https://github.com/cra-ros-pkg/robot_localization/blob/rolling-devel/src/ekf.cpp)
[PX4 EKF2](https://docs.px4.io/main/en/advanced_config/tuning_the_ecl_ekf)

GraphGNSSLib demonstrates nonlinear optimization of individual pseudorange
and Doppler measurements. GTSAM documents relinearization and elimination
of expired states into a boundary prior. EVO implements boundary elimination with its existing C QR. Satellite-level factors would require a larger block system and a receiver clock referenced across epochs.
[GraphGNSSLib](https://github.com/weisongwen/GraphGNSSLib)
[GTSAM filtering and smoothing](https://borglab.github.io/gtsam/kalmanfilteringandsmoothing/)

Windows x64 synthetic tests cover constellation combinations, low C/N0
weighting, static response, Doppler-driven motion, an anomalous code-position
epoch, and graph window/continuity. The controller and browser tests cover
profile persistence and estimator selection. Native Linux, macOS and
truth-referenced RF accuracy comparisons are pending.
