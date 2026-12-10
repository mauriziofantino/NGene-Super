# Partenza assistita del ricevitore EVO

## Configurazione

Nel profilo del ricevitore, sezione `[navigation]`, oppure nel pannello
*PVT signal and corrections*:

```ini
[navigation]
start_mode=warm
assistance_doppler_hz=0
```

| Modalità | Dati e operazioni |
| --- | --- |
| `cold` (default) | Ricerca completa e navigazione dal segnale. La sessione live parte senza leggere posizione, orbite, clock o ionosfera precedenti e senza accedere alla rete. Alla chiusura può salvare quanto ricevuto, preservando eventuali generazioni locali più recenti. |
| `warm` | Usa l'ultima posizione e le orbite recenti per dare precedenza ai satelliti visibili, dal più vicino al più lontano. Può restringere il primo tentativo Doppler. Con TOW osservato su un canale, usa orbita e clock disponibili per calcolare lo pseudorange prima di decodificare le effemeridi in aria. |

A-GNSS resta disabilitato. I profili con `start_mode=hot` vengono caricati
come `warm`. La chiave precedente `assistance_position_m` viene letta per
compatibilità e omessa al salvataggio.

`assistance_doppler_hz` include l'incertezza dell'oscillatore, la componente
radiale della velocità del ricevitore e l'errore della previsione. Con zero
la griglia Doppler resta completa.

## Algoritmo

