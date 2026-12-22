# GPS L1C on recorded RF

The standalone probe consumes zero-IF, non-inverted, interleaved signed CI8.
It uses a C/A seed at the exact file sample and searches the ten 1 ms
epochs of the L1C code. It sums eight independent 10 ms pilot powers per
window. The reported contrast divides the winning power by the mean of
the other nine epoch maxima. It is a measurement, not an acquisition
threshold or a false-alarm estimate.

The optional CSV contains 40 s of pilot and data prompts. A pilot Costas
loop handles unknown overlay polarity. The JavaScript inspection script
checks alternation, recurrence and CRC on the hard-decision systematic
bits. The C `decode-prompts` tool searches frame phase and polarity,
then runs BCH, deinterleaving, soft LDPC, parity and CRC. Valid frames
pass through the L1C navigation snapshot adapter, which uses the real
exclusive frame sample as its time anchor.

From the repository root, build the probe independently of the receiver:

```sh
cc -std=c11 -O3 -Iinclude development/profiling/L1C/replay.c \
   src/common/dsp/gps_l1c.c src/receiver/core/channel.c src/common/error.c -lm -o build/l1c-replay
```

For MSVC, compile `replay.c` with `/std:c11 /O2 /MD /Iinclude` and link the
Release `ngene_dsp.lib` and `ngene_base.lib` from the receiver build.

```sh
CAP=captures/hackrf-b1c-20261127-120004
build/l1c-replay "$CAP/capture-1/hackrf-gnss-l1_000000.cs8" \
  16367600 14 0 -2279 449.8728042617828 build/l1c-g14-prompts.csv
build/l1c-replay "$CAP/capture-2/hackrf-gnss-l1_000000.cs8" \
  16367600 14 1227570000 -2359 630.7582977264344 build/l1c-g14-second-prompts.csv
node development/profiling/L1C/inspect-prompts.cjs build/l1c-g14-second-prompts.csv
cc -std=c11 -O3 -Iinclude -Isrc development/profiling/L1C/decode-prompts.c \
   src/receiver/navigation/gps_cnav2.c src/receiver/core/channel.c src/common/error.c -lm \
   -o build/l1c-decode-prompts
build/l1c-decode-prompts build/l1c-g14-second-prompts.csv 14
```

For the decoder probe on Windows, compile `decode-prompts.c` and link
`ngene_navigation.lib` and `ngene_base.lib`. Exit status 1 means the
real window yielded no navigation frame eligible for PVT.

## Recorded RF evidence

Windows x64, recordings dated 2026-11-27, 16,367,600 complex samples/s,
15 MHz configured RF bandwidth. Seeds came from C/A acquisition in
`build/b8-frontend-matrix-20261127-123047`. The USCG advisory on the day
before capture lists G13 and G14 as Block III and G15 as Block II.
[USCG advisory](https://content.govdelivery.com/accounts/USDHSCG/bulletins/434309d)

| Capture and file origin | PRN | Contrast in three consecutive windows |
| --- | --- | --- |
| HackRF 1, sample 0 | G14 | 57.85, 39.36, 36.51 |
| HackRF 1, sample 185929120 | G13 | 6.07, 7.07, 9.07 |
| HackRF 1, sample 0 | G15 | 1.60, 1.85, 1.36 |
| HackRF 2, sample 1227570000 | G14 | 20.90, 26.86, 28.24 |

The winning L1C epoch was stable for G13 and G14 on consecutive windows.
G15 changed epoch each time. G14 data alternated in 1797 of 1799
adjacent decisions in the first 18 s on both recordings. In the second
recording all 1800 compared pilot prompt signs repeated after 18 s.
Neither G14 run produced a non-degenerate systematic CRC candidate.
The BCH/LDPC decoder was also run on G13 at file sample 185929120 and on
G14 at file samples 0 and 2455140000 of HackRF 1, and 1227570000 of HackRF
2. It decoded zero valid SF2 and SF3 payloads. The constant-sign G14
window at 150 s had 2200 apparent BCH matches and no accepted payload.
The streaming decoder additionally requires two consecutive TOI headers
with consistent polarity and progression. On all four windows it
accepted zero synchronized frames and produced zero eligible
observations. Its frame boundary comes from the first sample of the
following frame. The routine currently runs in the replay probe.
No recorded window exercised a successful CNAV-2 payload or produced
an L1C PVT contribution.
GPS.gov describes L1C as developmental and without navigation data.
The recordings validate pilot acquisition and symbol extraction. They
provide no verified CNAV-2 clock, ephemerides, ISC or ionospheric data
for an L1C PVT or a comparison with SBAS. The positive decoder test needs
a real recording carrying valid CNAV-2.
[GPS civil signals](https://www.gps.gov/new-civil-signals) ·
[IS-GPS-800J](https://www.gps.gov/sites/default/files/2025-07/IS-GPS-800J.pdf)

A separate 60 s receiver replay of HackRF 1 from file time 150 s used the
existing C/A, Galileo, BeiDou and EGNOS paths with broadcast ionosphere
enabled. It produced 25 observed PVT epochs and 54 valid EGNOS PRN 121
frames, with zero gaps or dropped samples. The last observed fix used
4 GPS C/A, 2 Galileo and 6 BeiDou observations. Two Galileo ionospheric
delays were applied. No GPS SBAS differential or grid correction was
reported in this interval. Output is in
`build/l1c-ca-control-20261129/cold-1/timeline.json`. This is a receiver
control run and contains no L1C observations.

## Live receiver verification

On Windows x64 on 2026-11-30 the operational receiver was run with a
HackRF at 16,367,600 complex samples/s, 15 MHz configured bandwidth and
GPS PRNs 13–15. The 48 s Hybrid run processed 787,104,384 samples with
zero reported gaps. PRNs 13 and 14 tracked the L1C pilot, with C/N0
of 40.7 and 46.8 dB-Hz at the final snapshot. PRN 15 used the C/A
fallback. The two L1C channels delivered 1,738 and 1,469 live data
symbols to the decoder. Neither produced a valid CNAV-2 payload or
an eligible L1C measurement. The snapshot and profile are in
`build/gps-live-check-rpMfA5`.

A later Pure L1C run on the same Hardware tracked PRNs 13 and 14 and
reported only L1C for GPS searches and assignments. Over 58 s it
processed 955,236,480 samples with zero reported gaps. Projecting the
complex data prompt onto the pilot carrier supplied 4,687 and 4,301
symbols to CNAV-2, with zero accepted subframes. The PVT used four
Galileo measurements. The snapshot is in `build/gps-live-check-PyqP24`.
GNSS-SDR independently reports receiving CNAV-2 frames without usable
navigation data from GPS III in its October 2026 trial.
[GNSS-SDR telemetry decoder](https://gnss-sdr.org/docs/sp-blocks/telemetry-decoder/#gps-cnav-2-navigation-message)
