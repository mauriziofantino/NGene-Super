# ESA C coding and Doxygen review

1. Inventory the tracked tree and record the baseline. Apply the receiver extension
   contract below before changing receiver code. Map BSSC(2000)1 Issue 1
   rules to their applicability, verification method, evidence, and any deviation.
   Review production code, tests, benchmarks, and profiling tools. Record imported
   code and non-C files separately and assess the rules that apply to them.
2. Resolve layout and identifier findings by subsystem. Start with common code
   and public headers, then frontends, monitoring, the receiver chain, and the
   service. Apply the same review to tests and development tools. Review names
   in context, including parameters, members and loop indices. Preserve
   external interfaces, signal-processing decisions and numerical precision.
3. Document public and private functions in English Doxygen. Specify inputs,
   units, valid ranges, outputs and errors, and ownership and concurrency where
   applicable. Document member semantics, module invariants and error paths.
   Explain algorithms near their implementation, including equations with defined
   symbols and units, state transitions and decision criteria where relevant.
4. Rerun the layout and naming checks, generate the reference with warnings
   treated as errors, and review the rendered documentation. Build and run
   relevant tests on Windows, Linux and macOS. Record coverage, justified
   deviations, and outstanding checks in the rule matrix.

## First inventory

The working tree contains 771 tracked files. The layout audit covered 212
project-owned C sources and headers under apps, benchmarks, development/profiling,
include, src and tests. The formatter reported 48 diagnostics. The broad Doxygen
audit over those directories reported 1,901 diagnostics across 145 files.
These diagnostics include undocumented functions, types, members and incomplete
contracts. A diagnostic is not necessarily a distinct function.

The audit excludes imported NeQuick code from the layout and documentation counts.
The C++ dependencies, assembly, web assets, scripts and configuration still need
their applicable rules reviewed. The Windows compilation database only covers
the sources selected by its configuration. Other frontends and platform-specific
branches need their own compilation coverage.

See [the project coding conventions](CODING_STANDARD.md) for the published
checks. Retain the strict documentation target for verification. A separate
audit configuration uses Doxygen's FAIL_ON_WARNINGS mode to collect the complete
diagnostics and MathJax for rendered equations.

The Windows clang-tidy pass attempted 98 translation units. It reported 922
distinct short-name diagnostics and 83 distinct case or prefix diagnostics.
This baseline also contains a compiler diagnostic, so the count is partial.
Semantic readability review remains required even where the checks pass.

## Receiver extension contract and implementation plan

**Status: open.** Independent build-time replacement is a required receiver
property. The work below is proposed. Establish the baseline before editing
receiver sources. Keep ESA naming and documentation patches separate from changes
to algorithm selection so that a regression can be traced to one patch.

### What the original requirement means

