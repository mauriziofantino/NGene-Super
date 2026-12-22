# Scalogram offline measurements

The lab in `scalogram_lab.c` is separate from the receiver build. It compares
the existing scalar `10 * log10(power)` display conversion with a two-lane
SSE2 binary64 polynomial. The experiment has no external math dependency.
SLEEF was not available in the test environment. The polynomial assumes
positive, finite normal power values already clamped to 1e-10. The output
follows the existing float dBFS display contract. The first-stage FFT
measurement covers the in-place bit reversal and a standalone equivalent of
the first radix-4 butterfly at 1024 points. The end-to-end Morlet calculation
uses the existing FFT/IFFT and complex multiplication kernels. The scalar
reference converts each selected cell directly. The candidate includes its
power staging buffer and conversion pass. The small lab excludes queue work,
browser rendering, and RF real-time scheduling.

Run from the EVO repository with Release libraries already built. On an x64
Visual Studio Developer Command Prompt use:

```bat
cmake "-DOUTPUT=%CD%/build/ui-modules/scalogram_fft_tail.c" -P development/profiling/Scalogram/generate_fft_tail.cmake
cl /std:c11 /MD /O2 /fp:precise /D_CRT_SECURE_NO_WARNINGS /Iinclude /Isrc /Fo:build\ui-modules\scalogram_lab.obj /c development\profiling\Scalogram\scalogram_lab.c
cl /std:c11 /MD /O2 /fp:precise /Iinclude /Isrc /Fo:build\ui-modules\scalogram_fft_tail.obj /c build\ui-modules\scalogram_fft_tail.c
link /out:build\ui-modules\scalogram_lab.exe build\ui-modules\scalogram_lab.obj build\ui-modules\scalogram_fft_tail.obj build\ui-modules\ngene_dsp.lib build\ui-modules\ngene_platform.lib build\ui-modules\ngene_base.lib bcrypt.lib
build\ui-modules\scalogram_lab.exe captures\sige-gnss-20261127-122048\capture-1\sige-gnss-l1_000000.cs8
```

With a native Linux x64 build, substitute its build directory for `BUILD`:

```sh
cmake "-DOUTPUT=$PWD/BUILD/scalogram_fft_tail.c" -P development/profiling/Scalogram/generate_fft_tail.cmake
cc -std=c11 -O3 -Iinclude -Isrc development/profiling/Scalogram/scalogram_lab.c BUILD/scalogram_fft_tail.c \
  BUILD/libngene_dsp.a BUILD/libngene_platform.a BUILD/libngene_base.a \
  -pthread -lm -o BUILD/scalogram_lab
BUILD/scalogram_lab captures/sige-gnss-20261127-122048/capture-1/sige-gnss-l1_000000.cs8
```

With no argument the lab uses only its five deterministic inputs. The
optional file provides one ordinary raw CI8 frame. On other architectures
the version of the log used for this study falls back to scalar.

## Windows x64 Release, 12 December 2026

DSP source revision `cd7f50c`. MSVC build with profiling disabled. The recorded
SiGe CI8 file had SHA-256
`271762CF0017ED04EFC7B98BAF302959C8489E7AC5F39CA9AEE039FF318FA873`.
Errors were measured on tone, burst, noise, chirp, recorded CI8 and a
synthetic sweep from the -100 dBFS floor to +10 dBFS.

| Measurement | Scalar | SSE2 |
| --- | ---: | ---: |
| `log10` conversion CPU time per frame | 10.156 us | 5.469 us |
| Complete Morlet calculation CPU time per frame | 156.250 us | 144.531 us |
| Worst absolute error vs scalar | reference | 0.000003815 dB |
| Largest fixture RMS error vs scalar | reference | 0.000000120 dB |

Timings are medians of nine alternating trials. Ranges were 10.156 to
11.719 us and 4.688 to 5.469 us for the conversion, and 136.719 to 179.688 us
and 136.719 to 156.250 us for the full frame. Storage and arithmetic costs
reduce the isolated log improvement to a smaller and more variable
end-to-end improvement. The FFT start baseline wall-time medians were
0.045 us for copying, 0.486 us for copying and bit reversal, 1.015 us with
the radix-4 start included, and 3.830 us with the existing IFFT. These are
independent timings; their differences are approximate estimates.

