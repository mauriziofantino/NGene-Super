# Avvio assistito di NGene EVO

| Modalità | Dati utilizzati |
| --- | --- |
| Cold | Parte via radio senza caricare la cache e senza connessioni ai provider. |
| Warm | Riusa l'ultima posizione e i dati broadcast validi nel profilo. Quando la rete è disponibile, aggiorna RINEX in background. Senza dati utili, procede via radio. |
| Assisted (A-GNSS) | Usa la stessa cache e gli stessi download RINEX di Warm. Attiva anche i provider NTRIP e SNTP abilitati. Se un provider non risponde, usa i dati validi disponibili e continua la ricezione via radio. |

In **Navigation & PVT**, impostare **Receiver start** e salvare il profilo.
I profili precedenti con `start_mode=hot` o `start_mode=hot_local` vengono migrati ad `assisted`.
La modalità è disponibile anche da CLI nella sezione `[navigation]`.
Il replay usa solo i dati della registrazione e non avvia il gestore.

## Primo fix e assistenza di acquisizione

Il modello è quello del posizionamento calcolato dal ricevitore descritto in
[3GPP TS 38.305 §8.1.1](https://www.etsi.org/deliver/etsi_ts/138300_138399/138305/15.10.00_60/ts_138305v151000p.pdf#page=32).
[3GPP TS 37.355 §6.5.2.2](https://www.etsi.org/deliver/etsi_ts/137300_137399/137355/17.03.00_60/ts_137355v170300p.pdf#page=134)
distingue tempo e posizione di riferimento con la relativa incertezza,
modello di navigazione e dati di acquisizione. EVO ricava questi dati dai
provider e dal ricevitore locale. LPP resta fuori dall'implementazione.
I limiti e il metodo numerico qui descritti sono scelte di EVO.

### Posizione e frequenza

Selezionare Warm o Assisted. Specificare
`assistance_latitude_deg`, `assistance_longitude_deg`, `assistance_height_m`
e `assistance_position_radius_m` nella sezione `[navigation]`. Il raggio
deve includere l'errore tridimensionale della posizione e l'eventuale movimento.
Un raggio nullo disabilita l'avvio anticipato basato su posizione manuale.
La posizione salvata senza raggio resta utile per ordinare i PRN.
Con `assistance_use_cached_position=true` il raggio si applica al centro
dell'ultimo fix qualificato. Warm richiede una misura entro due ore.
Assisted può usare un centro più vecchio per formulare un'ipotesi. Il raggio
deve coprire lo spostamento possibile dall'epoca del fix. Se l'antenna si è
spostata oltre il raggio, aggiornare il centro o disattivare il riuso.
Impostare anche una `assistance_doppler_hz` positiva per limitare il
Doppler. Il pannello provider indica quando il limite è a zero, quando
manca la posizione con raggio o quando mancano effemeridi valide.

Per GPS C/A e Galileo E1 la ricerca può estrapolare orbite sane fino a 72 ore
dalla registrazione, toe e toc. Il limite resta sotto mezza settimana.
Oltre la validità di navigazione, la finestra si amplia di 250 Hz per giorno
di estrapolazione. L'API separa `search_only_orbits` da `valid_orbits`.
Si tratta di una previsione per il primo tentativo. La griglia completa
rimane disponibile al successivo. Il limite di due ore di orbita e clock
rimane vincolante per il riuso in PVT e nelle finestre di fase.

In Assisted il primo gruppo di almeno tre PRN distinti con PLL, picco
verificato e almeno 100 ms integrati può ricentrare le finestre ancora
da esaminare. Il ricentraggio riabilita anche un tentativo Doppler ristretto
per i PRN senza conferma assistita. Gli aggiornamenti ordinari del provider
non riabilitano tentativi consumati. La maggioranza deve concordare entro 100 Hz dalla mediana
del Doppler misurato meno quello previsto. La correzione di ricerca
`search_offset_hz` dura fino al gap. La larghezza configurata rimane
invariata. I Doppler originali alimentano tracking e PVT.
Un nuovo import riordina subito i PRN ancora da assegnare nella scansione.

### Tempo di ricezione e primo fix

La soluzione convenzionale ha precedenza. Se manca, oppure in Assisted
un fix convenzionale usa esattamente il numero di osservazioni necessario
a risolvere le incognite, il ricevitore tenta
un fix provvisorio con codice GPS L1 C/A e Galileo E1 e con effemeridi valide.
Anche il fix provvisorio usa lo stimatore configurato. Kalman e Factor
graph valutano la singola epoca provvisoria con uno stato temporaneo.
La storia convenzionale resta riservata alle misure con tempo decodificato.
Prima di una HOW o di un TOW, Assisted può stimare anche l'epoca comune.
L'idea di stimare separatamente il tempo grossolano e il bias di codice
è discussa nella [letteratura sul posizionamento da snapshot](https://www.cambridge.org/core/journals/journal-of-navigation/article/mixedinteger-leastsquares-formulation-of-the-gnss-snapshot-positioning-problem/2F9861F4BF564868D325642D26792FB4).
Il periodo primario più lungo misurato definisce la griglia, 4 ms per E1
e 1 ms per C/A. Servono PLL e picco verificato. Il codice GPS è osservabile
anche prima del sincronismo dei bit. L'ora del modello dà un punto di
partenza. Una QR stima posizione, un bias per sistema e uno scarto di
tempo comune attraverso la velocità radiale e la deriva del clock satellite.
Serve ridondanza anche dopo questa incognita aggiuntiva, quindi almeno sei
satelliti per un sistema o sette per due. La correzione entro 2 s si arrotonda
a periodi interi comuni senza modificare le frazioni misurate. Si verifica
anche il GDOP del modello esteso, escludendo dal calcolo la varianza in secondi.

Durante l'avvio Assisted i tentativi avvengono ogni 200 ms. Prima di pubblicare
`coarse_time=true`, due soluzioni su campioni diversi a distanza di 0,1–1,5 s
devono concordare entro 20 ms di tempo trascorso e 25 m di spostamento
rispetto alla velocità Doppler. La prima etichetta RF risolve lo scarto
comune della prima serie di interi. Le altre verificano i singoli canali.
Una posizione con tempo stimato rimane provvisoria.

La prima coppia TLM/HOW con parità e identificativo coerenti fornisce
il tempo al termine della seconda parola, 4,8 s prima del TOW annunciato.
Il decoder continua a richiedere dieci parole per dichiarare valido il TOW.
Una parità errata revoca la HOW provvisoria. Il riferimento nominale del solver
resta il tempo di trasmissione più recente più 70 ms.

Per ogni canale il modello di range con clock satellite e rotazione terrestre
seleziona solo il numero intero di periodi. La fase e il rate restano quelli
misurati, riferiti allo stesso campione. Lo scarto rispetto al periodo scelto
deve rientrare nel margine di due raggi più 1 km e, sommato al margine, restare
sotto mezzo periodo. Il candidato richiede ridondanza, velocità risolta, GDOP
al massimo 10, RMS dei residui al massimo 15 m e posizione entro il raggio.
Sono criteri ingegneristici per l'avvio provvisorio. La qualifica statistica
dell'integrità rimane aperta.

Il fix provvisorio non aggiorna la posizione in cache o la storia dei filtri.
Il controllo successivo confronta i periodi integrati con il TOW ricevuto
sulla stessa assegnazione. Un disaccordo blocca il percorso rapido fino a una
soluzione convenzionale ridondante con Doppler e DOP disponibili. La perdita
del tracking annulla le verifiche pendenti del canale senza contare una
conferma. Un gap cancella l'intera storia degli interi. In presenza di un fix
convenzionale senza ridondanza, la soluzione provvisoria lo sostituisce
solo se aggiunge misure di codice e supera tutte le verifiche di geometria,
residui, Doppler e posizione. Il tentativo conserva il fix convenzionale
quando le misure aggiuntive sono insufficienti.
L'API espone `provisional_codes`, `confirmed_codes` e `rejected_codes` per epoca.
Il residuo di codice per satellite `code_residual_m` precede i filtri temporali.
`ionosphere_m` e `troposphere_m` indicano i metri sottratti a ogni riga
nell'ultima iterazione. Lo skyplot visualizza questi valori al passaggio
del puntatore. Il valore zero può indicare modello assente o disabilitato.
L'età dei coefficienti si verifica separatamente dall'età dell'orbita.

`code_qualified` richiede un fix convenzionale, ridondanza, GDOP positivo
fino a 10, RMS dei residui fino a 15 m e assenza di contraddizioni.
Solo questi fix aggiornano la posizione di assistenza. Per riusare il clock
serve anche Doppler valido. Nei 3,1 s dopo un fix qualificato con velocità,
uno spostamento ECEF che differisce di oltre 100 m dall'integrale trapezoidale
della velocità Doppler attiva `motion_inconsistent`. L'API conserva il
risultato grezzo, la mappa interrompe la traccia e il fix è degradato.
Il controllo si azzera al gap e non può qualificare da solo il primo fix.
I limiti sono controlli ingegneristici da verificare su traiettorie dinamiche.

Per un'interruzione breve dopo una soluzione convenzionale ridondante, la
propagazione di bias e deriva sul contatore di campioni può fornire un nuovo
riferimento fino a 2,5 s. Il margine di posizione usato è 1 km più 500 m/s
per il tempo trascorso. Questo percorso usa il clock convenzionale precedente.

In Assisted il worker interroga SNTP prima dei trasferimenti di navigazione.
Il ricevitore parte con il riferimento locale e acquisisce la risposta
durante l'aggiornamento periodico. Il riferimento corregge
l'UTC interno. La HackRF pubblica la dimensione del primo trasferimento e
l'intervallo monotono tra richiesta RX e primo callback con
`first_transfer_samples` e `first_transfer_seconds`. Questo intervallo include
il riempimento del buffer, il trasporto e lo scheduling. La sola latenza USB
e l'UTC del primo campione rimangono sconosciuti.

[Prove di avvio, integrità e replay](validation/TTFF_HACKRF_2026-12-12.md).

## Acquisizione assistita via SUPL/LPP

La modalità Assisted attuale costruisce le finestre da orbite e posizione
locale. Il profilo provider gestisce RINEX, NTRIP/RTCM e SNTP. Un download
riuscito può alimentare il PVT via effemeridi anche in assenza di una
restrizione di acquisizione confermata.

Per interoperare con un server di posizionamento, il provider deve aprire
una sessione SUPL autenticata con TLS e gestire ULP e LPP. In modalità
UE-based il PVT è calcolato in EVO. La richiesta LPP deve specificare i
segnali attivi e chiedere tempo e posizione di riferimento, modello di
navigazione e `GNSS-AcquisitionAssistance`. Quest'ultimo porta Doppler,
fase di codice e incertezze per satellite all'epoca di `GNSS-ReferenceTime`.
La finestra Doppler applicata al campione deve includere anche l'errore
dell'oscillatore locale. La finestra di codice è utilizzabile solo se
l'incertezza dopo la conversione da tempo GNSS a indice del campione è
abbastanza piccola. Il tempo del PC e il tempo di arrivo di un buffer USB
della HackRF non forniscono quella conversione a precisione di codice.
[3GPP TS 37.355 §6.5.2.2](https://www.etsi.org/deliver/etsi_ts/137300_137399/137355/17.08.00_60/ts_137355v170800p.pdf#page=174) ·
[OMA SUPL ULP 2.0.5](https://www.openmobilealliance.org/release/SUPL/V2_0_5-20191028-A/OMA-TS-ULP-V2_0_5-20191028-A.pdf)

La verifica di interoperabilità richiede un SLP autorizzato per il
ricevitore e una risposta che contenga i campi di acquisizione richiesti.
La verifica sul ricevitore deve misurare primo lock, primo fix provvisorio
e primo fix convenzionale qualificato, su più coppie Cold/Assisted a parità
di profilo, con le finestre effettivamente applicate registrate per PRN.
La conferma blu riguarda solo una ricerca ristretta che ha superato la
conferma RF.

## Provider

Aprire **Navigation & PVT → Navigation data servers** per leggere, modificare e salvare
la configurazione JSON del profilo e leggere lo stato di ciascun provider. La
stessa configurazione può essere scritta direttamente in
`assistance-providers.json`, nella directory di `--output-dir`. Il processo
rilegge il file durante una sessione Warm o Assisted. Con un profilo senza
configurazione specifica, la sola fonte attiva è il [feed RINEX pubblico IGS/BKG](https://igs.bkg.bund.de/ntrip/about),
prodotto mobile `brdc_last.rnx.Z` via HTTPS. Gli esempi DLR, NTRIP, archivio
locale e SNTP restano disabilitati. Una lista di provider vuota consente di
usare la cache senza contattare server. I nomi sono univoci e il massimo è
otto. Il worker controlla il profilo ogni 2 s, compatibilmente con le operazioni
in corso. Il feed BKG predefinito viene aggiornato ogni 900 s. Dopo un errore
il worker riprova dopo il minore tra 60 s e l'intervallo configurato.
L'esempio DLR usa `day_offset=-1` per il giorno UTC concluso. Cambia la
data nell'URL. I limiti di validità dei record restano invariati e l'archivio
può essere già scaduto per il ricevitore live.

### Dove trovare i dati e come verificarne l'uso

La directory è `captures/` salvo diversa impostazione di `--output-dir`.
La ricezione live salva `navigation-cache.txt` alla chiusura quando sono cambiati
i dati. Contiene orbite e posizione qualificata. Il worker decodifica in memoria,
aggiorna `navigation-import.txt` quando cambia l'import e conserva la misura SNTP
in `assistance-sntp.txt` senza sovrascrivere `assistance-time.txt` dell'operatore.
La misura scade entro 300 s. Il riuso offline dipende dalla validità di ciascun dato.
Per escludere la rete salvare `{"version":1,"providers":[]}` nella configurazione
dei provider prima dell'avvio Assisted. La migrazione di un vecchio profilo locale
ad Assisted abilita il normale comportamento dei provider configurati.

Il pannello mostra `assistance-status.json` tramite `/api/v1/navigation/assistance`.
Lo stato di ciascun download e il relativo esito sono consultabili nel pannello.
La risposta riguarda l'ultimo tentativo, anche in caso di HTTP 404. La presenza
di byte o frame non garantisce dati validi. I conteggi del provider descrivono
l'import. Il campo `assistance` in `/api/v1/status` riporta la cache del ricevitore
e i PRN previsti, limitati e confermati dall'inizio della sessione.
Il campo `configured_mode` riporta il profilo salvato. `mode` descrive
il ricevitore in esecuzione e vale `inactive` con il modulo GNSS fermo
o `replay` con un file I/Q. `telemetry_ready` indica la pubblicazione
della prima epoca di navigazione.
Per il singolo fix consultare
`pvt.sky[].assisted_orbit` e `provisional_codes`.

Nella lista canali **Acquisition** è rosso durante la ricerca.
**Confirmed** è blu in Assisted e ambra in Warm se la ricerca riuscita
ha saltato righe Doppler o applicato una finestra di fase al massimo coarse.
È bianco per una conferma senza restrizioni, incluso il ripiego dopo una
ricerca assistita fallita. La sola precedenza per visibilità e
l'uso di effemeridi nel PVT non cambiano il colore. Il tracking parte dal
Doppler e dalla fase confermati dalla ricerca e continua con i correlatori RF.
Il tempo di trasmissione convenzionale proviene dal segnale.
La lista canali indica separatamente i PRN con ricerca ristretta e le
conferme assistite della sessione, le orbite in cache usate dal fix corrente
e le misure di codice provvisorie. Quando una ricerca assistita è osservata
dalla pagina satellite, la mappa completa viene calcolata dopo la decisione.

| Protocol | Impostazioni |
| --- | --- |
| `rinex` | File locale o URL HTTP/HTTPS, intervallo, priorità a parità di epoca, autenticazione opzionale e CA personalizzata. L'importatore riconosce RINEX 3/4, gzip e Unix compress. I file compressi richiedono libarchive nella build. |
| `ntrip` | NTRIP v1/v2 su TCP con mountpoint esplicito, finestra di ricezione e TLS facoltativo. Il decoder operativo importa le effemeridi RTCM 1019 e 1046. |
| `sntp` | Host, porta, timeout e intervallo. Una misura corrente con incertezza accettabile può correggere il riferimento UTC usato per la freschezza dei dati e la previsione. |

I template di URL supportano `{year}`, `{doy}`, `{week}` (settimana GPS),
`{hour}` (UTC), `{constellation}`, `{product}` e `{format}`. `auth` accetta
`none`, `basic` o `bearer`. `credential_env` identifica la variabile di
ambiente dell'eseguibile EVO che contiene il segreto. `ca_file` identifica
il file della CA. Il nome utente `username` è richiesto per Basic.
L'autenticazione in chiaro richiede `allow_cleartext_auth: true` per quel
provider. Il client nativo rifiuta la richiesta di invio GGA. La diagnostica esclude i segreti.

Il gestore operativo e' un worker C11 del ricevitore. Per importare RINEX
locale, configurare un provider `rinex` con `file` e avviare Warm o Assisted.
CMake rileva libcurl (HTTP(S), NTRIP) e libarchive (gzip e Unix compress).
Il feed BKG predefinito usa HTTPS e un file `.Z`, quindi richiede entrambe
le librerie di sviluppo in fase di build. Il pannello dei provider mostra
un errore esplicito quando manca il backend necessario. RINEX locale non
compresso e SNTP operano anche in una build senza queste due librerie.

Il trasporto NTRIP nativo richiede un mountpoint configurato. La selezione
da sourcetable e l'invio GGA del gestore storico restano da portare.
Il worker conserva il formato NGNAV1 e pubblica con sostituzione atomica.
Il refresh HTTP nativo usa la cadenza configurata; la cache HTTP condizionale
e la provenienza dettagliata del gestore storico restano da portare.
**Clean data** cancella cache, import e diagnostica della sessione con RX fermo.
Il file di configurazione dei provider va modificato dalla stessa sezione.

### Servizi verificati nella documentazione pubblica

- **IGS/BKG** pubblica RINEX broadcast da una rete globale, con prodotto mobile
  aggiornato ogni 15 minuti. Il caster `BCEP00BKG0` richiede registrazione. Il
  prodotto giornaliero DLR distribuito da BKG può includere BeiDou B1C CNV1.
  La disponibilità presso il provider conta più della periodicità teorica.
  [BKG Real-Time](https://igs.bkg.bund.de/ntrip/about) ·
  [Prodotti IGS MGEX](https://rts.igs.org/mgex/data-products/).
- **NASA CDDIS** è un archivio scientifico. L'accesso a dati che richiedono
  Earthdata Login dipende dalle credenziali e dal percorso scelto.
  [CDDIS GNSS](https://www.earthdata.nasa.gov/s3fs-public/2022-01/CDDIS_FactSheet.pdf).
- **GFZ** pubblica RINEX di osservazione e altri prodotti scientifici con accesso
  libero. Un file di osservazione da solo non fornisce effemeridi broadcast.
  [GNSS Observatory](https://gnss.gfz.de/data).
- Per **SNTP** usare una fonte che consenta il polling configurato. Una stima
  SNTP è distinta dalla marcatura temporale del front-end.
  [NIST Internet Time Service](https://www.nist.gov/pml/time-and-frequency-division/time-distribution/internet-time-service-its).

Una sorgente locale può fornire una stima già disponibile prima della
prima previsione in Warm o Assisted. Il file di profilo
`assistance-time.txt` usa l'intestazione `NGTIME1` e, sulla riga seguente,
quattro valori in secondi. Sono l'istante Unix dell'host alla misura,
l'offset UTC meno host, l'incertezza e la validità. Il ricevitore accetta
solo un riferimento corrente. Un aggiornamento del solo orologio
ricalcola le previsioni anche quando le effemeridi sono identiche.

SNTP usa timestamp host frazionari. Scarta una risposta se durante
lo scambio la durata UTC e quella monotona divergono di oltre 1 ms.
La stima di incertezza include ritardi non negativi, dispersione del
server e disaccordo tra i due orologi. L'offset resta un riferimento
UTC del calcolatore. La marcatura fisica dei campioni richiede un
legame misurato tra orologio SDR e tempo esterno.
[RFC 5905](https://www.rfc-editor.org/rfc/rfc5905.html).

## Implementazione e contratti

```mermaid
flowchart LR
    RINEX["RINEX locale / HTTP(S)"] --> Manager["Gestore provider"]
    NTRIP["NTRIP / RTCM"] --> Manager
    SNTP["SNTP"] --> Manager
    Manager --> Snapshot["Import e riferimento UTC"]
    Snapshot --> Worker["Worker C di assistenza"]
    Worker --> Scheduler["Scheduler di acquisizione"]
    Worker --> Navigation["Cache broadcast del PVT"]
    RF["Campioni I/Q"] --> Scheduler
    RF --> Tracking["Tracking e TOW per canale"]
    Tracking --> Navigation
    Manager --> Diagnostics["Diagnostica del profilo"]
```

1. Warm e Assisted avviano un unico worker per la ricezione corrente. Il
   gestore scarica, decodifica e normalizza i dati. Una coda
   di dimensione fissa e i limiti di messaggio e trasferimento circoscrivono
   il lavoro di trasporto.
2. Una sola pubblicazione atomica consolida i record di ciascun satellite in
   `navigation-import.txt` (NGNAV1). Orbita e clock avanzano insieme. Il
   ricevitore riceve gli aggiornamenti in memoria dopo ogni provider utile,
   mentre il file viene consolidato a fine giro. Il confronto controlla le rispettive epoche e conserva la consistenza del
   record broadcast. La stessa cache serve acquisizione e PVT, quindi il
   PVT non esegue un download separato. Ogni provider segue la propria cadenza. Il ricevitore preferisce i dati radio a parità di generazione. Per il riuso in PVT il limite di orbita e clock è due ore.
3. Il worker C legge gli snapshot. Il thread ricevitore usa un try-lock per
   importare quelli pronti in memoria durante l'aggiornamento periodico del
   PVT. In caso di contesa riprova al prossimo aggiornamento. Download,
   parsing e I/O della cache restano fuori dal percorso dei campioni.
4. La previsione riusa il modello di orbita broadcast e ordina i satelliti
   previsti visibili per distanza. La posizione manuale WGS84 richiede un
   raggio di incertezza maggiore di zero. Per Assisted, il limite Doppler
   include l'errore geometrico del raggio e l'incertezza temporale oltre a
   `assistance_doppler_hz`, che copre dinamica e oscillatore non modellati.
   Senza un limite valido si usa la griglia completa. Dopo un tentativo
   ristretto la ricerca successiva usa la griglia completa. Nessun satellite
   è eliminato dall'ordine di ricerca.
   La richiesta della mappa coarse mantiene la griglia completa per il PRN osservato.
5. Il percorso convenzionale può riusare i record importati quando ogni canale partecipante
   ha il suo tempo di trasmissione misurato via radio. La stima UTC non risolve
   le ambiguità dei periodi di codice dei campioni I/Q. Si può isolare il
   contributo delle effemeridi o della priorità tramite
   `assistance_radio_orbit_only` e `assistance_natural_order`. Impostando
   il limite Doppler a zero si esaminano tutte le righe in frequenza.

Per GPS C/A e Galileo E1 in Assisted, dopo un fix RF qualificato con velocità,
il clock della costellazione e l'orbita valida predicono la fase sul contatore
dei campioni. La finestra circolare ammette 3 km equivalenti più 25 chip/s di
estrapolazione, per un massimo di 1 s nella stessa epoca. Un gap invalida la
previsione. Il filtro FFT e la stima del rumore mantengono tutti i ritardi.
La finestra limita la scelta del picco. Resta un solo tentativo ristretto
per PRN e sessione. La sola UTC host o SNTP non lega il codice ai campioni.
Vedi la [verifica live e replay](validation/REGRESSION_2026-12-14.md).

### Formati e segnali

| Ingresso | Stato | Uso |
| --- | --- | --- |
| RINEX 3 LNAV GPS, I/NAV Galileo | Importati | Orbita, clock, acquisizione e PVT convenzionale o provvisoria. |
| RINEX 4 LNAV GPS, I/NAV Galileo, CNV1 BeiDou | Importati | Orbit–clock e modelli iono compatibili. |
| RTCM 1019 GPS e 1046 Galileo | Decodificati | Stesso modello broadcast e regole di validità del RINEX. |
| RTCM 1005/1006 | Decodificati | Coordinate ARP e altezza opzionale della stazione. |
| RTCM 1075/7, 1085/7, 1095/7, 1105/7, 1115/7, 1125/7, 1135/7 | Decodificati | Epoche native, ID satellite/segnale, range, fase, rate e C/N0 di stazione per diagnostica e futuro DGNSS. |
| RTCM 1020, 1041, 1044, 1045 e 1042 | Fuori dal contratto corrente | GLONASS, NavIC e QZSS non hanno un consumatore nell'attuale pipeline A-GNSS. F/NAV non sostituisce I/NAV. L'orbita/clock 1042 legacy non sostituisce il clock CNV1 di BeiDou B1C. |

[Specifiche RINEX IGS](https://igs.org/formats-and-standards/) ·
[Standard RTCM](https://www.rtcm.org/rtcm-standards) ·
[Linee guida IGS sui messaggi RTCM](https://files.igs.org/pub/resource/guidelines/Guidelines_for_IGS_Real_Time_Broadcasters_and_Stations.pdf).

I messaggi di stazione conservano l'epoca nativa e il riferimento alla
stazione. Usarli per assistenza Doppler richiede la compensazione della
geometria relativa e degli oscillatori, più una comparazione con la previsione
broadcast. Il Doppler di una stazione non entra direttamente negli osservabili
del rover. Il decoder nativo attuale estrae le effemeridi 1019 e 1046. La diagnostica dettagliata dei messaggi stazione e MSM del gestore storico resta da portare. Il PVT continua a usare le misure del rover.

## Verifica e avanzamento

La build Windows x64 Release ha passato `navigation_assistance` con
import RINEX 4 locale attraverso il worker Warm, pubblicazione della cache,
CRC e decodifica RTCM 1019/1046. La prova UDP su loopback ha verificato una
correzione UTC nota con il client SNTP C. Restano da verificare HTTP(S),
NTRIP, decompressione e chiusura durante trasferimento sulla build Linux;
macOS e RF restano da qualificare.

### Verifiche storiche del gestore precedente

La verifica del feed pubblico ha importato 58 effemeridi in modalità Warm.
Una seconda esecuzione in Assisted sullo stesso profilo ha riportato il
riuso dei dati locali senza un secondo download. Il test locale copre anche
due voci con lo stesso URL, la risposta HTTP 304 e lo scaricamento completo
dopo la rimozione dell’import locale.

La baseline è `6eb95f7` su Windows x64, da cui è stato creato il branch
locale `feature/assisted-gnss`. I test deterministici `navigation_assistance` e
`navigation_assistance_providers` coprono cache, epoche, orbite, CRC,
messaggi RTCM frammentati, GGA opt-in e integrazione con server locali
RINEX/HTTP, NTRIP v1/v2 e SNTP. I test su loopback e i test sintetici non
attestano benefici sul TTFF o le prestazioni real-time con un front-end RF.

La build Release x64 con MSVC 19.52 ha passato 33 CTest. Il test Edge headless
mirato ha verificato il selettore Cold/Warm/Assisted, il salvataggio dei
provider e il rifiuto delle credenziali inserite direttamente nel JSON.
Il test browser completo ha rilevato cinque tentativi di bootstrap quando
il servizio è irraggiungibile, rispetto all'unico tentativo atteso. Lo
stesso risultato si riproduce sulla baseline isolata. La formattazione
passa per i file C modificati. Il controllo completo segnala violazioni
preesistenti nei file FFT e OSNMA.

Il 10 dicembre 2026 il feed HTTPS mobile IGS/BKG ha fornito 32 effemeridi
GPS e 26 Galileo. Il prodotto DLR dello stesso giorno ha restituito HTTP 404.
Il gestore ha conservato i dati utilizzabili del feed mobile. Il caster
registrato non è stato provato con credenziali reali.

Nel precedente import storico BKG/DLR del 26 novembre, alla finestra delle
16:40 UTC, il parser RINEX aveva caricato 32 record GPS, 24 Galileo e 30
BeiDou CNV1. Il test dimostrava disponibilità di dati importabili per quella
finestra. La prova del 10 dicembre ha verificato la configurazione
multi-provider corrente.

Il benchmark `ngene_acquisition_tests --benchmark-assistance` ha eseguito
12 prove accoppiate su campioni GPS L1 C/A sintetici a 2,4 Msps. La griglia
di ricerca ha visitato 16 righe autonome e 2 assistite, più la riga di
stima del rumore in entrambe le configurazioni. Le medie del tempo a parete
sono state 54,9 ms e 29,2 ms. La conferma ha prodotto lo stesso Doppler
(1.246 Hz), la stessa fase (123,3794 chip) e la stessa decisione. Un centro
volutamente errato ha richiesto il ritorno alla griglia completa. Questa
misura riguarda una ricerca per PRN. Il TTFF e le scadenze real-time
richiedono una campagna RF separata.

Nel confronto Cold, la baseline 6eb95f7 e la nuova build Release x64
hanno riletto gli stessi 180.000.000 campioni del RTL-SDR del 27 novembre,
con lo stesso profilo. Entrambe hanno completato 75 s senza gap o perdite
software, con 9 fix osservati e primo fix a 66,004 s. I satelliti ammessi
e le stime di posizione sono variati. Rispetto al riferimento LNIKS, il
3D RMS dei nove fix è stato 12,67 m sulla baseline e 15,82 m sulla nuova
build. Una sola coppia di replay non qualifica la parità di accuratezza.
È una verifica della modalità autonoma. Per il confronto A-GNSS serve
uno snapshot di assistenza associato all'epoca di acquisizione.

Il PVT stima già separatamente velocità e deriva comune da Doppler. Per
usare quella deriva come correzione della frequenza del front-end servono
una stima di affidabilità e una verifica di segno, latenza e dinamica sulle
misure RF. È una dipendenza del futuro adattamento dell'offset.

### Verifica sull'antenna in montagna, 24 dicembre 2026

HackRF locale su Windows, 4,092 MS/s, 16 canali, Kalman statico e monitor
spettro disabilitato. Le partenze sono sessioni RF consecutive con directory
isolate. Assisted riusa la posizione approssimata del profilo locale.
I tempi decorrono dalla richiesta di avvio e la telemetria è letta a 4 Hz.

| Avvio | 8 canali attivi | Primo fix | Primo fix qualificato | PRN confermati con ricerca assistita |
| --- | ---: | ---: | ---: | ---: |
| Cold | 28,0 s | 50,7 s | — | 0 |
| Assisted, provider irraggiungibili nel primo ambiente di esecuzione | 28,5 s | 55,7 s | — | 0 |
| Assisted, RINEX BKG corrente letto da file | 8,8 s | 22,2 s | 22,2 s | 10 |
| Assisted, HTTPS BKG e SNTP nativi | 8,3 s | 30,9 s | 58,9 s | 10 |

Il RINEX locale ha reso riutilizzabili 32 orbite GPS e 24 Galileo. Sono
state osservate restrizioni Doppler. La prova non ha esercitato una
finestra di codice né un fix provvisorio. Il nuovo tentativo di aggiungere
ridondanza a un fix esattamente determinato è coperto da `broadcast_pvt`.
La ripetizione HTTPS/SNTP ha importato anch'essa 32 orbite GPS e 24 Galileo,
ha ottenuto un riferimento SNTP con incertezza di 31 ms e ha usato
almeno un'orbita importata al primo fix. Le sessioni sono durate 80 s,
tranne la ripetizione online di 65 s. Non sono stati osservati gap o
perdite di campioni note. Le prove non misurano il bias di posizione
perché manca una verità indipendente per questa antenna.

| Milestone | Stato |
| --- | --- |
| M0–M3 | Baseline Windows, cache/gestore, import RINEX 3/4, NTRIP v1/v2 e RTCM 1019/1046. |
| M4–M5 | UTC host/SNTP, posizione manuale o precedente, priorità e prima finestra Doppler con fallback. Ricentraggio iniziale per l'acquisizione. Restano aperti PPS e adattamento continuo. |
| M6–M8 | Decodifica ARP/MSM e integrazione PVT con transmit time misurato. Da misurare il beneficio della stazione sul Doppler. Assisted stima l'epoca prima della HOW e passa alla verifica con tempo RF. Resta aperta la marcatura UTC assoluta dei campioni. |
| M9–M10 | Configurazione e diagnostica nel profilo web e test automatici; servono benchmark A/B su RF/replay, caster reali con accesso e build native Linux e macOS. |
| M11 | SUPL, LPP e RRLP restano estensioni. Valutare interoperabilità, identità richieste dai server e licenze prima della loro attivazione. |

Per i risultati dell'esperimento Hot precedente e il motivo per cui è stato
ritirato, vedi [Cold/Warm/Hot, report storico](REPORT_AVVII_COLD_WARM_HOT.md).
