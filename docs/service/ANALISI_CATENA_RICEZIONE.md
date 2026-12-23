# Analisi della catena di ricezione: trasferimento campioni, tracking e stabilità del PLL

Date: 2026-12-19. Revisione analizzata: `f183183` (branch `feature/sdr-rx-tx`).
Solo repository EVO (`nav-ngene-evo`); NGene Classic non è stato letto né modificato.

## Metodo e provenienza

Questo documento è una **revisione del codice** (lettura), non una nuova validazione RF.
Le affermazioni sono di tre tipi, esplicitati di volta in volta:

- **Verificato nel codice**: riferimento `file:line` alla revisione `f183183`.
- **Documentato**: citazione di un documento già presente in `docs/service/` o
  `docs/service/validation/` (le evidenze RF restano quelle lì registrate, con la loro
  revisione e ambiente).
- **Analisi precedente**: risultati dell'analisi sul trasferimento campioni condotta in
  questa sessione di lavoro; qui riportati in forma sintetica.

Nessuna misura, test o prova hardware è stata eseguita per produrre questo file. Ogni
interventione su soglie, anelli o decisioni di continuità richiede approvazione esplicita
e va misurata prima (vedi `CODING_STANDARD.md` e `PROJECT_STATUS.md`).

## Sintesi

1. Il sintomo "salti di frequenza Doppler fuori banda PLL che fanno uscire tutti i canali
   dal tracking e ripartenza in FLL" **corrisponde a un fenomeno già documentato e
   misurato**: eventi comuni a tutti i canali, presenti nei campioni **a monte** del
   tracker (step di portante ~116 Hz e/o ripetizioni/perdite USB non marciate). Non è
   prodotto dal software di tracking.
2. La risposta **PLL → FLL → PLL** è la strategia di recupero **progettata e verificata su
   replay** (`RecoverGpsCarrierStep` per GPS C/A, holdover ±40 Hz, riacquisizione).
3. La catena fino al tracking è **ben scritta e testata**; non è stato trovato un bug di
   codifica che da solo provochi la caduta simultanea di tutti i canali. Le debolezze reali
   sono limitazioni di progetto e item aperti (W1–W5 sotto).
4. **SiGe e HackRF divergono in modo evidente a livello frontend** (decode marker 1-bit +
   coda profonda + inversione di spettro per SiGe; ring nativo + callback pesante +
   detector ripetizioni per HackRF), ma **convergono sullo stesso ring comune e sugli
   stessi kernel di tracking/rotazione**: non esistono "rotazioni veloci" diverse fra i
   due frontend.

---

## 1. Pipeline di trasferimento campioni

```text
USB bulk (callback/pump del vendor)
  -> ring nativo (TNgIngress, formato device)        [HackRF/RTL/bladeRF/file]
  -> worker common-source: acquire lease, convert, publish, release
  -> ring comune (CI8/CI16, formato unico del run)
  -> engine: assemblaggio finestra + ring centrale
  -> dispatch immutabile a ogni canale / recording / diagnostica
SiGe/Pluto: bypass del ring nativo (decode/refill diretto nel workspace del worker)
```

Riferimenti strutturali: `ingress.c`, `common.c`, `ring.c`, `receiver.c`, `bank.c`.
Contratto: `FRONTEND_STREAM_DECISIONS.md`. Copie e "ottimizzazione successiva da misurare":
`ARCHITECTURE.md` (~linea 137). Benchmark ring: `NATIVE_IQ_PERFORMANCE.md`.

### Geometria di default (`include/ngene/limits.h`)

- `NG_DEFAULT_WINDOW_SAMPLES 16000` coppie per slot.
- `NG_DEFAULT_INGRESS_BLOCKS 128` (ring nativo), `NG_DEFAULT_RING_BLOCKS 16` (ring centrale).
- `NG_RTL_TRANSFER_DEFAULT_BYTES 262144` (256 KiB per transfer RTL).
- Ring nativo e comune: 128 slot × 16000 coppie ≈ 410 ms a 5 MSPS, ≈ 102 ms a 16 MSPS.

### Risultati dell'analisi sul trasferimento (sintesi F1–F12)

