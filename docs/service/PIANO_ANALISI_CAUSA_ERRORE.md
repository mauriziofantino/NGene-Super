# Piano di analisi RCA incrementale — salti Doppler/common-mode e perdita di lock PLL

Date: 2026-12-19. Target: agente esecutore (Astra 6.3) con contesto nuovo.
Repository: **solo EVO** (`nav-ngene-evo`). NGene Classic è fuori ambito anche in lettura.
Riferimento analisi di partenza: [`ANALISI_CATENA_RICEZIONE.md`](ANALISI_CATENA_RICEZIONE.md).

## 0. Scopo e Deliverable finale

**Scopo**: determinare la causa radice (root cause) dei *salti di frequenza Doppler/portante
comuni a tutti i canali* che fanno uscire i canali dalla condizione di tracking e provocano
la ripartenza in FLL. L'analisi è **incrementale** e **guidata dalle ipotesi**: ogni fase
produce evidenza che riduce lo spazio delle cause prima di passare alla successiva.

**Deliverable finale**:
1. Un **report RCA** (markdown in `docs/service/validation/`) con la causa radice
   identificata o l'insieme ristretto di candidati, etichettato per revisione e ambiente.
2. Per ogni ipotesi: verdetto (confermata/esclusa/aperta) con l'evidenza discriminatoria.
3. **Solo se** la causa è una debolezza software **e** l'utente approva: una modifica
   minimale, con test deterministici + evidenza replay, verificata su Windows/Linux/macOS.
4. Aggiornamento dei documenti di progetto pertinenti (vedi Fase 6).

