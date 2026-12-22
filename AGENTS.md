# Contributor and agent guidance

## Ambito permanente del lavoro

**NON DEVO TOCCARE CLASSIC.** Per NGene, la directory di lavoro e sempre
`nav-ngene-evo`, anche se la sessione si apre in `NGene Classic`.
Prima del primo comando verificare la directory di lavoro e impostare
esplicitamente EVO per letture, modifiche, build e test.

Lavorare esclusivamente nel repository EVO. NGene Classic e fuori ambito anche
in lettura: non aprirlo, ispezionarlo, usarlo come riferimento o modificarlo
senza una richiesta esplicita dell'utente per l'operazione specifica.
Non sostituire il lavoro richiesto con proposte e non interrompere l'esecuzione
per chiedere se procedere.

Before changing NGene behavior, read [the current project status](docs/service/PROJECT_STATUS.md),
the relevant decisions in [the roadmap](docs/service/ROADMAP.md), and the technical
documents for the subsystem being changed. For GNSS acquisition, tracking, navigation,
observables, or PVT work, also read the relevant source-migration and signal-processing
contracts. Do not treat historical increment reports as current requirements without
checking the current status and code.

## Engineering principles

- Portable C11 is the implementation language for EVO, including the receiver,
  its background providers, and all new first-party SDR backends. C++ is reserved
  for cases where it is strictly necessary. External dependencies may use C++.
  Keep any necessary C++ integration private behind a C interface, and document
  the technical reason. The receiver build, installed service and runtime must
  not require or launch Python.

- Preserve the project's explicit requirements and the established GNSS algorithm.
  Keep algorithmic decisions (search stages, decision criteria, confirmation rules, and
  thresholds) distinct from numerical adaptations needed for a different sample format,
  rate, or hardware. Do not change those decisions or tune thresholds without explicit
  approval.
- Preserve signal precision and correctness. More detections or fixes do not, by
  themselves, establish better accuracy. Assess scheduling, load distribution, and
  resource use before proposing lossy approximations. Any approved approximation must
  have an explicit numerical contract and validation against a suitable reference.
- Prefer root-cause fixes, small coherent changes, explicit errors, and existing
  interfaces and helpers. Do not hide failures, silently fall back to a different
  format or algorithm, or add experimental instrumentation to production paths.
- Maintain the portable C11 architecture and project conventions in
  [CODING_STANDARD.md](docs/service/CODING_STANDARD.md) and
  [ARCHITECTURE.md](docs/service/ARCHITECTURE.md). Keep vendor-specific behavior in
  frontend adapters and preserve shared-stream, ownership, timing, and precision
  contracts.
- For new and edited C code, use descriptive ESA-style names for variables, fields,
  parameters, and loop indices. Run the C layout check documented in the coding
  standard. Write English Doxygen contracts and describe algorithms at the appropriate
  scope, including equations with units when useful. Document assumptions, invariants,
  and decision rules needed to understand the implementation.
- Verify each code or build-system change on Windows, Linux, and macOS.
  Use the native CI jobs in [the build workflow](.github/workflows/build.yml)
  for the exact revision under review. Record each platform's result and mark
  unavailable checks as pending.
- Validate the requested behavior, not just compilation. Run the smallest relevant
  tests, add regression coverage for behavior changes, and clearly distinguish
  deterministic tests, replay evidence, and tests performed on physical RF hardware.
  Never claim hardware validation from a mock, build, or replay alone.

## Keeping project memory current

- [PROJECT_STATUS.md](docs/service/PROJECT_STATUS.md) is the concise, current summary
  of delivered capabilities, limits, and next planned work. Update it when a milestone
  or project priority changes; do not turn it into a per-prompt activity diary.
- Update the relevant technical decision, increment, or validation record when behavior,
  rationale, evidence, or known limitations change. Keep test results reproducible and
  label historical evidence with the revision and environment it describes.
- Review the roadmap and status together whenever work completes a roadmap item or
  changes its order. Record unverified work as unverified, and do not imply a release
  commitment or hardware result that the project has not established.

## Esecuzione e verifica delle richieste

- All'inizio del lavoro, rileggi due volte il prompt prima di procedere.
- Se hai dubbi su cosa viene richiesto, chiedi chiarimenti all'inizio, prima di
  svolgere il lavoro che dipende dalla risposta.
- Esegui quanto richiesto e verifica il risultato prima di dichiararlo completato.
- Prima della risposta finale, rileggi la richiesta e le istruzioni applicabili.
  Controlla se hai effettivamente svolto ogni parte richiesta. Se manca qualcosa,
  completala oppure indica il blocco concreto e le verifiche ancora da fare.
