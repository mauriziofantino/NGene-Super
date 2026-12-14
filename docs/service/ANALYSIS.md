# Signal analysis

Engineering reference. For current operator instructions and native I/Q formats, see the
[diagnostics manual](https://github.com/mauriziofantino/nav-ngene-evo/wiki/Signal-Diagnostics). The CI8 arithmetic examples below retain
the original numerical explanation; current input formats also include CU8 and SC16 Q11.

Frontend → shared bypass → single common ring → same window delivered to every channel.
PSD and histogram workers copy independent diagnostic bursts. Legacy pre/post tap API
fields remain compatible, but their redundant UI selectors have been removed.

Current frontend streams are common signed CI8 or CI16 Q15; legacy CU8/Q11 replay is
converted before publication. Histogram amplitudes and rail indicators use the common
representation. Source ADC bits are separate metadata. Before statistics or FFT processing,
each worker subtracts fixed I/Q offsets using SIMD and widened int32 storage. The first
complete observation estimates the rounded offsets once per input tap and format in a
receiver session; PSD and histograms share that estimate. Later bursts reuse it, including
after diagnostic-setting changes, gaps and pause/resume. A receiver restart or format change
estimates again. Residual means remain observable rather than forced to zero per burst.
There is no IIR or streaming DC remover; shared and recorded samples remain unchanged.
See [frontend decisions](FRONTEND_STREAM_DECISIONS.md).

Workspace operation separates lane selection and presentation subscriptions. The explicit active mask independently controls PSD, histogram/statistics and wavelet producers, all fed from the common ring. The lease-driven behavior below describes the legacy whole-session start API. See [workspace processing control](WEB_WORKSPACES.md).

## Capture and ownership

An optional worker computes PSD and histograms. Each lane has two private bursts of at most
262144 complex pairs, with independent lengths and rates. Zoom FFT can use up to 2,097,889
native pairs in its two PSD input slots. Larger workspace is allocated when a configuration
first needs it. The tap uses a try-lock and bounded
copy, skipping a submission on contention; it performs no DSP or I/O. A discontinuity
discards an incomplete burst. Snapshots are published by value, deeply copied before
telemetry and copied again into browser history. No frontend/ring pointer crosses these
boundaries.

The worker selects the most recent ready burst and exposes one current snapshot. The browser
allows one outstanding status request and retains only the latest frame awaiting rendering.
Skips, contention and invalid frames are counted.

`TestDiagnostics` in `tests/test_sdr.c` must not require an immediate successful
submission: the worker can hold the mutex even before the first observation.
The fixture retries only `NG_FULL` for at most 500 attempts with a 1-ms yield,
rejects other errors immediately, and still requires successful submission and
both real PSD/histogram publications. It does not resubmit after `NG_OK` or alter
production backpressure. The original single-call assertion was reproduced failing
intermittently in `native_iq_ingress_and_pipeline` on Linux x86_64 (2026-11-12).
After the fix, the test passed 100 consecutive executions using
`ctest --test-dir build-linux-bladerf -R '^native_iq_ingress_and_pipeline$' --repeat until-fail:100 --output-on-failure`. A skipped sequence never creates a
synthetic waterfall row. The GUI withdraws interest when panels are unused. The server
combines the connected browsers' requests and revokes capture when the last consumer disables
a panel or closes its connection. A two-second lease handles clients that stop requesting
updates. The capture-only CLI does not instantiate the worker.

With spectrum and both waterfalls disabled, the GUI does not validate or copy PSD data,
accumulate history, prepare bitmaps or draw canvases. Resize callbacks and
already queued redraws check the enable state again. Histograms remain independent.
Separate PSD and histogram sequences avoid redrawing unchanged data or an unrelated panel;
the waterfalls redraw only when their shared history accepts a new row, respecting its
rate limit. While paused, resizing and reenabling can redraw cached data without new FFTs.

Spectrum and both waterfalls have independent header **Enable** switches. The first enabled plot
also sets the runtime producer to `spectrum_enabled=true`; disabling the last sets it to
false. Disabled content is hidden. Any enabled plot maintains their shared PSD demand.
A disabled view skips bitmap preparation and drawing. The single waterfall history advances
while either waterfall is enabled; with both disabled it stays frozen while the spectrum
continues. Changing the same Diagnostics setting synchronizes all three switches, including
while paused. The runtime update uses the server's
applied settings and preserves unrelated parameters and local drafts. Saving the profile is
required to persist it to INI.

The 3D view projects frequency/time/power as an orthographic surface: power changes
vertex height and foreground surfaces can hide background surfaces. The colour-only
relief implementation was rejected by the user on 2026-11-05. The views share stored
rows, bins, full frequency band, power normalization, pause and Clear. Their screen time
coordinates differ because 3D adds power height. Projection uses the available
observations, so partially filled history already spans the whole time grid.
The represented time interval grows until the configured capacity is reached. The oldest
strip joins the floor to cover the grid beneath the raised surface. A per-frequency visibility
horizon avoids drawing hidden strips without pooling bins or rows. The renderer is bounded
by 2048 history rows and 1024 telemetry bins and runs only in the browser.

The backend discards incomplete and queued bursts when interest is revoked. Active work
checks cancellation between bounded stages and does not publish cancelled results. An FFT
already executing may finish before the next check. An idle worker waits for notification
without periodic polling. WebSocket replies omit arrays and checksum work for unrequested
diagnostics; receiver metadata, counters and recording remain available.
`spectrum_enabled=false` suppresses calculation even if a browser continues to request it.

Each diagnostic instance uses less than 6 MiB for its workspace, temporal history and plan,
separate from receiver queues. There are no per-block allocations. Window coefficients are
regenerated only when their shape or size changes. Recording retains its overflow/error
policy; recordings are not dropped to keep the GUI smooth.

## Runtime parameters

| INI `[analysis]` key | Values / default |
| --- | --- |
| spectrum_enabled / histogram_enabled | true/false; both default to true |
| spectrum_source / histogram_source | pre/post; both default to post |
| fft_size | 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536; default 2048 |
| window | rectangular, hann, hamming, blackman, blackman_harris; default hann |
| overlap_percent | Integer 0..99; default 50; hop=floor(N*(100−overlap)/100) |
| averages | 1..64 Welch segments; default 4; constrained by the input burst limit |
| update_hz | PSD 0.1..30 Hz; default 4 |
| histogram_update_hz | Histogram 0.1..30 Hz; default 4 |
| histogram_pairs | 1024..262144; default 65536 |
| histogram_bins | 16, 32, 64, 128, 256; default 64 |
| units | dbfs_bin / dbfs_hz; default dbfs_bin |
| temporal | none / mean / ema; default none |
| temporal_frames | 1..16; default 4; used for mean |
| smoothing_alpha | New-frame weight (0,1]; default 0.2; used for ema |

Rates bound burst start frequency; capture and computation can lower the achieved rate.
Standard FFT uses contiguous native pairs. Zoom FFT mixes and filters contiguous pairs before
integer decimation, then uses contiguous decimated samples within each FFT. Overlap applies to
Welch segments inside a burst. For FFT size N and S segments, the retained span is
N + (S − 1) × floor(N × (100 − overlap)/100). Standard FFT needs that many native pairs.
At decimation D > 1, the native count is D × (span + 23) + 1, including FIR support.
The Zoom FFT budget covers 65,536 points at ×32 with one Welch segment. The web console
reduces Welch segments when needed to preserve the selected FFT size and decimation.
Histograms keep their own sample count.

GET/POST `/api/v1/analysis/config`; writes require a token and revision. A new revision
invalidates earlier bursts and results. **Apply analysis settings** changes the in-memory
session/profile. **Apply & save** while stopped persists it. INI export includes runtime
changes.

The diagnostic FFT limit is 65536 points. GNSS coarse acquisition grids use
an independent limit of 16384 points.

## Scalogram wavelets

The controls above the scalograms apply to both views. The settings are saved
under `[analysis]` in the active profile and can change while Monitoring runs.

| Setting | Range and default |
| --- | --- |
| Wavelet | Morlet (default), Morse, Paul, or Shannon |
| FFT points / complex I/Q pairs | Powers of two from 512 to 65536, default 1024 |
| FFT arithmetic | Float (default), experimental INT32 precise or Q14 scaled |
| Signed scales | Even values from 8 to 64, default 32, split equally on either side of DC |
| Time points | 16 to 192, default 96, distributed over the supported interior |
| Frame rate | 0.1 to 30 Hz, default 4 Hz |
| Lowest / highest center | 0.1 to 37.5% of Fs, default 1.5625 to 25%, mirrored about DC |
| Wavelet shape | Morlet omega 3 to 12 (default 6), Morse gamma 1 to 8 (default 3), Morse beta or Paul order 2 to 16 (default 4) |

The capture must fit the wavelet's edge margins and the requested time
points. Lower center frequencies and larger Morlet omega require more
samples. The worker uses one FFT per observation and one inverse FFT per
scale. Native I/Q loading, the FFT kernels and the frequency-domain complex
products reuse the existing DSP implementations. The bank is constructed
lazily when a capture needs it. Stopping Monitoring cancels wavelet work.
The integer FFT modes can change weak coefficients and the noise floor.

The Morlet bank retains its Gaussian impulse response. Morse and Paul use
the peak-normalized analytic response exp(order * (log(r) + (1 - r^gamma)/gamma))
for positive frequency ratio r, with configurable gamma for Morse and gamma = 1 for Paul.
Shannon uses a rectangular prototype from 2/3 to 4/3 of the center frequency.
For these three families the impulse response is limited to 184 samples at the default lowest center
on either side, with a cosine taper over the outer quarter. This bounds edge
support and rounds the ideal Shannon band edges. The resulting filter is
normalized at its center frequency. Equal center-tone readings do not imply
equal noise bandwidth. [Lilly and Olhede](https://arxiv.org/abs/1203.3380)

The Windows x64 Release `analysis_worker_contract` compares Morlet against
direct complex correlation and checks gain, signed-frequency rejection, live
reconfiguration and disabled-lane publication for the selectable families.
`tests/web_modules.cjs` switches all four families during paced replay and
checks shared 2D/3D frame selection and INI export without restarting RX.
Native Linux and macOS runs, physical RF and CPU savings measurements remain
pending.

## Arithmetic and display

For the standard scaled CI8 FFT: fixed DC subtraction → ×128 → Q15 window → Q14 FFT /N → uint64 power and Welch accumulation. Segment
averaging uses linear power. Temporal mean/EMA uses double linear power, followed by log10
for display. FFT butterflies remain integer. Configuration, epoch or detected discontinuity
changes reset temporal state.

Coherent gain G=sum(w)/N; ENBW=Fs*sum(w²)/(sum(w))². dBFS/bin uses tone normalization
(CI8 radius 128 = 0 dBFS); dBFS/Hz divides normalized power by ENBW. This is not dBm.
Integer quantization and numerical noise remain: a longer FFT does not guarantee greater
dynamic range. Bin zero is not overwritten; the fixed estimated offset is subtracted
before windowing. Any useful constant component in that estimate is removed with the offset.

FFT-shifted output is reduced to at most 1024 display values using maximum pooling for larger
FFTs; peak frequency and Δf retain native resolution. Pooling preserves peaks rather than
integrated noise power. The waterfall is a sequence of snapshots, rather than a continuous
STFT. Every row uses the same colour scale; history, rate and axes have separate controls.

Histograms describe samples after fixed offset subtraction, using uint32 counts and 64-bit moment
accumulators. The axis covers the input format's signed range and doubles if needed to retain
centered excursions without clipping into an end bin. NGene computes residual mean,
standard deviation, RMS, minimum/maximum, zeros and residual DC magnitude, and separately
reports the removed I/Q offsets and initial estimate size. Endpoint counts refer to input
stream values before subtraction; they do not establish physical ADC or RF clipping. DC arithmetic and checks are
documented in [calibration and DC verification](CALIBRATION_DC.md).

[Implementation, tuning, ownership, benchmarks and limitations](ITERATION_04.md).

See the [Receiver and Zoom FFT validation](validation/EVO_RECEIVER_ZOOMFFT_2026-12-08.md) for
frequency mapping, spectral normalization, passband, replay results and the disconnected SiGe test.