Clang 22.1.3 cross-compilation of the extracted `NgSearchFftExecute` with
`-O3 -ffreestanding -Rpass=loop-vectorize` reported vectorized IFFT
normalization for Linux x86_64 and AArch64. The x86_64 width was two complex
samples. AArch64 reported width four, interleave two. The bit-reversal
loop was reported as not vectorized on either target. Clang vectorized
the initial radix-2 loop on both targets. The 1024-point FFT uses the
first radix-4 group directly. These are target code-generation results.
Native Linux GCC build, timing and RF real-time checks remain pending.

The production arithmetic and display are unchanged by this experiment.

## Candidate controls

Use Release libraries with the experimental integer backends disabled for the
configuration below. The lab tests 1024 points and leaves the operational
build unchanged. The fused floating-point candidate gathers bit-reversed
operands directly into the first radix-4 butterfly. On x64 the butterfly uses
SSE2 intrinsics. The shared FFT continuation is generated from the current
production source. Bitwise parity is checked for both directions on every
fixture before the complete Morlet comparison. The fused IFFT requires an
input buffer disjoint from its output, and its complete timing accounts for
the resulting memory passes.

The integer candidates use the receiver's existing mode-specific plans and
FFT wrappers on all transforms, including cached filter spectra. The product
and displayed power remain floating point. The integer wrapper selects a
block gain and restores the transform scale at each call. Bank setup is
outside the steady-state timing. Each candidate uses the scalar display log
for the arithmetic comparison. The reference uses the production floating-point
transform. In addition to maximum and RMS error, the lab reports newly visible
cells at the -80 dBFS display floor and changes in the strongest scale. The
extra dual-tone fixture combines amplitude 0.85 and 0.0001 at opposite signed
frequencies to reveal loss of weak components beside a strong carrier.

### Windows x64 Release baseline backend, 12 December 2026

DSP source revision `98edcdc`. Six fixtures include one recorded SiGe CI8
window with the SHA-256 given above. The fused floating-point FFT and IFFT
were bit-identical across 12,288 complex bins. All six complete scalogram
matrices matched the floating-point reference. Median standalone IFFT wall
time including input preparation was 3.762 us for the current transform
and 2.811 us for the fused candidate. The original copy, permutation and
radix-4 start together took 0.976 us, versus 0.411 us for the fused start.

| Transform | Complete frame CPU median | Nine-trial range | Max error on visible cells | Max fixture RMS on visible cells | Weak-tone reading |
| --- | ---: | ---: | ---: | ---: | ---: |
| Float reference | 156.250 us | 138.889-164.931 us | reference | reference | -74.6013 dBFS |
| Float fused | 121.528 us | 104.167-130.208 us | 0 dB | 0 dB | -74.6013 dBFS |
| INT32 precise | 1284.722 us | 1206.597-1423.611 us | 42.155 dB | 2.931 dB | -74.8025 dBFS |
| Q14 scaled | 260.417 us | 251.736-295.139 us | 40.736 dB | 19.578 dB | -38.3129 dBFS |

For recorded I/Q, INT32 had 0.319 dB RMS and Q14 had 0.422 dB RMS on
visible cells. The precise maximum is from the burst. The Q14 maximum on
visible cells is from the dual tone; the all-cell maximum was 61.009 dB.
At 1024 points without experimental AVX2, the existing precise FFT uses
scalar butterfly stages. The precision results apply to the existing
block-gain wrappers and their fixed-point FFT contracts, including the
inverse and the filter-bank FFT. They do not measure a redesign of the
CWT in fixed point.

### Windows x64 Release with experimental INT32 and Q14 AVX2

The same lab ran against a separate Release DSP build with
`NGENE_EXPERIMENTAL_INT32_AVX2=ON` and
`NGENE_EXPERIMENTAL_Q14_AVX2=ON`. The host reported AVX2 CPU and OS state
support and the Q14 backend reported AVX2/SSE2. Compile the generated
continuation with `NG_SEARCH_INT32_AVX2=1` for the matching plan definition.

| Transform | Complete frame CPU median | Nine-trial range |
| --- | ---: | ---: |
| Float reference | 381.944 us | 130.208-451.389 us |
| Float fused | 321.181 us | 112.847-373.264 us |
| INT32 precise AVX2 | 2022.569 us | 798.611-2274.306 us |
| Q14 scaled AVX2 | 659.722 us | 217.014-789.931 us |

