# Gemini Code Review Check (`nav-ngene-evo`)

**Date:** 2026-12-03  
**Scope:** `src/common/dsp/`, `src/receiver/core/`, `src/common/stream/`, `src/common/frontend/`, `src/service/web/`, `src/service/control/`, `src/common/config/`, `src/common/recording/`, `src/receiver/acquisition/`, `src/receiver/tracking/`, `src/receiver/navigation/`

---

## Executive Summary

Overall, the `nav-ngene-evo` codebase demonstrates strong C11 portability, clean subsystem boundaries, and solid defensive engineering—particularly in SPSC ring buffer arithmetic (`src/common/stream/ring.c`), HTTP/WebSocket input validation (`src/service/web/server.c`), and tracking parameter validation (`src/receiver/tracking/tracking.c`).

The primary areas for improvement are:
1. **A few edge-case/UB bugs in DSP** (`NgTrackingReplica` non-monotonic phase wrap assumption, `CyclePhase` `double`-to-`uint32_t` rounding UB, `NgIqMoments` unenforced `n <= 262144` accumulator overflow bound).
2. **Repeated per-call table initialization** in navigation decoders (`viterbi.c`, `beidou_bcnv1.c`, `sbas_stream.c`) and **two-pass memory traffic** in `NgIqCenterBlock`.
3. **Significant untapped SIMD/AVX2 potential** in sample-level primitives (`power.c`, `moments.c`, `dc_block.c`, `tracking_replica.c`) and navigation hot loops (`NgGalileoViterbi`, `Convolve` in `beidou_bcnv1.c`, `Pair` in `sbas_stream.c`).

---

## 1. Coding Errors

### High / Medium Priority
- **Non-monotonic phase assumption in `NgTrackingReplica`** — `src/common/dsp/tracking_replica.c:36`
  - `int needsWrap = count && (phases[0] - offset < 0 || phases[count - 1] - offset >= period);`
  - Assumes `phases` is monotonically non-decreasing. If `phases` is non-monotonic (e.g., negative `codeRate`), `needsWrap` can evaluate to `0` while interior samples fall outside `[0, period)`. In the SSE2 path (line 58), `_mm_cvttpd_epi32(phase)` would then produce out-of-bounds `indices[]` used to index `chips[indices[k]]`.
- **Unenforced 32-bit accumulator overflow bound in `NgIqMoments`** — `src/common/dsp/statistics/moments.c:46-101`
  - `n` is documented as `0..262144` to prevent `uint32_t` lane overflow in `pi`/`pq` (SSE2 `_mm_madd_epi16` / NEON `vpadalq_u16` accumulate into 32-bit lanes), but `n <= 262144` is not enforced at runtime. Passing `n > ~1,048,576` with max-amplitude CI8 (`-128`) silently overflows the 32-bit `pi`/`pq` accumulators before horizontal reduction.
- **Potential `double`-to-`uint32_t` Undefined Behavior in `CyclePhase`** — `src/common/dsp/nco.c:5-21`
  - If `phase` is very close to `1.0` (e.g., `1.0 - 1e-16`), `upper = phase * 4294967296.0` can round up to `4294967296.0`, making `(uint32_t)upper` undefined behavior in C11 (out of `uint32_t` range).

### Low Priority / Portability
- **Platform-dependent `unsigned long` in `NgGalileoViterbi`** — `src/receiver/navigation/viterbi.c:67`
  - `unsigned long dec, paths[240];` — `unsigned long` is 64-bit on LP64 (Linux/macOS) and 32-bit on LLP64 (Windows), while `dec` only ever uses 32 bits (`& 31`, `1UL << ((2 * inputStateIndex) & 31)`). Using `uint32_t` halves `paths` memory usage on Linux/macOS and makes the bit-width explicit.
- **Silent in-place mutation of `symbols` in `NgGalileoViterbi`** — `src/receiver/navigation/viterbi.c:83-87`
  - Mutates the caller's `symbols` buffer in-place (`if (symbols[i] == 1) symbols[i] = 255;`), which is non-obvious from the function signature (`unsigned char *symbols`).
- **`strcpy` on fixed capability strings** — `src/common/frontend/hackrf.c:409,413`, `src/common/frontend/rtlsdr.c:451,455,460,463,466`
  - Currently safe because sources are string literals, but using `snprintf` (consistent with the rest of the codebase) prevents future truncation/overflow if capability strings grow.

