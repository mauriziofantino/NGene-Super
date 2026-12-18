# Generatore GNSS digitale di EVO · proposta di prima demo

**Stato al 10 dicembre 2026.** Studio sul codice EVO `b202582`, per approvazione prima dello sviluppo. La prima demo proposta deve portare un ricevitore avviato in Cold dal primo campione a osservabili e fix verificabili, in uno scenario di posizione e tempo noti. Il generatore deve alimentarlo in streaming anche senza creare un file I/Q completo. L'esito sul real-time dipende dalla piattaforma e resta da misurare. Il [piano di validazione e milestone](GENERATORE_GNSS_VALIDAZIONE.md) definisce come decidere se la demo ha raggiunto questi obiettivi.

## Base software e inventario di riuso

Oggi una sorgente nativa o FILE consegna viste di campioni al front-end comune. Condizionamento, assemblaggio delle finestre e ring alimentano un singolo consumatore logico. I canali ricevono la stessa finestra. Il banco collega acquisizione, tracking, decodifica, osservabili e PVT. Recorder e diagnostica hanno code o spazi di lavoro propri. Il servizio gestisce una sorgente attiva. Il workspace grafico *Signal Generator* è già presente come area indisponibile. I target CMake esistenti consentono di collegare DSP e Navigation indipendentemente dal controller e dagli SDK dei dispositivi. [Target effettivi](../../CMakeLists.txt) · [Architettura RX](ARCHITECTURE.md) · [Workspace](WEB_WORKSPACES.md).