The run varied substantially, including on the unchanged floating-point
reference. Absolute medians across the two binaries do not establish the
AVX2 speedup. In this interleaved comparison both integer candidates
remained slower than float. Their displayed errors and false-visible cell
counts matched the baseline backend results. The fused float result
again matched all 12,288 bins bit for bit and all six display matrices.

The x64 results qualify the fused radix-4 start for further testing at the
current 1024-point scalogram size. They do not qualify either tested integer
mode as an operator-selectable replacement. The 512- and 2048-point
transforms have an odd number of radix-2 stages and use a different start.
Native Linux and macOS timing and RF real-time testing remain open.

## PSD and wavelet time and CPU budget

The separate diagnostic budget translation unit includes the production
analysis DSP callback, without adding profiling to the receiver executable.
It measures stable per-burst processing on one calling thread. PSD includes
DC subtraction, the Hann window, four Welch segments with 50% overlap,
the selected FFT arithmetic, compression of the display bins, conversion
to dBFS and the integrity checksum. Zoom x4 additionally includes the
usual mixing, FIR and decimation. The production wavelet reference uses
Morlet and the current 1024-pair capture. The three wavelet prototypes
use the same input and support, with cached spectra prepared before
measurement. RF acquisition, inter-thread queueing, initial preparation,
browser work, other receiver modules and frame drops are outside the budget.

The lab warms the plans, calibrates batch length per configuration and
rotates and reverses the order over seven rounds. Wall time uses the
monotonic clock. CPU time is the time charged to the calling thread.
The ranges are extrema of batch averages, not per-frame latency percentiles.
At cadence R, the CPU budget is median CPU milliseconds per frame times R.
Dividing by 1000 gives the fraction of one logical core. The sample capture
duration is pairs divided by sample rate and is shown separately.
The production wavelet cadence is 4 Hz. The PSD table also reports
the configuration ceiling of 30 Hz.

Example using the baseline Windows x64 Release build:

```bat
cmake "-DOUTPUT=%CD%/build/ui-modules/diagnostic_budget.c" -P development/profiling/Scalogram/generate_budget.cmake
cmake "-DOUTPUT=%CD%/build/ui-modules/scalogram_fft_tail.c" -P development/profiling/Scalogram/generate_fft_tail.cmake
cl /std:c11 /MD /O2 /fp:precise /D_CRT_SECURE_NO_WARNINGS /Iinclude /Isrc /Fo:build\ui-modules\diagnostic_budget.obj /c build\ui-modules\diagnostic_budget.c
cl /std:c11 /MD /O2 /fp:precise /Iinclude /Isrc /Fo:build\ui-modules\scalogram_fft_tail.obj /c build\ui-modules\scalogram_fft_tail.c
link /out:build\ui-modules\diagnostic_budget.exe build\ui-modules\diagnostic_budget.obj build\ui-modules\scalogram_fft_tail.obj build\ui-modules\ngene_core.lib build\ui-modules\ngene_dsp.lib build\ui-modules\ngene_platform.lib build\ui-modules\ngene_base.lib bcrypt.lib
build\ui-modules\diagnostic_budget.exe captures\sige-gnss-20261127-122048\capture-1\sige-gnss-l1_000000.cs8 8183800
```

For the isolated AVX2 build set the two existing experimental FFT options
to ON and use that build's libraries and output directory. Compile the
generated continuation with `NG_SEARCH_INT32_AVX2=1` for the matching
plan. This build also uses the existing AVX2 Zoom FIR. A Zoom timing
comparison across builds therefore includes the FIR backend change.

### Measured budgets on Windows x64, 12 December 2026

MSVC Release, DSP source revision `98edcdc`, receiver profiling disabled.
Recorded SiGe CI8 at 8,183,800 pairs/s, using the first contiguous block.
The source file SHA-256 is listed above. The baseline was run twice, with
the separate AVX2 run between them. The 2-second host-wide busy samples
before and after were 13.28% / 5.07%, 14.81% / 5.18% and 17.39% / 5.51%,
respectively. These were background samples with the diagnostic bench
idle. The user had left the PC available, but the counters show background
activity. The same-thread comparisons and repeat results characterize the
observed cost under these conditions.

The table reports time in ms per frame and percent of one logical core at
4 Hz. Standard is the last baseline run. All PSD rows use four Welch
segments. The AVX2 run uses the experimental INT32 and Q14 backends and
the AVX2 Zoom FIR. Wavelet Q14 and INT32 are lab candidates.

