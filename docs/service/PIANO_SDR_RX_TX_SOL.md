# NGene EVO · piano SDR RX e TX per Sol

Proposta tecnica del 17 dicembre 2026 su `30def5d`. Il documento definisce gli interventi da valutare. La catena operativa resta invariata. [Verifiche e riproduzione](validation/EVO_SDR_RX_2026-12-17.md) · [Contratto del flusso](FRONTEND_STREAM_DECISIONS.md) · [Progetto del generatore](GENERATORE_GNSS.md)

## 1. Decisione consigliata

**Realizzare in EVO una libreria C11 per le sessioni SDR a partire dagli adattatori già presenti. Mantenere libhackrf, libbladeRF, librtlsdr e libiio come dipendenze native private.** Il primo intervento utile è correggere la continuità dei metadati. Il secondo è individuare lo stadio che perde tempo o dati su ogni dispositivo. La TX può avanzare su un'uscita digitale indipendente.

| Alternativa | Beneficio | Costo e limite | Decisione proposta |
|---|---|---|---|
| Solo aumento delle code e modifiche agli SDK | Assorbe alcuni ritardi dell'host | Più memoria e latenza. Rimangono errori interni, carico sostenuto e differenze fra piattaforme | Usare come prova A/B |
| Libreria EVO con adattatori e SDK nativi | Controllo di proprietà dei buffer, tempi, errori, guadagni e TX. Consente migrazione per dispositivo | Impegno medio, con prove fisiche distinte per profilo | **Procedere per incrementi** |
| Copia integrale degli SDK nel repository | Build riproducibili anche senza rete dopo il primo import | Aggiornamenti, dipendenze transitive, licenze e divergenza dai fornitori. Da sola lascia invariato il flusso | Preferire versioni, hash, patch e cache dei sorgenti |
| Riscrittura dei protocolli USB e del controllo RF | Accesso diretto alle richieste USB quando documentate | Impegno molto alto. Occorre mantenere compatibilità con tuner, FPGA, firmware, IIO, DMA e tre sistemi operativi. Nessuna garanzia sulle perdite a monte | Riaprire per un solo dispositivo dopo una prova che isoli il limite dello SDK |

La prima consegna deve supportare la selezione delle quattro famiglie. La seconda aggiunge sessioni indipendenti su unità distinte, compreso un RX e un TX. Il duplex sulla stessa unità è una capacità da verificare separatamente. Ogni ricevitore mantiene un solo flusso e un solo dominio di clock. Fusione coerente, MIMO e sincronizzazione fra radio sono progetti separati.

## 2. Dove passano oggi i campioni

```text
HackRF / RTL-SDR    callback SDK ─┐
bladeRF RX0         sync_rx ─────┴─> ingresso nativo SPSC ─┐
Pluto USB           refill IIO + decodifica nel lettore ───┤
                                                         ↓
                 lettore comune → conversione → ring comune
                                                         ↓
          bypass → assemblaggio finestre → ring centrale → canali e servizi
```

- [Ingresso nativo](../../src/frontend/ingress.c). `NgIngressSubmit` divide il trasferimento in blocchi da al massimo `windowSamples`, copia i dati prima della scadenza del puntatore e conserva i metadati. Ogni coda SPSC ha un produttore e un lettore.
- [Lettore comune](../../src/frontend/common.c). `NgFrontendCommon` avvia la sorgente, acquisisce una vista, converte nel ring comune e rilascia la vista. Con `stop` live, dopo il primo blocco, ferma la pubblicazione su gap, salto di indice o nuova epoca. Può attendere 50 ms a ring pieno trattenendo la vista. Il replay può attendere più a lungo. `drop_newest` scarta il nuovo blocco.
- [Ring](../../src/stream/ring.c). Copia e conversione avvengono sotto mutex. La coda comune e quella nativa usano entrambe `ingressBlocks` e `windowSamples`. Le statistiche esposte sommano i rifiuti, ma mostrano l'occupazione della sola coda comune. Un margine calcolato a slot pieni è un limite superiore.
- [Ricevitore](../../src/core/receiver.c). `NgReceiverRunScheduled` copia nell'assemblatore. `Dispatch` copia ancora nel ring centrale, acquisisce e rilascia la finestra nello stesso flusso di esecuzione. Aumentare `ring_blocks` qui offre poco margine contro uno stallo USB. Il registratore usa una coda propria e può causare un arresto esplicito.

