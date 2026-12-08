# NGene EVO workspaces and processing control

## Operating model

The top bar links to Home and the three workspaces. A horizontal row below the RX header provides the active workspace shortcuts and leaves the full width for data. GNSS Receiver provides direct links to configuration, acquisition results and maps, channels and tracking, navigation data, Galileo OSNMA, and PVT with skyplot. Signal Monitoring provides shortcuts to the RF plots and settings. Home shows the module cards and four common stream counters. A compact set of RX counters remains visible in the shared RX bar.

RX settings expand in the current workspace, with a full-page option for longer edits. Start streaming opens shared RX and holds it open until Stop streaming or end of input. The route and the state of the processing modules are independent. Spectrum, histogram and Morlet wavelets are selected by default. Apply & start streaming saves an edited profile in the same action. Stop streaming stops RX and its consumers. The workspaces also provide independent Start and Stop controls. The single INI form and draft are shared with GNSS configuration. Source, replay, session limits, buffers, recording and profile tools are available from the shared RX workspace. GNSS tabs cover signals, acquisition, tracking and navigation. The TX configuration area is reserved for Signal Generator and displays its availability.

Signal Monitoring reuses the spectrum/PSD, two waterfalls, two Morlet scalograms, I/Q histograms and amplitude statistics. Choose producers with **Analyses to run**. **Analysis settings** changes the numerical settings. **Display settings**, the plot switches and **Pause plots** control browser presentation. The spectrum and two waterfalls share one PSD calculation. The two scalograms share one wavelet result. Waterfall history and rendering are browser-side and advance while the RF views request snapshots. Histogram statistics and Morlet transforms are independent of PSD.

GNSS Receiver retains configuration, channel allocation, acquisition and tracking observations, correlators, navigation and Galileo OSNMA access, and PVT/map/sky view. The acquisition overview reuses the result table and completed-search maps, while each channel retains its satellite-specific view. The complete INI remains editable while the shared input is idle. Analysis settings use the established live analysis configuration endpoint. Full-profile save is required for persistence. The module requests and monitor lane mask are runtime state, and plot settings are browser presentation state. A newly started service waits for an explicit operational command.

Signal Generator has an informational workspace with an unavailable control. The executable exposes neither file synthesis nor a synthetic frontend. Synthetic samples in test fixtures and development profiling are outside the operator service. File output and internal routing are future capabilities.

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
| Activate GNSS | Start or join the shared stream. When joining live RX, the control manager creates the acquisition instances, tracking banks and scheduler. The input thread attaches the completed set between reads. |
| Deactivate GNSS | Detach the channel dispatcher between input reads. The control manager joins its dependent work and clears live GNSS snapshots. Preserve input and sample time for other consumers. A new activation creates fresh channels for acquisition and tracking. |
| Activate Monitoring | Apply the selected PSD, histogram and wavelet lanes independently of status/plot subscriptions. The legacy INI enable flags apply to legacy session startup. Start the source if needed. |
| Remove a Monitoring lane | Stop submitting bursts, invalidate partial and pending work, cancel and retire in-flight work before acknowledging. Plot/network subscriptions control presentation and array delivery. |
| Start or stop recording | Open the source on demand, attach/detach the existing recorder, and drain its queue on stop. GNSS and Monitoring are optional. |
| Release the last consumer | Stop the source and join the workers. The idle controller sleeps on a condition variable. |
| End of file or source failure | Report input end or error, close source and recording and cease processing. Previously enabled modules can be resumed explicitly. A saved source can be changed while idle. |

Module transitions preserve the GNSS algorithms, their scheduling waves and their normal sample intervals. GNSS creation and destruction occur at an input read boundary. In particular, activation time can temporarily occupy the source owner during a hot transition. Hardware queue margin and real-time deadlines still need physical validation.

The existing revision guard and command IDs identify completion. The modular routes are POST /api/v1/modules/receiver/on, /off, and /api/v1/modules/monitoring/{0..7,off}. The mask uses PSD=1, histogram/statistics=2 and wavelet=4. POST /api/v1/stream/start/0 holds the source open without activating a processing module. POST /api/v1/stream/start/{1..7} retains the combined start behavior for clients that use it. If the applied sample rate cannot initialize GNSS, selected monitoring continues with the receiver error shown. Status exposes requested and effective GNSS state, requested and effective analysis masks and the input-end flag. Legacy receiver/start and receiver/stop retain whole-session semantics and legacy plot interest leases. The browser uses explicit module operations.

[Customer journey and implementation plan](NGene-EVO-customer-journey.png)

## Zoom FFT and plot export