| ID | Finding |
|----|---------|
| F1 | 3 stadi di copia obbligatori (USB→nativo, nativo→comune, comune→centrale) + copia recorder opzionale. |
| F2 | Copia/conversione eseguita **sotto mutex del ring**. |
| F3 | Ring centrale: `NgRingPush` + `NgRingAcquire` imediato pass-through (`receiver.c:37`). |
| F4 | ~9 operazioni ring per transfer USB da 256 KiB a causa del chunking su `windowSamples`. |
| F5 | `WakeAll`/broadcast per ogni push. |
| F6 | Contesa sulla pubblicazione delle statistiche per blocco. |
| F7 | Letture atomiche `InterlockedCompareExchange` su Windows. |
| F8 | Pluto: `iio_channel_convert` per-campione + profondità coda zero (nessun loss accounting). |
| F9 | SiGe: ~74% di slot sprecati (uno slot per acquire). |
| F10 | SiGe: check marker scalare NEON + `Stop` che ignora gli errori degli eventi. |
| F11 | HackRF: `memcmp` dell'intero transfer per la continuità (`NgHackrfRepeatedPacket`). |
| F12 | bladeRF: copia interna al vendor. |

**Quantificazione onesta**: non è un collo di bottiglia CPU su x64 desktop alle rate attuali
(~0,3% di un core a 16 MSPS). Conta su ARM embedded, multi-SDR, rate massime e per il
**jitter**, non per il throughput.

**Ordine di ottimizzazione suggerito (misurare prima)**: F3 → F2+F5 → F6 → F9 → F8 →
F1/F4/F10.

---

## 2. Ring nativo vs ring comune

Sono i due stadi di coda tra device USB e receiver engine, con ruoli diversi.

### Ring nativo ("native ingress")

- Definito da `TNgIngress` (`src/common/frontend/ingress.c/.h`), creato da `NgIngressInit`
  in ciascun adapter con ring nativo (`hackrf_usb.c:673`, `hackrf.c:412`).
- **Formato**: quello **nativo del dispositivo**, senza normalizzazione
  (HackRF `CI8`, RTL-SDR `CU8`, bladeRF `SC16_Q11`/`SC8_Q7`).
- **Scopo**: i buffer dei callback vendor sono validi solo durante la callback o fino al
  recycling dello slot USB. `NgIngressSubmit` (`ingress.c:80`) copia il transfer in slot
  del ring "prima che il puntatore scada", a chunk limitati da `windowSamples`.
- **Gestisce**: la contabilità a livello di *trasporto* — gap dichiarati dal device,
  overflow software con policy `stop`/`drop_newest`, errori di transport, timing del primo
  transfer.
- **Produttore/lettore**: produttore = thread USB (callback o pump libusb); lettore = il
  worker common-source.
- **Eccezioni**: SiGe e Pluto **non** hanno ring nativo; il file replay ha `live=0`
  (backpressure invece di policy drop).

### Ring comune (common ring)

- Creato in `NgFrontendCommon` (`src/common/frontend/common.c`), che **avvolge** qualsiasi
  sorgente nativa in una struct `Common` con thread worker dedicato (`common.c:47-184`).
- **Formato**: **uno solo per run**, scelto dalle `frontend.stream_format`
  (`auto`/`CI8`/`CI16`), indipendente dall'hardware. Tutti i consumer a valle vedono la
  stessa rappresentazione.
- **Chi lo popola**: il worker `Worker` fa il ciclo `acquire` (lease zero-copy) →
  `NgRingPushConverted`/`NgRingPushConvertedWait` (conversione SIMD scritta direttamente
  nello slot libero) → `release` del lease nativo (`common.c:129-137`).
- **Lettore**: il receiver engine (`receiver.c:214`). Contabilità overflow separata.

### Perché due ring e non uno

