# Decisions and increments

NGene is the basis of the project. Every future GNSS module will begin with analysis of the corresponding original code, documenting reuse, adaptation, and replacement in the [migration map](LEGACY_MIGRATION.md).

## Proposal for review

The [digital signal generator study](GENERATORE_GNSS.md) proposes a separate EVO process and a software-only first demo. Its [milestones and validation plan](GENERATORE_GNSS_VALIDAZIONE.md) await architectural approval.

## Accepted requirements

Every supported receiver setting must be editable in the GUI and persist
through the receiver profile. Expose settings for each supported constellation,
including acquisition, tracking and navigation. Use a single control for
settings shared by the signal chain. Compatibility aliases use the control
for their canonical key. When a setting is specific to a signal or stage,
label it there and validate values against that signal's processing contract.


EVO uses C11 on Windows, Linux and macOS for Intel/AMD and ARM. The
[SDR migration](PIANO_SDR_RX_TX_SOL.md) consolidates HackRF, bladeRF, Pluto
and RTL-SDR behind one native EVO library with a single libusb per package.
Vendor host SDKs serve as references during the migration. HackRF One and
RTL2832U/R820T have opt-in direct RX candidates. Adopting either candidate
depends on the physical and platform qualification in the SDR plan.
SoapySDR and a C++ engine remain outside the scope.

The engine is the sole logical consumer of the GNSS ring: all channels receive the same stream portion. Conditioning is separate and can be disabled. FFTs, correlations, and other DSP building blocks are internal libraries, with appropriate SIMD/NEON backends and no FFTW. FAST XOR may retain controlled approximations; PRECISE will use SIMD products. Historical CPU utilization figures are not mandatory thresholds.

## Implemented now

- C API and strict, validated INI configuration.
- Receiver lifecycle and native HackRF, RTL-SDR, bladeRF and fixed-profile SiGe I/Q frontends.
- CI8, CU8, SC16 Q11 and CI16 Q15 file replay; one active source per service. Parallel live reception
  and replay use separate processes. Deterministic input generation is confined to tests
  and optional documentation capture tooling.
- Dedicated common-source worker, exact SIMD conversion to signed CI8/CI16, aligned SPSC rings, window assembly and common dispatch.
- Channel state contract and validation; optional dispatcher with a fixed pool and dynamic jobs per window. GPS/Galileo tracking, navigation and a first broadcast PVT are integrated with the current status limits.
- Optional GPS L1 C/A acquisition for PRNs 1..32, retaining coarse search, Doppler/code refinement, and independent 3-of-4 confirmation; numerical adaptations and validation limits are recorded in [GPS acquisition](GPS_ACQUISITION.md). This is not tracking or a navigation fix.
- Galileo E1-B acquisition for PRNs 1..32 with 4-ms coherent periods, eight sums and 3-of-4 confirmation; common wrong-Doppler noise policy with GPS. See [scope/limits](GALILEO_ACQUISITION.md). Independent controller/CLI/INI configuration and selected-channel maps are integrated; RTL recording/recovery evidence is documented in the current performance report.
- Recorder, segments, metadata, and overflow/EOF/stop handling.
- Controller, dark GUI with separate configuration/observation, common-stream recording with ADC/transport provenance, and file transfers.
- Separate DSP library for FFT, statistics, and power; common APIs with SSE2/NEON backends selected for the target. Spectrum/waterfall, histograms, and runtime configuration.
- Diagnostics with end-to-end PSD integrity, synchronized 2D and rectangular relief waterfalls, independent histograms, and I/Q statistics.
- Separate hardware/signal tuning and NCO/digital IF contract. Streaming DC removal is retired; historical conditioning keys are ignored on import and omitted on save.
- SSE2/NEON intrinsics primitives and C reference; native Windows MSVC x64/ARM64 presets.
- Core portability and tests; documentation of checks actually performed.

## Proposed increments

### GPS L1C

1. PVT first. Identify the code that produced each GPS observation, admit one
   measurement per PRN, and save the receiver's preference in
   `[navigation] gps_pvt_signal=l1ca|l1c`. Use the other code when the preferred
   one cannot contribute at the current epoch. Keep one GPS clock bias.
2. Apply the existing elevation-dependent tropospheric model and the GPS
   Klobuchar model to eligible L1C measurements. The L1C producer supplies the
   CNAV-2 subframe 3 page 1 coefficients and the subframe 2 group delay and
   component-specific ISC. Keep SBAS corrections on the existing L1 C/A path.
3. Add L1C primary and overlay replicas, coarse acquisition, refinements and
   confirmation, then tracking and CNAV-2 on the shared input. Preserve GPS
   satellite identity across the two signals and keep their broadcast caches
   distinct. Check simultaneous tracking and PVT selection on RF replay.