In Signal Monitoring, drag a band on the spectrum or enter a center offset in kHz and a decimation factor in Zoom FFT. The factor sets the FFT sample rate to the input rate divided by that factor. The shaded outer 10% at each edge is the filter transition. The spectrum and both waterfalls use the resulting frequency scale. Reset zoom in the plot toolbar restores the input bandwidth, including in fullscreen. In Power scale, use dBFS/Hz to compare noise across resolutions. Keeping the same FFT length at ?4 reduces the equivalent noise bandwidth by four and lowers broadband noise in dBFS/bin by about 6 dB. Spectrum FFT arithmetic applies in both modes. The PNG button captures the canvas at its current resolution, including in fullscreen.

The analysis worker processes a contiguous copied I/Q burst from the existing diagnostic tap. Its Blackman-windowed complex FIR combines translation and anti-alias filtering, evaluates only retained outputs, and leaves the shared ring untouched. FIR dispatch uses AVX2 on supported x86-64 builds, SSE2 or NEON where available, and a scalar fallback. Zoom reuses the configured FFT arithmetic and the same platform dispatch as the receiver kernels. The scaled integer path windows and converts the filtered samples directly into the Q14 FFT buffer. Float and precise integer use the shared search plan. All three retain Welch averaging and calibrated PSD. The format of the source samples (for example signed 8-bit CI8) is selected in RX settings, independently of FFT arithmetic. CI8 input is supported by all three choices. The burst cap is 262144 input pairs. Reduce decimation, FFT size or Welch segments to fit. [Zoom FFT tutorial](https://www.arc.id.au/ZoomFFT.html)

The Windows x86-64 MultiSDR verification used AVX2 and a deterministic 65,536 pairs/s CI8 fixture. At ?8 decimation the 512-point FFT produced 16 Hz bin spacing, located the ?3,584 Hz tone within 0.001 Hz, preserved its amplitude within 0.15 dB, and returned less than ?55 dBFS/bin at the expected alias of the out-of-band tone. Browser replay verified independent activation, mouse and numeric Zoom FFT controls, restoring full band, and PNG export in the normal and fullscreen layouts. Hardware validation and native Linux and macOS checks remain pending.

The follow-up broadband fixture compares two sides of an asymmetric noise spectrum at the same 96 Hz equivalent noise bandwidth. Across float, INT32 and Q14, band-mean densities agree within 0.75 dB. On a recorded SiGe CI8 capture at 8.1838 Msps, two intervals 250?650 kHz from the digital center differed by about 0.10 dB and 1.01 dB between full-band FFT 1024 and zoom ?4 FFT 256. At FFT 1024 in both modes, noise per bin fell by 6.01?6.94 dB in the same intervals. Over 16 published observations per setting, the median worker time was 0.74 ms full-band and 0.26 ms at ?4 with equal bin spacing. Zoom ?4 at FFT 1024 took 1.35 ms with four times finer bin spacing. These timings include the worker processing and describe this Windows replay only. Hot GNSS activation on the same SiGe replay kept Monitoring active on the same run with zero reported drops or gaps.

The fused FIR computes only retained outputs, which avoids the work of filtering the full-rate stream and then discarding outputs. A multistage decimator or overlap-save convolution could reduce costs at higher factors if benchmarked with the required passband and alias rejection. [Collins Zoom FFT](https://www.arc.id.au/ZoomFFT.html), [MathWorks Zoom FFT](https://www.mathworks.com/help/dsp/ug/zoom-fft.html), [Liquid DSP FIR decimator](https://liquidsdr.org/doc/firdecim/)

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

### Windows replay and regressions · 2026-12-08

The MSVC x64 Release builds passed with profiling disabled, both in replay-only mode and with HackRF, RTL-SDR, bladeRF and SiGe enabled. The native-adapter executable also passed the module replay regression. On this host the Ninja runtime-staging command hit nested cmd.exe quoting. The test executable was linked through the generated build rules with that post-step omitted, then the project's StageRuntime.cmake script was run directly for ngene.exe and staged its Windows DLLs. For the SDR build, the staging scan found two byte-identical copies of libusb. The existing DLL beside the executable was retained and the cached RTL-SDR DLL was staged beside it. Repository build scripts were left as supplied.

- CTest passed all 30 Windows tests, including the controller, common stream, engine scheduling, analysis, recording/replay, tracking and broadcast PVT contracts. The tests that spawn MSBuild and Windows PowerShell ran with temporary-directory access and a process-scoped script execution setting.
- The module browser regression verified startup inactivity, analysis selection, navigation while processing, independent recorder startup, source switching, finite EOF and source open failure. GPS acquisition and tracking resumed on the existing source stream after GNSS reactivation. PSD and histogram counters held after monitoring shutdown. Verified that bytes from captures made with and without processing enabled are present in the common input.
- The workspace, plot-enable, diagnostics-interest, RF views, acquisition/tracking, profile validation and end-to-end file transfer browser regressions passed. The file transfer test needed unsandboxed access to resolve Windows temporary paths. The layout check passed on edited C files. The repository-wide check still reports existing formatting violations in src/web/osnma_access.c and src/web/osnma_access.h.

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