**Fuori ambito** (senza approvazione esplicita dell'utente):
- modificazione di soglie, anelli (DLL/FLL/PLL), decisioni di acquisizione/continuità;
- ottimizzazioni prestazionali (topic separato: finding F1–F12);
- qualunque intervento che introduca approssimazioni lossy senza contratto numerico.

## 1. Lettura obbligatoria prima di iniziare

L'agente **deve** rileggere, in questo ordine, prima di ogni azione:

1. `AGENTS.md` (regole permanenti: EVO only, C11 portabile, misurare prima, no modifiche
   non approvate, verifica multipiattaforma, grading dell'evidenza).
2. `docs/service/PROJECT_STATUS.md` (stato corrente, limiti, lavoro pianificato).
3. `docs/service/ROADMAP.md` (decisioni accettate e ordine degli incrementi).
4. `docs/service/ANALISI_CATENA_RICEZIONE.md` (analisi di partenza: W1–W5, cause A/B, F1–F12).
5. `docs/service/FRONTEND_STREAM_DECISIONS.md` (contratto native→common, formati, policy).
6. `docs/service/TRACKING.md` (loop, holdover, carrier-step, validazioni).
7. `docs/service/validation/EVO_PLL_HACKRF_2026-12-17.md` e
   `docs/service/validation/EVO_HACKRF_TRACKING_2026-12-09.md` (evidenza RF esistente).

**Non trattare i report incrementali storici come requisiti attuali** senza verificare stato
e codice (regola di `AGENTS.md`).

## 2. Contesto autocontenuto (riassunto operativo)

### Sintomo
Capita che compaiano **salti di frequenza Doppler anomali, fuori dalla banda dei PLL**,
comuni a **tutti** i canali, che li fa uscire dal tracking; il ricevitore riparte in FLL
(pull-in di frequenza) prima di rientrare in PLL.

### Cosa si sa già (dall'analisi di partenza)
- I salti sono **presenti nei campioni a monte del tracker** (misurati con correlatori
  indipendenti sul CI8 pre-condizionamento). Il software di tracking non li "crea".
- Due meccanismi common-mode documentati:
  - **Causa A — step di portante comune**: ~116–117 Hz (~0,074 ppm a L1) su G15/G14/G10
    insieme; causa fisica (riferimento di frequenza/dispositivo) **aperta**.
  - **Causa B — ripetizioni/perdite USB non marciate**: campioni byte-identici ripetuti a
    lag di 16.384 coppie (= buffer bulk 32.768 B) con **indice consecutivo, zero gap, zero
    overflow** → tempo reale slippato senza flag GAP.
- La risposta **PLL→FLL→PLL** è **by design** (`RecoverGpsCarrierStep` GPS C/A; holdover
  ±40 Hz; riacquisizione). Non è il bug.
- Debolezze note (W1–W5): Galileo/BeiDou senza carrier-step recovery; falso aggancio da DC;
  ambiguità discriminatori (FLL modulo π, Costas vicino a ±π/2); detector ripetizioni a
  copertura ristretta; recovery che richiede stato *qualified* precedente.

### File chiave (mappa minima)
- Tracking/loop: `src/receiver/tracking/tracking.c`, `bank.c`.
- Engine/dispatch: `src/receiver/core/receiver.c`, `channel_dispatch.c`.
- Frontend: `src/common/frontend/hackrf_usb.c`, `sige.c`, `sige_decode.c`, `rtlsdr.c`,
  `bladerf.c`, `pluto.c`, `ingress.c`, `common.c`.
- DSP: `src/common/dsp/search.c`, `tracking_replica.c`, `convert.c`.
- Test: `tests/test_tracking.c`, `test_frontend_stream.c`, `test_sdr.c`,
  `test_engine_scheduler.c`, `test_hackrf_usb.c`, `test_sige.c`, `test_replay.c`.

## 3. Regole vincolanti (da `AGENTS.md`, non negoziabili)

- **R1. EVO only.** Non aprire, ispezionare o modificare NGene Classic.
- **R2. C11 portabile** per ogni modifica; C++ solo se strettamente necessario, privato
  dietro interfaccia C. Nessun Python nel build/runtime.
- **R3. Misurare prima.** Nessuna ottimizzazione o modifica "a occhio"; ogni approssimazione
  approvata deve avere contratto numerico e validazione contro un riferimento.
- **R4. No modifiche non approvate** a soglie, anelli, decisioni di acquisizione/continuità.
  Se l'analisi suggerisce tali modifiche: **proponile, non applicarle**.
- **R5. Grading dell'evidenza.** Distinguere in modo esplicito:
  - *test deterministici* (ctest, fixture sintetiche);
  - *evidenza replay* (registrazioni RF ri-giocate, scheduling variabile);
  - *test su hardware RF fisico*.
  **Non** claimare validazione hardware da mock, build o replay.
- **R6. Verifica multipiattaforma.** Ogni modifica codice/build verificata su Windows,
  Linux, macOS; registrare esito per piattaforma e marcare come *pending* quelle non
  disponibili. `AGENTS.md` rinvia ai job CI nativi in `.github/workflows/build.yml`, ma
  tale file **non è presente** nel checkout attuale: in tal caso eseguire i comandi di
  build/test nativi di ogni piattaforma (sezione 9) e annotare l'assenza del workflow.
- **R7. Tracciabilità.** Etichettare ogni risultato con **revisione** (`git rev-parse HEAD`)
  e **ambiente** (OS, compilatore, hardware). Marcare il lavoro non verificato come non
  verificato.
- **R8. Doxygen inglese** per ogni codice C nuovo/modificato; eseguire il layout check
  (`CODING_STANDARD.md`).
- **R9. Nomi descrittivi in stile ESA** per variabili/campi/parametri/indici del C nuovo.

## 4. Metodo: fasi incrementali con gate

Ogni fase ha: **obiettivo**, **azioni concrete**, **evidenza discriminatoria**,
**deliverable**, **criterio di accettazione**, **gate** (continua / stop-and-report /
escalation). Non procedere alla fase successiva se il gate non è superato.

> Convenzione comandi (dai documenti del repo): build `cmake --build build/<dir>`,
> test `ctest --test-dir build/<dir> -C Release --output-on-failure`, test mirato
> `ctest --test-dir build/<dir> -C Release -R '<regex>' --output-on-failure`. Replay via
> frontend `file` con sidecar `.meta.ini` (`REPLAY.md`).

---

### Fase 0 — Baseline riproducibile

**Obiettivo**: avere una build e un caso sintomo **riproducibile** prima di qualsiasi misura.

**Azioni**:
1. Registrare revisione e ambiente: `git rev-parse HEAD`, OS, compilatore, modello SDR.
2. Build della dir di lavoro (es. `build/rca-baseline`) e run completo `ctest` su
   Windows; ripetere su Linux/macOS se disponibili (altrimenti marcare *pending*).
3. Eseguire i test di tracking/continuità di riferimento:
   `ctest -R 'tracking|frontend_stream|engine_scheduler|hackrf_usb|sige|replay'`.
4. Ottenere una **registrazione** che contenga il sintomo:
   - ri-giocare una cattura esistente (es. `build/phase-entracque-20261217/` se presente,
     o una nuova con HackRF/RTL/bladeRF/SiGe); oppure
   - se il sintomo non è riproducibile on-demand, **fermarsi** e riportare: senza un caso
     riproducibile l'RCA non procede oltre le ipotesi non verificabili.
5. Registrare la geometria del run: sample rate, center/signal frequency, IF, formato
   (CI8/CI16), numero canali, worker, policy overflow, `stream_format`.

**Evidenza discriminatoria**: il sintomo (uscita dai PLL + ripartenza FLL) compare nel run
di baseline ed è osservabile nei log/telemetria.

**Deliverable**: `validation/RCA_PHASE0_BASELINE.md` con revisione, ambiente, comando di
build/test, descrizione della registrazione usata (path, durata, device, parametri RF).

**Gate**: baseline verde (test deterministici passano) **e** sintomo riproducibile → Fase 1.
Altrimenti stop-and-report.

---

### Fase 1 — Cattura e classificazione dell'evento

**Obiettivo**: per **ogni** episodio di perdita di lock, sapere *quale* evento l'ha
provocato, *quando* (in coppie di campioni/tempo segnale) e con *quali contatori*.

**Azioni**:
1. Abilitare/raccogliere la telemetria per episodio (il run espone `status.jsonl`,
   `effective.json`, `live.ini` — vedi materiale in `validation/EVO_PLL_HACKRF_2026-12-17.md`):
   - contatori stage: `native_ingress` e `common_ingress` (occupancy, peak, drop, refused
     pushes) — distinti;
   - eventi USB: shortfall M0, overrun, errori di transport, timing dei transfer;
   - `gapEvents` dell'engine (`receiver.c:79-81`);
   - stato per canale: transizioni PLL→FLL→holdover→riacquisizione, `carrierError`,
     `dllError`, Doppler filtrato vs NCO.
2. Costruire una **cronologia** degli episodi: tempo segnale, canali coinvolti (tutti o
   un sottoinsieme), contatori al momento dell'evento.
3. **Classificare** ogni episodio in una classe:
   - (i) salto **senza** gap/drop/shortfall → Candidato A (step di clock) o B (ripetizione
     non rilevata) o H5 (falso aggancio);
   - (ii) episodio **con** shortfall/overrun/USB anomalo → Candidato C (perdita USB) o H7
     (jitter host);
   - (iii) episodio **con** flag GAP/discontinuità → discontinuità dichiarata (attesa, non
     bug): verificare solo che la risposta (invalidazione canali) sia corretta.

**Evidenza discriminatoria**: la classe (i)/(ii)/(iii) separa "evento nei campioni senza
segnalesche di trasporto" da "evento di trasporto" da "discontinuità dichiarata".

**Deliverable**: `validation/RCA_PHASE1_EVENT_LOG.md` (tabella episodi + classificazione) +
log/telemetria grezzi referenziati.

**Gate**: almeno un episodio classificato in classe (i) o (ii) → Fase 2. Se solo classe (iii)
→ l'RCA si chiude sulla discontinuità dichiarata (risposta by-design), stop-and-report.

---

### Fase 2 — Isolamento a monte/avallo (segnale vs software)

**Obiettivo**: stabilire se il salto è **nei campioni consegnati al tracking** o è introdotto
da uno stadio software (ring, engine, dispatch, mixer).

**Azioni**:
1. **Correlatore indipendente** sul CI8 **pre-condizionamento** (come il 17/12): misurare la
   frequenza del prompt (spettro del prompt complesso elevato al quadrato, media rimossa, NCO
   fisso) attorno all'episodio. Strumenti di riferimento: `probe.cjs`/`delay.cjs` in
   `build/phase-entracque-20261217/` (rigenerare se assenti).
2. **Fingerprint dei campioni** dal callback USB in avanti (callback → ring nativo → ring
   comune → dispatch tracking): confrontare hash/segmenti per verificare che i byte non
   vengano alterati, duplicati o riordinati dal software.
3. **Confronto live vs replay a seed fissi**: ri-giocare la stessa registrazione con gli
   **stessi seed** di acquisizione assegnati agli stessi campioni (come il confronto
   controllato del 9/12 in `TRACKING.md:412-446`), senza nuove acquisizioni. Se live e replay
   divergono sull'evento → sospetto software; se coincidono → l'evento è nei dati.
4. Verificare i **bordi di batching/dispatch**: `bank.c` `Accumulate`/`Frame`
   (batching 1 ms) e `receiver.c` assemblaggio finestre — escludere duplicazioni/perdite ai
   confini (i test `test_frontend_stream.c`/`test_engine_scheduler.c` coprono 37 vs 2048
   coppie bit-per-bit: rieseguirli).

**Evidenza discriminatoria**:
- salto **già presente** pre-tracking e **identico** live/replay → causa nei dati (A/B/H5/H7);
- salto **assente** pre-tracking ma presente a valle → bug software (H4): localizzare lo
  stadio con il fingerprint.

**Deliverable**: `validation/RCA_PHASE2_ISOLAMENTO.md` con misure del correlatore
indipendente, esito fingerprint, confronto live/replay.

**Gate**: evento isolato "nei dati" → Fase 3 (ipotesi fisica/transport). Evento isolato
"introdotto dal software" → Fase 3 (ipotesi H4) **e** escalation: localizzare il bug con un
test deterministico riproducibile prima di qualsiasi modifica.

---

### Fase 3 — Test delle ipotesi (esperimenti controllati)

**Obiettivo**: confermare/escludere ogni candidata con un esperimento **discriminante**.
Eseguire in ordine di plausibilità crescente; ad ogni esito aggiornato la tabella ipotesi.

| ID | Ipotesi | Esperimento discriminante | Esito atteso se vera |
|----|---------|---------------------------|----------------------|
| **H1** | Step del riferimento di frequenza/clock del device (~ppm) | Confronto con riferimento esterno **10 MHz/PPS**; misura ppm dello step; correlazione con transients USB/alimentazione | Step comune ~constante in ppm, indipendente dal satellite; presente anche con riferimento esterno |
| **H2** | Ripetizione pacchetti a lag/allineamento diverso da quello detectato | Estendere la ricerca di ripetizioni a **tutti** i lag (scan byte-identici); iniezione sintetica di duplicati via DLL di lab (fuori build); fingerprint callback→tracking | Sequenze duplicate con indice consecutivo; il detector attuale le manca |
| **H3** | Perdita USB non riportata (avanzo di tempo) | Correlazione con M0/overrun; prove a profondità coda diverse (4 vs 16); iniezione pause nel callback | Shortfall/perdite coerenti con l'evento, oppure perdita senza report |
| **H4** | Bug software in tracking/dispatch/ring | Replay a seed fissi + test deterministici che riproducano il salto; ispezione staging con fingerprint | live≠replay o test deterministico rosso |
| **H5** | Falso aggancio da continua/interferenza (non un salto reale) | Controfattuale con **rimozione DC** (già fatta il 17/12: impedisce il falso recupero a −500 Hz); spettro del prompt con media rimossa | Il "salto" scompare/si riduce togliendo la DC; aggancio su frequenza errata |
| **H6** | Variazione di sample rate/geometria del timing | Verifica geometria stream e stabilità del sample rate; assemblaggio finestre engine | Sample rate/timing cambia e scala tutti i Doppler |
| **H7** | Jitter host/scheduling (CPU, disco, USB) | Correlazione con carico concorrente CPU/disco; pause nel callback (il 17/12: 80 ms a coda 4 → 12 shortfall) | Gli episodi correlano con carico/stall host |

**Azioni per ciascuna ipotesi**:
1. Descrivere l'esperimento **prima** di eseguirlo (ipotesi, previsione, come falsificarla).
2. Eseguire su hardware fisico quando l'ipotesi lo richiede (H1, H3, H7); su replay/fixture
   quando è possibile (H2, H4, H5, H6).
3. Registrare esito + interpretazione. **Non** sovrapporre conclusionsi: un esito di replay
   non prova l'hardware e viceversa (R5).
4. Per H2: se si confermano ripetizioni a lag diverso, **proporre** (non applicare)
   l'estensione del detector — è una decisione di continuità (R4).

**Evidenza discriminatoria**: ogni ipotesi ha un esito **falsificabile**; le ipotesi si
escludono a coppie (es. H1 vs H2: uno step di clock è comune e ~constante in ppm, una
ripetizione è un duplicato di byte con tempo slippato).

**Deliverable**: `validation/RCA_PHASE3_IPOTESI.md` con tabella ipotesi→verdetto→evidenza.

**Gate**: almeno un'ipotesi confermata con evidenza fisica/deterministica → Fase 4. Se tutte
escluse → riaprire con ipotesi nuove (es. interferenza RF, multi-path, antenna) o declare
l'RCA inconclusa con lo spazio delle cause ridotto (stop-and-report).

---

### Fase 4 — Determinazione della causa radice

**Obiettivo**: sintetizzare l'evidenza in una (o poche) causa(e) radice.

**Azioni**:
1. Concatenare le cronologie (Fase 1), l'isolamento (Fase 2) e i verdict (Fase 3).
2. Identificare la causa radice **più plausibile coerente con tutta l'evidenza**; se più
   cause confluiscono (es. H1 *e* H7), documentarlo.
3. Distinguere con chiarezza:
   - causa **fisica/device** (H1, H3, H7, interferenza) → fuori dal controllo software:
     raccomandazioni (riferimento esterno, coda USB, alimentazione) ma **nessuna** modifica
     di soglie/anelli;
   - causa **software** (H4) o **debolezza note W1–W5** → Fase 5 solo con approvazione.
4. Verificare che la causa radice spieghi **la contemporaneità su tutti i canali** (common
   mode) e la **ripartenza in FLL**.

**Deliverable**: `validation/RCA_PHASE4_ROOT_CAUSE.md` (statement della causa radice +
catena evidenza + cosa resta aperto).

**Gate**: causa radice determinata. Se software/debolezza → chiede approvazione utente per
Fase 5 (R4). Se fisica/device → Fase 6 (documentazione + raccomandazioni).

---

### Fase 5 — Modifica condizionale (solo se causa software E approvazione utente)

**Obiettivo**: correzione **minima** e contrattuale della debolezza software confermata.

**Vincoli (R2–R4, R8, R9)**:
- C11 portabile; nessuna dipendenza Python; interfaccia C privata per eventuale C++.
- **Misurare prima** (R3): baseline delle metriche prima/dopo (es. episodi per minuto,
  lock minimo, transizioni PLL→FLL→PLL, epoche PVT senza soluzione).
- **Non** cambiare soglie/anelli/decisioni di continuità senza approvazione esplicita
  (R4): se la correzione le tocca, fermarsi e riportare.
- Ogni approssimazione con **contratto numerico** esplicito + validazione contro riferimento.
- Doxygen inglese (R8) + layout check; nomi stile ESA (R9).

**Azioni** (esempio per una debolezza W):
1. Implementare la modifica minimale in un file/contratto chiaro (es. per W1: estensione del
   carrier-step recovery a Galileo **solo** se approvata; per W2: rimozione DC con contratto).
2. Aggiungere **test deterministici** di regressione (fixture sintetiche: salto noto, rientro,
   transizioni PLL→FLL→PLL) in `tests/test_tracking.c` o correlato.
3. Verifica su **replay** della registrazione sintomo (evidenza replay, R5).
4. Build + ctest completo; poi **verifica multipiattaforma** Windows/Linux/macOS con i job CI
   nativi (R6); registrare esito per piattaforma, marcare *pending* le non disponibili.
5. **Hardware RF fisico** solo se la modifica richiede prova su device reale: mai claimare
   validazione hardware da mock/replay (R5).

**Deliverable**: patch + test + report `validation/RCA_PHASE5_FIX.md` (prima/dopo,
piattaforme, tipo di evidenza).

**Gate**: test deterministici verdi + replay coerente + verifica multipiattaforma (o pending
documentato). Altrimenti revert e stop-and-report.

---

### Fase 6 — Documentazione e handoff

**Obiettivo**: lasciare la memoria di progetto coerente e tracciabile.

**Azioni**:
1. Registrare il report RCA in `docs/service/validation/` con revisione + ambiente (R7).
2. Aggiolare i documenti di progetto **pertinenti** (solo se cambia comportamento/rationale/
   evidence/limiti):
   - `PROJECT_STATUS.md`: solo se cambia lo stato/limiti/lavoro pianificato (non di diary);
   - il documento tecnico del subsystem toccato (es. `TRACKING.md`,
     `FRONTEND_STREAM_DECISIONS.md`);
   - `ROADMAP.md` se si completa/riordina un item.
3. Marcare il lavoro non verificato come non verificato; etichettare l'evidenza storica con
   revisione e ambiente.
4. Aggiornare `ANALISI_CATENA_RICEZIONE.md` se l'RCA modifica i finding W1–W5/cause A/B.

**Deliverable**: documenti aggiornati + report RCA in `validation/`.

---

## 5. Standard dell'evidenza e formato di registrazione

Ogni risultato deve riportare:
- **Revisione** (`git rev-parse --short HEAD`) e **branch**.
- **Ambiente**: OS, compilatore/versione, modello SDR e firmware, antenna/riferimento.
- **Tipo di evidenza** (R5): `deterministico` | `replay` | `hardware`.
- **Comando** eseguibile per riprovare.
- **Esito** numerico/osservativo e **interpretazione**.

Template di report di fase (markdown):

```markdown
# RCA Fase N — <titolo>
Revisione: <hash>  Branch: <branch>  Ambiente: <OS/compilatore/SDR>
Data: <AAAA-MM-DD>

## Obiettivo
## Azioni eseguite (comandi)
## Evidenza (tabella/tipi: deterministico|replay|hardware)
## Interpretazione
## Verdetto / impatto sulle ipotesi
## Gate superato? (sì/no + cosa manca)
## Aperti
```

## 6. Gate decisionali e condizioni di stop

- **Stop-and-report** se: sintomo non riproducibile (Fase 0); tutte le ipotesi escluse
  (Fase 3); causa radice fisica/device senza lever software (Fase 4); Gates non superati.
- **Escalation (richiesta approvazione utente)** prima di: modificare soglie/anelli/
   decisioni di continuità (R4); applicare fixing software (Fase 5); estendere il detector
   di ripetizioni (decisione di continuità).
- **Non interrompere l'esecuzione** per chiedere "se procedere" sulle attività di analisi
   (lettura/misure) già nel perimetro; chiedere **solo** prima delle modifiche non approvate
   (R4) o se manca un prerequisito (es. registrazione riproducibile, hardware, riferimenti).

## 7. Rischi e guardrail

- **G1. Non fabbricare evidenza**: un replay non prova l'hardware; un mock non prova il
  device; una build non prova il comportamento (R5).
- **G2. Non introdurre falsi agganci**: ogni modifica deve essere validata anche contro il
  rischio di false lock (W2/H5), non solo contro la perdita di lock.
- **G3. Non rompere il contratto di continuità**: gap/discontinuità devono restare marcati e
  gestiti come da `FRONTEND_STREAM_DECISIONS.md`; non "ponticare" campioni mancanti.
- **G4. Non sovrastimare la causalità**: correlazione non è causalità; per ogni causa
  radice richiesta una catena evidenza completa (Fase 1→2→3→4).
- **G5. Rispetto dei tempi/contesto**: l'RCA può richiedere hardware e riferimenti esterni
  (10 MHz/PPS) non sempre disponibili; marcare come *pending/bloccato* ciò che non è
  eseguibile, senza simulatori di risultati.

## 8. Checklist deliverable

- [ ] Fase 0: baseline verde + sintomo riproducibile (`RCA_PHASE0_BASELINE.md`).
- [ ] Fase 1: cronologia + classificazione episodi (`RCA_PHASE1_EVENT_LOG.md`).
- [ ] Fase 2: isolamento segnale/software + live-vs-replay (`RCA_PHASE2_ISOLAMENTO.md`).
- [ ] Fase 3: tabella ipotesi H1–H7 con verdetto ed evidenza (`RCA_PHASE3_IPOTESI.md`).
- [ ] Fase 4: statement causa radice + catena evidenza (`RCA_PHASE4_ROOT_CAUSE.md`).
- [ ] Fase 5 (condizionale): fixing approvato + test + multipiattaforma (`RCA_PHASE5_FIX.md`).
- [ ] Fase 6: documenti di progetto aggiornati + report in `validation/`.
- [ ] Ogni risultato etichettato per revisione/ambiente/tipo di evidenza (R7).

## 9. Appendice — strumenti e riferimenti

### Comandi di build/test (convenzione repo)
```bash
cmake --build build/<dir>
ctest --test-dir build/<dir> -C Release --output-on-failure
ctest --test-dir build/<dir> -C Release -R 'tracking|frontend_stream|engine_scheduler|hackrf_usb|sige|replay' --output-on-failure
```

### Replay (frontend `file`, vedi `REPLAY.md`)
Sidecar `<PREFIX>.meta.ini` con `[frontend]` (type=file, sample_rate_hz, center/signal
frequency) e `[replay]` (format, path, start_sample, sample_limit, realtime, loop).
`realtime=true` usa clock monotono; `loop=true` segnala gap con missing sconosciuto.

### Tool di misura esistenti (in `build/phase-entracque-20261217/`, rigenerare se assenti)
`scan.cjs`, `delay.cjs` (ritardo via correlazione circolare), `probe.cjs` (ricerca
frequenza su griglia 1 Hz senza retroazione), `offset.cjs`, `dc-only.cjs`, `sige.cjs`,
`trace.c` (tracker fuori build), `replay.cjs` (seed salvato + campione iniziale).

### Riferimenti documentazione
- `AGENTS.md`, `docs/service/PROJECT_STATUS.md`, `docs/service/ROADMAP.md`.
- `docs/service/ANALISI_CATENA_RICEZIONE.md` (W1–W5, cause A/B, F1–F12).
- `docs/service/FRONTEND_STREAM_DECISIONS.md`, `docs/service/TRACKING.md`,
  `docs/service/REPLAY.md`, `docs/service/CODING_STANDARD.md`.
- `docs/service/validation/EVO_PLL_HACKRF_2026-12-17.md`,
  `docs/service/validation/EVO_HACKRF_TRACKING_2026-12-09.md`.

### Ipotesi — promemoria finale
H1 clock/riferimento device · H2 ripetizioni pacchetti · H3 perdita USB non riportata ·
H4 bug software · H5 falso aggancio da DC · H6 sample rate/timing · H7 jitter host.
L'RCA procede solo con evidenza **discriminante** e **grading** (deterministico/replay/
hardware); nessuna modifica non approvata a soglie, anelli o continuità.