# NGene EVO workspaces and processing control

## Operating model

The three workspace cards and four live stream counters are shared across all views. Each card opens its workspace and shows the module state. The NGene brand returns to Home. The header links to Recording & replay and System health. GNSS Receiver provides direct links to configuration, channels and tracking, navigation data, Galileo OSNMA, and PVT with skyplot. Signal Monitoring provides shortcuts to the RF plots and settings.

RX settings expand in the current workspace, with a full-page option for longer edits. Start streaming opens shared RX and holds it open until Stop streaming or end of input. The route and the state of the processing modules are independent. Spectrum, histogram and Morlet wavelets are selected by default. Apply & start streaming saves an edited profile in the same action. **Apply & start GNSS** saves the same profile and starts shared RX with GNSS processing active. Stop streaming stops RX and its consumers. The workspaces also provide independent Start and Stop controls. The single INI form and draft are shared with GNSS configuration. Source, replay, session limits, buffers, recording and profile tools are available from the shared RX workspace. GNSS tabs cover signals, acquisition, tracking and navigation. The TX configuration area is reserved for Signal Generator and displays its availability.

Signal Monitoring reuses the spectrum/PSD, two waterfalls, two wavelet scalograms, I/Q histograms and amplitude statistics. Choose producers with **Analyses to run**. **Analysis settings** changes the numerical settings. **Display settings**, the plot switches and **Pause plots** control browser presentation. The spectrum and two waterfalls share one PSD calculation. The two scalograms share one wavelet result. Waterfall history and rendering are browser-side and advance while the RF views request snapshots. Histogram statistics and wavelet transforms are independent of PSD. The panel above the scalograms applies FFT length and arithmetic, time and frequency grid, cadence and wavelet shape settings to both views. Live plots start closed each time Signal Monitoring is opened. Use each
plot's switch to open it. Web diagnostics require both the lane selected
under **Analyses to run** and a current plot subscription. Closing the
last plot in a lane or leaving the workspace withdraws that subscription.
A hidden or disconnected browser stops renewing its leases. Other open
clients continue to receive the lanes they requested. The snapshot capture controls open on demand. Apply uses the same live analysis configuration and profile persistence as Zoom FFT and can switch families while Monitoring is running. Stopping Monitoring hides the RF plots and the last frozen snapshot, discards browser plot history, and retains the controls and display selections for the next activation while the workspace stays open.

GNSS Receiver retains configuration, channel allocation, acquisition and tracking observations, correlators, navigation and Galileo OSNMA access, and PVT/map/sky view. In Channels, select a slot to inspect its acquisition seed, search maps when the corresponding grid is available, and tracking diagnostics. Receiver settings remain editable in the next-run draft during GNSS processing and temporary telemetry interruptions. Use **Save INI** to download a copy of the complete draft and **Load INI** to reopen one. Both commands are in the EVO header on every workspace. Loading an INI opens the profile within EVO configuration. Use **Apply & save** during streaming. GNSS settings take effect the next time GNSS Receiver starts, including on an already open stream. RX input settings take effect the next time streaming starts. Analysis settings use the established live analysis configuration endpoint. Full-profile save is required for persistence. The module requests and monitor lane mask are runtime state, and plot settings are browser presentation state. A newly started service waits for an explicit operational command.

Signal Generator provides a scenario route editor with GeoJSON import and export. The native generator is pending. The executable exposes neither file synthesis nor a synthetic frontend. Synthetic samples in test fixtures and development profiling are outside the operator service. File output and internal routing are future capabilities.

### SiGe RX availability

A saved SiGe profile can be opened by a replay-only executable. The shared RX
bar reports missing SiGe support using the connected service capability and
blocks starting the source from the console. The profile remains editable.

Build with `cmake -DMULTISDR=ON -P build.cmake` and use the exact executable on
the script's `Launch:` line. The executable's `--version` must report
`native-SiGe=yes`. Then use `--list-devices` to check USB enumeration. SiGe can
appear as FX2 boot `1781:0b39` or native I/Q `16c0:072f`. Opening the boot
device loads the embedded firmware and waits for the runtime USB device. USB
access is needed for both identities.

### Live receiver log

System health can collect the existing WebSocket status frames in the browser.
**Start live log** records up to one sample per second plus lifecycle changes.
**Download JSON** saves the session, applied profile revisions, RX counters,
tracking and PVT state. Keep the tab visible until the test ends. The report
remains available after stop or an RX error while the page stays loaded.
[SiGe and HackRF procedure](validation/EVO_S3_LIVE_LINUX.md).