**Priorità diagnostiche.** Nella prova sintetica la coda comune perde l'informazione del gap se scarta proprio il blocco che lo dichiara. Il difetto riguarda `drop_newest`. In [HackRF](validation/EVO_PLL_HACKRF_2026-12-17.md) le code estese hanno assorbito pause di 80 ms, ma la causa delle ripetizioni originarie rimane aperta. Su [RTL-SDR](validation/EVO_HACKRF_LIVE_MATRIX_2026-12-11.md) sei gruppi di cadute del PLL ricompaiono nel replay. Per Pluto i log indicano uno scarto di consegna con coda comune quasi vuota. Nessuna di queste osservazioni permette di attribuire ogni perdita di aggancio allo stesso stadio.

## 3. Scelte per dispositivo

| Famiglia e libreria | RX da conservare | Intervento prioritario | Uscita da realizzare |
|---|---|---|---|
| [HackRF](../../src/frontend/hackrf.c) · libhackrf | Callback CI8, indice host, protezione M0 se disponibile, controllo dei pacchetti ripetuti | Misurare il tempo nel callback e distinguere shortfall firmware, ripetizioni e rifiuti host. Verificare anche ingressi periodici che potrebbero attivare il controllo | [HackRF One](https://hackrf.readthedocs.io/en/latest/hackrf_one.html) half-duplex. Callback CI8 alimentato da dati già pronti. Provare avvio, fine e flush con code 4 e 16 |
| [bladeRF](../../src/frontend/bladerf.c) · libbladeRF | RX0, SC8 Q7 o SC16 Q11 con metadati. Timestamp relativo, `actual_count`, prefissi dopo timeout e overrun | Usare come riferimento per i salti di indice. Conservare la gestione dell'overlap di un tick. Confrontare prima letture sincrone su buffer EVO, poi eventualmente asincrone | Primo candidato TX hardware. [TX sincrona con metadati](https://www.nuand.com/libbladeRF-doc/v2.6.0/sync_tx_meta_bursts.html) su TX0 in Q11. Verificare fine burst e underrun. [Duplex](https://www.nuand.com/bladeRF-brief.pdf) subordinato al profilo |
| [ADALM-Pluto](../../src/frontend/pluto.c) · libiio 0.x USB | `iio_buffer_refill`, due conversioni per coppia in Q11 e normalizzazione CI16. Indice host | L'acquisizione ignora `timeoutMs`, il contesto imposta 1 s. Separare lunghezza DMA e finestra GNSS, rendere cancellabile il refill, provare lettura dedicata e conversione a blocchi validata | [Pluto](https://www.analog.com/en/resources/evaluation-hardware-and-software/evaluation-boards-kits/adalm-pluto.html) supporta il duplex. Uscita IIO non ciclica con formato DAC verificato. Qualificare anche il limite aggregato USB |
| [RTL-SDR](../../src/frontend/rtlsdr.c) · librtlsdr | [Lettura asincrona](https://github.com/osmocom/rtl-sdr/blob/v2.0.2/include/rtl-sdr.h), CU8 → CI8 esatto, indice host | Ridurre la durata delle raffiche a parità di margine misurato. Verificare seriali duplicati, cancellazione e RAW_IO Windows | [Solo RX](https://www.rtl-sdr.com/about-RTL-sdr/). Rifiutare TX prima di aprire il dispositivo |

**Dimensionamento iniziale.** Una coppia I/Q occupa 2 byte in CI8/CU8 o 4 in SC16/CI16. Traffico utile per direzione = Fs × byte per coppia. Durata di riempimento = coppie per trasferimento / Fs. Valori teorici, senza overhead, calcolati sui profili del repository.

| Profilo RX | MB/s decimali | Consegna al codice EVO | Implicazione |
|---|---:|---|---|
| [HackRF](../../config/hackrf.ini) a 16 MS/s | 32 | 262.144 byte in 8,192 ms | 131.072 coppie consumano 9 slot da 16.000, ultimo da 3.072 |
| [RTL-SDR](../../config/rtlsdr.ini) a 2,4 MS/s | 4,8 | 262.144 byte in 54,61 ms | 55 slot da 2.400 in un callback, su 128. Provare 32 e 64 KiB oltre alla base da 256 KiB |
| [bladeRF](../../config/bladerf.ini) a 16 MS/s, Q11 | 64 | Richiesta EVO di 16.000 coppie in 1 ms | Distinguere il buffer SDK da 16.384 e la richiesta EVO. Il trasferimento USB include anche metadati |
| [Pluto](../../config/gps-pluto.ini) a 4,092 MS/s | 16,368 | 16.000 coppie in 3,91 ms con i default | Misurare separatamente refill, decodifica e pubblicazione |

Su Pluto, 8,1838 MS/s simultanei per direzione a 4 byte/coppia richiederebbero 65,47 MB/s utili. Superano già i 60 MB/s lordi di [USB 2.0 High Speed](https://www.usb.org/document-library/usb-20-specification). Un profilo può essere valido per il convertitore e insostenibile per il collegamento. Pubblicare le combinazioni effettivamente provate.

## 4. Contratto della libreria da sviluppare in EVO

### Sessioni, identità e configurazione

1. Estrarre progressivamente un target interno `NGene::Sdr` dai sorgenti di [ngene_core](../../CMakeLists.txt). Conservare [TNgFrontendOps](../../include/ngene/frontend.h), `NgFrontendOpen`, `NgFrontendOpenNative` e la compatibilità dei profili. Evitare dipendenze circolari con configurazione, DSP e registrazione. Lasciare SDK e tipi USB privati agli adattatori.
2. Separare enumerazione strutturata, interrogazione capacità, prenotazione, configurazione, avvio e chiusura. Usare famiglia, seriale completo, eventuale percorso USB, canale e direzione. Rifiutare selezioni ambigue e conflitti, anche fra processi RX e generatore. Serializzare le operazioni globali di libhackrf. La chiusura di una sessione deve lasciare vive le altre.
3. Per ciascuna direzione descrivere formati, duplex, timestamp, frequenze, bande, filtri, guadagni, passi e liste discrete. Tenere separati valore richiesto, accettato, riletto e misurato. Oggi HackRF riporta Fs e LO configurati, RTL riporta la banda richiesta, bladeRF e Pluto restituiscono anche valori applicati. Conservare la provenienza in API, GUI, log e metadati.
4. Validare in due tempi, prima i limiti del profilo e poi quelli del modello alla frequenza scelta. Ricalcolare IF = frequenza del segnale − LO applicato. Verificare banda utile, Nyquist, compatibilità delle griglie GNSS e memoria in base a Fs effettiva. Se il valore differisce, applicare solo la politica esplicita del profilo. Rifiutare combinazioni incompatibili. Nessun ricampionamento automatico.
5. Distinguere banda analogica, filtri baseband ammessi e FIR programmabile eventualmente supportato. Documentare unità, valori predefiniti e ritardo di gruppo dove noto. Un cambio di Fs, LO o filtro richiede riapertura e nuova epoca nella prima versione. Bias tee e alimentazione antenna restano opzioni esplicite.

### Guadagni

Estendere [calibration.c](../../src/frontend/calibration.c) e il [contratto ADC](CALIBRATION_DC.md). Offrire manuale, AGC nativo quando disponibile e calibrazione RX a ricevitore fermo. Restituire una proposta motivata, applicabile solo allo stesso dispositivo e profilo. Preservare i valori precedenti in caso di rifiuto, annullamento o errore.

- **HackRF** conserva la mappatura per RFIC, i passi LNA/VGA e lo stato dell'amplificatore. **RTL-SDR** usa la lista reale in decimi di dB e l'IF dell'E4000 dove previsto. **bladeRF** interroga intervallo e passo dopo la sintonia.
- **Pluto** richiede la parte mancante. Oggi `NgFrontendCapabilities` rifiuta la richiesta, la GUI disabilita la calibrazione e l'adattatore imposta `slow_attack` e banda pari a Fs. Leggere le modalità disponibili, gestire `manual` e `hardwaregain` con limiti verificabili, rispettare la banda richiesta e rileggere i valori. Coordinare [config.c](../../src/config/config.c), [frontend.c](../../src/frontend/frontend.c) e [app.js](../../web/app.js). Provare il salvataggio e il caricamento dei vecchi INI.
- Mantenere assestamento e tre osservazioni da 32.768 coppie native per candidato. Invalidare osservazioni discontinue. Misurare clipping prima della centratura e statistiche su copie locali. I criteri di carico ADC attuali restano invariati. Una taratura in dBm richiede una misura esterna.
- **TX** ha controlli e tabelle propri per guadagno o attenuazione e livello digitale. Separare dB, dBFS e dBm. Per una calibrazione assoluta salvare seriale, frequenza, filtro, percorso, strumento, incertezza e data della misura. Non riutilizzare i valori RX come potenza TX.

### Ricezione e trasferimenti

- Separare byte del trasferimento SDK, numero di richieste pendenti, capacità nativa in coppie, capacità comune e finestra GNSS. Tradurre i vecchi valori negli stessi default. Stimare memoria totale e margine in millisecondi per coda e per sessione, inclusi allineamento e buffer privati. Conservare la protezione da 512 MiB del piano RX.
- Per callback con memoria a prestito, provare una copia in un blocco preallocato per trasferimento e una coda di descrittori. Spezzare in viste nel lettore con rilascio dopo l'ultima vista. Conservare ordine, indici, timestamp, primo gap e politica di overflow anche con capacità parziale. Valutare esplicitamente la latenza del blocco grande.
- Per letture sincrone confrontare la scrittura in memoria di EVO con il percorso corrente. Misurare una prenotazione dello slot, riempimento fuori mutex e pubblicazione atomica o annullamento. Nessuno slot in scrittura può essere letto o riutilizzato. Mantenere un solo prestito attivo per lettore.
- Provare a evitare il passaggio nell'assemblatore per una finestra intera già allineata con bypass e nessun residuo. Mantenere il ring centrale e le finestre immutabili. Non unire intervalli separati da un gap. Accettare una modifica alla volta dopo confronto con il percorso originale.
- Per Pluto confrontare `refill` diretto, lettore dedicato con coda e conversione a blocchi. Verificare segno, shift, ordine dei canali, endian e stride contro `iio_channel_convert`. Prevedere una cancellazione che sblocchi il lettore **prima** del join e distruggere il buffer solo a operazioni concluse. [API libiio 0.26](https://raw.githubusercontent.com/analogdevicesinc/libiio/v0.26/iio.h).

### Trasmissione per il generatore

Conservare il [primo loopback digitale](GENERATORE_GNSS_VALIDAZIONE.md) e i processi separati. Testare il trasporto anche prima della sintesi GNSS con sequenze I/Q deterministiche. L'uscita di laboratorio è disabilitata per default e si qualifica separatamente su banco schermato e collegamento condotto con attenuazione adeguata.

```text
generatore → conversione finale → coda TX dedicata → adattatore di uscita
                                                       ├─ file o IPC locale → ingresso virtuale RX
                                                       └─ worker SDK o callback → SDR selezionata
```

- Nuovo contratto di uscita indipendente, con operazioni `open / reserve / commit / cancel / start / drain / abort / stats / destroy`. Ogni blocco ha sessione, epoca, indice assoluto, conteggio in coppie, formato, frequenza e dominio temporale. Il produttore possiede lo slot fino a commit. Il consumatore lo libera solo dopo la copia o il completamento previsto dallo SDK.
- Precaricare la coda prima di avviare il dispositivo. Dimensionare il minimo dai dati richiesti all'avvio e dal ritardo massimo misurato del produttore con margine. Il clock del dispositivo governa l'uscita live. A coda piena limitare l'attesa del produttore. Al primo underrun live arrestare, segnalare indice e motivo. Niente ripetizioni o zeri impliciti per coprire deficit.
- Distinguere coppie prodotte, accettate, consegnate allo SDK, confermate quando osservabili, scartate, padding e saturazioni. Separare fine normale con svuotamento e cancellazione immediata. Un ritorno positivo dello SDK da solo non certifica l'uscita RF.
- Quantizzare una volta con scala, arrotondamento e saturazione definiti. Verificare CI8 per HackRF, Q11 per bladeRF e allineamento DAC per Pluto. L'[esempio ADI](https://raw.githubusercontent.com/analogdevicesinc/libiio/v0.26/examples/ad9361-iiostream.c) colloca i 12 bit TX nei bit alti. Validare il layout esposto dalla singola unità.
- In [libhackrf v2026.01.3](https://raw.githubusercontent.com/greatscottgadgets/hackrf/v2026.01.3/host/libhackrf/src/hackrf.c) il riempimento iniziale può richiedere 16 × 262.144 byte nella build estesa, cioè 2.097.152 coppie. Un trasferimento corto può essere completato a multipli di 512 byte. Testare code corte, coda finale, flush e completamento. Se è richiesta durata esatta, rifiutare prima dello start le lunghezze non rappresentabili. Verificare gli equivalenti vincoli di fine burst bladeRF e push parziale IIO.

## 5. Windows, Linux e macOS

Mantenere una sola implementazione C per famiglia. Isolare la selezione degli header e il collegamento in [CMake](../../CMakeLists.txt), [HackRFProvider](../../cmake/HackRFProvider.cmake) e [MultiSdrProvider](../../cmake/MultiSdrProvider.cmake). Rendere disponibili in EVO codice proprio, versioni, hash, patch ripetibili, riferimenti alle licenze e test. Evitare percorsi assoluti o DLL copiate a mano nelle installazioni.

| Piattaforma | Stato e intervento |
|---|---|
| Windows | HackRF e bladeRF in AUTO cercano prima uno SDK installato. RTL in AUTO usa i sorgenti. Le patch di coda HackRF e RAW_IO RTL dipendono dal provider. Rendere deterministica la selezione di una sola libusb compatibile anche con libiio, verificando simboli e dipendenze del pacchetto pulito |
| Linux | AUTO può utilizzare librerie di sistema. Provare anche build da sorgenti fissate. Controllare permessi USB, disponibilità backend IIO USB, librerie caricate e simboli effettivi. Le patch WinUSB restano specifiche di Windows |
| macOS | Verificare target e dipendenze della stessa architettura, percorsi dylib e rpath del pacchetto installato. Provare Apple Silicon e, dove disponibile, Intel. Registrare separatamente gli esiti |

Pluto oggi è opzionale con `NGENE_WITH_PLUTO`, ricerca di `iio.h` e libreria esterna 0.x. Estendere [preset](../../CMakePresets.json), [build.cmake](../../build.cmake), elenco dispositivi compilati e verifica del pacchetto. Mantenere build solo replay e MultiSDR esistenti. Aggiungere una variante esplicita con Pluto. Verificare mediante compilazione e link le API realmente usate, comprese quelle opzionali TX. Una richiesta esplicita non soddisfatta deve produrre un errore chiaro.

## 6. Sequenza di lavoro per Sol

Ogni riga è una consegna verificabile. L'ordine propone prima le correzioni che non dipendono da una SDR. Le prove RX per dispositivo e l'uscita digitale possono avanzare indipendentemente una volta stabiliti i contratti.

| ID | Dipende da | Lavoro e criterio di chiusura |
|---|---|---|
| S0 · continuità | — | Riprodurre i tre casi della [nota di verifica](validation/EVO_SDR_RX_2026-12-17.md) in `tests/test_frontend_stream.c`. Correggere solo l'accumulo in `common.c`. Conservare l'ignoto, sommare esattamente i noti, separare le epoche, verificare overflow aritmetico e più scarti consecutivi. Nessun cambiamento a `stop` e replay |
| S1 · osservabilità | S0 | Distinguere le code in statistiche, API e registrazioni mantenendo il totale compatibile. Provare rallentamenti separati del callback, lettore, ricevitore e disco. Il primo stadio in errore deve essere identificabile senza contare due volte la perdita |
| S2 · sessioni e build | S0 | Creare il target e la descrizione delle capacità. Compilare i quattro adattatori insieme, uno alla volta e solo replay. Simulare due unità, seriali ambigui e conflitti tra calibrazione, RX e TX. Un errore parziale libera solo le risorse della sessione interessata |
| S3 · RX e configurazione | S1, S2 | Prima Pluto e RTL per verificare refill e raffiche. Poi HackRF con 4/16 trasferimenti e bladeRF con timestamp. Aggiungere fixture libiio, controlli manuali, calibrazione e round-trip dei profili. Conservare il percorso precedente finché il confronto A/B non dimostra il vantaggio |
| S4 · uscita digitale | S2 | Coda TX, file, destinazione simulata ed ingresso virtuale separato. Confrontare sequenza e hash col riferimento dopo quantizzazione. Verificare contropressione, disconnessione, fine, annullamento e primo underrun. Nessun SDK necessario per questa prova |
| S5 · uscite native | S1, S4 | Implementare un adattatore alla volta, prima bladeRF, poi HackRF e Pluto. RTL rifiuta sempre TX. Per ognuno eseguire mock ABI, verifica di formato, timeout, coda finale, drain e abort. Qualificare fisicamente solo sul banco dedicato |
| S6 · concorrenza e qualifica | S3, S5 | Provare due RX distinti, RX e TX su dispositivi diversi e solo infine duplex sulla stessa unità compatibile. Arresto o scollegamento di uno lascia l'altro operativo. Pubblicare matrice dispositivo × sistema × direzione × profilo con i limiti osservati |

### Criteri proposti per decidere se adottare le ottimizzazioni

- **Correttezza.** Sorgente deterministica numerata, formati estremi e code parziali, wrap, gap noti/ignoti, nuova epoca, sovraccarico e stop durante I/O. Zero differenze inattese di valori, ordine, metadati e file. Nessuna sovrascrittura di dati in uso. Verificare i conti a code ferme per stadio, separando accettati, consegnati, pendenti e scartati. I campioni mancanti a monte restano distinti.
- **Prestazioni.** Confrontare SDK diretto, ingresso EVO senza GNSS, GNSS, GNSS con registrazione e monitor. Usare stesso profilo, porta, SDK, firmware e carico. Proposta iniziale di tre prove da 120 s per variante e 30 minuti sul profilo candidato. Misurare coppie/s, CPU per milione di coppie, byte copiati, memoria, occupazione, tempi p50/p99/p99,9 e massimo di servizio, attesa e arresto. Per la TX confrontare anche il minimo della coda.
- **Esito.** Ai rate dichiarati richiedere zero perdite osservabili e nessun underrun inatteso. Iniettare ritardi di 5, 20, 50, 80 e 350 ms e verificare assorbimento oppure errore coerente col margine. Adottare solo cambiamenti che migliorano CPU, latenza o tolleranza agli stalli oltre la variabilità delle ripetizioni, senza regressioni di continuità e precisione. Se il flusso medio è insufficiente, escludere il profilo dalla matrice qualificata.
- **Limite della prova.** Senza contatore hardware, usare una sequenza nota indipendente o un riferimento esterno per qualificare la continuità fisica. Riportare altrimenti “perdita hardware non osservabile”. Per TX verificare separatamente il segnale ricevuto sul banco. I test sintetici, il replay e il numero di fix non attestano prestazioni RF o accuratezza di posizione.
- **Consegna.** Per ogni incremento registrare revisione, sistema, architettura, dipendenze, firmware, profilo, comandi, dati e prove mancanti. Verificare i tre sistemi sulla stessa revisione. Mantenere i banchi sperimentali in `development/profiling/` fuori dalla build operativa. Ripristinare la build ordinaria e controllare il layout C. Se una variante fallisce, conservare il percorso qualificato e documentare il limite senza ripiegamenti silenziosi.

### Primo incarico da passare a Sol

> Lavora esclusivamente in `nav-ngene-evo`. Leggi `AGENTS.md`, i documenti correnti e la nota di verifica. Inizia da S0. Fai fallire il test sul caso noto e su quello di durata ignota, quindi correggi la propagazione del gap nel lettore comune. Usa barriere deterministiche. Verifica più scarti, cambio di epoca, arresto, registrazione e replay. Consegna diff, prove prima/dopo e controlli pendenti. Mantieni intatti SDK, soglie, ricerca coarse, raffinamenti Doppler e codice, conferma M-su-N, tracking e PVT. Prosegui con gli incrementi successivi mantenendoli separati e indicando quali richiedono hardware.