L'orbita e il clock broadcast producono posizione e velocità del satellite
nel riferimento terrestre. La componente di velocità sulla linea di vista
e il drift del clock danno la previsione Doppler, (f_D=-f_{L1}\dot\rho/c),
per un ricevitore fermo alla posizione precedente. Il limite configurato
copre movimento e offset di frequenza sconosciuti. Il tentativo assistito
sceglie bin della griglia esistente, includendo il mezzo passo di griglia.
Quando il tentativo fallisce, il giro successivo per quel PRN torna alla
ricerca completa. Per ogni bin Doppler esaminato la PCPS valuta tutti i
ritardi del periodo di codice. Il massimo misurato guida il raffinamento se
supera la soglia coarse. Seguono il raffinamento Doppler, quello del codice e
la conferma. [ESA Navipedia — GNSS Basic Observables](https://gssc.esa.int/navipedia/index.php/GNSS_Basic_Observables).

Il PVT usa il tempo di trasmissione osservato via radio su ciascun canale,
allineato al campione comune tramite il tracking. Per GPS L1 C/A il TOW
può arrivare dal HOW di un singolo subframe valido. In Warm, le effemeridi e
il clock validi in cache consentono di usare subito queste osservazioni.
La posizione precedente serve alla priorità dei PRN e al Doppler di
acquisizione. La telemetria `startup_assistance` vale 1 quando si applicano
dati orbitali assistiti al tentativo che produce il fix.

## Cache e correzioni

`navigation-cache.txt` risiede nella directory del profilo
(`--output-dir`, default `captures`). Alla chiusura del ricevitore live
si sostituisce atomicamente il file dopo averlo scritto. Contiene l'ultima
posizione calcolata dal PVT e i parametri broadcast
decodificati per satellite e segnale. Per aggiornare un'orbita, né `toe`
né `toc` possono regredire. Il riferimento UTC disambigua la settimana. Il
confronto usa le epoche GNSS native, indipendentemente dal ritardo di elaborazione. A parità di
generazione si preferisce la radio. Un avviso RF di salute valido per la
generazione più recente impedisce il riuso e resta in cache tra le sessioni.
Il PVT applica lo stesso confronto anche durante il passaggio dalla cache
ai dati RF. Warm tenta il fix quando ci sono abbastanza osservazioni con TOW
misurato e orbita e clock utilizzabili. Il replay usa i dati del segnale
registrato.

In **Navigation & PVT**, **Clean data** cancella l'ultima posizione, la cache
broadcast, l'import web e i relativi file temporanei del profilo attivo.
Il comando richiede RX fermo. Dopo la pulizia, selezionare `cold` per partire
senza scaricare dati. Una successiva partenza warm può scaricarli di nuovo.

Il riuso richiede età entro due ore per il riferimento salvato, toe e toc.
Le due ore sono il limite adottato da EVO per la cache. La scadenza
effettiva può dipendere da segnale, issue-of-data e salute.
I coefficienti Klobuchar, NeQuick-G e BDGIM hanno un controllo di età
separato e possono entrare già nel primo PVT da radio, cache o RINEX. Hopfield calcola la troposfera da geometria e quota anche nel
primo fix. La quantità disponibile per l'iono dipende dai record ricevuti
o importati. [ESA Navipedia — Tropospheric Delay](https://gssc.esa.int/navipedia/index.php/Tropospheric_Delay).

## Download e importazione

All'inizio di una sessione live warm EVO tenta un aggiornamento
HTTPS in background. I record locali validi entrano subito nella ricerca e nel
PVT. Il feed IGS/BKG pubblica una finestra mobile aggiornata ogni 15 minuti.
La richiesta HTTP condizionale evita il trasferimento di un prodotto invariato
quando l'import locale contiene ancora dati validi. L'import confronta le
epoche del singolo satellite con i dati già presenti, conserva le generazioni
più recenti e modifica il file solo quando cambia il contenuto utile.
Un download fallito lascia disponibili i dati locali.
[Servizio IGS/BKG in tempo reale](https://igs.bkg.bund.de/ntrip/).

Il feed operativo BKG usa RINEX 3.05 e fornisce a EVO effemeridi GPS LNAV e
Galileo E1-B I/NAV. L'importatore cerca anche il prodotto giornaliero
BRD400DLR in RINEX 4, che può aggiungere BeiDou B1C CNV1 e modelli ionosferici
con un'epoca dichiarata. La disponibilità dipende dalla data di pubblicazione
e dal limite di due ore. BeiDou D1/D2 non fornisce il clock e le correzioni
richiesti da B1C. Il feed RINEX 3 verificato non includeva coefficienti
ionosferici.
[Prodotto BRD400DLR](https://igs.org/mgex/mgex-product-descriptions/) ·
[Specifiche RINEX 4.02](https://files.igs.org/pub/data/format/rinex_4.02.pdf).

Il refresh richiede Python 3 sul PATH oppure il percorso all'interprete
in `NGENE_NAV_PYTHON`. Per estrarre gli archivi Unix `.Z` usa `gzip` o 7-Zip.
Si possono caricare i dati anche
prima dell'avvio del ricevitore, nella stessa directory del profilo.

```powershell
python scripts/import-gnss-navigation.py --profile captures --bkg-live
python scripts/import-gnss-navigation.py --profile captures --file navigation.rnx.gz
python scripts/import-gnss-navigation.py --profile captures --url https://server/path/navigation.rnx.gz
```

`--bkg-day YYYY-MM-DD` seleziona l'archivio BRD400DLR di quella data.
Per una prova storica specificare anche l'epoca UTC di utilizzo con `--at`. L'output
è `navigation-import.txt`.
## Verifica

Sulla build Release Windows x64 sono passati sette CTest mirati a
navigazione, PVT, acquisizione e ciclo di vita del ricevitore. Il PVT sintetico
restituisce lo stesso fix con TOW osservato, effemeridi riutilizzate e Klobuchar
da cache. Con un solo TOW osservato, gli altri canali non contribuiscono al fix.
La prova HTTP verifica che i profili Hot vengano salvati come Warm e che
A-GNSS sia disabilitato nello schema web e rifiutato dall'API. Il test di cache
copre il mancato arretramento del clock, il riuso dei coefficienti da un altro
PRN e la persistenza dello stato di salute. La prova HTTP verifica la
cancellazione limitata ai file di assistenza e il rifiuto di revisioni
obsolete. `clang-format --dry-run --Werror` passa sui sorgenti C modificati.
Il controllo complessivo segnala violazioni preesistenti nei sorgenti FFT e
OSNMA. Verifiche native Linux e macOS in sospeso.

Il download del 10 dicembre 2026 ha importato record sani e recenti per 32
satelliti GPS e 27 Galileo dal feed operativo IGS/BKG. La seconda richiesta
ha conservato il file con lo stesso timestamp. La misura del TTFF su RF
rimane aperta.

Nella verifica precedente su Windows x64 erano passati 5 CTest mirati. Il test deterministico copre il salvataggio e la rilettura di
configurazione, posizione, effemeridi e modello ionosferico, la scadenza, il confronto tra generazioni radio e RINEX,
e la stima Doppler. La ricostruzione Hot era stata verificata solo su una fase sintetica, senza una misura RF di accuratezza o TTFF.
Dal prodotto BKG/DLR del 26 novembre 2026, alle 16:40 UTC, l'import reale
ha selezionato 32 record GPS LNAV, 24 Galileo I/NAV e 30 BeiDou CNV1.
Un record BeiDou ha portato coefficienti ION entro il limite di età scelto.
Il download non costituisce una prova di ricezione né di TTFF.
L'eseguibile Windows è stato verificato dopo staging diretto delle DLL,
poiché il comando post-build generato ha avuto un errore di quoting in cmd.
Verifiche native Linux e macOS e misura cold/warm su RF ancora aperte.

## Chiusura della fase A-GNSS · 10 dicembre 2026

La revisione EVO esaminata è `b202582`. Cold e Warm sono operative. A-GNSS è una voce disabilitata. Il [report storico Cold/Warm/Hot](REPORT_AVVII_COLD_WARM_HOT.md) descrive l'esperimento intermedio a partire da `b2fbcf8`.

| Decisione | Implementazione e motivazione |
| --- | --- |
| Separare provenienza e freschezza | Ingressi RF, cache di profilo e import normalizzato. Lo script gestisce file, URL HTTPS, prodotto mobile IGS/BKG e giornaliero DLR distribuito da BKG. Sono prodotti espliciti. La selezione confronta orbita e clock per satellite. Un registro generico di provider con discovery, priorità configurabili e failover resta da progettare. [Importatore](../../scripts/import-gnss-navigation.py) · [Cache](../../src/tracking/assistance.c). |
| Conservare la semantica temporale | Il TOW è espresso nella scala nativa. Il riferimento UTC disambigua la settimana e il campione comune determina l'epoca di osservazione. L'import esplicita GPS–UTC e tratta separatamente BDT. Ogni canale contribuente richiede il proprio riferimento di trasmissione misurato. Per GPS può bastare un HOW valido. Orbita e clock rendono utilizzabile l'osservabile per il PVT. [PVT](../../src/navigation/pvt.c) · [Banco](../../src/tracking/bank.c). |
| Circoscrivere la previsione | Posizione precedente plausibile e orbita recente servono a ordinare i PRN visibili per distanza. Il C/N0 effettivo resta da misurare. La banda Doppler deve coprire moto e oscillatore ignoti. Il software non stima una distribuzione dell'errore di posizione. Dopo un tentativo fallito può ripristinare la griglia completa. La PCPS valuta tutti i ritardi per riga. |
| Archiviare Hot | Trasferire il TOW fra satelliti implicava scegliere un periodo intero di codice usando geometria stimata. Una fase sintetica verificava il calcolo sotto le sue ipotesi. Mancano evidenza di accuratezza della PVT, statistica degli errori di ambiguità e benchmark TTFF su RF. Il percorso e il filtro post-PCPS sono stati rimossi. Le due funzionalità future, inclusa Hot, attendono indicazioni del responsabile. |
| Preservare il punto di integrazione differenziale | EGNOS L1 riceve messaggi SBAS e applica correzioni GPS utilizzabili all'epoca. Il solver dispone di un ingresso per esse. Base/rover generico, correzioni RTCM da rete e relativa gestione delle età richiederebbero contratti propri. EDAS/SISNeT è rinviato. [SBAS](../../include/ngene/sbas.h) · [Stato e prove EGNOS](PROJECT_STATUS.md). |

RINEX 3/4 su HTTPS è il percorso di scambio verificato. Il nome NTRIP nel percorso del prodotto BKG non indica che Warm apra una sessione NTRIP. Per eventuali discussioni di interoperabilità, LPP riguarda lo scambio di informazioni di posizionamento e SUPL il servizio di localizzazione su user plane. La revisione esaminata non implementa questi due protocolli. Scelta dei provider e dei protocolli differenziali rimane aperta. [Specifiche RINEX IGS](https://igs.org/formats-and-standards/) · [3GPP TS 36.355, LPP](https://portal.3gpp.org/desktopmodules/Specifications/SpecificationDetails.aspx?specificationId=2441).

L'evidenza storica della sezione Verifica comprende sette CTest mirati su Windows, verifica API e import da prodotti reali. Restano da misurare separatamente righe Doppler visitate, tempo CPU di acquisizione, TTFF ed errore di posizione alle stesse epoche su acquisizioni ripetibili. La parità del fix sintetico Warm non quantifica un guadagno sul campo. Predizione basata sul solo almanacco e qualificazione nativa Linux/macOS restano aperte.
