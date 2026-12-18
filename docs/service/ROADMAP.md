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

## Remaining work

### Digital signal generator

Approve the [digital loopback design](GENERATORE_GNSS.md) and qualify the first
GPS L1 C/A demo against the [acceptance plan](GENERATORE_GNSS_VALIDAZIONE.md).

### SDR and stream qualification

Close the remaining [Linux S3 HackRF clock-reference comparison](validation/EVO_HACKRF_COMMON_MODE_LINUX_2026-12-18.md)
with matched live RX runs. Record the CLKIN source, carry the I/Q and firmware
continuity measurements through the event and verify sustained TOW and PVT on
the selected reference. Qualify the R820T candidate against the SDK when hardware is
available. The [SDR plan](PIANO_SDR_RX_TX_SOL.md) tracks the remaining
bladeRF, Pluto, digital output, TX and concurrency work.

### GPS L1C

Validate an RF-derived CNAV-2 frame and a healthy L1C contribution to mixed PVT.
Compare C/A only, assisted, pure L1C and hybrid acquisition on identical I/Q
with L1C present, absent and interrupted. Measure first confirmed lock,
reacquisition, false locks, CPU cost and PVT. Use one GPS observation per PRN
and keep broadcast caches separate. [RF replay evidence](../../development/profiling/L1C/README.md).

### BeiDou B1C, tracking and PVT

Qualify code pull-in, pseudoranges and three-system PVT accuracy from the same
sample epoch using the [BeiDou verification plan](PIANO_INCREMENTALE_EVO.md#piano-operativo-di-verifica-beidou-b1c).
Finish qualification of PLL false-lock supervision, holdover and reacquisition.
Expand RF validation of assisted startup and absolute sample timing, and compare
the [PVT estimators](PVT_ESTIMATORS.md) against position references.

### Arithmetic and scheduling

Use the [arithmetic plan](PIANO_ARITMETICHE.md) for the next receiver and monitoring
kernel work. Complete native Linux and macOS validation and measure acquisition
admission and tracking deadlines on matched GPS/Galileo replay before changing
the operational settings.