The [approved architecture, section 14.2](WORKING_MANUAL.md#142-r--approved-architecture-and-boundaries)
requires replaceable C interfaces, per-instance state and declared workspace.
In Git revision `3f24237`, `docs/ROADMAP.md` line 36 specifies compile-time
replacement while preserving coordination. This is the earliest written record
found on this branch. A developer must be able to supply a C implementation for
acquisition, tracking or PVT, rebuild the standard receiver and use it in both
the CLI and the web service. Only the developer's module and build selection
should be needed. The receiver continues to manage the RF source, time, common
ring, channels, scheduling, assistance, recording, telemetry and shutdown.

### How coverage diverged from that requirement

| Evidence from Git | Consequence for verification |
| --- | --- |
| `2052158` exposed `NgAcquisitionCreateWithStrategy` and tested it with a fixture. The controller used `NgAcquisitionCreate`. | A fixture could exercise a replacement without proving that the shipped application could select it. |
| `a8d9822` introduced `NGENE_TRACKING_SOURCE`. The later EGNOS path in `51018bb` requires `NgTrackingSeedEgnos`, declared in a private header. | An author following the public tracking header alone can miss a required symbol. |
| `b4f5975` built `pvt.c` directly into navigation and called `NgPvtCompute` from the bank. `661a72c` includes a separate provisional solve with its own estimator. | Replacing only the ordinary solve leaves an independent assisted path to the built-in solver. |
| `75b7d76` removed the explicit compile-time replacement sentence from the roadmap. The approved manual retains the requirement. | Restore it in the accepted requirements and link the acceptance tests when implementing this plan. The integration gaps predate that edit. |

At the reviewed tree (base `48a68b6` plus local work), the engine accepts
caller-supplied [channel operations](../../include/ngene/channel.h) through
[NgReceiverRunScheduled](../../include/ngene/receiver.h). The scheduler,
acquisition pool, tracking and broadcast PVT tests passed in the existing
Windows Release build. They do not establish independent replacement in the
standard executable. The missing check is a build and execution test with an
external implementation for each stage.

### Required boundary between the receiver and the algorithms

The replaceable unit is the **complete processing block**. A developer can
supply any one of the three blocks and use the other two supplied by NGene.
Each built-in implementation remains a complete, usable reference. The engine
routes data and schedules work. The selected block decides how to estimate
the requested quantities.

| Owner | Inputs | Outputs and responsibilities |
| --- | --- | --- |
| Engine | One ordered stream from the common ring | Deliver borrowed read-only I/Q windows with signal metadata, actual sample rate, digital IF, format, epoch, first sample, count and gap flags. Manage channel assignment, resource limits, dispatch, cancellation, validation of handoffs and publication. |
| Acquisition | Successive common I/Q windows, target signal and PRN, optional assistance bounds | Decide how much data to use, how to combine it and when a candidate is valid. Return a coarse physical Doppler in Hz and code shift in chips, with signal identity, epoch, reference sample and validity for tracking. |
| Tracking | Common I/Q windows plus the accepted coarse estimate for the assignment | Maintain private state and return fine Doppler and code phase estimates, code rate, measurement time and lock validity. Deliver the timed prompt or symbol data needed for demodulation and observations. |
| PVT | Common-epoch observations, satellite and time information, ancillary corrections and validity | Own the estimation model, weights, history and solution decisions. Report position, velocity, time, clocks and quality with explicit validity, epoch and units. |

The engine is the sole logical reader of the ring. Reuse the borrowed
[TNgIqView window contract](../../include/ngene/channel.h). Delivery may split
an integration or contain several completed integrations. Both signal blocks
must be able to consume consecutive windows, keep private partial sums and
emit zero, one or several time-tagged results per call. Delivery boundaries
must never set integration lengths. A block chooses coherent intervals,
noncoherent sums, overlap, bit or secondary-code handling, decision rules,
refinement and reset of its accumulators. Acquisition owns its search and
confirmation policy. Tracking owns its discriminators, loops and lock tests.
The engine validates metadata, finite values, continuity and legal transitions.
It passes the block's validity decision on to the next stage.

Use the current sign and time conventions. Doppler excludes digital IF.
Express the coarse shift as local replica phase modulo the primary period at
the stated sample. If a method computes delay instead, its adapter must
convert the sign and reference explicitly. The standard seed refers to
the first capture sample. Fine phase refers to the exclusive end of the
reported integration. Keep residual delay relative to the predicted seed
distinct from absolute code phase. The tracker advances the seed to the
first available tracking sample using the elapsed signal time exactly once.
Test this with a delayed handoff, a wrap through zero and nonzero IF.
Reject a stale generation. On discontinuity invalidate partial integrations
and outstanding results before processing the next continuous interval.

A synchronous callback releases its view on return. A block requesting
deferred work must retain only its own bounded state or samples copied into
preallocated storage. Reuse the existing capture and worker facilities where
appropriate. A busy block must report any interval it skipped so it cannot
integrate across missing input. The scheduler accounts for admission, CPU
and backpressure without silently shortening the requested integration.
Keep module-specific settings and validation with the selected implementation.
Existing settings remain inputs to the built-in blocks. Preserve the existing
profile, CLI and web configuration paths for those blocks.

### Public DSP library available to module authors

Keep [NGene::Dsp](../../include/ngene/dsp/README.md) independently usable.
Expose optimized operations through published headers. Authors choose how
to compose FFTs, NCOs, replicas, mixers, correlations, coherent sums and
power accumulation. Backend selection and SIMD details belong to the library.
Audit the public [search primitives](../../include/ngene/dsp/search.h),
[FFT](../../include/ngene/dsp/fft.h), [NCO](../../include/ngene/dsp/nco.h)
and [replica correlators](../../include/ngene/dsp/tracking_replica.h).
Identify any private-only operations needed by the examples, including
signal-specific replicas. Publish the smallest missing reusable interfaces
with scaling, precision, supported sizes, alignment, workspace lifetime and
thread-safety contracts. Keep library use optional for each operation.

Build an external example from a directory outside the receiver sources.
Give it only public include paths and declared library dependencies. Verify
that a DSP-only example links independently of the controller, web service,
SDR drivers and receiver orchestration. Compare its outputs with the
reference kernels and measure the same Release backend as the standard
receiver. The module author should be able to reuse optimized arithmetic
without implementing SIMD or adopting the built-in integration policy.

### 1. Capture the reference and write the acceptance cases first

- Identify the actual working tree by commit and local diff, including the
  current controller and SIMD changes. Save the build options, compiler, host,
  selected kernels, effective INI, inputs and hashes, assistance data and timing
  source. Keep reference and candidate binaries in separate build directories.
- Use the existing [scheduler](../../tests/test_engine_scheduler.c),
  [acquisition pool](../../tests/test_acquisition_pool.c) and
  [channel slot](../../tests/test_channel_slots.c) tests to pin handoffs,
  sample ownership, cancellation and reset. Capture deterministic input and
  output vectors at each stage using test code outside the operational main.
- Record repeated reference-versus-reference runs before setting acceptance
  bands. Include a cold replay and a controlled assisted case with a matching
  epoch, orbit data, receiver prior and clock. Cover the ordinary solution
  and a case that actually enters the provisional solve. A cold replay alone
  cannot establish assisted TTFF.
- First reproduce the missing replacement paths. A request to select an
  external implementation must fail the acceptance case if the built-in
  algorithm runs silently. Record the observed failure for each stage.

### 2. Make selection explicit at build time

Use portable C11 and the existing [CMake targets](../../CMakeLists.txt).
Proposed source selectors are `NGENE_ACQUISITION_SOURCE`, the existing
`NGENE_TRACKING_SOURCE` and `NGENE_PVT_SOURCE`. Keep the tracking selector's
current whole-module semantics and supported source lists. Forward the
selectors through [build.cmake](../../build.cmake) on all three platforms.
The script currently assembles an explicit list of options and omits even
the tracking selector.

Use isolated directories for builds with overrides. Test switching a reused
build from module A to B and back to the defaults, including paths with spaces.
Print the resolved choices at configuration and verify the linked symbols.
Reject missing files, incompatible interfaces, conflicting definitions and
unsupported requested signal combinations with a precise diagnostic. Preserve
the default launch path and profile semantics. Keep the standard algorithms
selected by default, with direct calls where they exist today. Compile each
alternative against the published headers and the required public libraries.
Avoid per-sample dispatch, extra worker threads, repeated allocations, extra
I/Q copies and new locks on the processing path.

### 3. Complete one stage at a time

**Tracking.** Start here because a source selector already exists. Verify it
with a separately authored module using the [public API](../../include/ngene/tracking.h).
Publish the EGNOS seed and signed prompt contract currently in
[egnos.h](../../src/receiver/tracking/egnos.h), including units and the exclusive
end sample. Cover creation, validation, signal switching, confirmed seed,
window processing, broadcast restoration, observation, snapshot and teardown.
Keep navigation decoding available through the existing navigation library.
Correct the DSP-only dependency description in [TRACKING.md](TRACKING.md)
when publishing the interface. Exercise slot reuse across signals, concurrent
slots, EGNOS enabled and disabled, discontinuity and return to acquisition.
The bank owns reservations, dispatch order and the completion barrier.
Keep its batching independent of the tracking integration. Provide a public
way to deliver timed prompts to the existing decoders, so an external tracker
can reuse navigation without copying private tracking code. Verify that
long loop updates still deliver each required navigation symbol on time.

**Acquisition.** Both [main.c](../../apps/main.c) and the
[controller](../../src/service/control/control.c) use the standard constructors.
Select the complete acquisition block behind those constructors. The current
[TNgAcquisitionStrategy](../../include/ngene/acquisition.h) receives a prepared
capture. The GPS convenience constructor fixes 56 ms and the constellation
constructor takes a duration at creation. Keep these APIs for existing callers
and offer them as helpers inside an acquisition block. Add the window entry
point before capture assembly so an author can implement streaming, adaptive
or overlapping searches. Put the existing 56, 224 and 570 ms choices, native
sample conversion, grid validation and built-in confirmation rules inside
the reference implementation. A custom search must be able to accept a seed
without fabricating a 3-of-4 count or a PCPS map. Distinguish optional
algorithm diagnostics from required handoff fields in the API and telemetry.
Declare workspace creation and destruction per lane, supported signals,
concurrency and optional map production. Make ownership explicit on partial
startup, cancellation, destruction and restart.

The [runner](../../src/receiver/acquisition/acquisition.c) currently compares
strategy addresses for workspace allocation, worker quotas, BeiDou grouping
and map handling. A substituted function pointer alone can reduce execution
to one lane or lose diagnostics. Preserve native policies and expose the
required capabilities explicitly. Test GPS C/A, the L1C and combined GPS
modes, Galileo E1, BeiDou B1C and the auxiliary EGNOS search. Verify PRN
identity, capture origin, code phase, Doppler, search bounds, measured search
savings, full-grid retry, result publication and cancellation on a gap.
The standard strategy retains coarse search, Doppler and code refinement,
M-of-N confirmation, thresholds, noise estimation and FFT precision. The
runner retains signal-time CPU credits and admission control.

**PVT.** Provide a single build-selected solve interface for the ordinary
[bank job](../../src/receiver/tracking/bank.c) and the
[provisional assisted candidate](../../src/receiver/tracking/assistance.c).
Route both through that boundary, preserving the public
[PVT entry points](../../include/ngene/pvt.h) and their existing defaults.
Keep shared observation, orbit and clock computations, code-epoch refinement,
method parsing and qualification available independently of the selected
solver. Replacing all of [pvt.c](../../src/receiver/navigation/pvt.c) would
also remove helpers used by acquisition assistance.

Define a public observation interface at the common epoch with signal and
satellite identity, time system, measurement times, pseudoranges, Doppler or
range rates, uncertainties where available, validity and correction provenance.
Expose satellite states and correction helpers for evaluation at the trial
position and transmit time. Preserve iterative updates in the native solver.
Apply each correction once. Keep the existing snapshot API as a compatible
entry point. The built-in methods consume the existing method and noise
settings. An external solver defines its own model and state.
Document coordinate frames, time systems, units, validity flags, residuals,
clock conventions and failure outcomes. Allow private solver state independent
of the built-in Kalman and graph storage. Create it before processing, reset
it explicitly and release it after worker shutdown. Keep a separate clean
workspace for every provisional attempt. A rejected candidate must leave
the conventional history intact. Preserve generation checks, gap invalidation,
one job in flight and the existing 5 Hz assisted startup and 1 Hz normal
cadence. Keep qualification, assistance feedback and publication with the
receiver. Test all [five built-in methods](PVT_ESTIMATORS.md), including
rank loss, duplicate epochs, stale results and failed assisted candidates.

### 4. Prove independent replacement in the standard receiver

Build the eight combinations of built-in and external acquisition, tracking
and PVT from one source tree. Run CLI replay and a web-controlled session
for each. Use external test modules with deterministic observable results,
including a sentinel for each stage and a separate indication of each PVT
call path. Verify that the next stage consumes the result. A link check or
a successful process exit cannot detect an ignored implementation. Include
two receiver instances with distinct state, stop during work, a gap,
failed initialization and restart. Exercise an invalid selection and verify
the diagnostic. Keep test counters and synthetic outputs outside production.

**Window and algorithm independence.** Feed identical deterministic I/Q
through partitions shorter than, equal to and longer than the chosen
integration. Include an irregular split at a noninteger number of samples
per millisecond. Use an external acquisition block that chooses its own
coherent span and number of noncoherent sums, then changes them between
attempts. Use an external tracker with a different update interval and
with multiple outputs in a single window. Check expected sums, counts,
Doppler, phase and sample stamps against an independent reference. Check
that downstream consumers see every required prompt and observation once.
Repeat with a gap within an integration, cancellation, delayed work and slot
reuse. A module that ignores the supplied samples cannot pass this test.

Use an external PVT example driven by the observation set, with a known
perturbation of one observable and a predictable change in its output.
Check ordinary and provisional histories separately. Demonstrate that
the external solver receives inputs before a built-in fix or temporal
filter is applied.

Provide one minimal compilable example per stage, tested using public headers
and the shared build script. Document the required symbols, workspace size
and ownership, permitted threads, lifetime, supported modes, equations and
error handling in Doxygen. Add these cases to the normal regression suite
and record native Windows, Linux and macOS results for the same revision.
Mark unavailable platforms as pending.

### 5. Protect behavior and performance at each integration step

Compare the default build before and after each change. Also run a forwarding
test module where practical to isolate interface cost from algorithm cost.
Measure third-party algorithms independently. A developer-supplied algorithm
can have a different accuracy and processing cost.

| Check | Acceptance evidence |
| --- | --- |
| Deterministic execution | With identical input, arithmetic and ordering on the same toolchain, require identical decisions, sample indices, channel transitions and numerical outputs. Exclude host timestamps from the comparison. Investigate any divergence before proceeding. |
| Acquisition and tracking | Compare searches per signal second, time to first, fourth and eighth PLL lock, sustained locks, losses, reacquisition, C/N0, Doppler and code residuals. Record by signal with the same CPU budget and worker count. |
| PVT and assistance | Compare time to provisional and first qualified fix separately, qualified epochs, code residuals, position and velocity error against known truth, bias, scatter and outliers. Check corrections and cache updates. |
| Real-time operation | Measure CPU time per signal second, memory, p95/p99 window service time, maximum queue occupancy, missed deadlines, gaps, overruns and known dropped samples. Exercise Monitoring closed and active, plus recording, at matching rates and loads. |

Alternate matched reference and candidate runs on the same machine. Reuse
the same I/Q range, pacing, profile, SIMD path and assistance state. Preserve
the raw measurements and repeatability bands from step 1. Block integration
on a deterministic mismatch, a new input loss or a reproducible degradation
outside the reference variation. Resolve inconclusive results with more paired
runs. Repeat live continuity tests with the same antenna, device, USB path
and rate, including HackRF at 16 MS/s. Record live RF separately from replay.
The earlier Windows versus Linux runs used different environments and cannot
serve as a before-and-after acceptance test.

Keep each stage independently reversible. If a check fails, isolate its patch
and reproduce against the saved reference. Do not compensate by loosening
thresholds, raising CPU budgets, changing precision or masking transport
errors. Close the requirement only after the external builds, default-path
comparisons and documented platform checks have passed.