## Common sample path and lifecycle

One source worker owns the frontend lease, the existing frame assembly and the single central I/Q ring. The GNSS scheduler and workspace monitoring tap receive the same borrowed window in the existing dispatch order. GNSS consumes it synchronously. Monitoring copies only requested bursts into its existing bounded queues. The recorder also taps that shared stream. Legacy pre-capture uses the shared raw frontend block. The current operational frontend pipeline uses bypass conditioning. Legacy profiles retain their tap fields, and workspace monitoring always selects the common ring.

~~~mermaid
flowchart LR
    Frontend[Shared front-end or replay] --> Ring[Single I/Q ring]
    Ring --> GNSS[GNSS channel scheduler]
    Ring --> Monitor[Monitoring burst queues]
    Ring --> Record[Recorder queue]
    Frontend -. Legacy pre-capture tap .-> Record
~~~

The manager and receiver owner acknowledge operations separately from UI navigation:

| Operation | Requested and effective behavior |
| --- | --- |
| Activate GNSS | Start or join the shared stream. For hot activation the manager prepares acquisition, tracking and scheduling resources, then the input thread attaches them between reads. |
| Deactivate GNSS | Detach the dispatcher between input reads. The manager joins its workers and clears GNSS snapshots. Keep input open and preserve sample time, including when GNSS was the sole consumer. A new activation creates fresh channels for acquisition and tracking. |
| Activate Monitoring | Allow the selected PSD, histogram and wavelet lanes. The web service starts producing each lane when a live plot subscribes. The legacy INI enable flags apply to legacy session startup. Start the source if needed. |
| Remove a Monitoring lane | Stop submitting bursts, invalidate partial and pending work, cancel and retire in-flight work before acknowledging. Web plot subscriptions also gate burst submission and analysis. |
| Start or stop recording | Open the source on demand, attach/detach the existing recorder, and drain its queue on stop. GNSS and Monitoring are optional. |
| Release the last consumer of an input that is not held open | Stop the source and join the workers. The idle controller sleeps on a condition variable. |
| End of file or source failure | Report input end or error, close source and recording and cease processing. Previously enabled modules can be resumed explicitly. A saved source can be changed while idle. |

Module transitions preserve the GNSS algorithms, their scheduling waves and their normal sample intervals. During a hot transition, only attachment and detachment require an input read boundary. Channel allocation and worker joins run on the manager so that shared RX can keep draining. Hardware queue margin and real-time deadlines still need physical validation.

The existing revision guard and command IDs identify completion. The modular routes are POST /api/v1/modules/receiver/on, /off, and /api/v1/modules/monitoring/{0..7,off}. The mask uses PSD=1, histogram/statistics=2 and wavelet=4. POST /api/v1/stream/start/0 holds the source open without activating a processing module. POST /api/v1/stream/start/{1..7} retains the combined start behavior for clients that use it. If the applied sample rate cannot initialize GNSS, selected monitoring continues with the receiver error shown. Status exposes requested and effective GNSS state, requested and effective analysis masks and the input-end flag. Legacy receiver/start and receiver/stop retain whole-session semantics and legacy plot interest leases. The browser uses explicit module operations.

[Customer journey and implementation plan](NGene-EVO-customer-journey.png)

## Zoom FFT and plot export

In Signal Monitoring, drag a band on the spectrum or enter a center offset in kHz and a decimation factor in Zoom FFT. The factor sets the FFT sample rate to the input rate divided by that factor. The shaded outer 10% at each edge is the filter transition. The spectrum and both waterfalls use the resulting frequency scale. Full band and Reset zoom in the spectrum and waterfall toolbars restore the shared input bandwidth, including in fullscreen. Use dBFS/Hz to compare noise across resolutions. Spectrum FFT arithmetic applies in both modes. The PNG button captures the canvas at its current resolution, including in fullscreen.