---

## 2. Coding Inefficiency

- **Per-call recomputation of constant tables in navigation decoders:**
  - `src/receiver/navigation/viterbi.c:68,72-75` (`NgGalileoViterbi`): `int metricTab[2][256]` is recomputed on every call (256 iterations) despite having constant values.
  - `src/receiver/navigation/beidou_bcnv1.c:208-212` (`Ldpc`): `work->gf[64][64]` (4 KB GF(64) multiplication table) is recomputed via `Product(...)` on every soft-LDPC invocation.
  - `src/receiver/navigation/sbas_stream.c:68-69` (`Pair`): `Parity(target & 0117u)` and `Parity(target & 0155u)` are recomputed for all 64 states on every `Pair()` call (4 lanes × 500 Hz = 2,000 calls/sec, ~256,000 parity evaluations/sec).
- **Store-to-load forwarding stalls in `NgSearchMixPrefixCi8Arithmetic`** — `src/common/dsp/search.c:43-109`
  - Inside the `k += 8` SIMD loop, `ar[16]` and `ai[16]` are populated by a scalar loop computing `lround(7.0 * ci)` and `cos/sin` recurrence, loaded into SSE2/NEON registers, and then unpacked back to scalar `real[8]`/`imag[8]` arrays for rounding and `double` prefix accumulation. Additionally, the `ci`/`cq` recurrence (`ci = ci * di - cq * dq`) drifts over long blocks compared to phase-accumulator/LUT approaches.
- **Two-pass memory bandwidth in `NgIqCenterBlock`** — `src/common/dsp/statistics/dc_block.c:12-109`
  - Reads `view->samples` once to compute `dc[2]`, then calls `NgIqSubtractDc` which re-reads `view->samples` from memory. For large blocks (up to 262,144 I/Q pairs = 1 MB), this doubles memory bandwidth pressure.
- **Scalar gather after vector phase math in `NgTrackingReplica`** — `src/common/dsp/tracking_replica.c:60-61,81-82`
  - Both SSE2 (`_mm_set_epi32(chips[indices[3]], ...)`) and NEON (`float signs[2] = {(float)chips[indices[0]], ...}`) fall back to scalar gathers from `chips[]`.
- **Unnecessary JSON parsing mutex in `src/service/web/server.c:1839-1841`**
  - `cJSON_ParseWithLengthOpts` is wrapped in `server->jsonMutex`, serializing concurrent POST JSON parsing even though `cJSON_ParseWithLengthOpts` is reentrant when global allocator hooks are not dynamically mutated.

---

## 3. Vulnerabilities

Overall security posture is strong:
- `src/service/web/server.c` enforces `Host`/`Origin` matching (`AllowedRequest`, lines 366–380), `X-NGene-Token`, `Content-Type: application/json`, `Content-Length` bounds (`1..16384`), NUL-byte rejection, duplicate-key rejection, strict filename allowlisting (`FileNameValid`, lines 1234–1253), and `volatile` clearing of OSNMA credentials (`ClearSensitive`, lines 383–389).
- `src/common/stream/ring.c` (`NgRingCreateFormat`, lines 67–115) thoroughly guards against `SIZE_MAX` overflows before and after 64-byte alignment padding.
- `src/receiver/navigation/` bit-extraction helpers and frame/subframe indices are properly bounded by fixed constants.

**Gaps found (missing defensive checks in internal DSP APIs):**
- **`src/common/dsp/power/power.c`** (`NgPowerAccumulate`, `NgPowerAccumulateReference`): No NULL pointer checks on `iq` or `power`, and no bounds/overflow check on `n`.
- **`src/common/dsp/statistics/moments.c`** (`NgIqMoments`, `NgIqMomentsReference`): No NULL pointer checks on `samples`, `sum`, `squares`, and no runtime check on `n <= 262144`.
- **`src/common/dsp/tracking_replica.c`** (`NgTrackingCodePhases`, `NgTrackingReplica`, `NgTrackingCorrelateRuns`): No NULL pointer checks on input/output buffers (`phases`, `output`, `chips`, `prefix`, `i`, `q`), and `NgTrackingReplica` does not validate `period > 0`.

---

## 4. Potential Improvements