| Componente e sorgente | Dipendenza e uso proposto | Limite o rischio da verificare |
| --- | --- | --- |
| Identità satellite/segnale, [channel.h](../../include/ngene/channel.h), [channel.c](../../src/receiver/core/channel.c) | Base. Riutilizzare le corrispondenze RX per GPS, Galileo e BeiDou al confine del loopback. Nel formato scenario usare sistema, SVID, segnale e componente espliciti. | Il conteggio delle tre costellazioni e i limiti PRN dimensionano tabelle RX. Ampliare quell'enum per descrivere scenari futuri cambierebbe il contratto del ricevitore. |
| GPS L1 C/A, [gps_ca.c](../../src/common/dsp/gps_ca.c) | DSP + Base. Riuso diretto di `NgGpsCaGenerate` per PRN 1–32 e del generatore campionato con fase persistente. | Convenzione di segno dei chip, fase fra blocchi, velocità del codice e allineamento al bit da verificare con vettori ICD esterni. |
| [GPS L1C](../../src/common/dsp/gps_l1c.c), [BeiDou B1C](../../src/common/dsp/beidou_b1c.c), [repliche Galileo](../../src/receiver/acquisition/galileo.c) | I primi due espongono primitive DSP per componenti del segnale. Le tabelle E1-B sono private dell'acquisizione. Valutare accesso di sola lettura solo quando si implementa Galileo. | La replica RX o una componente pilota da sola non rappresenta un segnale trasmesso completo. Validare modulazione, potenze relative, codici secondari e messaggi per ciascun segnale. |
| Orbite e clock, [broadcast.h](../../include/ngene/broadcast.h), [pvt.c](../../src/receiver/navigation/pvt.c) | Navigation + Base e matematica. `NgPvtSatellite` offre posizione/velocità ECEF, clock e drift all'epoca di trasmissione per la prima demo. Usare un record coerente benché la struttura contenga anche campi del decoder. | Verificare relatività, ritardo di gruppo e rotazione terrestre con convenzioni esplicite. Il wrapper usa il percorso GPS C/A. Non assumerlo universale per altri segnali o per orbite GLONASS. |
| Dati orbitali e tempo, [importatore RINEX](../../scripts/import-gnss-navigation.py), [assistance.c](../../src/receiver/tracking/assistance.c) | Lo script offline sa leggere determinati record RINEX 3/4. Riusare parsing e conversioni verificabili in preparazione. Modello scenario con settimana estesa, scala ed epoca esplicite. | Il merge Warm filtra rispetto a una data e conserva il record recente. Per un intervallo simulato servono storico degli issue, passaggi di validità e campi necessari all'encoder. Il file di cache RX è insufficiente come archivio di scenario. |
| Messaggi di navigazione, [broadcast.c](../../src/receiver/navigation/broadcast.c), [navigation.c](../../src/receiver/navigation/navigation.c), [test LNAV](../../tests/test_navigation.c) | Parser, sincronizzazione e controllo di parità sono ottimi consumatori di prova. Il test codifica parole di fixture. Progettare il piccolo encoder LNAV della demo con calendario e campi dichiarati. | Un decoder o una parola di fixture non costituiscono un servizio di generazione di messaggi. Occorrono TOW, parità concatenata, dati orbita/clock congruenti con la geometria e politica per pagine accessorie. |
| Coordinate e atmosfera, [pvt.c](../../src/receiver/navigation/pvt.c), [NeQuick-G](../../src/receiver/navigation/nequick_e1.c), [BDGIM](../../src/receiver/navigation/bdgim.c) | Geodetica, Klobuchar GPS e Hopfield sono interni al PVT. Estrarre solo funzioni matematiche necessarie, con test RX prima/dopo. NeQuick-G e BDGIM candidati per estensioni. | Stesse equazioni a entrambe le estremità possono cancellare un errore. Verificare in isolamento segni, quote, unità e limiti di validità. |
| Oscillatore, [nco.c](../../src/common/dsp/nco.c), [nco.h](../../include/ngene/dsp/nco.h) | DSP. Tabella immutabile e stato di fase Q64 per componente. Verificare la rotazione complessa prima del riuso. | L'API ruota con esponente negativo per il mixer RX. Un Doppler invertito può sembrare un problema di tracking. Verificare con tono analitico positivo e negativo. |
| Formati, [types.h](../../include/ngene/types.h), [format.c](../../src/common/stream/format.c), [convert.c](../../src/common/stream/convert.c) | Base. Riuso diretto delle descrizioni CI8/CI16, conteggi in coppie complesse e viste native. Sommare ad alta precisione e quantizzare una volta all'uscita. | Dichiarare scala, ordine I/Q, endian su disco, IF, saturazioni e conversione CU8 dove pertinente. Una scrittura per componente non implica una politica di clipping o di normalizzazione corretta. |
| SIMD e ricerca, [search.c](../../src/common/dsp/search.c), [back-end](../../src/common/dsp/sample_backend.c), [repliche](../../src/common/dsp/tracking_replica.c) | Confrontare kernel utilizzabili con un riferimento scalare. Lasciare PCPS, correlazioni, soglie, tracking e solver nei rispettivi moduli RX. FFT/PSD utili alla misura del segnale. | Un kernel che calcola somme o correlazioni RX non genera una forma d'onda. Nessun vantaggio SIMD presunto, verificare resti, allineamento, arrotondamento e piattaforma. |
| Buffer e OS, [ring.c](../../src/common/stream/ring.c), [frontend.h](../../include/ngene/frontend.h), [platform.c](../../src/common/platform/platform.c) | Riuso dei contratti di lease e dei servizi temporali e thread. Ring SPSC in memoria utilizzabile dove proprietà e durata coincidono. | Puntatori, lease e oggetti di sincronizzazione interni non sono un protocollo IPC. Serve framing e ownership distinti al confine tra processi. |
| Replay, registrazione e strumenti, [file.c](../../src/common/frontend/file.c), [metadata.c](../../src/common/recording/metadata.c), [benchmark tracking](../../benchmarks/tracking/README.md), [profiling](../../development/profiling) | Core legge raw + sidecar. Conservare il formato EVO per confronto A/B. Riusare metodi di misura, test e script fuori dal main. | Il lettore FILE tratta il file come coppie contigue. Il sidecar da solo non ricrea lacune interne. Per la demo un gap di trasporto invalida il run. |
| UI e controllo, [workspace.js](../../web/workspace.js), [mappa PVT](../../web/pvt-map.js), [control.c](../../src/service/control/control.c) | Riuso della navigazione web e delle convenzioni di stato. Scenario editor separato dalla traccia PVT misurata. | La mappa RX usa tile online. Il thread HTTP non deve possedere campioni né imporre il ritmo al generatore. |