The analysis worker processes a contiguous copied I/Q burst from the existing diagnostic tap. Its Blackman-windowed complex FIR combines translation and anti-alias filtering, evaluates only retained outputs, and leaves the shared ring untouched. FIR dispatch uses AVX2 on supported x86-64 builds, SSE2 or NEON where available, and a scalar fallback. Zoom reuses the configured FFT arithmetic and the same platform dispatch as the receiver kernels. The scaled integer path windows and converts the filtered samples directly into the Q14 FFT buffer. Float and precise integer use the shared search plan. All three retain Welch averaging and calibrated PSD. The format of the source samples (for example signed 8-bit CI8) is selected in RX settings, independently of FFT arithmetic. CI8 input is supported by all three choices. Zoom FFT supports 65,536 points through ×32 decimation. The console reduces the Welch segment count when it would exceed the native burst budget. [Zoom FFT tutorial](https://www.arc.id.au/ZoomFFT.html)

The Windows x86-64 MultiSDR verification used AVX2 and a deterministic 65,536 pairs/s CI8 fixture. At ?8 decimation the 512-point FFT produced 16 Hz bin spacing, located the ?3,584 Hz tone within 0.001 Hz, preserved its amplitude within 0.15 dB, and returned less than ?55 dBFS/bin at the expected alias of the out-of-band tone. Browser replay verified independent activation, mouse and numeric Zoom FFT controls, restoring full band, and PNG export in the normal and fullscreen layouts. Hardware validation and native Linux and macOS checks remain pending.

The Waterfall snapshot panel uses one native I/Q window for both the 2D and 3D views. With **Repeat time (s)** set to 0, **Start** captures one window. A positive value repeats captures at the configured interval with one computation at a time. **Stop**, hiding the panel or leaving Signal Monitoring ends the sequence. Stopping Monitoring disarms and frees the rolling I/Q history, rejects new snapshot work and waits for any accepted STFT to finish before acknowledging the stop.

The Windows x64 Release replay regression in `tests/web_modules.cjs` checks single and repeated capture, stopping the timer, rejection of snapshot requests while monitoring is off, and the fresh arm required after restart. With `NGENE_TEST_CPU=1`, it also samples two-second windows on the same paced 2.4 Msps replay with GNSS inactive. On 12 December 2026 the service used 11.7% of one core with all three producers and the snapshot history active, versus 10.8% before activation and 4.3% after shutdown. These short intervals show variation in total process load. Native Linux, macOS and physical RF measurements are pending.

## Contextual help and future Wiki

The source inventory lives alongside the fields. Every operational parameter has a stable key emitted as data-parameter and a short description on its control and label. Pointer hover opens the description after a short delay. Keyboard focus opens it immediately, and moving away, blurring or using Escape dismisses it. Tooltips use the English console terminology.

| Inventory | Stable Wiki section convention | Source |
| --- | --- | --- |
| Frontend, device gains, file replay, source lifecycle and buffer geometry | Source and shared input, keyed by INI section and field | [Profile fields and help](../../web/app.js) |
| GNSS signals and reservations, acquisition, tracking, navigation, DSP | GNSS Receiver, keyed by existing INI parameter | [GNSS module descriptors](../../web/module-parameters.json) |
| Analysis configuration, PSD, histogram and wavelet lane choices | Signal Monitoring, keyed by the INI parameter or monitoring.* identifier | [Analysis fields and help](../../web/app.js) |
| Display, replay picker, channel selector/range, OSNMA credentials | Operator views, keyed by interface.*, channels.* and osnma.* | [Interface help](../../web/app.js) |

Use these identifiers as keys for a future Wiki index. Add authored links when the corresponding sections exist. Disabled legacy reference fields remain reference material. Operational values, ranges and validation continue to come from the corresponding profile descriptors and the C parser.

## UX sources and decisions

- LabVIEW groups instrument controls and indicators close to their measurements. EVO retains dense plots, with visible units and live state next to the relevant controls. [NI front-panel design](https://www.ni.com/docs/en-US/bundle/labview/page/designing-user-interfaces.html), [Building LabVIEW interfaces](https://www.ni.com/en/support/documentation/supplemental/08/building-labview-user-interfaces.html/1000)
- Progressive disclosure keeps the Home focused on opening and operating a module. Runtime analysis and display settings can be opened individually. [NN/g](https://www.nngroup.com/articles/progressive-disclosure/), [Microsoft desktop UX checklist](https://learn.microsoft.com/en-us/windows/win32/uxguide/top-violations), [GNOME HIG](https://developer.gnome.org/hig/)
- Short verb labels identify the action. State badges have readable text, alongside functional colour, and settings remain reachable by keyboard. [Qt Creator UI text](https://doc.qt.io/qtcreator-extending/qtcreator-ui-text.html)
- A source and its consumers have explicit operations. EVO reuses the single shared source model with dedicated controls for receivers, analysis and capture. [GNU Radio Companion](https://wiki.gnuradio.org/index.php?title=Your_First_Flowgraph), [SDRangel workspaces and device sets](https://github.com/f4exb/sdrangel/wiki/Quick-start), [SDR++ source controls](https://github.com/AlexandreRouma/SDRPlusPlus/wiki/Manual/a9cd69917eea7bbf67c2339ccf2a716c303319b8)
- Signal Analyzer separates display selection from numerical settings. RF instrumentation similarly exposes tuning and power/measurement units at the measurement. EVO groups these controls without adding a second tuning configuration. [MATLAB Signal Analyzer](https://in.mathworks.com/help/signal/ug/explore-signals.html), [Keysight spectrum analyzer](https://helpfiles.keysight.com/csg/e5080b/Applications/Spectrum_Analyzer.htm)

## Validation procedure

Build the web-enabled executable. Set NGENE_EXECUTABLE to its path and run node tests/web_modules.cjs with Playwright available. On Windows, NGENE_TEST_CPU=1 adds process CPU time and working-set samples during the paced replay. The test uses a GPS C/A fixture at 2.4 Msps and 2,400-pair common windows, observes published acquisition, tracking, analysis and recorder counters and checks that enabling/disabling consumers preserves the run ID where required. PVT solution accuracy and deadline qualification require suitable navigation/RF data. Synthetic generation scenarios are inapplicable to this executable.

### Demand-driven diagnostics verification · 2026-12-24

Windows x64 Release replay verified that Monitoring starts with closed
plots, that either view in a shared group keeps its producer running, and
that closing the last view stops the producer sequence while input
samples continue to advance. The WebSocket regression verified that one
client's unsubscribe or disconnect leaves other clients' lanes active.
Stopping Monitoring also stops snapshot work and leaves the other
stream consumers available.

Linux x86-64 Release in a local Debian container passed all 37 CTest
checks with HackRF, RTL-SDR, bladeRF and SiGe enabled. Both Windows and
Linux reported Q14 AVX2 and INT32 AVX2 enabled with native SIMD selection.
Clang produced Mach-O objects for the x86-64 SSE2 and AVX2 kernels and
the ARM64 NEON kernel. The complete macOS build and runtime checks remain
pending.

### Windows replay and regressions · 2026-12-08

The MSVC x64 Release builds passed with profiling disabled, both in replay-only mode and with HackRF, RTL-SDR, bladeRF and SiGe enabled. The native-adapter executable also passed the module replay regression. On this host the Ninja runtime-staging command hit nested cmd.exe quoting. The test executable was linked through the generated build rules with that post-step omitted, then the project's StageRuntime.cmake script was run directly for ngene.exe and staged its Windows DLLs. For the SDR build, the staging scan found two byte-identical copies of libusb. The existing DLL beside the executable was retained and the cached RTL-SDR DLL was staged beside it. Repository build scripts were left as supplied.

- CTest passed all 30 Windows tests, including the controller, common stream, engine scheduling, analysis, recording/replay, tracking and broadcast PVT contracts. The tests that spawn MSBuild and Windows PowerShell ran with temporary-directory access and a process-scoped script execution setting.
- The module browser regression verified startup inactivity, analysis selection, navigation while processing, independent recorder startup, source switching, finite EOF and source open failure. GPS acquisition and tracking resumed on the existing source stream after GNSS reactivation. PSD and histogram counters held after monitoring shutdown. Verified that bytes from captures made with and without processing enabled are present in the common input.
- The workspace, plot-enable, diagnostics-interest, RF views, acquisition/tracking, profile validation and end-to-end file transfer browser regressions passed. The file transfer test needed unsandboxed access to resolve Windows temporary paths. The layout check passed on edited C files. The repository-wide check still reports existing formatting violations in src/service/web/osnma_access.c and src/service/web/osnma_access.h.

A single short process sample per mode produced the following results. CPU is expressed as a percentage of one logical core. Working set was sampled at the end of each interval. The test uses an 850 ms observation delay and the two status reads bracketing that delay. CPU measurement includes elapsed time between the two process snapshots, including retrieval overhead.

| Mode | CPU | Working set (MiB) | 1 ms blocks observed | Reported dropped pairs |
| --- | ---: | ---: | ---: | ---: |
| All inactive | 0.8% | 6.7 | 0 | 0 |
| PSD only | 9.7% | 107.8 | 907 | 0 |
| GNSS with PSD and histogram | 92.5% | 155.4 | 906 | 0 |
| Same stream after GNSS off | 3.6% | 109.0 | 808 | 0 |
| GNSS only after reactivation | 89.0% | 155.8 | 804 | 0 |
| Recording only | 6.1% | 109.0 | 909 | 0 |

Replay rewinds contribute discontinuity events. The recording-only run started with a fresh source. These process samples show the effect of retiring GNSS work on this replay. The smaller differences between GNSS-only and combined processing vary with search scheduling and host load. Counter checks provide the independent evidence for disabled PSD, histogram and wavelet work. GPU use, per-window execution time, end-to-end latency and deadline misses were not measured. There is no matched whole-executable baseline against the previous revision.

Native Linux and macOS verification, physical front-end disconnect/recovery and RF real-time qualification remain pending. A real navigation fix is outside the single-PRN fixture. Generator file output and synthetic routing require an operational generator implementation before those acceptance cases apply.

## Restoring the hot-transition and plot fixes on the GUI branch

The GUI branch and `main` had diverged from `316b4be`. The GUI branch was
missing the plot toolbar and live channel lifecycle changes from the local
`main` commit `31eafd3`. Reintegrating those changes preserves the receiver
configuration and per-channel diagnostics on the GUI branch.

Before the lifecycle fix, the shared input thread called channel allocation
and joined acquisition/tracking workers during a module switch. While the
input thread was occupied, the producer could fill the common ring and report
`Common stream reader stalled for 50 ms; ring full, continuity lost`. With the
fix, the manager prepares and retires channels, and the input thread only
attaches or detaches them at the window boundary. The 50 ms safety timeout
and the stream continuity contract are unchanged. The message alone identifies
a full ring and a delayed reader; it gives no timing attribution for a failure
outside a module transition.

Browser regression covers Reset zoom on the spectrum in fullscreen and on both
waterfalls with the same shared analysis configuration. It also checks PNG export,
GNSS activation and retirement on the same streaming run, and the editable
receiver profile after an absent SiGe error.

Windows Release MultiSDR replayed a recorded SiGe CI8 stream at 8.1838 Msps
with the 16K spectrum at x4, histogram and wavelet lanes enabled. Seven GNSS
switches kept the same run alive. After 135 seconds of continued joint
operation, the run had consumed 1,125,021,744 pairs, tracked up to 15 channels,
and reported zero known dropped pairs and zero gaps. The common ingress peak
was 37 of 128 slots. Logs and the run script are in `build/evo-stall-merge/`.
The USB receive path was not exercised with a connected SiGe in this run.

## Waterfall snapshot

In Signal Monitoring, enable **Waterfall snapshot** below the live waterfalls
and above Wavelet analysis. Choose a look-back window from 10 to 500 µs,
an FFT length and the overlap. The console limits FFT choices to powers of two
that fit the actual sample rate, selected duration and overlap. The service
also reduces oversized FFT requests to fit two complete frames. **Start** freezes the
latest complete interval and renders a 2D image and a 3D surface from the
same result. The two views sit side by side and stack on narrow displays. Each has independent
PNG and fullscreen controls. The time
labels are FFT window centers relative to the newest captured sample. The
frequency axis is signed baseband in kHz. The results remain frozen while
the live plots continue.

The enabled feature retains up to 500 µs of post-conditioning I/Q in a
separate capped circular history. It copies samples without DSP and never
borrows the receiver ring. The writer uses try-lock and a missed block
invalidates contiguity. The request makes one bounded copy so analysis can
continue after releasing the history and controller locks. A low-priority
worker computes the STFT with complete, periodic-Hann windows, no padding,
and complex signed frequencies. The step in samples is
`max(1, floor(N × (100 - overlap_percent)/100))`. The newest FFT ends at the newest
captured pair. The snapshot uses the complete native baseband and its own
settings. There is no snapshot DC subtraction, ZoomFFT decimation, Welch
averaging or temporal smoothing. Output is coherent-gain-normalized
dBFS/bin with 512 display groups maximum, retaining each group's peak.
The HTTP request uses integer `duration_us`. The response returns the effective
FFT size and encodes [-160, 0] dBFS/bin in bytes.

A gap, insufficient history, or fewer than two complete FFT frames is
reported explicitly. More than 1024 frames is rejected so the user can
shorten the interval, reduce overlap, or increase the FFT length. The
capture currently supports input rates up to 20 Msps. 3D rendering uses
WebGL. Only one snapshot computation can run at a time for the service.

### Validation with 10–500 µs windows

- Windows x64 Release MultiSDR passed 39 CTest contracts across the suite and a
  rerun of three build-support tests. Edge replay at 2.4 Msps exercised 65,536
  points at ×32, Welch adjustment, the 10 µs setting, and the 500 µs server
  limit. A 500 µs snapshot at 50% overlap used 512 points and 1,200 I/Q pairs.
- The independent Zoom FFT reference passed on Windows and Linux x86-64.
  The 65,536-point ×4 synthetic replay differed by at most 0.00084 dB over
  the compared signal bins. Linux GCC 14 Release passed all 33 CTest contracts
  in a Debian container. Native macOS and connected RF checks are pending.
- The Channel browser test checked both confirmation colors. Rendering the
  saved Assisted status from the 14 December 8.1838 Msps run showed six blue
  and eight white confirmations. No new RF run was used for this check.

### Earlier validation with millisecond windows

- A C fixture wraps the history ring and separates a continuous 10 ms
  chirp that crosses zero from an incomplete interval after a gap.
  It checks the dominant bin against the instantaneous frequency in
  each FFT frame.
- The Edge integration test checks the arm-only state, both images after
  capture, 10 ms of samples at 2.4 Msps and unchanged live FFT settings.
- A 1 ms synthetic chirp at 8.1838 Msps, swept from -1.5 to +1.5 MHz,
  was visible in both images from one 10 ms capture. At FFT 256 and 50%
  overlap, the time step was 15.64 µs.
- On the same synthetic replay, a 200 ms snapshot with FFT 8192 and 75%
  overlap returned 796 frames and 512 groups in 263 ms end to end,
  with zero reported input drops. This is a replay measurement.
- Windows tests repeated the independent ZoomFFT reference against
  synthetic and previously recorded SiGe I/Q. The browser now keeps the
  configured band while a new frame is pending and labels a peak in the
  shaded transition as potentially aliased. The DSP equations and
  [previous validation](validation/EVO_RECEIVER_ZOOMFFT_2026-12-08.md)
  still apply. The branch retains the hot Receiver lifecycle fix and
  the reset controls. Native Linux/macOS and connected-SiGe RF validation
  remain pending.

## Scalogram snapshot

Below Wavelet analysis, open **Scalogram snapshot** and select **Start**.
With **Repeat time (s)** set to 0, the console freezes the next published
wavelet observation. A positive value requests successive observations at that
interval. The producer frame rate and browser refresh bound the capture cadence.
Each pair uses one observation and the wavelet settings already
applied above the live plots. The transform settings determine the I/Q window.
Both views share the same data and colour limits, display side by side on wide
screens, and each offers PNG export and fullscreen. Snapshot requests work
while the live plots are paused or both live scalogram views are hidden.
Monitoring must have the Wavelet transform lane active.

**Stop**, closing the controls or leaving Signal Monitoring cancels the pending
capture and repeat timer. The last rendered pair remains available until
Monitoring stops or a new RX run starts. Resizing and fullscreen redraw that
same frame.

On 15 December 2026, the Windows x64 Release build passed
`tests/web_modules.cjs` with headless Edge and paced 2.4 Msps I/Q replay. The
test checks the waterfall layout and fullscreen redraw, matching wavelet frame
identities, capture with live plots paused and hidden, narrow-screen stacking,
PNG export, repeated capture, and cancellation. Native Linux, macOS and
physical RF validation are pending.

## Settings and terminal shutdown

Tracking and Acquisition show shared settings first. The constellation buttons
open one group of signal-specific settings at a time in the same profile draft.
Validation opens the relevant constellation when a hidden field needs attention.
Channel shows Acquisition while a slot is searching for a satellite. Confirmed
appears blue when the successful search used a Doppler or code-phase restriction
and white for an unrestricted confirmation.

Ctrl+C sends a shutdown notice to established browser sockets, including tabs
that have stopped polling. The console suspends telemetry, file and calibration
polling, cancels requests in flight, and keeps one status notice. Reloading after
the service is restarted starts a new session.
