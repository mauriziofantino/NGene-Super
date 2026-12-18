# Engineering and service documentation

This folder holds technical reference material and the historical development record.
For current operating instructions, use the [operator manual](https://github.com/mauriziofantino/nav-ngene-evo/wiki/Home).
Historical reports describe the software and test environment at the time they were written;
they do not establish the current feature set or platform acceptance status.

## Technical reference

- [Digital GNSS generator feasibility, architecture and component inventory](GENERATORE_GNSS.md).
- [Digital demo validation, acceptance criteria and milestones](GENERATORE_GNSS_VALIDAZIONE.md).
- [Receiver startup assistance and A-GNSS phase closure](STARTUP_ASSISTANCE.md).

- [Current project status and implementation principles](PROJECT_STATUS.md).
- [Architecture and module boundaries](ARCHITECTURE.md).
- [Coding conventions](CODING_STANDARD.md).
- [FFT arithmetic, precision and implementation review](FFT_REVIEW.md).
- [Diagnostic worker contracts](ANALYSIS.md).
- [Gain calibration, SIMD DC removal and verification](CALIBRATION_DC.md).
- [Frontend stream decisions, SiGe USB and alternatives](FRONTEND_STREAM_DECISIONS.md).
- [SDR RX/TX feasibility and implementation plan for Sol](PIANO_SDR_RX_TX_SOL.md) and [Windows transport checks](validation/EVO_SDR_RX_2026-12-17.md).
- [Native I/Q formats and performance](NATIVE_IQ_PERFORMANCE.md).
- [Configuration engineering notes](CONFIGURATION.md).
- [Web GUI and control API notes](WEBGUI.md).
- [Recording format](RECORDING.md) and [replay contracts](REPLAY.md).
- [Windows build engineering notes](WINDOWS.md) and [VS Code workflow](VSCODE.md).
- [Source provenance and dependencies](PROVENANCE.md).
- [Original NGene migration map](LEGACY_MIGRATION.md).
- [Roadmap and open work](ROADMAP.md).
- [Arithmetic qualification plan](PIANO_ARITMETICHE.md) and [SIMD sample pipeline](PIANO_SIMD_CAMPIONI.md).

## Historical records

- [Working manual and original receiver inventory](WORKING_MANUAL.md).
- Iteration reports: [0.4](ITERATION_04.md), [0.5](ITERATION_05.md),
  [0.6](ITERATION_06.md), [0.6.1](ITERATION_06_COMPLETION.md),
  [0.6.3](ITERATION_063.md) and [multi-SDR 0.6.4](MULTISDR_064.md).
- [Windows 0.6.2 acceptance report](WINDOWS_BUILD_062.md).
- [Historical validation summary](VALIDATION.md) and [0.6.4 evidence summary](VALIDATION_064.md).
- [0.6 recap](RECAP_06.txt).
- [API rename map](API_RENAMES.csv) and [complete identifier rename map](IDENTIFIER_RENAMES.csv).
- [Raw validation evidence](validation/).

Authored documentation has been translated into English. Raw compiler, operating system,
test and machine-readable evidence remains verbatim to preserve its evidentiary value;
localized messages inside those artifacts are not rewritten.
