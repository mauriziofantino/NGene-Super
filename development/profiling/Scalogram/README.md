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
cl /std:c11 /MD /O2 /fp:precise /D_CRT_SECURE_NO_WARNINGS /Iinclude /Isrc /Fo:build\ui-modules\scalogram_lab.obj /Fe:build\ui-modules\scalogram_lab.exe development\profiling\Scalogram\scalogram_lab.c build\ui-modules\ngene_dsp.lib build\ui-modules\ngene_platform.lib build\ui-modules\ngene_base.lib bcrypt.lib
build\ui-modules\scalogram_lab.exe captures\sige-gnss-20261127-122048\capture-1\sige-gnss-l1_000000.cs8
```

With a native Linux x64 build, substitute its build directory for `BUILD`:

```sh
cc -std=c11 -O3 -Iinclude -Isrc development/profiling/Scalogram/scalogram_lab.c \
  BUILD/libngene_dsp.a BUILD/libngene_platform.a BUILD/libngene_base.a \
  -pthread -lm -o BUILD/scalogram_lab
BUILD/scalogram_lab captures/sige-gnss-20261127-122048/capture-1/sige-gnss-l1_000000.cs8
```

With no argument the lab uses only its four deterministic inputs. The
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