| Workload | Mode | Standard wall / CPU ms | Standard CPU at 4 Hz | AVX2 wall / CPU ms | AVX2 CPU at 4 Hz |
| --- | --- | ---: | ---: | ---: | ---: |
| PSD 2048 full | Float | 0.079 / 0.077 | 0.031% | 0.079 / 0.081 | 0.032% |
| PSD 2048 full | INT32 precise | 0.238 / 0.235 | 0.094% | 0.204 / 0.193 | 0.077% |
| PSD 2048 full | Q14 scaled | 0.346 / 0.342 | 0.137% | 0.354 / 0.348 | 0.139% |
| PSD 16384 full | Float | 0.625 / 0.610 | 0.244% | 0.653 / 0.656 | 0.263% |
| PSD 16384 full | INT32 precise | 2.417 / 2.422 | 0.969% | 2.009 / 1.875 | 0.750% |
| PSD 16384 full | Q14 scaled | 2.909 / 2.775 | 1.110% | 2.845 / 2.801 | 1.120% |
| PSD 16384 Zoom x4 | Float | 2.052 / 2.034 | 0.814% | 1.473 / 1.420 | 0.568% |
| PSD 16384 Zoom x4 | INT32 precise | 4.126 / 4.044 | 1.618% | 2.868 / 2.781 | 1.112% |
| PSD 16384 Zoom x4 | Q14 scaled | 4.944 / 4.492 | 1.797% | 4.293 / 4.102 | 1.641% |
| Wavelet Morlet | Float | 0.168 / 0.157 | 0.063% | 0.162 / 0.164 | 0.066% |
| Wavelet Morlet | Float fused | 0.128 / 0.129 | 0.052% | 0.127 / 0.124 | 0.050% |
| Wavelet Morlet | INT32 precise | 1.849 / 1.872 | 0.749% | 1.192 / 1.207 | 0.483% |
| Wavelet Morlet | Q14 scaled | 0.296 / 0.288 | 0.115% | 0.287 / 0.282 | 0.113% |

Capture durations for the four workloads were 0.626 ms, 5.005 ms,
20.031 ms and 0.125 ms respectively. The two baseline runs had median CPU
times of 0.070 and 0.077 ms for PSD 2048 float, 1.871 and 2.034 ms for PSD
16384 Zoom float, and 0.160 and 0.157 ms for production Morlet. The
corresponding 4 Hz core budgets for the combination of PSD 2048 scaled and
production Morlet were 0.197% and 0.200%. PSD scales with the actual frame
cadence. On the last baseline run PSD 16384 Zoom x4 at 30 Hz alone
required 6.10%, 12.13% and 13.48% of one core for float, precise and
scaled respectively. AVX2 figures were 4.26%, 8.34% and 12.30%.

The results exclude histograms, sample dispatch, capture copying, HTTP,
browser drawing, and GNSS acquisition or tracking. The combined estimates
sum the measured budgets and do not establish scheduling margin or live
latency. Fractional differences between wall and CPU time within the same
short batch are affected by the resolution of the Windows CPU counter.

### Isolated FFT kernels with integer inputs already packed

`fft_kernel_budget.c` separates transforms from the complete diagnostic
callback. The inputs are identical deterministic integer I/Q values,
prepared as int16, int32 and float before timing. The float transform is
in-place, so its timed path includes copying the input to work storage.
The raw integer transforms use caller-owned disjoint input and output.
The modes are rotated through five batches. The wrapped cases include
their float copy, block peak scan, conversion and scale restoration.
No windowing, PSD power, logarithms, or scalogram products are timed.
The paths have different arithmetic contracts, so this is not an output
equivalence test.

The PSD calls the convergent `NgFftExecuteRounded` path. Its SSE2
butterflies stay in integer registers, but use wider accumulators,
nearest-even rounding and the general stage loop. The fast Q14 native
path has fused initial assembly stages and cache-blocked butterflies.
The optional Q14 AVX2 backend is selected for `NG_FFT_NATIVE` only. It
does not replace the convergent rounded path used by PSD. The experiment
therefore compares these paths separately.

Windows x64, standard backend, median elapsed microseconds per forward FFT:

| Points | Float + copy | Q14 native | Q14 rounded | INT32 raw | Q14 wrapper | INT32 wrapper |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1024 | 2.626 | 1.846 | 16.061 | 9.631 | 6.663 | 20.689 |
| 2048 | 6.689 | 4.515 | 54.864 | 28.957 | 15.522 | 54.080 |
| 16384 | 98.701 | 46.662 | 675.281 | 359.426 | 136.936 | 565.103 |