1. **Normalizzazione**: un solo formato a valle indipendentemente dal device
   (`FRONTEND_STREAM_DECISIONS.md`: "a run has one common format shared by every
   downstream consumer").
2. **Proprietà/lifetime**: il lease nativo viene rilasciato appena la conversione è fatta;
   DSP e recording non toccano mai puntatori vendor.
3. **Separazione delle responsabilità**: il ring nativo conta le perdite *di trasporto*, il
   ring comune le perdite *di pubblicazione*. Lo status API le espone come `native_ingress`
   e `common_ingress` separati.

**Costo (F1)**: per HackRF/RTL/bladeRF ogni campione fa *due* copie complete. Quando formato
nativo == formato comune (HackRF CI8→CI8), la seconda è un `memcpy` byte-identico
(`convert.c:19-21`) senza valore di conversione — duplicazione giustificata dai contracts
solo per isolamento/lease, non per necessità numerica.

---

## 3. Il ring nativo è utile per HackRF/RTL/bladeRF?

**Sì, ma non è strettamente necessario, e non è la causa dell'instabilità di quei tre
frontend.**

### Cosa dà davvero

1. **Scudo di lifetime** dei buffer vendor (necessario in qualche forma): o si copia subito
   (ring nativo), o si convertisse nella callback (rifiutato dai docs: SIMD e pubblicazione
   resterebbero sul thread USB), o è il worker stesso a pilotare il USB (modello SiGe).
2. **Assorbimento di burst**: coda USB (15-16 × 256 KiB) + ring nativo (128 slot) davanti
   al worker.
3. **Contabilità perdite** a livello trasporto e punto di normalizzazione formato.

### Perché non è probabile che sia l'instabilità

- **Evidenza 1 — il SiGe non ha ring nativo e si comportava allo stesso modo.** I docs
  riportano "both SiGe and HackRF stop after a few seconds on Windows". Il denominatore
  comune di SiGe e HackRF non è il ring nativo: è il worker common-source, il ring comune e
  la policy di stop.
- **Evidenza 2 — nella cascade di fail il ring nativo arriva ultimo.** Il worker comune
  blocca su `NgRingPushConvertedWait(..., 50)` e dopo 50 ms fallisce ("Common stream reader
  stalled for 50 ms", `common.c:138-146`, policy default `NG_OVERFLOW_STOP`, `config.c:81`);
  il ring nativo impiega 102-410 ms a riempirsi → esaurisce prima lo stadio comune.
- **Evidenza 3 — la causa documentata è a livello device.** `PROJECT_STATUS.md` (rev.
  2026-12-18) e `validation/EVO_PLL_HACKRF_2026-12-17.md`: pacchetti I/Q **ripetuti** dal
  device followed by code displacements and false carrier recovery; l'adapter **si ferma di
  proposito** (rilevatore repeat-packet + `hackrf_set_rx_overrun_limit(1)`).

### Inneschi di stop/instabilità per frontend (dal codice)

| Frontend | Inneschi di stop/instabilità |
|---|---|
| HackRF | overrun firmware armato a 1; rilevatore repeat-packet (stop, false-positive su input ripetitivi legittimi); stall comune >50 ms; recorder queue piena |
| RTL-SDR | watchdog 2 s senza progresso (path direct, `rtl2832u_rx.c:171`); dispatcher librtlsdr terminato anticipatamente; stall comune >50 ms; recorder pieno |
| bladeRF | il più tollerante: overrun → annotate gap, non stop; timeout senza dati → continue. Restano: stall comune >50 ms, recorder pieno, overflow ingress |

Nota: **recorder queue piena = stop dell'intera acquisizione** (`receiver.c:66-71`): un
disco lento ferma il ricevitore su *tutti* i frontend. La policy `stop` di default trasforma
qualsiasi discontinuità o stall oltre ~50-80 ms in arresto secco.

### Si può togliere il ring nativo dai tre?

Tecnicamente sì (bladeRF: `bladerf_sync_rx` già sincrona nel worker; HackRF/RTL: modello
SiGe), ma è una ristrutturazione maggiore che tocca il contratto in
`FRONTEND_STREAM_DECISIONS.md`, va misurata prima e **non guarirebbe le cause documentate**
(repeat packets, policy stop, recorder, stall engine). Sarebbe un guadagno di copia/latenza
(F1/F2), non di stabilità.

---

## 4. Instabilità del PLL: salti di Doppler comuni a tutti i canali

### 4.1 Il sintomo è reale, misurato e già documentato

I "salti di Doppler fuori banda PLL che colpiscono tutti i canali insieme" **non sono
prodotti dal software**: sono presenti nei campioni a monte del tracker. Due cause
common-mode, entrambe verificate con correlatori indipendenti sul CI8 pre-condizionamento
(`validation/EVO_PLL_HACKRF_2026-12-17.md`):

**Causa A — salto di portante comune** (`TRACKING.md:349-363`, doc 17/12 righe 106-116):
G15/G14/G10 cambiano **insieme** di 116-117 Hz (~0,074 ppm a L1) in una finestra di ~1 s.
Il salto è già nel segnale; causa fisica (riferimento di frequenza/dispositivo) **ancora
aperta**. `RecoverGpsCarrierStep` ha corretto +117,5 e −115 Hz sul replay.

**Causa B — discontinuità temporale dei campioni senza flag GAP** (doc 17/12 righe 19-38):
sequenze di campioni **byte-identici ripetuti** a distanza di 16.384 coppie (= buffer bulk
32.768 byte). L'indice resta consecutivo, **zero gap, zero overflow** → i campioni entrano
nel tracking come se fossero continui, ma il tempo reale è slippato: shift comune del ritardo
codice (−3216, −233 campioni su G24/G12/G15) + salto di fase apparente. "Un PLL locale non
può produrre né una copia dei byte a monte del tracker né questo spostamento comune del
codice."

In entrambi i casi **tutti i canali vedono lo stesso evento** → perdita di qualifica PLL
simultanea. Questa è la firma del sintomo.

### 4.2 La risposta PLL → FLL → PLL è in gran parte *by design*

Il comportamento "il ricevitore riparte con gli FLL" **non è un bug**: è la strategia di
recupero corrente, verificata su replay (`TRACKING.md:378-409`):

- **GPS C/A** (`tracking.c:916-978`, `RecoverGpsCarrierStep`): al primo degrado del
  rapporto PLL (<0,4 per 100 ms), ri-riferisce i prompt a un oscillatore alla frequenza
  dell'ultimo aggancio valido, stima il residuo su 100 ms **entro ±175 Hz** (griglia 2,5 Hz,
  `NG_GPS_CARRIER_STEP_MAX_HZ`, `tracking.c:46`), e se il picco codice è centrato e la
  concentrazione di fase >0,8 sposta il NCO e **riporta in FLL** (`snapshot.pll=0`, riga
  971). Il criterio di convergenza (1 Hz su 100 ms, `tracking.c:1096-1104`) riporta in PLL.
  Su replay: abbandoni da 23→1, 54 transizioni PLL→FLL→PLL con identità di slot invariata.
- **Holdover** (`tracking.c:787-907`): per GPS/Galileo, ricerca residui **entro ±40 Hz**
  (`NG_HOLDOVER_MAX_DOPPLER_HZ`, `tracking.c:44`); se fallisce per 2 s
  (`NG_TRACKING_HOLDOVER_MS=2000`, `limits.h:5`) → `active=0` → **FAST_REACQUISITION** →
  nuovo seed → FLL.
- **Gap/discontinuità** (`tracking.c:1284-1290`, `bank.c:164-178`): qualsiasi GAP o salto di
  indice invalida **tutti** i canali insieme → holdover → riacquisizione → FLL.

### 4.3 Ambiguità dei discriminatori (documentate)

(`validation/EVO_PLL_HACKRF_2026-12-17.md:82-104`)

- Limite non ambiguo della misura FLL modulo π: **±1/(4T)**, con T fra i centri dei prompt
  = **±250 Hz a 1 ms, ±62,5 Hz a 4 ms**. Periodo di ambiguità 500 Hz / 125 Hz.
- Un residuo di +117 Hz si legge +117 Hz a 1 ms e **−8 Hz a 4 ms** (Galileo).
- "In prossimità di ±π/2 il Costas può saltare di quasi mezzo ciclo. Nel PLL GPS a 1 ms il
  solo termine proporzionale può così cambiare di circa 20 Hz."
- **Falso aggancio da continua**: la DC (I≈1,16, Q≈3,33 conteggi) interagisce con le righe
  del codice C/A a 1 kHz → G15 si è riagganciato a −500 Hz (falso). "La continuità del
  trasporto non esclude un falso aggancio." **Nessuna rimozione DC implementata.**

---

## 5. Qualità del codice della catena fino al tracking

### 5.1 Mappa della catena

| Stadio | File | Ruolo |
|---|---|---|
| Frontend USB | `hackrf_usb.c`, `rtlsdr.c`, `bladerf.c`, `sige.c`, `pluto.c` | produzione campioni |
| Ring nativo/comune | `ingress.c`, `common.c`, `ring.c` | buffering + normalizzazione formato |
| Engine | `receiver.c` | assemblaggio finestre, rilevamento gap, ring centrale, dispatch |
| Conditioner | `bypass.c` | **identità** in produzione (`NgConditionerBypass`, `main.c:82`) |
| Scheduler canali | `channel_dispatch.c` | pool worker fisso, barriera per finestra |
| Pool canali | `bank.c` | slot, ammissione acquisizione, PVT, reset su discontinuità |
| Tracking | `tracking.c` | NCO, DLL/FLL/PLL, holdover, carrier-step recovery |
| Mixer/NCO | `search.c` | rotazione portante double + prefissi di somma |
| Replica codice | `tracking_replica.c` | fasi codice SIMD |
| Acquisizione | `gps.c`, `galileo.c` | ricerca, raffinamento, conferma seed |

### 5.2 Valutazione onesta

**Il codice della catena è scritto bene.** `tracking.c` è difensivo e testato: divisioni
guardate (`early+late>0`, `dot!=0`, `accumulated>=1`), indici di probe entro i limiti
(`holdoverReal[100]`, `carrierProbeCount<100`), NCO di portante robusto (ricorsione double
con rinormalizzazione ogni 1024 campioni e **fase ricaricata da `carrierPhase` per chunk**,
`search.c:1278-1400` + `tracking.c:1393-1395`), batching testato bit-per-bit (37 vs 2048
coppie, `TRACKING.md:279`). **Non è stato trovato un bug di codifica che da solo provochi la
caduta di tutti i canali.** Il NCO software non "crea" salti: insegue fedelmente ciò che
riceve.

Le debolezze reali sono **limitazioni di progetto e item aperti**, non errori di
implementazione.

### 5.3 Debolezze/potenziali errori (in ordine di gravità)

| # | Problema | Riferimento | Effetto sul sintomo |
|---|---|---|---|
| **W1** | **Nessun carrier-step recovery per Galileo/BeiDou.** `RecoverGpsCarrierStep` è solo GPS C/A (`gpsCa`, `tracking.c:1039`). Galileo/BeiDou dipendono dall'holdover ±40 Hz; salti >40 Hz → holdover fallito → riacquisizione completa | `tracking.c:1039`; `TRACKING.md:393` ("l'estensione a Galileo … resta aperta") | I canali Galileo/BeiDou cadono più severamente e ripartenza più lenta in FLL |
| **W2** | **Falso aggancio da componente continua.** La DC interagisce con le righe del codice C/A a 1 kHz → falso recupero a −500 Hz. Nessuna rimozione DC implementata | doc 17/12 righe 63-80, 205-206 | Dopo un salto, un canale può bloccarsi su una frequenza sbagliata |
| **W3** | **Ambiguità dei discriminatori ai bordi.** FLL modulo π (±1/(4T)); Costas vicino a ±π/2 può saltare di quasi mezzo ciclo. Stesso evento letto diversamente da GPS (1 ms) e Galileo (4 ms) | doc 17/12 righe 94-104; `tracking.c:1069,1075` (`atan` a 1 argomento, non `atan2`) | Salti oltre la banda FLL non ambigua si aliasano |
| **W4** | **Ripetizioni a indice consecutivo non rilevate come gap.** Il detector HackRF confronta solo il lag di 32.768 byte con match esatto; duplicati ad allineamento/lunghezza diversi sfuggono → entrano come continui | doc 17/12 righe 19-38, 120-125; `hackrf_usb.c:343` | Causa B: salto di Doppler **senza** contatore gap → il più difficile da diagnosticare |
| **W5** | **Il recovery richiede stato precedente.** `RecoverGpsCarrierStep` esige `failureMs≠0` (canale già *qualified*) e `cn0Valid` (100 prompt). Un salto nei primi ~100 ms dopo il seed non innesca il probe | `tracking.c:919-924`, `400-409` | Casi margine: canale appena acquisito può perdere il PLL senza recovery |

### 5.4 Osservazioni minori (non bug)

- `oldMean` inizializzato a 0 vs `meanFrequency=initialCarrier` (`tracking.c:314-315`): di
  proposito, rende il primo transition possibile a 200 ms.
- `holdoverMs` non azzerato in `NgTrackingSeed`: inoffensivo perché `snapshot.holdover` viene
  azzerato dal `memset` e `CompleteHoldover` gira solo in holdover.
- `lockAge` è in unità di periodo-codice (= ms per GPS 1 ms e Galileo 4 ms): le deadline
  4000/8000/1000 sono coerenti. Con `gpsCoherentMs>1` `Complete()` resta a cadenza 1 ms.
- `L1cTaps` (`tracking.c:616-687`): l'ajustamento d'indice a singola sottrazione è sicuro
  con le costanti attuali (`NG_GPS_L1C_PRIMARY_LENGTH=10230`, `SUBCHIPS=12`, chunk ≤2048),
  ma è fragile se cambiassero `NG_TRACKING_CHUNK` o la lunghezza primaria.

---

## 6. SiGe vs HackRF: differenze nella catena di gestione

**Risposta breve:** sì, differenze **evidenti a livello frontend** (decode, threading, ring
nativo, inversione, ampiezza sample). **Nessuna** differenza nei kernel di tracking/mixing né
nelle "rotazioni veloci": entrambi producono CI8, passano dallo stesso ring comune e
raggiungono lo stesso mixer NCO, selezionato dalla config (`fastCarrier`), non dal frontend.

### Pipeline a confronto

**HackRF** (`hackrf_usb.c`, backend libusb diretto):

```text
USB bulk → [thread Receive: libusb_handle_events]  (hackrf_usb.c:554)
         → callback Complete → Publish:              (hackrf_usb.c:361,330-358)
              NgHackrfRepeatedPacket (detector ripetizioni)   ← kernel H1
              NgIngressSubmit (copia chunk nel ring nativo)    ← kernel H2
         → ring nativo (TNgIngress, CI8)              (hackrf_usb.c:673)
         → [worker common: acquire lease nativo]
         → NgRingPushConverted (CI8→CI8 = memcpy)     ← kernel C
         → ring comune → engine → tracking (mixer CI8)
```

**SiGe** (`sige.c` + `sige_decode.c`):

```text
USB bulk (512 letture in coda, 4 MiB ≈ 256 ms)     (sige.c:16-18)
         → callback Complete: solo slot->ready = 1 (leggero)  (sige.c:60-65)
         → [worker common: Acquire]               (sige.c:139-214)
              libusb_handle_events + NgSigeDecode  ← kernel S1
              (unpack marker 1-bit → ±1 CI8, check alternanza)
         → ring comune (push diretto, NESSUN ring nativo) → engine → tracking (mixer CI8)
```

### Tabella delle differenze

| Aspect | SiGe | HackRF | Rif. |
|---|---|---|---|
| **Ampiezza sample** | **1 bit** (`adcBits=1`, valori ±1) | 8 bit (CI8 full range, `adcBits` non dichiarato) | `sige.c:639` vs `hackrf_usb.c:688` |
| **Kernel di produzione** | `NgSigeDecode`: unpack marker SSE2/NEON + check alternanza I/Q | nessun decode; samples già I/Q | `sige_decode.c:4-70` |
| **Ring nativo** | **assente** (decode → buffer → ring comune) | **presente** (`TNgIngress`, CI8) | struct `Sige` senza `ingress` vs `hackrf_usb.c:673` |
| **Threading USB** | 1 thread (worker common fa eventi+decode); callback leggerissimo | thread `Receive` dedicato; callback fa copia pesante + detector | `sige.c:60-65` vs `hackrf_usb.c:361,554` |
| **Buffering burst** | 512×8192 B = 4 MiB in coda (~256 ms) | ring nativo (128 slot) + coda USB | `sige.c:16-18` |
| **Inversione spettro** | **`spectrumInverted=1`** | non impostata (0) | `sige.c:637` vs `hackrf_usb.c` assente |
| **Rate/IF** | fissi 8.1838 MSPS, IF 38.5 kHz | configurabili, IF = signal−center | `config.h:122-125` vs `hackrf_usb.c:681-687` |
| **Continuità/perdite** | check marker (non vede perdita di coppie intere I/Q) | detector repeat-packet + shortfall firmware M0 | `sige_decode.c:30` vs `hackrf_usb.c:343,411` |
| **Clock domain** | `sige-device-samples` | `device-no-hardware-timestamp` | `sige.c:642` vs `hackrf_usb.c:690` |

### Cosa è IDENTICO (escluso come causa di differenza)

- **Kernel di tracking/mixing**: entrambi CI8 → stesso ring comune → stesso
  `MixTrackingChunk`. La "rotazione veloce" (`fastCarrier` → `NgSearchMixPrefixCi8Lanes`
  4-lane vs `NgSearchMixPrefixCi8` precisa, `tracking.c:1260`) è **selezionata dalla config,
  non dal frontend**. Stesso NCO double con rinormalizzazione ogni 1024 campioni.
- **Conversione anello→comune**: stesso `NgIqConvert` (CI8→CI8 memcpy o CI8→CI16).
- **Check di continuità a livello comune**: stesso worker `common.c`, stesso STOP-policy
  ("RF continuity lost", `common.c:86-96`) per entrambi.
- **Loop DLL/FLL/PLL, holdover, carrier-step recovery**: codice condiviso, indipendente dal
  frontend.

**Non esiste una "rotazione veloce diversa"** tra i due: l'unica differenza
rotation-adjacent è l'inversione di spettro (SiGe invertita), che è lo *stesso* kernel con
parametro `inverted` diverso — una caratteristica del device, non un kernel distinto.

### Rilevanza per il sintomo instabilità

Le differenze continue **non cambiano il comportamento dei loop**, ma cambiano *come i salti
entrano e vengono diagnosticati*:

1. **Ampiezza 1-bit vs 8-bit**: il SiGe campiona a 1 bit (±1). Diversa la quantizzazione e
   il C/N0 effettivo, ma il sample arriva comunque come CI8 al tracking. Non è una causa di
   salti di Doppler.
2. **Punti ciechi di continuità diversi** (rilevante): il check marker SiGe **non rileva la
   perdita di coppie intere I/Q** ("perdita di coppie intere può lasciare intatti i marker",
   doc 17/12); l'HackRF ha il detector repeat-packet ma con **copertura di lag ristretta**
   (solo 32.768 byte, match esatto). Entrambi possono lasciato passare discontinuità
   temporali non marciate → salti di fase/Doppler apparenti **senza flag GAP**. Questo è il
   meccanismo comune del sintomo, non una differenza fra i due.
3. **Threading/jitter**: HackRF fa la copia pesante nel callback (thread `Receive`) → il
   jitter USB si riflette direttamente nel ring nativo; SiGe sposta il decode sul worker con
   4 MiB di coda → assorbe meglio i burst ma con più latenza. Diverse le *firme di jitter*,
   non la causa dei salti.

---

## 7. Cosa NON è la causa (escluso per evidence)

- **Ring nativo/comune**: trasparenti alla fase (memcpy verbatim, conversioni esatte, gap
  marcati). Il SiGe (senza ring nativo) aveva gli stessi stop → il denominatore comune non è
  il ring.
- **Mixer/NCO software**: double, ricaricato per chunk, rinormalizzato; non introduce
  rotazioni.
- **Batching `bank.c`**: testato bit-per-bit; le ripetizioni del 17/12 arrivano dal device
  (distanza = buffer USB), non dal batching.
- **Conditioner**: bypass in produzione, non tocca i campioni.
- **Assistenza/PVT**: non assiste i loop di tracking (mai da telemetria); al massimo
  influenza i seed di acquisizione, non la perdita di lock.

---

## 8. Item aperti e prossimi passi (misurare prima)

1. **Correlare l'evento**: al primo sgancio, catturare (a) `native_ingress` vs
   `common_ingress` (occupancy/drop), (b) eventi USB (shortfall M0, overrun), (c) contatore
   `gapEvents`. Se il salto compare **senza** gap/drop/shortfall → causa B (ripetizione non
   rilevata) o A (step di clock); se coincide con un transfer anomalo → USB.
2. **Estendere il campionamento diagnostico** (fingerprint campioni dal callback USB in
   avanti, come il 17/12) a **RTL-SDR e bladeRF**, che non hanno ancora questa evidence.
3. **Verificare il riferimento di clock** (10 MHz/PPS esterno): è l'item aperto più
   promettente per gli step di frequenza reali (~0,074 ppm).
4. Se si confermassero ripetizioni a lag diverso: ampliare la copertura del detector HackRF
   — ma è una **decisione di continuità**, va approvata esplicitamente (può rifiutare input
   digitalmente ripetitivi legittimi).
5. **W1**: valutare l'estensione del carrier-step recovery a Galileo (schema di modifica da
   approvare, non applicato).