La cache NGNAV1 conserva orbita, clock, riferimenti temporali, issue, salute e coefficienti ionosferici gia decodificati. Puo alimentare la geometria dello scenario se epoca e copertura risultano valide. La sequenza di parole, pagine e simboli richiede trame conservate con riferimenti temporali oppure un encoder con i campi richiesti dal segnale. La cache Warm rimane un ingresso di sola lettura per lo scenario.

## Riscontro sul riferimento GNSS-SDR-SIM

È stata esaminata in sola lettura la copia del workspace, base `c6aa2dd`. In `gpssim.c` la CLI combina epoca, file di navigazione, scelta GPS/Galileo, frequenza di campionamento, formato e posizione statica o moto. `readUserMotion`, `readUserMotionLLH` e `readNmeaGGA` accettano rispettivamente tracce ECEF, geodetiche e messaggi GGA. La simulazione percorre la traiettoria a 10 Hz. Nel ciclo su `iumd` accumula campioni per 0,1 s e li scrive su file o stdout. L'uscita incrementale rende possibile un consumatore digitale, ma non documenta deadline rispettate o il comportamento di un ricevitore concorrente.

Il planner in `tools/route_planner.html` permette di spostare waypoint, scegliere velocità e quota, importare GPX/KML/GeoJSON, salvare GeoJSON ed esportare il moto campionato. `tools/route_core.js` calcola percorso, velocità e campioni. `tools/route2motion.py` offre un percorso CLI. Tile OSM e servizi opzionali per il terreno dipendono dalla rete. Sono previste quote inserite localmente e una conversione EGM96. Una traccia già campionata perde decisioni editoriali come le soste se si conserva il solo CSV. Per EVO conviene salvare lo scenario sorgente, le sue risorse e la traiettoria risolta. L'interfaccia del riferimento è un confronto funzionale. I suoi player e il suo ciclo di 100 ms non entrano nella demo.


### Dal riferimento funzionale al generatore EVO

Il ciclo offline in gpssim.c assegna canali visibili con allocateChannel,
usa computeRangeSys e computeCodePhase per aggiornare distanza e frequenze
a passi di 0,1 s, genera i messaggi GPS e Galileo con funzioni distinte
e infine accumula e quantizza i contributi prima di fwrite. La cadenza
della geometria è già distinta da quella dei campioni nel riferimento.
EVO può mantenere questa distinzione con una cadenza misurata sul proprio
modello di errore e consegnare I/Q direttamente alla destinazione digitale.

Il perimetro del generatore comprende GPS L1 C/A, Galileo E1 e BeiDou B1C.
GPS resta il primo caso per collaudare il percorso end-to-end. Galileo
richiede le componenti E1-B/E1-C, I/NAV e GST. Per BeiDou, riusare i
generatori di codice e le primitive B1C data/pilot già disponibili
in DSP. Il backend deve ancora costruire i messaggi B-CNAV1 e
qualificare BDT, clock e modulazione per componente. Il motore comune
gestisce somma e consegna, con stato, modulazione e messaggio per segnale.

## Streaming e precalcolo opzionale

GNSS-SDR-SIM è un esempio di produzione offline di I/Q per un replay
successivo. Nella demo EVO il destinatario digitale riceve i blocchi
man mano che vengono sintetizzati. Il file rimane un'opzione di collaudo.

La prima prova calcola gli stati orbitali durante lo streaming, a una cadenza distinta dal campionamento. Se il margine misurato è insufficiente, si può abilitare il precalcolo. In quel caso il generatore passa da **Preparazione** a **Pronto** dopo aver validato le
risorse e preparato traiettoria, stati orbitali e clock alle epoche
necessarie, intervalli di visibilità e calendario dei messaggi. Se
cambiano scenario o input, la preparazione precedente perde validità.
Lo start dello streaming è abilitato solo per lo scenario pronto.
Un errore di preparazione lascia lo start indisponibile. Il manifest
registra durata del preprocessing e memoria occupata.