In the same Windows object, disassembly of `NgSearchFftExecuteInt32`
shows an integer division in inverse normalization. Since the FFT length
is a power of two, an exact replacement preserving truncation toward zero
is an independent optimization to evaluate. The forward-only table does
not include that inverse cost.

The separate AVX2 build used the same fixtures, rotation and timing.
Median elapsed microseconds per forward FFT:

| Points | Float + copy | Q14 native | Q14 rounded | INT32 raw | Q14 wrapper | INT32 wrapper |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 1024 | 2.983 | 1.939 | 18.703 | 5.991 | 7.476 | 18.729 |
| 2048 | 6.613 | 4.092 | 52.908 | 13.015 | 15.122 | 37.968 |
| 16384 | 97.626 | 40.471 | 660.431 | 177.572 | 131.137 | 374.764 |

For reproduction on Windows link `fft_kernel_budget.c` as a single C11
Release translation unit with the corresponding `ngene_dsp`,
`ngene_platform` and `ngene_base` libraries and `bcrypt.lib`. Use the same
MSVC `/MD /O2 /fp:precise` options as the other lab tools. The CSV includes
batch extrema and median thread CPU time.

### Q14 rounding A/B at identical short input and optimized Rounded

Windows x64 Release, baseline `613c996`. The PSD lab compiled the existing
analysis callback and changed only its Q14 FFT call. It checked the
actual windowed input bytes at all Welch FFT calls. At 16384 points and
four Hann segments, replay with the current gain gave the nominal DC
group at -74.531 dBFS/bin in float, -74.539 in Rounded and -74.530 in native.
The earlier replay artifact did not recur with the native kernel.

The CI8 regression with opposite sample pairs in the range -3 through +3
is independent of the frontend. Its nominal DC group with four Welch
segments measured -119.347 dBFS/bin in float, -114.391 in Rounded and
-89.708 in native. Native SIMD and its scalar, arithmetic-floor reference
produced identical published PSD arrays and peak frequencies for every
scenario, for both Windows builds. The native result exceeds the
existing -105 dBFS/bin noise-guard threshold. In the two-tone scenario,
the weak-tone group remained within 0.016 dB of float for both integer
variants, while native raised nominal DC to -65.257 dBFS/bin.

The optimized Rounded kernel fuses the first two stages while retaining
the saturated nearest-even outputs between them. Later stages are
cache-blocked and use the exact signed rounding bias in SSE2. The
existing optional AVX2 backend now also provides a convergent stage
kernel for widths of at least 16. The generic scalar fallback keeps the
same arithmetic.

The independent signed-quotient scalar oracle passed bit-for-bit for all
12 FFT lengths from 8 to 16384, across five fixtures with random,
near-rail and tie-sensitive values, with independently shifted input and
output addresses. The complete optimized PSD also matched the previous
Rounded build exactly on all audit spectra and peak frequencies. The
FFT and analysis contracts passed on the standard and AVX2 Windows builds.

| Windows x64, 16384 points, four Welch segments | Previous Rounded | Optimized Rounded | Native | Float |
| --- | ---: | ---: | ---: | ---: |
| Standard, full band | 3.194 ms | 1.582 ms | 1.125 ms | 0.707 ms |
| Standard, Zoom x4 | 4.837 ms | 2.495 ms | 1.959 ms | 2.080 ms |
| AVX2, full band | 3.167 ms | 1.530 ms | 1.132 ms | 0.698 ms |
| AVX2, Zoom x4 | 4.237 ms | 1.750 ms | 1.341 ms | 1.582 ms |

Times are wall-clock medians from seven interleaved batches on the same
recorded window, with audit copies excluded. They cover complete PSD
DSP and exclude UI, sample input and live GNSS scheduling. In the Windows
paired run the reduction versus previous Rounded was 48-59%. Native
Linux and macOS verification remains pending.

Generate the audit translation unit with `generate_rounding_ab.cmake`
and link as for the diagnostic budget. For the paired benchmark, compile
the baseline `src/common/dsp/fft/fft.c` from the revision above as a separate unit,
renaming its six public `NgFft*` definitions with the `NgPreviousFft` prefix.
Use the same FFT backend flags for both units, add that object when linking,
and define `NGENE_PSD_AB_PREVIOUS` for the audit unit.