The PVT selection and correction path accepts synthetic L1C observations.
The DSP library now generates L1C pilot, data and overlay replicas for
PRNs 1–32. The navigation library implements CNAV-2 channel decoding
and maps valid payloads into sample-anchored PVT inputs. Real HackRF
replay has reached prompt extraction and decoder rejection of the
recorded patterns. A successful CNAV-2 frame and an RF-derived L1C
solution remain unverified. [RF replay evidence](../../development/profiling/L1C/README.md).
Receiver configuration exposes the following operational acquisition strategies:

| Mode | Per-PRN acquisition and tracking policy |
|---|---|
| C/A only | Acquire and track C/A. |
| L1C assisted C/A | Acquire C/A, then use its code phase and Doppler to test ten L1C code epochs. Track L1C after independent confirmation, or track C/A on failure. A later reacquisition reruns the selection. |
| Pure L1C | Search L1C data directly, then track the TMBOC pilot and demodulate the data component. |
| Hybrid | Search L1C first. Fall back to C/A when the L1C attempt fails. Maintain one tracked assignment per PRN. |

Do not select an L1C code solely because C/A was detected. Test each mode
on identical I/Q with L1C present, absent and interrupted. Compare time
to first confirmed lock, reacquisition, false locks, CPU cost and PVT.
The L1C assignment feeds CNAV-2 on the live input. Its broadcast state is
kept separate from the LNAV cache. Only a healthy observation with valid
CNAV-2 time, ephemerides and ISC can contribute to a GPS L1C PVT.
[IS-GPS-800J](https://www.gps.gov/sites/default/files/2025-07/IS-GPS-800J.pdf)

The [frontend stream decision record](FRONTEND_STREAM_DECISIONS.md) records completed
Windows SiGe USB checks and current stream/display contracts. The [arithmetic review plan](PIANO_ARITMETICHE.md)
defines the next kernel work for the receiver and RF monitor. The [DSP options study](DSP_OPTIONS_PLAN.md)
records earlier evidence for the comparison.
GPS/Galileo DLL/FLL/PLL, multi-correlator tracking, bounded slot allocation and a shared tracking pool are integrated with the limits in [TRACKING.md](TRACKING.md). GPS LNAV, Galileo I/NAV, consistent ephemeris caches, common-epoch code/Doppler and selectable broadcast PVT estimators are integrated. Full Classic supervision, tightly coupled estimation and integrity qualification remain pending. See [position estimators](PVT_ESTIMATORS.md). The increments
below retain their platform and RF validation requirements even where adapter or replay
support exists.

For BeiDou B1C, acquisition, tracking, B-CNAV1 and the mixed PVT are connected
on replay. B8 accuracy qualification starts with per-satellite code timing
and pseudorange on the common sample, using the existing least-squares PVT
as the benchmark. [BeiDou analysis and test plan](PIANO_INCREMENTALE_EVO.md#piano-operativo-di-verifica-beidou-b1c) ·
[B8–B10 evidence](../../development/profiling/B8/README.md)

1. **GNSS DSP contracts and kernels:** expand Galileo PRN coverage and validate recorded/live Galileo separately; port useful NCO, replicas, and correlations from the archive; define scaling/ranges and a C reference before x86/ARM SIMD. Compare safe historical XOR, candidate SAD, and products against the acquisition/channel requirements; do not presume a winner. Approximate arithmetic remains experimental.
2. **Tracking:** adapt NGene algorithms behind the APIs, with private scratch and explicit integration. Implement tracking, HOLDOVER and fast reacquisition; revisit the channel contract as real algorithms are connected.
3. **Navigation and assistance:** [Cold, Warm and Assisted](STARTUP_ASSISTANCE.md) support a shared navigation cache and configurable native C11 RINEX, NTRIP/RTCM and SNTP providers. NTRIP uses an explicit mountpoint in the native implementation. Assisted separates search-only orbit extrapolation from navigation, estimates common carrier offset for acquisition and supports a provisional coarse-time fix before HOW with later RF time checks. Absolute sample timing, robustness to bit timing errors, broader RF coverage and native platform qualification remain open.
4. **Observables and PVT/PNT:** common epochs, pseudoranges, satellite positions, and integration of the recoverable solver.
5. **Additional frontends and conditioning:** new I/Q formats, filters/resampling with delay and time-grid contracts; explicitly selected recording before/after conditioning.
6. **Physical-device validation:** verify frontend selection, gains, stream stability, recordings, and timing on Windows/Linux/macOS with the user's hardware. Keep platform-specific evidence separate; select replay datasets for repeatable comparisons.

The interfaces allow compile-time replacements without changing coordination. A stable dynamic plugin ABI is not promised, nor is compatibility of future GNSS algorithms with arbitrary rates without validation.
