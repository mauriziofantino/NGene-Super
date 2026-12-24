# NGene — Software GNSS Receiver

<img src="web/ngene-logo.svg" alt="NGene logo" width="72" align="right">

NGene is a software GNSS receiver project for receiving, inspecting and processing satellite
navigation signals from software defined radios or recorded I/Q samples. This repository
develops the original NGene receiver into a portable C11 application with a shared sample
stream, modular signal processing and a browser based operator console.

The current application provides live I/Q reception, recording, file
replay and spectrum diagnostics. Acquisition, tracking,
navigation message decoding and position, velocity and time (PVT) computation are not yet integrated.

![NGene receiver console](docs/images/receiver-dashboard.png)

*Actual NGene console running a deterministic I/Q replay fixture. This illustration is not
an over-the-air GNSS capture or a position solution.*

## Capabilities

- Native HackRF, RTL-SDR, bladeRF RX0 and fixed-profile SiGe I/Q inputs, plus file replay.
- Common signed CI8/CI16 rings, SIMD conversion and a dedicated source worker. Automatic precision preserves native ADC information.
- SIMD block-mean DC removal before diagnostic spectra, histograms and gain analysis;
  no IIR filter or conditioning controls. Old DC profile keys are retired and ignored.
- Optional GPS L1 C/A acquisition: Classic-derived coarse search, Doppler/code refinement
  and independent 3-of-4 confirmation, through a replaceable kernel channel strategy.
- Common-stream recording with segmentation, format/ADC provenance and gap accounting.
- Spectrum/PSD, synchronized 2D and rectangular relief waterfalls, I/Q histograms and live receiver counters.
- Runtime diagnostic controls: switching off all three RF views stops their shared
  FFT/PSD production. Histograms can remain active independently.
- Internal integer FFT and mathematical functions with compiler selected SSE2 or NEON
  implementations, a scalar reference and an optional pool for parallel channel processing.

