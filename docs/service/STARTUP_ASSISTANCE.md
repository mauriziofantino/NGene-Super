# Partenza assistita del ricevitore EVO

## Configurazione

Nel profilo del ricevitore, sezione `[navigation]`, oppure nel pannello
*PVT signal and corrections*:

```ini
[navigation]
start_mode=hot
assistance_doppler_hz=0
assistance_position_m=0
```

| Modalità | Dati e operazioni |
| --- | --- |
| `cold` (default) | Ricerca completa e navigazione dal segnale. La sessione live parte senza leggere posizione, orbite, clock o ionosfera precedenti e senza accedere alla rete. Alla chiusura può salvare quanto ricevuto, preservando eventuali generazioni locali più recenti. |
| `warm` | Usa l'ultima posizione e le orbite recenti per dare precedenza ai satelliti visibili, dal più vicino al più lontano. Può restringere il primo tentativo Doppler. Con TOW osservato su un canale, usa orbita e clock disponibili per calcolare lo pseudorange prima di decodificare le effemeridi in aria. |
| `hot` | Come warm. Con un limite all'errore della posizione precedente, può ricavare il tempo di trasmissione di altri canali dal TOW live della stessa costellazione. Con un limite Doppler impostato usa lo stesso riferimento per restringere anche la finestra della fase di codice. |

`assistance_doppler_hz` include l'incertezza dell'oscillatore, la componente
radiale della velocità del ricevitore e l'errore della previsione. Con zero
la griglia Doppler resta completa. Per GPS L1 C/A il TOW può arrivare dal HOW di un singolo subframe valido. `assistance_position_m` include lo
spostamento possibile dall'ultimo fix. Con zero ogni canale deve fornire il
proprio TOW. Il vecchio fix è un riferimento geometrico, mai pubblicato come
un nuovo fix.

Le modalità descrivono i dati effettivamente a disposizione del ricevitore.
Non si assume che l'orologio del PC identifichi il millisecondo di un campione
HackRF. Il primo riferimento fine per la fase di codice viene dal segnale.
[ESA Navipedia — TTFF](https://gssc.esa.int/navipedia/index.php/TTFF).

## Algoritmo

L'orbita e il clock broadcast producono posizione e velocità del satellite
nel riferimento terrestre. La componente di velocità sulla linea di vista
e il drift del clock danno la previsione Doppler, (f_D=-f_{L1}\dot\rho/c),
per un ricevitore fermo alla posizione precedente. Il limite configurato
copre movimento e offset di frequenza sconosciuti. Il tentativo assistito
sceglie bin della griglia esistente, includendo il mezzo passo di griglia.
Quando il tentativo fallisce, il giro successivo per quel PRN torna alla
ricerca completa. Rimangono attivi coarse FFT, raffinamenti, soglie e
conferma. [ESA Navipedia — GNSS Basic Observables](https://gssc.esa.int/navipedia/index.php/GNSS_Basic_Observables).

Con un TOW live alla stessa epoca di campione, il ricevitore sottrae al
tempo di riferimento la differenza di distanza geometrica e di correzione
clock. Nel PVT si sceglie il periodo intero più vicino alla previsione,
con periodi primari di 1, 4 e 10 ms rispettivamente per GPS L1 C/A,
Galileo E1-B e BeiDou B1C. Il limite differenziale è due volte il limite
di posizione, più 300 m di margine per la previsione geometrica semplificata
e i ritardi. La ricostruzione richiede che il limite resti sotto mezzo periodo di codice.
Per un fix con tempi ricostruiti si richiedono ridondanza,
controllo residui e compatibilità con il limite di posizione. Il solver
rimane LMS con QR. La telemetria PVT espone `startup_assistance`: bit 1
per broadcast da cache, bit 2 per tempo di codice ricostruito.
[LPP, ETSI TS 136 355](https://www.etsi.org/deliver/etsi_ts/136300_136399/136355/09.14.00_60/ts_136355v091400p.pdf) ·
[Coarse Time Positioning](https://insidegnss.com/coarse-time-positioning/).

## Cache e correzioni

`navigation-cache.txt` risiede nella directory del profilo
(`--output-dir`, default `captures`). Alla chiusura del ricevitore live
si sostituisce atomicamente il file dopo averlo scritto. Contiene l'ultima
posizione ottenuta senza ambiguità assistite e i parametri broadcast
decodificati per satellite e segnale. Per aggiornare un'orbita, né `toe`
né `toc` possono regredire. Il riferimento UTC disambigua la settimana. Il
confronto usa le epoche GNSS native, indipendentemente dal ritardo di elaborazione. A parità di
generazione si preferisce la radio. Un avviso RF di salute valido per la
generazione più recente impedisce il riuso e resta in cache tra le sessioni.
Il PVT applica lo stesso confronto anche durante il passaggio dalla cache
ai dati RF. Warm e hot tentano il fix appena ci sono abbastanza osservazioni
con TOW e orbita/clock utilizzabili. Hot può tentare un fix aggiuntivo con
periodi di codice ricostruiti entro il limite configurato. La cache assistita
non è disponibile nel replay.

In **Navigation & PVT**, **Clean data** cancella l'ultima posizione, la cache
broadcast, l'import web e i relativi file temporanei del profilo attivo.
Il comando richiede RX fermo. Dopo la pulizia, selezionare `cold` per partire
senza scaricare dati. Una successiva partenza warm o hot può scaricarli di nuovo.

Il riuso richiede età entro due ore per il riferimento salvato, toe e toc.
Le due ore sono il limite adottato da EVO per la cache. La scadenza
effettiva può dipendere da segnale, issue-of-data e salute.
I coefficienti Klobuchar, NeQuick-G e BDGIM hanno un controllo di età
separato e possono entrare già nel primo PVT da radio, cache o RINEX. Hopfield calcola la troposfera da geometria e quota anche nel
primo fix. La quantità disponibile per l'iono dipende dai record ricevuti
o importati. [ESA Navipedia — Tropospheric Delay](https://gssc.esa.int/navipedia/index.php/Tropospheric_Delay).

## Download e importazione

All'inizio di una sessione live warm o hot EVO tenta un aggiornamento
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

Sulla build Release Windows x64 sono passati i quattro CTest mirati
`navigation_assistance`, `broadcast_pvt`, `acquisition_pool_contract` e
`controller_lifecycle`. Il PVT sintetico ricostruisce lo stesso fix con
TOW osservato, effemeridi riutilizzate e Klobuchar da cache. Il test di cache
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
la stima Doppler e la ricostruzione della fase con un TOW live sintetico.
Dal prodotto BKG/DLR del 26 novembre 2026, alle 16:40 UTC, l'import reale
ha selezionato 32 record GPS LNAV, 24 Galileo I/NAV e 30 BeiDou CNV1.
Un record BeiDou ha portato coefficienti ION entro il limite di età scelto.
Il download non costituisce una prova di ricezione né di TTFF.
L'eseguibile Windows è stato verificato dopo staging diretto delle DLL,
poiché il comando post-build generato ha avuto un errore di quoting in cmd.
Verifiche native Linux e macOS e misura cold/warm/hot su RF ancora aperte.
