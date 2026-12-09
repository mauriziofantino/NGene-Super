# EVO navigation recovery and least-squares validation

The GPS L1 C/A decoder keeps the existing 20-ms coherent symbol and transition
checks. After 600 symbols without a parity-valid subframe, it discards the
symbol phase and tries to synchronize again, even if the carrier PLL continues
to report lock. The HOW still expires after 300 symbols. Broadcast ephemerides
and demodulation counters survive this recovery. The carrier/code loops and
the acquisition decisions are independent of this decoder restart.

The double-precision broadcast PVT uses the existing pivoted QR and independent
clock offsets. After convergence, the code residual sum of squares is compared
with `(40 m)^2 (n - p)`, where `n` is the number of observations and `p` the
number of estimated states. This conservative empirical limit screens gross
inconsistency. For each removable row, subtracting its squared residual divided
by `1 - leverage` predicts the subset sum of squares. A unique candidate is
removed and the complete nonlinear fit is re-evaluated. Ambiguous failures and
failed refits produce no fix. A fit with exactly as many observations as states
has no residual degrees of freedom. This test provides no integrity guarantee.
[ESA Navipedia RAIM fundamentals](https://gssc.esa.int/navipedia/index.php/RAIM_Fundamentals).

Windows x64 tests cover bit-phase recovery with PLL still asserted, retained
ephemerides, and exclusion of a 500 m code fault on synthetic GPS and mixed
GPS/Galileo, including week rollover. Clean broadcast PVT fixtures cover all
seven constellation combinations. The modified C files pass the formatter.
The repository-wide formatter reports existing violations in FFT and web
sources. CMake runtime DLL staging was run directly after the generated Windows
post-build command failed in cmd quoting. Native Linux/macOS checks are pending.

Local replay logs and effective profiles are under `build/nav-pvt-evo-replay/`.
The 16.3676 Msps CI8 capture in `captures/b1c-hackrf-20261126-163658-reference/`
yielded zero PVT fixes with either executable, with at most one observation
eligible for position. At least one valid HOW was seen in both runs. The shorter
8.1838 Msps carrier-step replay also yielded zero fixes. These runs cannot
establish position accuracy or reproduce the reported cluster shift. The
reference executable was the existing local EVO build and acquisition timing
may vary between runs. Live HackRF and 8.814 Msps remain unverified.

After a live report of continued decoding loss, the GPS LNAV decoder
separates rejection of a corrupted word from loss of the latest accepted
HOW. It retains that anchor through one missed subframe while PLL and
symbol timing remain continuous. It checks the next parity-valid HOW
against the expected boundary, time and subframe ID, and expires the
anchor after two misses. Galileo's TOW age resets on a TOW-bearing page.
The tests exercise the skipped GPS subframe and subsequent recovery in
both polarities. Live HackRF remains unverified.
[IS-GPS-200N](https://www.navcen.uscg.gov/sites/default/files/pdf/gps/IS-GPS-200N.pdf).
