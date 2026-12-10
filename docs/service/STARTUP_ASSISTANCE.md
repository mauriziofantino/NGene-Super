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
| `cold` (default) | Ricerca completa e navigazione dal segnale. La sessione live può salvare dati per la successiva partenza. |
| `warm` | Usa l'ultima posizione e le orbite recenti per dare precedenza ai satelliti sopra l'orizzonte. Può restringere il primo tentativo Doppler se si specifica un limite in Hz. Con TOW già osservato su un canale, usa orbita e clock validi dalla cache per calcolare lo pseudorange prima di decodificare le effemeridi in aria. |
| `hot` | Come warm. Se si conosce un limite all'errore della posizione precedente, può ricavare il tempo di trasmissione di altri canali da un TOW live della stessa costellazione. Con un limite Doppler impostato usa lo stesso riferimento per restringere anche la finestra di ricerca della fase di codice. |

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
e i ritardi. Per un fix con tempi ricostruiti si richiedono ridondanza,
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
decodificati per satellite e segnale. Il decoder operativo continua a
elaborare i messaggi in aria. Per ogni satellite e segnale la cache conserva la generazione più recente in base alle epoche di orbita e clock, preferendo la radio a parità di generazione. La chiusura salva il risultato locale e non avvia download. I record assistiti entrano in copia nel PVT,
con dati RF preferiti quando disponibili. Warm e Hot tentano il fix prima con i TOW osservati e le effemeridi riutilizzabili. Solo Hot può tentare un fix aggiuntivo con periodi di codice ricostruiti, entro il limite di posizione configurato. I replay non leggono né
aggiornano la cache live.

Il riuso richiede età entro due ore per il riferimento salvato, toe e toc.
Le due ore sono il limite adottato da EVO per la cache. La scadenza
effettiva può dipendere da segnale, issue-of-data e salute.
I coefficienti Klobuchar, NeQuick-G e BDGIM hanno un controllo di età
separato. Hopfield calcola la troposfera da geometria e quota anche nel
primo fix. La quantità disponibile per l'iono dipende dai record ricevuti
o importati. [ESA Navipedia — Tropospheric Delay](https://gssc.esa.int/navipedia/index.php/Tropospheric_Delay).

## Download e importazione

Lo script usa soltanto la libreria standard di Python. Il processo RF
rimane indipendente dalla rete. Eseguire l'import prima di avviare il
ricevitore, nella stessa directory di profilo selezionata per EVO:

```powershell
python scripts/import-gnss-navigation.py --profile captures --file navigation.rnx.gz
python scripts/import-gnss-navigation.py --profile captures --url https://server/path/navigation.rnx.gz
```

`--bkg-day YYYY-MM-DD` seleziona il prodotto giornaliero BRD400DLR dal
mirror IGS/BKG. Per ispezionare un archivio storico usare anche `--at`
con il tempo UTC d'uso. Un archivio giornaliero pubblicato in ritardo
può essere troppo vecchio per una partenza live. L'import richiede RINEX
4 con effemeridi GPS LNAV, Galileo E1-B I/NAV o BeiDou B1C CNV1 coerenti
e sane. I record BDS D1/D2 non forniscono il clock e le correzioni B1C
richiesti da EVO. I record ION compatibili vengono importati quando
presenti e recenti. L'output è `navigation-import.txt`. Un download
fallito o senza record validi lascia il file precedente disponibile.
[IGS MGEX broadcast products](https://igs.org/mgex/mgex-product-descriptions/) ·
[Specifiche RINEX 4.02](https://files.igs.org/pub/data/format/rinex_4.02.pdf).

## Verifica

Windows x64, 5/5 CTest mirati. Il test deterministico copre il salvataggio e la rilettura di
configurazione, posizione, effemeridi e modello ionosferico, la scadenza, il confronto tra generazioni radio e RINEX,
la stima Doppler e la ricostruzione della fase con un TOW live sintetico.
Dal prodotto BKG/DLR del 26 novembre 2026, alle 16:40 UTC, l'import reale
ha selezionato 32 record GPS LNAV, 24 Galileo I/NAV e 30 BeiDou CNV1.
Un record BeiDou ha portato coefficienti ION entro il limite di età scelto.
Il download non costituisce una prova di ricezione né di TTFF.
L'eseguibile Windows è stato verificato dopo staging diretto delle DLL,
poiché il comando post-build generato ha avuto un errore di quoting in cmd.
Verifiche native Linux e macOS e misura cold/warm/hot su RF ancora aperte.