6. **W2**: valutare una rimozione DC con contratto numerico esplicito e validazione contro un
   riferimento (da approvare).

**Sintesi finale**: la catena fino al tracking è solida; il sintomo è un evento comune
**nei campioni** (step di portante o ripetizione/perdita USB non marciata), non un difetto
del software. La risposta PLL→FLL→PLL è progettata e verificata. Le leve reali sono W1
(Galileo/BeiDou senza carrier-step recovery), W2 (falso aggancio da DC) e W4 (copertura del
detector ripetizioni).

---

## 9. Riferimenti

### Codice (revisione `f183183`)

- `src/common/frontend/ingress.c/.h` — ring nativo (`TNgIngress`, `NgIngressSubmit`, `NgIngressInit`).
- `src/common/frontend/common.c` — worker common-source, ring comune, check continuità STOP.
- `src/common/stream/ring.c`, `src/common/stream/convert.c` — `TNgRing` SPSC, `NgIqConvert`.
- `src/common/frontend/hackrf_usb.c` — backend libusb HackRF (callback, ring nativo, detector, M0).
- `src/common/frontend/hackrf.c` — adapter HackRF SDK.
- `src/common/frontend/sige.c`, `sige_decode.c`, `sige.h` — adapter SiGe e decoder marker.
- `src/common/frontend/pluto.c`, `rtlsdr.c`, `rtl2832u_rx.c`, `bladerf.c`, `file.c` — altri adapter.
- `src/receiver/core/receiver.c` — engine, assemblaggio finestre, gap, ring centrale.
- `src/receiver/core/channel_dispatch.c` — pool worker canali, barriera.
- `src/receiver/core/channel.c` — transizioni di stato canale.
- `src/receiver/tracking/tracking.c` — loop, NCO, holdover, `RecoverGpsCarrierStep`.
- `src/receiver/tracking/bank.c` — pool slot, ammissione, PVT, reset su discontinuità.
- `src/receiver/acquisition/gps.c`, `galileo.c` — ricerca, raffinamento, conferma seed.
- `src/common/dsp/search.c` — mixing NCO (`NgSearchMixPrefixCi8`, `NgSearchCarrier`).
- `src/common/dsp/tracking_replica.c` — fasi codice SIMD.
- `include/ngene/limits.h`, `include/ngene/config.h`, `include/ngene/tracking.h`, `include/ngene/channel.h`.

### Documenti

- `docs/service/FRONTEND_STREAM_DECISIONS.md` — contratto native→common, formati, policy.
- `docs/service/TRACKING.md` — scope tracking, holdover, carrier-step, validazioni.
- `docs/service/ARCHITECTURE.md` — copie e ottimizzazione da misurare.
- `docs/service/NATIVE_IQ_PERFORMANCE.md` — benchmark ring.
- `docs/service/PROJECT_STATUS.md` — stato corrente (rev. 2026-12-18).
- `docs/service/validation/EVO_PLL_HACKRF_2026-12-17.md` — salti di Doppler, ripetizioni, falsi agganci.
- `docs/service/validation/EVO_HACKRF_TRACKING_2026-12-09.md` — cattura storica del salto 116-117 Hz.
- `docs/service/CODING_STANDARD.md` — regole di progetto (misurare prima, no modifiche non approvate).