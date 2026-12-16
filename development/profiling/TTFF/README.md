# TTFF, acquisition handover and atmosphere bench

Run from the EVO repository root with Node 22 or later. These tools are
development-only. Use an unused subdirectory of `build`. The command examples
use PowerShell, Ninja and Release binaries built with the Windows SDK.
Keep the entire working directory private. Profiles, seed navigation cache
and timelines can contain antenna coordinates.

## Assisted live profile

[The 16 December HackRF profile](hackrf-l1-assisted.ini) captures L1 at
8.1838 MS/s with 7 MHz bandwidth, LNA/VGA 32/38 dB, RF amplifier and
antenna power off. Its 36 slots share a 512-block ingress queue. Validate
gains for the connected hardware before reusing them. The 10 km position
bound assumes that the antenna is within that distance of the last qualified
fix. The profile includes no reference coordinates or provider credentials.
Use it with the appropriate site cache or supply a bounded manual position.
[Measurements and limitations](../../../docs/service/validation/ASSISTED_2026-12-16.md)
cover the first provisional position and subsequent RF checks.

## Physical receiver

Build `ngene` with native HackRF, web and tests enabled, then explicitly
build `ngene_gain_probe`. Stop any other process using the SDR. The bench
uses 16.3676 Msps, bandwidth 15 MHz and antenna power off.

For the December 14 regression profile set `$env:NGENE_TTFF_AUDIT='1'`
before invoking live.cjs with an existing gain.json. This selects 8.1838 Msps,
7 MHz, EGNOS and a 750 Hz bound in Assisted. Use a seed from the same
site. With an explicit `NGENE_TTFF_PROVIDERS` JSON path the run copies
the provider profile and starts without cached orbits. Without that variable
the test reuses the seed cache and, in Assisted, its import and recent SNTP
reference if present. Omit the server argument for offline operation.
The timeline contains predictions, actual restrictions and active seeds.
Keep the first qualified epoch separate from the first provisional fix.

```powershell
$root = 'build/ttff-new'
New-Item -ItemType Directory -Path $root
$lab = 'development/profiling/TTFF'
$bin = 'build/b1c-hackrf-release'
& "$bin/ngene_gain_probe.exe" --sweep | Set-Content -Encoding ascii "$root/adc.csv"
node "$lab/live.cjs" "$bin/ngene.exe" $root calibrate 18
node "$lab/live.cjs" "$bin/ngene.exe" $root cold-seed 125
node "$lab/live.cjs" "$bin/ngene.exe" $root cold-1,cold-2 70
node "$lab/live.cjs" "$bin/ngene.exe" $root warm-1,assisted-1 38 "$root/cold-seed" time.windows.com
node "$lab/live.cjs" "$bin/ngene.exe" $root assisted-2,warm-2 38 "$root/cold-seed" time.windows.com
node "$lab/analyze.cjs" $root
```

Each name selects a new process and directory. Cold reads no cache. The
other starts get independent copies of the same seed. The seed must have
at least three redundant conventional epochs at the same antenna. A 10 km
prior radius is assumed for this stationary test only. With no server, Assisted uses local broadcasts only. Warm has an empty provider list in this comparison.
Assisted adds only SNTP. Check the provider result before counting a run
as synchronized. No test writes to a saved user profile. `failed.json`
marks an interrupted trial after process startup. Exclude these from
aggregate fix statistics and report failures separately.

## Historical replay

The file bench inserts timing and observation logging into a disposable
source copy. The `base` argument defaults to revision `70c7352` and accepts a
third argument specifying a different Git revision. `work` is the current
algorithm with synchronous 4 ms dispatch, `single` with synchronous 1 ms
dispatch, `async` uses production scheduling. `atmosphere` is the 4 ms
synchronous build with additional native snapshot export. Use matching
compiler, platform, source and configuration to read its temporary binary
files. Never import untrusted snapshot files.

```powershell
Copy-Item -LiteralPath "$lab/lniks.json" -Destination "$root/lniks.json"
foreach ($kind in 'base','work','single','async','atmosphere') {
    node "$lab/replay-lab.cjs" "$root/$kind-tree" $kind
    cmake -S "$root/$kind-tree" -B "$root/$kind-bin" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNGENE_BOOTSTRAP_VCPKG=OFF -DNGENE_PROFILE_ACQUISITION_JOBS=OFF -DNGENE_BUILD_TESTS=OFF -DNGENE_WITH_HACKRF=OFF -DNGENE_WITH_RTLSDR=OFF -DNGENE_WITH_SIGE=OFF -DNGENE_WITH_PLUTO=OFF -DNGENE_WITH_BLADERF=OFF -DNGENE_WITH_WEB=ON
    cmake --build "$root/$kind-bin" --target ngene
}
cmake --build "$root/atmosphere-bin" --target atmosphere
$hackrf = 'captures/hackrf-b1c-20261127-120004/capture-2/hackrf-gnss-l1_000000.cs8'
$sige = 'captures/sige-gnss-20261127-122048/capture-1/sige-gnss-l1_000000.cs8'
foreach ($kind in 'base','work','single','async') {
    node development/profiling/B8/replay.cjs "$root/$kind-bin/ngene.exe" "$lab/replay.ini" $hackrf "$root/$kind-hackrf" 72 "$root/lniks.json" --start-seconds=75 --single
    node development/profiling/B8/replay.cjs "$root/$kind-bin/ngene.exe" "$lab/replay.ini" $sige "$root/$kind-sige" 120 "$root/lniks.json" --start-seconds=0 --single
}
$env:NGENE_LAB_EPOCHS = Join-Path (Get-Location) "$root/atmos-hackrf.bin"
node development/profiling/B8/replay.cjs "$root/atmosphere-bin/ngene.exe" "$lab/replay.ini" $hackrf "$root/atmos-hackrf" 95 "$root/lniks.json" --start-seconds=75 --single
$env:NGENE_LAB_EPOCHS = Join-Path (Get-Location) "$root/atmos-sige.bin"
node development/profiling/B8/replay.cjs "$root/atmosphere-bin/ngene.exe" "$lab/replay.ini" $sige "$root/atmos-sige" 120 "$root/lniks.json" --start-seconds=0 --single
foreach ($source in 'hackrf','sige') {
    & "$root/atmosphere-bin/atmosphere.exe" "$root/atmos-$source.bin" 2> "$root/atmos-$source/timing.log" | Set-Content -Encoding ascii "$root/atmos-$source/delays.csv"
}
node "$lab/analyze.cjs" $root
```

The timing stream contains elapsed microseconds per successful solve.
`delays.csv` contains mode, sample, latitude and longitude in radians,
height, GDOP, code degrees of freedom, residual RMS, qualification flag
and one field per used satellite with PRN, ionosphere, troposphere, code
residual in metres and elevation in radians. All four atmospheric variants
are compared on their common epochs. Replay consumes no live assistance.
Review `inputs.json`, `report.json`, `per-prn.csv` and `fixed-position.csv`.
`live.csv` contains aggregate data only. Null metrics denote missing evidence.

For the handover regression build `ngene_tracking_replay` in separate
baseline and current benchmark directories with `NGENE_TRACKING_BENCHMARK=ON`.
Pass both executable paths, the RTL-SDR capture and output JSON to
`handover.cjs`. The capture is
`captures/rtlsdr-gnss-20261127-121240/capture-1/rtlsdr-gnss-l1_000000.cs8`.
Keep these development builds separate from the operational receiver.