La sintesi percorre i segmenti preparati e conserva lo stato di codice
e portante fra blocchi. Il passo di preparazione si sceglie in base
all'errore massimo verificato di ritardo, Doppler e fase sulla traiettoria.
Verificare anche la continuità ai cambi di segmento e di issue orbitale.


## Architettura proposta e modalità

```mermaid
flowchart LR
  UI[Editor o CLI] --> S[Scenario versionato]
  NAV[Archivio NAV immutabile] --> P[Preparazione e convalida]
  S --> P
  P --> G[Processo generatore digitale]
  DSP[Librerie EVO Base DSP Navigation] --> G
  DSP --> RX[Processo EVO RX]
  G --> IQ[Blocchi I/Q indicizzati]
  IQ --> V[Trasporto locale e sorgente virtuale RX]
  V --> RX
  IQ --> F[Raw e sidecar opzionali]
  P --> T[Traiettoria e dati di riferimento]
  G --> T
  F --> X[Ricevitore indipendente]
  RX --> A[Confronto per epoca]
  T --> A
  X --> A
```

**Receiver only** conserva il servizio e la sorgente RX usuali. **Digital simulation** alimenta una destinazione digitale scelta esplicitamente. **Digital loopback** usa una sorgente virtuale nel processo RX. **Offline validation** produce lo stesso stream senza pacing, con metadata e file di riferimento separati. **Laboratory hardware validation** è una fase futura e richiede una decisione distinta. SiGe rimane esclusivamente RX.

```mermaid
sequenceDiagram
  participant P as Preparazione
  participant G as Generatore
  participant L as Trasporto locale
  participant R as Front-end virtuale RX
  P->>G: Scenario validato, orbite, messaggi, seed
  G->>L: Descrittore immutabile di sessione
  L->>R: Negoziazione formato e capacità
  loop Fino alla durata richiesta
    G->>L: Epoca, indice iniziale, conteggio, payload
    L->>R: Blocco completo in ordine
    R->>R: Acquire, finestre comuni, release
  end
  G->>L: Fine con conteggio cumulativo
  L->>R: Fine o errore distinto
```

Generatore e RX come eseguibili separati nello stesso progetto C11 isolano profili, arresti e tempi di vita. Il generatore collega i target condivisi. Un'istanza del ricevitore mantiene un solo ingresso. Primo candidato per l'IPC: pipe locale con convenzione di framing versionata, letture parziali ricomposte, endian definito, sessione, formato, sample rate, IF, indice assoluto e quantità di coppie. Confrontare memoria condivisa solo se il costo delle copie è misurabile. Un collegamento in-process con ring ridurrebbe le copie, ma accoppierebbe scheduler, arresti e regressioni. Il file con sidecar resta il controllo più semplice per isolare gli errori.

Il produttore possiede lo slab fino all'accettazione del trasporto. Il lettore virtuale espone un lease immutabile fino al release. Banda e capienza sono negoziate all'avvio. In modalità senza pacing un consumatore lento può applicare contropressione. In tempo reale si registra la prima deadline mancata e si interrompe con indice e motivo al primo underrun/overrun. Un'interruzione simulata di un satellite conserva il flusso di campioni. Riavvio e cancellazione chiudono entrambi gli estremi e producono un nuovo identificativo di sessione. Il ricevitore accede solo a I/Q e descrittore di campionamento. Posizione vera, pseudorange attesi e messaggi di riferimento vanno esclusivamente al verificatore.

**Front-end.** L'attuale `TNgFrontendOps` gestisce start, acquire, release, stop, stats e destroy. Gli adattatori operativi di EVO sono sorgenti RX anche quando l'hardware supporta altre direzioni. Proposta: descrittori distinti per sorgente e destinazione, con direzione, formati, rate, dominio di clock, tipo virtuale/fisico, seriale e duplex effettivamente supportato dal driver. Una destinazione digitale richiede apertura, consegna, drain/fine e abort. Evitare di aggiungere callback di uscita obbligatorie agli adattatori RX. Per eventuali dispositivi distinti riservare le risorse per identità e direzione, rifiutare conflitti e registrare i clock separati. Un'apparente coincidenza del rate nominale non dimostra sincronismo.