1. **Make constant decoder tables `static const`**:
   - `metricTab[2][256]` in `src/receiver/navigation/viterbi.c`
   - `gf[64][64]` in `src/receiver/navigation/beidou_bcnv1.c`
   - 64-entry parity table in `src/receiver/navigation/sbas_stream.c`
2. **Add runtime `period > 0` and `n <= 262144` assertions/checks** in `NgTrackingReplica` and `NgIqMoments` (or chunk `NgIqMoments` internally in blocks of 262,144 samples so callers are not restricted).
3. **Clamp `upper` in `CyclePhase`** (`src/common/dsp/nco.c`) before casting to `uint32_t` (e.g., `if (upper >= 4294967296.0) upper = 0.0;` or integer-based phase accumulation).
4. **Replace `strcpy` with `snprintf`** in `src/common/frontend/hackrf.c` and `src/common/frontend/rtlsdr.c`.
5. **Remove `server->jsonMutex`** around `cJSON_ParseWithLengthOpts` in `src/service/web/server.c:1839-1841`.

---

## 5. SIMD and Intrinsic Improvements

### A. Missing AVX2 Paths in Core DSP Primitives
`src/common/dsp/sample_backend.h` currently only defines `NG_SSE2` (128-bit) and `NG_NEON` (128-bit). Adding AVX2 paths with runtime dispatch (`NgDspAvx2Available` in `src/common/dsp/x86/avx2_available.h`) would double throughput on x86_64:
- **`src/common/dsp/power/power.c` (`NgPowerAccumulate`)**: Currently processes 4 `int16` I/Q pairs/iter (SSE2). AVX2 (`_mm256_madd_epi16`) doubles this to 8 pairs/iter.
- **`src/common/dsp/statistics/moments.c` (`NgIqMoments`)**: Currently processes 8 CI8 pairs/iter (SSE2). AVX2 doubles this to 16 pairs/iter.
- **`src/common/dsp/statistics/dc_block.c` (`NgIqCenterBlock`, `NgIqSubtractDc`)**: AVX2 (`_mm256_cvtepi8_epi32` / `_mm256_cvtepi16_epi32`) halves loop iterations and eliminates the 2-step `unpacklo`/`unpackhi` widening.
- **`src/common/dsp/tracking_replica.c` (`NgTrackingCodePhases`, `NgTrackingReplica`)**: AVX2 processes 4 `double` lanes/iter instead of 2.

### B. Unaligned Loads/Stores & Missing `__restrict`
- All SSE2/AVX2 kernels (`power.c`, `moments.c`, `dc_block.c`, `x86/fft_q14_avx2.c`, `x86/search_fft_avx2.c`, `x86/fft_sse2_32.c`) use `_mm_loadu_si128` / `_mm256_loadu_si256` without alignment fast-paths or `__restrict` qualifiers.
- `x86/fft_q14_avx2.c:11` and `x86/search_fft_avx2.c:20` assume `width / 2` is a multiple of 8 or 4 with no scalar/SSE2 tail, relying on caller stage-width invariants.

### C. High-Value SIMD Targets in Navigation & Tracking
1. **`src/receiver/navigation/viterbi.c:94-187` (`NgGalileoViterbi`)**:
   - 120 trellis stages × 64 states using integer Add-Compare-Select (ACS). Max metric is `120 * 255 = 30,600`, which fits in `int16_t`. Vectorizing with SSE2/AVX2/NEON (`_mm_add_epi16`, `_mm_max_epi16`, `_mm_cmpeq_epi16`, `_mm_movemask_epi8`) processes 8–16 states per instruction.
2. **`src/receiver/navigation/beidou_bcnv1.c:137-149` (`Convolve`)**:
   - `O(64^2)` min-plus XOR convolution called 6 times per row × 100 rows × 16 sweeps (~39M inner-loop iterations per SF2 LDPC decode). The 64-element `int` inner loop is a prime target for AVX2/SSE4.1/NEON (`_mm256_add_epi32` + `_mm256_min_epi32`).
3. **`src/receiver/navigation/sbas_stream.c:60-81` (`Pair`)**:
   - 64-state `double` ACS + normalization loop executed across 4 lanes every 2 ms.
4. **`src/receiver/tracking/tracking.c:559-598` (`L1cTaps`)**:
   - Per-sample `double` accumulation across `first..last` taps could be batched/vectorized for multi-tap configurations.
