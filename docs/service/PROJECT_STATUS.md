# Project status and implementation principles

Last reviewed: 2026-12-18
Validated Linux RX baseline: `864fb54`

This is the concise, current project handoff for contributors. The roadmap contains
the accepted direction; subsystem documents contain detailed contracts and evidence.
Historical increment reports describe only the revisions and environments they name.

The [GNSS design review](CONSOLIDAMENTO_GNSS.md) records how Classic acquisition,
per-cell detection, coherent dwell, data/pilot timing and real-time scheduling
map onto the current code. Its actions are integrated into the existing B and F
increments in [the incremental plan](PIANO_INCREMENTALE_EVO.md).

## Current state

The SDR migration has a dedicated `NGene::Sdr` build target for hardware
adapters and a shared libusb resolver. Windows staging checks for conflicting
libusb DLLs, and RX telemetry identifies the native and common queues
separately. Vendor SDKs still serve the hardware during migration. The
[SDR plan](PIANO_SDR_RX_TX_SOL.md) defines their eventual removal. HackRF One
has an opt-in direct libusb RX backend. At 16 Msps on Windows, six
one-minute runs with 16 pending reads showed zero observed gaps or software
drops. Direct RX used 17% less median process CPU and 20% less median USB
dispatcher CPU per million pairs. The ranges overlapped. The preliminary
short-run CPU penalty did not persist. SDK and direct RX with 4 or 16
reads tolerated requested receiver stalls up to 80 ms and reported the
expected common-ring overflow at 350 ms. The SDK remains the default pending
USB dispatcher stall, long-duration, RF and Linux/macOS qualification. The
RTL2832U/R820T now also has an opt-in libusb RX backend for the standard
`rtlsdr` profile and receiver. It exposes the R820T gain list and delivers
native CU8 through the common frontend. The SDK remains the default and
provides E4000 controls. Physical R820T reception, the USB geometry comparison,
and native Linux/macOS qualification are pending.
[HackRF RX results](validation/EVO_SDR_RX_2026-12-17.md#10-backend-hackrf-one-rx-via-libusb) ·
[RTL-SDR RX candidate](validation/EVO_SDR_RX_2026-12-17.md#12-s3--rtl-sdr-rx-diretto-nel-ricevitore).

The [17 December HackRF continuity review](validation/EVO_PLL_HACKRF_2026-12-17.md)
found repeated I/Q packets followed by common GPS code displacements and a
false carrier recovery. A separate capture shows a real common frequency step.
The bundled Windows HackRF library now queues 16 USB reads. The adapter rejects
the observed repeat pattern and arms firmware overrun protection where available.
SiGe queues 512 reads. The default live stop policy rejects discontinuities
before publication. The Linux runs below exercised the new SiGe queue. Unreported
losses on devices without sample timestamps remain possible.

The Linux S3 runs maintained qualified PVT on SiGe through the evaluated
Cold and Assisted/Kalman Static intervals. HackRF One lost PVT in both modes.
A diagnostic build reproduced the loss with matching sample fingerprints
from the USB callback through the tracking dispatch. Raw I/Q showed a common
carrier excursion and a coherent change in code-delay slope. An offline
counterfactual preserved lock over that event by removing the measured
carrier excursion. The physical clock-reference comparison and sustained
HackRF qualification remain open. System health exports the applied profiles,
receiver snapshots and final transport state.

[Linux evidence](validation/EVO_HACKRF_COMMON_MODE_LINUX_2026-12-18.md) ·
[Linux live procedure](validation/EVO_S3_LIVE_LINUX.md).

The digital GNSS generator is at design review. The proposed first demo feeds GPS L1 C/A I/Q to a Cold receiver through local digital loopback. Generator throughput and end-to-end accuracy have yet to be measured. [Feasibility and scope](GENERATORE_GNSS.md) · [Acceptance plan](GENERATORE_GNSS_VALIDAZIONE.md).

NGene EVO is a portable C11 GNSS receiver foundation with native HackRF, RTL-SDR,
bladeRF RX0, fixed-profile SiGe, and optional USB ADALM-Pluto inputs; file replay; shared-stream recording;
browser diagnostics; and modular DSP and channel interfaces.

The EVO header opens shared RX configuration and imports or exports the complete
INI draft from any workspace. GNSS and RX changes take effect on their next
respective start. After a terminal shutdown the same browser tab can export its
draft, reconnect and apply it. Channel diagnostics show the acquisition seed for
the active tracking assignment. The Zoom FFT validation covers synthetic and
recorded SiGe I/Q on Windows. Live USB and native Linux and macOS verification
remain open.
[Receiver and Zoom FFT validation](validation/EVO_RECEIVER_ZOOMFFT_2026-12-08.md).

GPS L1 C/A acquisition is implemented for PRNs 1–32. It preserves the established
coarse search, Doppler refinement, code refinement, and 3-of-4 confirmation sequence.
The numerical and I/Q adaptations, limits, and validation are documented in
[GPS_ACQUISITION.md](GPS_ACQUISITION.md). Acquisition results are not tracking locks
or navigation fixes.

GPS L1C acquisition, pilot tracking and data demodulation are connected to the
receiver. Receiver configuration selects C/A only, C/A-assisted L1C, pure
L1C or hybrid. Windows HackRF trials have tracked L1C and shown C/A fallback.
An RF-derived CNAV-2 payload and an L1C contribution to PVT remain to be
validated. [RF validation](../../development/profiling/L1C/README.md).

Galileo E1-B acquisition for PRNs 1..32 and GPS L1 C/A share an adaptive worker
pool. Capacity follows available processors and free channel slots; cooperative
stage permits also limit already running jobs. Tracking/PVT precede acquisition.
Small source windows are grouped into an owned native millisecond for tracking,
amortizing worker barriers without resampling or changing arithmetic. Diagnostics
pause while foreground processing catches up, independently of OS priorities.

Native acquisition checks the coarse FFT grid against the opened stream
before workspace allocation. Galileo FFT size 16384 requires at least
4.096 Msps, including rates supplied by replay metadata.
[F2a verification](../../development/profiling/F2a/README.md).

GPS and Galileo compress each capture once and allocate FFT scratch for the
selected arithmetic. Float mode skips integer baseband quantization. The
Windows benchmark measured lower preparation time for the tested float
profiles and lower memory for all arithmetic modes.
[F2b verification](../../development/profiling/F2b/README.md).

Integer PCPS uses magnitude shifts for spectrum packing while preserving
signed truncation. Windows Q14 searches were faster at one worker and
matched the previous decisions within each tested mode.
[F3 verification](../../development/profiling/F3/README.md).

On x64, the native int32 FFT uses SSE2 butterflies from 2048 complex points.
The Windows Release benchmark matched the scalar output bit for bit and
measured a 30–53% reduction in full int32 PCPS search time on its GPS and
Galileo fixtures with one and four workers. The scalar path covers smaller
sizes and the default ARM build. The opt-in NEON candidate matched the scalar
reference in emulation. Native performance qualification is pending.
[F4 verification](../../development/profiling/F4/README.md).

The opt-in x86-64 AVX2 int32 FFT matched the baseline bit for bit at all
12 sizes on Windows. The paired PCPS bench measured a median reduction
of 15% for GPS and 24% for Galileo at one worker. The macOS ARM64 job
collects paired NEON timings on its next run.

The opt-in x86-64 AVX2 Q14 FFT matched SSE2 and scalar outputs on Windows.
The direct FFT bench measured lower median time from 128 to 8192 points.
PSD and full PCPS results depended on size and worker count.
[Q14 verification](../../development/profiling/F4/README.md#incremento-avx2-q14).

The F4 FFT package retains wide, compact fixed-shift and compact adaptive
kernels, including the x64 AVX2 candidates. Compact adaptive AVX2 matched
the scalar output and reduced FFT stage time by about 69% on Windows.
The INT32 path completed more work in scheduled replay. Compare kernels
under the same arithmetic contract and measure packing and scale restoration
before attributing processing cost to the sample width.
[F4 kernel package and measurements](../../development/profiling/F4/README.md#kernel-int8-adattivo-avx2-e-pacco-librerie).

The experimental F4 scheduler can borrow an existing worker and a free
workspace for a second Doppler row. Windows replay matched the published
decisions for common jobs and recovered about 14 MiB of working set versus
dedicated helper workspaces. Throughput and tracking latency varied under
measured foreground load.
[F4 workspace reuse](../../development/profiling/F4/README.md#riuso-del-workspace-e-del-worker-nello-scheduler).

F4 qualification is closed on Windows with the direct precise INT32 path
as the operating profile. The final replay matched published decisions on
common jobs, including with identical tracking work. Doppler-row reuse
and the compact kernels remain available for experiments. Linux and macOS
validation is recorded as pending native work.
[F4 qualification](../../development/profiling/F4/README.md#chiusura-della-qualifica-f4-su-windows) ·
[Native test matrix](../../development/profiling/F4/qualification-native.md).

BeiDou B1C B0 extends the acquisition runner and tracking cache to PRN 63
and a pool with three subscriptions. B1 adds independent data and pilot
primary replicas, verified offline for all 63 PRNs per component. B2 compares
a 16384-cell SIMD grid and native block correlation on synthetic pilot data.
Native Doppler and code refinement recover all injected delays in the fixture.
The reduced grid shows delay-dependent peak loss, so threshold and RF/replay
qualification remain open. Secondary-code support for Galileo and BeiDou is
deferred to a future plan.
[B2 acquisition lab](../../development/profiling/B2/README.md).
B3 verifies pilot BOC(1,1) phase continuity and Early/Prompt/Late on arbitrary
offline window partitions and exercises closed-loop convergence with Doppler
ramps, multiple signal levels and a prompt-driven FLL to PLL transition.
The lab also exercises fade recovery, gap reset with an injected new seed,
and half-chip seed rejection. Offline C/N0 moments agree within 1.124 dB
on the AWGN fixture. Strong coherent echoes can bypass the guard veto.
The closed-loop two-ray test reproduces false PLL locks on strong echoes.
Adding two guard taps does not improve those cases. Qualification of the
tracked code delay on RF remains open.
B4 adds a B-CNAV1 decoder with streaming symbol framing and sample-anchored
frame output, plus a synthetic SIMD I/Q data bridge. The operational
tracker feeds the data prompt to this decoder on replay.
[B-CNAV1 decoder](BEIDOU_BCNV1.md).
B5–B7 adds matched B-CNAV1 broadcast caches, BDT code-time observation
building, and a three-system QR PVT with independent code biases. All seven
constellation combinations are exercised on synthetic observations. Real-signal
accuracy of the code, Doppler and mixed solution remains under investigation.
[BeiDou broadcast and PVT](BEIDOU_PVT.md).
[B3 tracking lab](../../development/profiling/B3/README.md).
[BeiDou incremental plan](PIANO_INCREMENTALE_EVO.md#6-beidou-b1c--incrementi-approvabili).

B8 adds a repeatable, out-of-process replay matrix with input hashes, cold
starts and an explicit continuity break. Windows replay covers the existing
GPS/Galileo chain. B10 exposes confirmation, tracking, decoding and PVT use as
independent states and exercises BeiDou PRN 63 in a labelled mixed-constellation
preview. The receiver configuration also enables the B1C signal on live
or recorded input. The shared channel pool accepts B1C acquisition results,
and the tracking data prompt feeds B-CNAV1. Healthy, matched BDT observations
are eligible for the mixed PVT solve. B8 recovered three-system fixes after
a replay gap. Against the LNIKS antenna reference, the RTL-SDR cold runs
gave 12.67 and 12.64 m 3D RMS on fixes using BeiDou, and the post-gap run
gave 256.76 m on the earlier campaign. On the current Windows revision,
the same replay recovered 27 three-system fixes after one gap with zero
sample loss. 3D RMS was 7.36 m and 59.91 m in the two cold runs and
41.30 m after the gap. A direct local BOC(1,1) reference
compared the actual acquisition outputs for C32 and C12. Residuals of
about 0.63–0.66 chip were already present at the acquisition reference
sample in two historical RTL assignments, one before and one after the
gap. The independently correlated B1C data and pilot components agree
on these discrepancies. Both assignments reached PLL. The code pull-in
envelope and absolute pseudorange accuracy remain open. B9 is deferred
while the antenna is unavailable. B10 passed the three Windows browser
regressions on the same build. Native Linux and macOS qualification
remains pending.
[BeiDou analysis and test plan](PIANO_INCREMENTALE_EVO.md#piano-operativo-di-verifica-beidou-b1c).
[B8–B10 evidence](../../development/profiling/B8/README.md).

Receiver profiles can select unweighted or weighted QR least squares, static
and dynamic Kalman, or a five-epoch robust GNSS factor graph. The additional
estimators have Windows synthetic coverage. Accuracy on reference RF tracks
remains open. [Position estimators](PVT_ESTIMATORS.md)

The broadcast PVT uses GPS Klobuchar, Galileo E1 NeQuick G and BeiDou B1C
BDGIM when the required coefficients are available. The receiver profile
can disable these corrections and the PVT view reports their per-system
counts. The optional EGNOS L1 receiver can search GEO PRNs 121 and 136.
Enable it under Receiver & signals in the receiver profile. GPS PVT uses fresh fast
range and long-term orbit/clock corrections with matching broadcast IODE.
The PVT view reports the GEO, accepted frames and corrected GPS observations.
Windows x64 replay of the 27 November RTL-SDR recording accepted frames
from both GEOs. Two replay windows produced fixes with one GPS observation
corrected by PRN 121 and two GPS observations corrected by PRN 136. Synthetic CI8 replay independently exercised PRN 121 from
acquisition through CRC validation. GPS L1 can also use MT18/MT26 delays
when fresh grid points enclose the GPS L1 pierce point, at latitudes up to
75 degrees. Unavailable or unsupported cells fall back to the configured
broadcast model. Replay from the start of the 27 November RTL-SDR capture
produced a GPS fix with two differential corrections and one ionospheric
correction from GEO PRN 121. EDAS/SISNeT is deferred. [Ionosphere models](BEIDOU_PVT.md#ionosfera-broadcast-a-frequenza-singola)

The F6 mixed GPS/Galileo replay matrix measures the existing tracking pool
and acquisition permits at fixed precision. More acquisition permits reduced
observed contention and advanced Galileo confirmation on the test capture at
higher CPU cost. Exact event parity and per-job deadlines remain open.
[F6 replay](../../development/profiling/F6/README.md).

The development build can trace acquisition jobs by constellation, epoch,
first sample and PRN. In one 30-second int32 replay pair, the 46 decisions
with matching keys agreed between SSE2 and AVX2. Admission and deadline
qualification remain open.

The F5 offline GPS bench includes a 16-level carrier and a Q15 mixer with
byte rescaling. The new candidates remain experimental. The bench verifies
phase continuity and measures prompt deflection and saturation.
[F5 offline bench](../../development/profiling/F5/README.md).

Shared workspace cards open Signal Monitoring, GNSS Receiver and the unavailable Signal Generator workspace from every view. Explicit module controls share one input ring with the independent recorder. Monitor lane selection survives browser navigation. Local Windows replay validation and remaining platform checks are recorded in [WEB_WORKSPACES.md](WEB_WORKSPACES.md).
The recording view supports a profile-persisted queue of timed capture windows. The PVT view resets when the GNSS module restarts within the same shared stream. [Web console](WEBGUI.md#scheduled-recordings)

Channels is a stable table with numeric C/N0 and horizontal bars. Total slots,
GPS/Galileo reservations and automatic preference are configurable. Only the
selected channel computes optional taps/current search display; confirmed maps
are archived after seed publication. Galileo spacing is expressed in half-chip
slots. Static module-status dots have been removed.

Classic GPS LNAV parity and Galileo I/NAV deinterleaving/Viterbi/CRC decoding feed
per-satellite consistent broadcast caches. Common-epoch code/Doppler observations
feed a double-precision C pivoted-QR broadcast least-squares PVT, with separate
GPS, Galileo and BeiDou biases, Earth rotation and Hopfield troposphere.
Tracking dispatches nominal 1 ms windows. One worker solves the sampled
navigation epoch separately, including the constellation-specific atmospheric
models. A gap prevents publication of a result from the old generation.
The PVT skyplot shows each applied slant delay and the unfiltered code residual
on hover. A gross code displacement inconsistent with Doppler is flagged and
omitted from map history. Robustness under motion and full integrity
qualification remain open.

Live startup offers [Cold, Warm and Assisted (A-GNSS)](STARTUP_ASSISTANCE.md).
Warm and Assisted share local navigation data and native C11 RINEX refresh. The receiver no longer launches an interpreter. HTTP(S) and NTRIP use libcurl, and compressed RINEX uses libarchive when available.
Assisted can also use configured NTRIP/RTCM and SNTP providers.
Assisted can use older GPS and Galileo orbits for the first acquisition search
while enforcing a separate two-hour limit on navigation reuse. With a bounded
position, fresh orbits and redundant tracked codes, it can estimate the common
epoch before a GPS HOW or decoded TOW. All five estimators can return a
provisional fix. [Live HackRF evidence](validation/ASSISTED_2026-12-16.md).
Conventional time validation and fallback remain independent. Pilot peak
checks at B1C handover corrected the historical C32 and C12 discrepancies.
Channel colors show actual Doppler or code restrictions, independently of visibility order.
The PVT API separates current epochs from the last qualified fix and reports
measured FGO epochs. The PVT map offers an offline [metric target](WEBGUI.md#receiver-position-and-track)
under Track only, raster OpenStreetMap and OpenFreeMap vector styles including
3D buildings. The auxiliary
EGNOS channel publishes the same tracking state as the main slots.
[Windows live and replay checks](validation/REGRESSION_2026-12-14.md) document
the observed RF timing losses and remaining deadline excursions.
A hard 1 ms deadline, absolute sample timestamps and native Linux and macOS
qualification remain open. [TTFF validation](validation/TTFF_HACKRF_2026-12-12.md).

PLL power qualification and bounded loss/reacquisition now release failed slots;
parsed broadcast data survives reacquisition, but fresh decoding must establish
TOW. Complete Classic false-lock correction, NCO holdover and verified fast
reacquisition remain pending. A PLL convergence flag alone is not a qualified fix.

A 65-second RTL E4000 physical recording has zero reported software gaps/drops,
but simultaneous losses of GPS correlation also reproduce in an isolated tracker.
The recovery replay reaches mixed PVT with six GPS and two Galileo satellites;
continuity is not yet established, and RTL hardware-internal loss is unmeasured.
The user reports that HackRF is connected to the PC and an antenna (17 November
2026). Live RF performance and navigation accuracy still require a measured run.
See [the measurements and limits](PERFORMANCE_NAVIGATION_2026-11-15.md) and
[the tracking contracts and remaining checks](TRACKING.md).

Acquisition now runs under a signal-time CPU budget (`acquisition.cpu_budget`,
default 1 core). Tracking uses a fused front end and chip-run correlation that keep
the decisions of the previous kernels. The search FFT is radix-2^2. In a 16 Msps
replay, process CPU fell from 3.8 to 1.25 cores with 4 workers. With 1 worker the
receiver thread went from 81 % to 22 % busy. This is replay evidence only; HackRF
real-time operation remains unverified. See
[the real-time measurements](PERFORMANCE_REALTIME_2026-11-16.md).

x64 SSE2 and AArch64 NEON cover tracking phases/replicas, carrier, rotation,
product/XOR correlations and the floating search FFT. ARM64 execution was checked
under emulation against independent arithmetic/DFT; ARM physical performance and
Linux/macOS runtime remain unverified. Separate Q14 FFT backends are unchanged.
SBAS decoding and the remaining Classic PNT/authentication features are not implied
by this first broadcast PVT pipeline.

## Implementation principles

1. **Preserve user intent and GNSS decisions.** Do not silently change the algorithm,
   stage ordering, search decisions, confirmation logic, or thresholds. Keep those
   decisions separate from numerical changes required by a different native sample
   format, sample rate, IF, or device.
2. **Precision before apparent availability.** A greater number of detections or fixes
   is not proof of greater accuracy. Preserve mixer, correlator, tracking, and PVT
   precision; evaluate scheduling and load distribution before considering
   approximations. An approximation requires explicit approval, a stated error budget,
   and comparison with an appropriate reference.
3. **Make contracts and provenance explicit.** Specify units, scaling, sample indices,
   time/epoch behavior, ownership, buffer lifetime, concurrency, error behavior, and
   supported formats. Keep hardware-specific transport in adapters and preserve the
   shared-stream architecture.
4. **Fix causes, not symptoms.** Trace failures to the responsible layer; surface
   actionable diagnostics rather than generic success-shaped fallbacks. Prefer focused
   changes and existing abstractions over parallel implementations or unrelated cleanup.
5. **Validate claims at the right level.** Add deterministic regression tests for
   changed behavior; run relevant build/tests; use replay to assess recorded data; and
   separately label physical-device/RF validation. A passing fixture or replay is not
   a claim of live receiver performance or navigation accuracy.
6. **Keep the project memory useful.** Update this status when delivered capabilities,
   limitations, or priorities change. Update subsystem documents with design rationale
   and reproducible evidence. Use Git history for individual changes; do not duplicate
   every prompt or commit in this status file.

## Where to continue

- [ROADMAP.md](ROADMAP.md): accepted requirements, delivered increments, and planned
  direction.
- [GPS_ACQUISITION.md](GPS_ACQUISITION.md): acquisition decision sequence, numerical
  adaptations, and verification limits.
- [ARCHITECTURE.md](ARCHITECTURE.md): module, dataflow, and ownership contracts.
- [CODING_STANDARD.md](CODING_STANDARD.md): C and documentation conventions.
- [README.md](README.md): index of engineering decisions, implementation records, and
  validation evidence.
