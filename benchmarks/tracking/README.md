# Isolated tracking throughput probe

Configure the ordinary root project with `-DNGENE_TRACKING_BENCHMARK=ON`, then build
`ngene_tracking_throughput`. It links the production tracking kernels and the same
bounded dispatcher. No instrumented receiver or hardware is used.

```
ngene_tracking_throughput 16000000 3 16 200 4
```

Arguments: sample rate Hz, odd tap count, channels (1..32), signal windows in ms,
worker count. Input allocation/generation and pool creation are outside the timer.
Every job receives the same immutable I/Q block, with independent NCO/loop state.
Output reports signal duration, elapsed seconds, their ratio, and a correlator
checksum. Compare equal arguments when changing kernels or worker count; do not
infer acquisition sensitivity, USB performance or position accuracy from this probe.

Measurements and limits are recorded in `docs/service/TRACKING.md`. Restore
`-DNGENE_TRACKING_BENCHMARK=OFF` for the normal build. The executable is never
installed or added to the default production build without this explicit option.

The optional ninth argument selects GPS L1C for all channels, the tenth selects
CI16, and the eleventh sets the CI8 mixer width in bits. Use zero for the
existing defaults. A nonzero twelfth argument emits the final tracking values
at full decimal precision. The profiling script in
`development/profiling/compare-simd-evo.ps1` accepts separate baseline and
candidate builds. Use `-CorrectnessOnly` to compare outputs without recording
performance measurements. Build the same benchmark harness on both revisions.