## Scenario, tempo e interfaccia geografica

Proposta di contratto JSON UTF-8 v1 leggibile da CLI, UI e test. Ogni run conserva il manifest risolto, la versione dell'implementazione e gli hash delle risorse. Campi minimi:

| Gruppo | Contenuto, unità e validazione |
| --- | --- |
| Identificazione e navigazione | Versione schema, ID, dataset NAV locale con digest, intervallo coperto, provenienza, eventuale tabella delle conversioni temporali. Rifiutare dati mancanti, non sani o incoerenti per il profilo richiesto. |
| Tempo | Epoca con scala esplicita, settimana estesa e secondi della settimana se GNSS, durata e rate in coppie/s. L'indice intero n identifica il campione a t₀ + n/Fs. Validare rollover, frazione finale e numero esatto di campioni. Il clock monotono del computer serve al pacing e alle misure. |
| Utente | Statico WGS84 con latitudine/longitudine in gradi e altezza ellissoidica in metri. Per dinamico, waypoint temporizzati o posizione e velocità ECEF, tempi relativi crescenti, soste esplicite, interpolazione dichiarata con velocità continua nei tratti di moto. Rifiutare salti non dichiarati e velocità incompatibili. |
| Segnali e ambiente | Lista di sistemi, segnali, componenti, selezione satelliti, maschera di elevazione, clock/bias, modello iono/tropo, profilo C/N0 in dB-Hz, rumore, eventi per satellite, seed e algoritmo pseudo-casuale versionati. Ogni default viene materializzato nel manifest. |
| Campionamento e destinazione | Fs, banda rappresentata, IF digitale, ordine e scala I/Q, formato, politica di quantizzazione, dimensioni di blocco/coda, modalità e destinazione digitale. Verificare banda e margine dal clipping prima del run. |