The application uses one active input source per service instance. To inspect a file while
another instance receives live data, run a second service on a different port and profile
directory. The [operator manual](https://github.com/mauriziofantino/nav-ngene-evo/wiki) explains the workflow and limits.

## Supported inputs

| Input | Native sample format | Requirements |
| --- | --- | --- |
| HackRF | CI8: signed 8-bit I and Q | Native libhackrf and a working USB driver |
| RTL-SDR | CU8: unsigned 8-bit I and Q | Native librtlsdr and a compatible tuner/USB driver |
| bladeRF RX0 | SC16 Q11, or CI8 when supported | Native libbladeRF and compatible device/FPGA configuration |
| SiGe native I/Q | Marker-tagged one-bit I/Q, decoded to signed CI8 | Embedded FX2 firmware loads from 1781:0b39 to 16c0:072f over libusb; fixed Fs 8.1838 Msps and IF +38.5 kHz |
| Recorded I/Q | CI8, CU8, SC16 Q11 or CI16 Q15 | Closed raw file and its stream parameters, preferably a metadata sidecar |

## Build and launch

[build.cmake](build.cmake) is the single build entry point on Windows, Linux and macOS.
Run it from the repository root on the target machine with a native C11 toolchain.
The script detects the host architecture, builds Release, runs CTest and prints
the exact command to launch the Web UI.

| Host | Native architecture detected by the script | Prerequisites |
| --- | --- | --- |
| Windows | x86-64, ARM64 or 32-bit x86 | Git, Visual Studio 2026 with the C/C++ workload, Windows SDK and the MSVC tools for the target, CMake 4.2 or later on PATH |
| Linux | x86-64, 32-bit x86, ARM64 or 32-bit ARMv7/ARMv8 | Native GCC or Clang with a C11 toolchain, CMake 3.26 or later |
| macOS | Apple Silicon (ARM64) or Intel (x86-64) | Xcode Command Line Tools, CMake 3.26 or later |

On Windows, Visual Studio Developer PowerShell makes the bundled CMake available.
On Apple Silicon, the script selects ARM64 even if CMake runs under Rosetta.
The 32-bit x86 and ARM entries require a compatible native system and toolchain.
The script selects the host architecture automatically. A 32-bit shell on a
64-bit Windows host still selects the native 64-bit target.

Use the same commands on each architecture:

```sh
cmake -P build.cmake
cmake -DMULTISDR=ON -P build.cmake
cmake -DACTION=clean -P build.cmake
cmake -DACTION=rebuild -DJOBS=4 -P build.cmake
```

The default build supports file replay. Use **MULTISDR** for HackRF, RTL-SDR,
bladeRF and SiGe. Keep the same setting when using **clean** or **rebuild**.
On Windows the first MultiSDR build may download pinned dependencies. USB
drivers are a separate setup step. On Linux and macOS, install the development
libraries for libusb, libhackrf, librtlsdr and libbladeRF before building MultiSDR.
The SiGe FX2 firmware is embedded and uploaded when EVO opens the device.

Outputs are written to `build/native-<os>-<arch>/` or
`build/native-<os>-<arch>-multisdr/`. The final `Launch:` line prints the
executable path and `--web` argument. If the startup report shows
all four native adapters as `no`, check the build mode and use the executable
from the `-multisdr` directory. MultiSDR checks for all four adapters and
fails if a requested adapter cannot be built. The same executable path is also stored
in `ngene-Release.path` inside the build directory.

The build report identifies the DSP kernels available for the detected target.
On x86-64, supported CPUs can enable additional Q14 and INT32 AVX2 kernels
alongside SSE2. ARM64 builds include the NEON INT32 kernel. Pass
`-DAUTO_SIMD=OFF` before `-P` to build without the automatically selected
optional kernels. The FFT arithmetic selected in the receiver profile is
independent of this build option. Build and CTest results cover the selected
host and toolchain. RF hardware validation is separate.

### Incremental build, cleanup and uninstall

After the first MultiSDR build, use CMake's existing build tree to rebuild
only the executable. For example, on Windows x64, from Developer PowerShell:

```powershell
cmake --build .\build\native-windows-x86_64-multisdr --config Release --target ngene --parallel 4
```

On Linux and macOS, pass the matching `build/native-<os>-<arch>-multisdr`
directory to the same command. The first Windows configure uses the pinned
vcpkg manifest for libusb, PThreads4W, librtlsdr, libcurl, libarchive and
their dependencies. Installed packages for that build are under
`vcpkg_installed/` in its build tree. CMake unpacks any bundled HackRF,
bladeRF and RTL-SDR sources it needs under `_deps/` in the same tree. The
toolchain path and configured package directory are in `CMakeCache.txt`.
The manifest install log records whether vcpkg found packages already
installed, restored them from its binary cache, or built them.

- Clean generated targets and retain the configure cache and packages with
  `cmake -DMULTISDR=ON -DACTION=clean -P build.cmake`.
- To discard the entire build and its local SDK copies, stop the executable
  and confirm the exact build directory under EVO's `build/`. Delete that
  directory only. A later configure may fetch packages again. The vcpkg
  toolchain's shared downloads and binary cache may be used by other builds.
- A build does not install a system-wide application. For an explicit
  installation, use a dedicated prefix, for example
  `cmake --install build/native-windows-x86_64-multisdr --config Release --prefix "$PWD/build/install-evo"`.
  To uninstall, stop the installed executable and remove that dedicated
  `build/install-evo` directory. For an existing shared prefix, use the
  build tree's `install_manifest.txt` to identify the installed files.
  Keep receiver profiles, recordings and USB drivers in their own locations.

## Operate the receiver

Open **http://127.0.0.1:8080** in a browser.

1. Select **Configure RX front-end** in the RX header and choose an SDR or
   **Recorded I/Q**. Set the sample rate, hardware tuning and signal frequency.
   Use **Calibrate gains** there on supported front-ends, or import replay parameters from a valid sidecar.
2. Review **GNSS Receiver** and the **Recording** settings as needed, then select
   **Apply & save full profile** while the shared input is idle.
3. **Start streaming** opens the input and keeps the current page. On **Home**, open **Signal Monitoring** or **GNSS Receiver** and start the desired module.
   In **Signal Monitoring**, choose the calculations under **Analyses to run**.
   Drag a band on the spectrum or set the center and decimation under **Zoom FFT**. Use **PNG** to export a plot, including from fullscreen. **Signal Generator** is unavailable
   in this build.
4. Use **Start recording** in the shared input bar to save samples, including
   when both processing modules are inactive. Use **Stop streaming** before changing the source. **Exit service** closes the application.

Recording and replay paths refer to the computer running NGene. **Transfer** downloads a
closed file to the browser's computer; retain its metadata and index for later analysis.
The service listens on loopback. A remote browser can use an SSH tunnel to the receiver.

For command line operation:

```sh
ngene --config config/hackrf.ini
ngene --replay "captures/example_000000.cs8"
ngene --config config/replay.ini --replay "captures/file-without-sidecar.cs8"
```

For a file without metadata, set its actual format, sample rate and RF references in the
profile first. Raw I/Q bytes do not encode those parameters.

## GNSS processing and RF views

GPS L1 C/A acquisition is available in the Acquisition workspace and CLI. Enable
`acquisition.enabled` in the profile, or start with `config/gps-hackrf.ini`,
`config/gps-rtlsdr.ini` or `config/gps-sige.ini`. Generic capture profiles default to disabled.
The worker searches PRNs 1..32, refines Doppler/code and confirms on fresh data. Results
include the capture epoch/sample origin; they do not represent tracking locks or a fix.
See [GPS acquisition](docs/service/GPS_ACQUISITION.md) for the strategy contract,
numerical adaptations, RF conventions and validation limits.

RF observation has three independent, resizable views in order: spectrum, 2D waterfall,
and a rectangular blue/cyan relief waterfall inspired by the FNIRSI DPO350P display.
The relief shades signal power on exactly the same frequency/time grid as 2D; it has no
perspective camera or displaced observations. Both waterfalls use one FFT history, rate,
frequency crop, power range and newest-at-top direction. Pause and either Clear button
operate on that shared history. Reenabling a paused view redraws the cached history.
Each Enable switch stops that view's bitmap preparation and rendering. History advances
while either waterfall is enabled, up to 2048 rows and 1024 telemetry bins, with no extra
temporal or frequency pooling. The views share one PSD producer: turning all three off
disables FFT production. Histograms, recording and input streaming remain independent.

Run tests/web_rf_views.cjs with Playwright and NGENE_EXECUTABLE pointing to the built receiver
for all eight view combinations, per-canvas inactivity, shared history registration,
all-off PSD production, profile compatibility, and desktop/mobile regression coverage.

Gain calibration collects three native I/Q windows per setting and stops RX before statistical
analysis. All three windows must pass. HackRF VGA sweeps stop at the first overloaded setting
in each LNA/RF-amplifier branch. A background worker reports progress and supports cancellation;
the console and service exit remain available. An unsuccessful calibration leaves the current
GUI gains intact. Accepted suggestions update the draft for review, without saving the profile.
The score compares ADC loading and distribution, not GNSS C/N0 or sensitivity. Histograms and
distribution statistics use centered samples; native clipping checks retain the original levels.
See [calibration and DC verification](docs/service/CALIBRATION_DC.md) for the criteria and limits.

The [frontend decision record](docs/service/FRONTEND_STREAM_DECISIONS.md) documents the
common formats, worker ownership, SiGe USB setup, removed DC filter, recording semantics
and alternatives considered.

## Documentation

- [Operator manual / wiki](https://github.com/mauriziofantino/nav-ngene-evo/wiki): setup, GUI, diagnostics, recording and replay.
- [Configuration reference](https://github.com/mauriziofantino/nav-ngene-evo/wiki/Configuration-Reference): keys, units, defaults and limits.
- [Troubleshooting](https://github.com/mauriziofantino/nav-ngene-evo/wiki/Troubleshooting).
- [Engineering and service documentation](docs/service/README.md): architecture, numerical
  contracts, provenance and historical verification records; see the [current project
  status and implementation principles](docs/service/PROJECT_STATUS.md) for contributor handoff.
- [Wiki maintenance](docs/WIKI-PUBLISHING.md): update the operator manual in its separate
  GitHub Wiki repository.

All maintained documentation is in English. Optional API documentation can be generated
with `-DNGENE_WITH_DOCUMENTATION=ON` and the `ngene_docs` build target when Doxygen is installed.

### ADALM-Pluto USB receive

Enable `NGENE_WITH_PLUTO=ON` in the CMake configuration and provide
libiio **0.x** with its USB backend. CMake locates `iio.h` and the
library using its normal search paths or the explicit cache entries
`NGENE_IIO_INCLUDE_DIR` and `NGENE_IIO_LIBRARY`. On Windows, install
the signed ADALM-Pluto USB driver and set `NGENE_RUNTIME_DIRS` to the
directory containing the libiio DLL and its dependencies. Use the
EVO toolchain runtime for the Visual C++ DLLs. On Linux and macOS,
use a libiio 0.x development package built with USB support and
ensure the current user can access the USB interface.

Use `ngene --list-devices` to enumerate the radio and
`ngene --web --config config/gps-pluto.ini` to load the GNSS profile.
Set `frontend.serial` when several Plutos are connected. Pluto RX uses
one signed 12-bit I/Q pair per ADC tick, preserves all ADC bits, and
publishes the LO, bandwidth and sample rate read back from hardware.
The USB stream provides no hardware sample timestamp. RX uses slow
attack AGC and sets the RF bandwidth from the requested sample rate.

Windows hardware check on PlutoSDR Rev.C, firmware v0.32 and libiio 0.26.
EVO processed 394,320,000 pairs with centered L1 and 257,216,000 pairs
with a +300 kHz digital IF. The hardware returned 4,091,999 pairs/s and
4,092,000 Hz RF bandwidth in both runs. EVO reported zero gaps, overflows
and transport errors. Neither run acquired a tracking lock or produced a
PVT fix. Native Linux and macOS verification is pending.