Un primo editor può offrire coordinate manuali, altezza e riepilogo di epoca, durata e satelliti anche offline. La mappa successiva aggiunge selezione puntuale, aggiunta/spostamento/rimozione e riordino di waypoint, velocità, quota, soste, lunghezza e durata ricalcolata. Senza tile resta disponibile il percorso su griglia locale e l'editing numerico. Prevedere sfondo opzionale locale con attribuzione e licenza compatibili. Il documento scenario conserva tutte le opzioni anche dopo la riapertura. GeoJSON Point/LineString è un buon formato geometrico di scambio (ordine longitudine, latitudine). GPX è utile per tracce temporizzate, KML per percorsi e modalità di quota. In import chiedere o registrare datum verticale e fonte, soprattutto per quote ortometriche, relative al suolo o mancanti. Esportare con rapporto dei campi persi, preservare i metadati completi nel manifest. Collaudare equatore, alte latitudini e attraversamento dell'antimeridiano. [GeoJSON RFC 7946](https://www.rfc-editor.org/rfc/rfc7946.txt).

## Segnali, modelli e perimetro della demo

| Sistema e segnale candidato | Base disponibile in EVO RX/DSP | Generazione proposta e verifica necessaria |
| --- | --- | --- |
| GPS L1 C/A, LNAV | Codici persistenti, acquisizione, tracking, subframe, PVT | **Prima demo.** Un solo tipo di messaggio e clock di sistema. Verifica da I/Q a PVT con un secondo ricevitore. |
| GPS L1C, CNAV-2 | Repliche data/pilot/overlay e decoder | Dopo la demo. Encoder CNAV-2, modulazione, potenze e ritardi inter-segnale da qualificare. |
| Galileo E1-B/E1-C, I/NAV | E1-B e I/NAV lato RX | Primo candidato per provare il disaccoppiamento fra scale temporali, componenti data/pilot e messaggi. Dichiarare banda/CBOC e copertura E1-C prima di dichiarare supporto. |
| BeiDou B1C, B-CNAV1 | Primitive B1C, decodifica e PVT misto | Successivo. Validare BDT, classe orbitale, codici secondari, messaggi e bias per componente. |
| GLONASS L1OF | Richiede un modello dedicato nello scenario | Futuro. Frequenza per canale, tempo di sistema e propagazione dei vettori di stato richiedono un profilo distinto. |
| QZSS L1 C/A | Somiglianze con GPS, limiti PRN RX espliciti | Futuro. ICD e assegnazione codici dedicati, copertura e visibilità da scenario. |
| NavIC L5 SPS | Banda e scala da rappresentare esplicitamente | Futuro. Catena digitale per la banda richiesta, dati orbitali, codice e messaggio dedicati. |
| SBAS L1, EGNOS ove applicabile | Percorso GEO, codici e correzioni lato RX | Futuro. Timeline messaggi/correzioni coerente con i satelliti assistiti e area di servizio. |

Il descrittore di segnale associa componenti, frequenza o canale, scala temporale, modello orbitale e calendario dei messaggi. L'ammissione richiede un generatore verificato per quella combinazione. Un singolo stream complesso rappresenta una banda coperta dal suo campionamento. Per bande disgiunte l'architettura prevede più stream riferiti allo stesso tempo simulato.

**Demo proposta.** Scenario statico GPS con buona geometria e ridondanza (candidato: almeno sei satelliti sani visibili), durata sufficiente a ricevere subframe LNAV 1–3 e osservare una finestra di fix successivi. Epoca storica e RINEX congelati. Un percorso rettilineo con velocità nota esercita la dinamica come secondo caso. Configurazione CLI/file riutilizzabile offline. Primo formato CI8 a IF zero, rate iniziale di confronto 2,048 Mcoppie/s già misurato nel tracking EVO. Congelare anche la risposta di banda del front-end simulato. Il confronto con un riferimento a rate superiore quantifica l'effetto sul segnale campionato. Eseguire Cold con dati desunti dai bit del segnale. A-GNSS e posizione vera non alimentano il solver.

| Profilo | Richiesto e differibile | Controllo fisico |
| --- | --- | --- |
| Ideale, demo | Geometria al tempo di trasmissione, tempo di volo, rotazione terrestre, clock satellite, visibilità, moto statico/rettilineo. Atmosfera e rumore disattivabili esplicitamente. | Registrare per epoca posizione/velocità, geometria e bias separati. Derivata di distanza, Doppler, fase di codice, clock e bit devono riferirsi allo stesso evento di emissione. |
| Nominale, demo | Rumore bianco gaussiano complesso ripetibile, C/N0 dichiarato per satellite, risoluzione e clipping dichiarati. Caso GPS con Klobuchar e Hopfield commutabili, coefficienti trasmessi e condizioni documentate. | Misurare potenza e densità di rumore nella banda dichiarata prima e dopo quantizzazione. Verificare ritardo di gruppo del codice e segno ionosferico della fase portante separatamente. |
| Degradato | Primo test con una perdita temporanea di disponibilità o un gradino di C/N0 a campione noto. Successivi profili per maschera variabile, bias/drift del ricevitore, atmosfera variabile e multipath. | Confrontare scenario ideale e degradato cambiando un solo fattore. Confrontare tempi di perdita/riaggancio con l'evento. L'interruzione di tutti i campioni è una prova separata del trasporto. |

La verità di riferimento include il contributo di ogni termine. Per GPS il modello di codice usa distanza geometrica, clock RX meno clock SV in metri, ionosfera e troposfera. Occorre dichiarare dove entrano relatività, rotazione terrestre e TGD per applicarli una volta sola. Il generatore deve serializzare gli stessi valori broadcast quantizzati che usa per propagare il segnale nel profilo ideale. Nel nominale eventuali differenze fra verità fisica e dati trasmessi vanno dichiarate. Riferimenti iniziali per messaggi e modelli: [specifiche civili GPS e revisioni](https://www.gps.gov/interface-control-documents-icds-interface-specifications-iss) · [modello degli osservabili](https://gnss-sdr.org/docs/sp-blocks/observables/) · [modelli atmosferici di EVO](BEIDOU_PVT.md).
