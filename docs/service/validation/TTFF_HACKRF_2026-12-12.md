# NGene EVO · TTFF, qualità del fix e correzioni atmosferiche

12 dicembre 2026 · Windows x64, MSVC Release · riferimento Git `70c7352`
e modifiche locali. [Banco e comandi di riproduzione](../../../development/profiling/TTFF/README.md)
· [Residui per PRN](TTFF_PRN_2026-12-12.csv) · [Avvii live](TTFF_LIVE_2026-12-12.csv).

## Risultato e limiti

Il percorso con una HOW anticipa il fix **provvisorio** nelle prove Hot e
Assisted con effemeridi e prior di posizione. Il primo fix convenzionale resta
separato. Cold continua a richiedere i dati radio. Le prove storiche a LNIKS
mostrano meno superamenti di 1 ms e una riduzione dell'RMSE complessivo
nelle coppie misurate. Su HackRF peggiora il primo punto. Non emerge un
guadagno sistematico sul TTFF Cold. La disponibilità convenzionale sulle
finestre principali rimane uguale.

Il ricevitore accetta una sola epoca PVT per volta. Il thread di tracking
passa una copia delle osservabili e dello stato SBAS al thread di navigazione.
La cache resta immutata fino alla consegna del risultato. Un gap invalida
l'epoca pendente e azzera la storia prima del riuso. Lo stop attende l'ultimo
calcolo. La navigazione resta a circa 1 Hz. Il tracking opera su finestre
nominali di 1 ms mantenendo gli integrali di codice e portante in double.
Ricerca coarse, raffinamenti e conferma M-su-N restano invariati.

### Replay Cold senza dati odierni

Profilo `replay.ini`, LMS, 20 canali, 4 worker di tracking, budget di
acquisizione 4. File del 27 novembre 2026, solo dati di navigazione del
segnale. Nessuna cache live, provider o UTC corrente. La verità LNIKS in
`lniks.json` entra soltanto nell'analisi. Gli hash completi e i metadati
si trovano nei manifest locali `inputs.json`.

- HackRF, capture-2, 16.367.600 coppie/s, da 75 a 147 s. SHA-256
  `7f77ced1dd96e4e015db767b0dbb9312e57156be4af521a75b9af59b7747e2f1`.
- SiGe, capture-1, 8.183.800 coppie/s, da 0 a 120 s. SHA-256
  `271762cf0017ed04efc7b98baf302959c8489e7ac5f39ca9aee039ff318fa873`.
  La registrazione è marcata incompleta nel metadato. I 982.056.000 campioni
  richiesti erano presenti e sono stati elaborati senza gap.

| Replay | TTFF s | Fix / s di file | Primo 3D m | RMSE H / V / 3D m | Bias U m | P95 3D m | >100 m | C/N₀ mediano dB-Hz |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| HackRF base | 42,005 | 30/72 | 8,97 | 15,67 / 61,27 / 63,24 | +26,80 | 108,15 | 3 | 40,21 |
| HackRF aggiornato | 42,002 | 30/72 | 19,03 | 14,06 / 52,82 / 54,66 | +18,37 | 101,20 | 2 | 40,37 |
| SiGe base | 29,005 | 91/120 | 39,66 | 10,04 / 23,19 / 25,27 | −4,31 | 55,53 | 2 | 42,06 |
| SiGe aggiornato | 29,002 | 91/120 | 38,66 | 7,89 / 17,36 / 19,07 | −1,43 | 37,12 | 1 | 41,76 |

Disponibilità osservata a 1 Hz sull'intera finestra, inclusa l'attesa
iniziale, 41,7% e 75,8%. Il limite di 100 m è un indicatore di errore
grossolano scelto per l'analisi. Un falso fix da intero errato richiede
anche la verifica dell'ambiguità. I 15 fix HackRF e gli 82 SiGe che
superano i nuovi controlli di qualità hanno RMSE 3D 21,59 e 12,42 m
e zero errori oltre 100 m. La selezione riduce il numero di epoche.
I risultati grezzi della tabella includono anche i fix degradati.

Le strategie di acquisizione completano le ricerche in ordine variabile.
Nel primo abbinamento esplorativo su 100 s di HackRF si erano osservati
solo 5 e 7 fix senza ridondanza, con RMSE 3D 50,60 e 49,37 m. Su SiGe, in
una prima replica della nuova catena a 4 ms, l'RMSE era 18,36 m. Nei log
di queste prime prove mancava la riga finale di timing. Il banco ora forza
il flush. Le differenze di roster, l'istante di campionamento del primo
fix spostato di circa 3 ms e il carico della macchina impediscono di
attribuire tutta la differenza di accuratezza a una sola modifica.

### Tempi delle finestre

Banco esterno con timer monotono attorno alla consegna della finestra
e fino al rilascio del ring. Include il lavoro sincrono del ricevitore,
esclude l'attesa dei dati e il tempo di completamento dei thread in parallelo.
Le misure comprendono lo startup e le finestre senza canali. Non misurano
la latenza antenna-schermo. Nessun gap o perdita nei replay in tabella.

| Replay | Passo e PVT | >1 ms / finestre | Media µs | P95 µs | Max ms | CPU processo s |
|---|---|---:|---:|---:|---:|---:|
| HackRF base | 4 ms sincrono | 16324 / 72003 | 385 | 1867 | 16,81 | 320,13 |
| HackRF aggiornato | 4 ms sincrono | 15535 / 72003 | 425 | 2305 | 12,36 | 360,08 |
| HackRF aggiornato | 1 ms sincrono | 237 / 72003 | 504 | 781 | 11,58 | 374,06 |
| HackRF aggiornato | 1 ms separato | 88 / 72003 | 464 | 711 | 10,29 | 362,58 |
| SiGe base | 4 ms sincrono | 24908 / 120012 | 426 | 2130 | 17,19 | 484,63 |
| SiGe aggiornato | 4 ms sincrono | 26056 / 120012 | 337 | 1462 | 11,07 | 526,41 |
| SiGe aggiornato | 1 ms sincrono | 228 / 120012 | 445 | 643 | 10,67 | 557,92 |
| SiGe aggiornato | 1 ms separato | 226 / 120012 | 479 | 655 | 8,39 | 503,64 |

Il raggruppamento precedente concentrava gran parte del lavoro in una
finestra ogni quattro. Distribuire le stesse integrazioni spiega la parte
principale della riduzione. Il thread separato riduce ulteriormente i picchi
del calcolo atmosferico. Su SiGe il conteggio a 1 ms è quasi invariato tra
PVT sincrono e separato. Parte del replay finale SiGe ha coinciso con build
e test. La CPU totale rispetto alla base cresce di circa il 13% e il 4%.
Le durate massime escludono una garanzia real-time rigida.

## Ionosfera e troposfera su epoche identiche

Nel residuo di codice il solver usa
`P + correzione_SBAS + c·clock_SV − range_ruotato − bias_sistema − T − I`.
I ritardi sono metri positivi lungo la linea di vista sopra l'orizzonte.
La prima iterazione stabilisce una posizione terrestre. Dalla successiva si
ricalcolano elevazione e ritardi. La troposfera Hopfield usa l'atmosfera
standard e la quota ellissoidica stimata. Manca una misura meteo locale.
Per GPS L1 C/A ha precedenza la griglia SBAS se valida, altrimenti si usa
Klobuchar se disponibile. Galileo E1 usa NeQuick G e BeiDou B1C usa BDGIM.
Nessun modello ionosferico viene trasferito tra costellazioni. La modalità
provvisoria conserva i dati RF e verifica separatamente l'età di quelli in
cache. I ritardi applicati e il residuo sono visibili per PRN sullo skyplot.

Registrazione degli snapshot del PVT prima dei filtri, 95 s HackRF dallo
stesso offset e 120 s SiGe. Ricalcolo fuori linea sulle medesime misure.
La ricostruzione delle soluzioni di produzione ha scarto massimo ECEF
inferiore a 0,01 mm. L'analisi usa le epoche comuni alle quattro combinazioni.
Su HackRF senza troposfera compare anche una 52ª soluzione, esclusa
dal confronto appaiato. Nessuna correzione EGNOS attiva.

| Modelli applicati | HackRF RMSE 3D / bias U / P95 m, 51 epoche | SiGe RMSE 3D / bias U / P95 m, 91 epoche |
|---|---:|---:|
| Nessuno | 48,28 / +18,08 / 109,64 | 26,13 / +16,16 / 44,06 |
| Solo ionosfera | 48,83 / +12,28 / 109,75 | 23,11 / +11,26 / 41,41 |
| Solo troposfera | 45,46 / +13,86 / 102,67 | 14,35 / +0,85 / 28,34 |
| Entrambi | 46,34 / +8,05 / 102,78 | 14,61 / −4,05 / 34,17 |

La troposfera ha un beneficio netto sulle due finestre. L'aggiunta
dell'ionosfera disponibile alla troposfera riduce il bias su HackRF,
peggiora leggermente entrambi gli RMSE e cambia segno al bias SiGe.
I dati non giustificano una disattivazione globale né un cambio di segno.
Una prova esplorativa tra costellazioni è stata rimossa dal banco.
Le misure riportate qui usano esclusivamente il modello del sistema.

| Ricevitore | Sistema | Correzioni I / righe | Mediana I se presente m | Mediana T m | Max T m |
|---|---|---:|---:|---:|---:|
| HackRF | GPS | 0/204 | — | 5,74 | 9,01 |
| HackRF | Galileo | 136/136 | 3,71 | 3,88 | 4,35 |
| HackRF | BeiDou | 72/90 | 5,25 | 6,65 | 6,83 |
| SiGe | GPS | 0/364 | — | 5,26 | 13,92 |
| SiGe | Galileo | 261/261 | 3,45 | 3,51 | 4,97 |
| SiGe | BeiDou | 155/312 | 5,21 | 6,03 | 29,93 |

I coefficienti GPS della pagina 18 non risultano applicati in queste
finestre Cold. L'assenza del modello è esposta come zero. Per il caso
SiGe C19 si osservano circa 29,9 m di troposfera a 3,7° di elevazione.
Nel CSV il contrasto mediano a LNIKS di C19 passa da +27,09 a −0,11 m
dopo i ritardi applicati. Quello di C32 passa da −1,84 a +0,09 m.
Il contrasto sottrae la mediana della costellazione per epoca e richiede
almeno due PRN. Il termine atmosferico è quello del solver alla posizione
stimata. Il residuo post-fit del QR è una grandezza diversa.

Il PVT LMS sulle epoche risolte ha durata mediana 1,93 ms HackRF e
2,35 ms SiGe, P95 2,49 e 2,69 ms. Con sola troposfera la mediana scende
a 24 e 33 µs. Sono misure fuori linea sullo stesso blocco di osservabili.
Il thread PVT consente di mantenere il calcolo completo dei modelli.

## Handover B1C e salto del fix

C32 identifica il PRN 32 di BeiDou. Nella cattura RTL-SDR a 2,4 Msps
due inizializzazioni del tracking convergevano a picchi diversi. Allo stesso
campione 300.009.600 e TOW nominale 472595,5211526484 s, la sola fase del
seme produceva lo scarto anche a Doppler fisso. Un aggancio laterale del
pilot di circa due terzi di chip spiega l'ordine di grandezza prima del PVT.
La prova a −1950 Hz passa da 197,187 a 0,035 m e a −1960 Hz da 197,310
a meno di 0,001 m di differenza tra le due ricostruzioni. L'ancora di
navigazione del caso anomalo passa dal campione 234.136.466 a 234.136.465.
Queste differenze misurano la ripetibilità a seme variato.

Il controllo confronta il prompt con due repliche laterali nei primi 300 ms.
Lo stesso lato deve superare entrambe le alternative di un fattore due in
potenza in due intervalli da 100 ms. La correzione avviene sulla replica
durante il periodo successivo, poi segue la riverifica. Su sette semi reali
cinque pseudorange rimangono identiche e due cambiano, comprese C32 e
C12 dopo un gap. C12 torna entro 0,96 m dai controlli. La fase è quella
pilot anche se il decoder SF1 usa i dati. Il pilot usa il suo TGD senza
l'ISC della componente dati.

La propagazione scalare separata in JavaScript usa Newton per Keplero,
clock iterato, relatività e parametri broadcast decodificati dal ricevitore.
Nei replay il massimo scarto ECEF satellite è 0,071 mm, quello del clock
espresso in metri è inferiore a 0,002 mm. Il confronto della rotazione
con il termine di Sagnac al primo ordine resta sotto 0,080 mm.
L'implementazione indipendente condivide le pagine decodificate. Rimangono
da verificare i parametri stessi con prodotti esterni coevi e gli ISC L1C
su RF. Nessun dato esterno corrente è stato usato nei replay.

Nel replay HackRF con aggiornamenti sincroni a 4 ms, quattro GPS e due
Galileo danno un VDOP di circa 13 già prima dei BeiDou. La quota passa
a 460,84 m con due BeiDou e a 308,26 m con quattro, quando il VDOP scende
a 2,54. Nella replica a 1 ms separata la quota arriva a 475,84 m **senza**
BeiDou, poi a 314,49 m con tre BeiDou. Il rischio resta legato anche alla
geometria. Ogni costellazione aggiunge un bias indipendente. Una sola
misura di un sistema nuovo può assorbire tutto il proprio errore nel bias.

### Pesatura e filtri separati dalla misura

Sulle stesse epoche del banco atmosfera, RMSE 3D e bias verticale in metri.
Il confronto senza BeiDou conserva le righe GPS e Galileo. I filtri sono
quelli già presenti, alimentati dal fix pesato di epoca.

| Metodo | HackRF RMSE / bias | SiGe RMSE / bias |
|---|---:|---:|
| LMS | 46,34 / +8,05 | 14,61 / −4,05 |
| LMS senza BeiDou | 46,94 / +11,67 | 17,03 / −6,55 |
| LMS pesato | 47,95 / +10,87 | 13,86 / −2,33 |
| Kalman statico | 18,06 / +3,42 | 10,82 / −5,58 |
| Kalman dinamico | 19,02 / +3,13 | 10,73 / −4,61 |
| FGO | 18,90 / +2,74 | 10,73 / −4,61 |

Il filtro statico riduce la dispersione su SiGe ma il bias in quota cresce.
Nessuna nuova pesatura, esclusione globale di BeiDou o regolazione di filtri
è stata promossa. Kalman e grafo direttamente su pseudorange e Doppler
restano da qualificare dopo una verifica più ampia dei bias per PRN.

## HackRF fisica · sito senza coordinate di riferimento

Il banco ha provato 252 combinazioni fisiche distinte sulla HackRF One
r9/MAX2839, tre finestre ADC per combinazione. 39 hanno superato i criteri.
Sette rappresentanti di classe sono passati alla prova GNSS di 18 s, poi
i migliori tre sono stati ripetuti in ordine inverso. La selezione massimizza
il minore dei due numeri medi di PLL agganciati, con C/N₀ disponibile,
zero gap e zero perdite di campioni.

- Scelta mantenuta per tutti gli avvii del banco, AMP attivo, LNA 40,
  VGA 34 dB, mappatura fisica 32 e 37 dB, banda 15 MHz, alimentazione
  antenna disattivata. Il profilo dell'utente resta invariato.
- RMS 0,10767 del fondo scala, circa −19,36 dBFS, frazione ai rail zero,
  errore gaussiano 0,05483, squilibrio I/Q 0,00163, DC 0,02993.
  L'RMS include rumore ed eventuali interferenze. Non è una misura
  calibrata della figura di rumore. Al guadagno più elevato la frazione
  ai rail arriva a 0,767.
- Due prove finaliste con 15 e 12 PRN osservati, 12 e 9 stabili per almeno
  metà dei campioni di stato, 10,49 e 7,95 PLL medi, C/N₀ 43,76 e
  44,87 dB-Hz. Nessuna perdita di PLL nelle due finestre. È la migliore
  fra le combinazioni provate sul segnale in quelle condizioni.

Ogni avvio usa una directory e un processo propri. Cold parte vuoto.
Le altre modalità usano copie identiche di una cache Cold locale e un
prior di 10 km intorno alla mediana dei fix ridondanti di quella sessione.
Warm ha lista provider vuota. Hot locale ignora anche gli import.
Assisted aggiunge SNTP. Il dato SNTP non richiede un precedente fix.
La prova Assisted con effemeridi locali non misura un download A-GNSS
a cache vuota. La posizione reale dell'antenna non è rilevata. Il CSV
riporta dispersione rispetto alla mediana ECEF delle posizioni qualificate
in ogni prova. Su questo sito non sono quantificabili RMSE assoluto,
bias assoluto e tasso di falsi fix rispetto a una verità indipendente.

### Avvii sulla build con PVT separato

| Modalità | Primo fix s di segnale | Primo osservato s a parete | Primo convenzionale s | Fix / durata | Provvisori | Conferme TOW / contraddizioni | C/N₀ dB-Hz | CPU s |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Cold | 36,002 | 36,87 | 36,002 | 35/70 | 0 | 0/0 | 42,55 | 310,55 |
| Warm | 30,002 | 30,29 | 30,002 | 8/38 | 0 | 0/0 | 43,57 | 168,45 |
| Hot locale | 14,001 | 14,40 | 21,002 | 25/38 | 7 | 10/0 | 43,13 | 199,31 |
| Assisted | 7,001 | 7,73 | 24,002 | 32/38 | 17 | 9/0 | 43,87 | 197,72 |

Il tempo a parete include avvio e polling HTTP ogni 250 ms. Tutte le quattro
prove hanno zero campioni persi e zero gap dichiarati. Le transizioni da PLL
agganciato a non agganciato osservate sono 1, 20, 13 e 0. Le prove sono
sequenziali, con segnale che varia. In Hot e Assisted il vantaggio di
7 e 17 secondi confronta il primo provvisorio con la prima epoca
convenzionale **dello stesso avvio**. I canali persi prima di ricevere il
TOW non vengono considerati confermati. Le 19 conferme osservate sono
decisioni per canale, non 19 fix indipendenti.

Le righe `-ms` del CSV identificano questa build. Le righe `-a`, `-b`,
`-retry` e `-final` sono prove intermedie a 4 ms. Nelle sei prove
Hot/Assisted precedenti il primo fix era tra 4 e 22 s, 4–5 s prima del
convenzionale, con 47 conferme e zero contraddizioni osservate. Due Warm
hanno dato 10 e 11 s. Un Cold di 65 s ha dato 38 s. Le righe `-base`
sono sessioni preliminari, non coppie sulla stessa RF. La sessione
`cold-seed` ha fornito la cache. In `assisted-b` e `assisted-base` SNTP
è fallito e il ricevitore ha proseguito in fallback.

Una prova Cold durante una compilazione ha saturato la coda con 115.072
campioni persi a circa 35 s. Un'altra ha registrato 65 s senza perdite
osservate fino all'ultimo polling, con primo fix a 36 s, ma il comando
di stop è stato rifiutato. Entrambe sono escluse dal CSV dei trial completi.
Nel primo Hot denominato `hot-final` la perdita di aggancio simultanea
ha lasciato cinque Galileo e GDOP 13,48. Due posizioni convenzionali si
sono spostate di circa 630 e 1.700 m dal gruppo iniziale. Il controllo
retrospettivo codice/Doppler le segnala entrambe e segnala anche il salto
di circa 148 m in `assisted-final`. È un controllo di coerenza su un sito
fermo. Non misura la probabilità di mancato allarme in moto.
Per le vecchie righe il CSV ricalcola qualità e controllo di movimento a
posteriori. I nuovi avvii non hanno riprodotto questi tre eventi.

### Riferimento temporale

In Assisted il provider SNTP tenta la sincronizzazione prima degli altri
provider con attesa iniziale limitata a 250 ms. Una risposta tardiva
entra al successivo aggiornamento. Il sistema operativo resta invariato.
Nella prova `assisted-ms` lo scarto UTC meno host era −33,87 ms, con
incertezza stimata 33,87 ms. Nella stessa sessione la prima callback USB
è arrivata 10,21 ms dopo l'avvio per 8,008 ms di segnale. La differenza
di 2,20 ms comprende setup e scheduling, senza una misura indipendente
della latenza USB. HackRF non fornisce l'istante UTC del primo campione.
L'incertezza supera mezzo periodo GPS C/A. Non si inizializza da solo UTC
senza HOW a freddo. Il ponte senza HOW a seguito di una soluzione
convenzionale usa bias e drift per un massimo di 2,5 s di continuità.
La verifica di questo ramo è sintetica.

### Integrazioni coerenti e configurazione

Il passo di dispatch e la durata di integrazione sono indipendenti.
In Receiver configuration → Tracking → GPS si seleziona
`tracking.gps_coherent_ms` tra 1, 2, 4, 5, 10 e 20 ms per i loop GPS L1 C/A.
Dopo PLL e bit sync si accumulano I e Q di Early, Prompt e Late entro
un bit. Il Prompt di navigazione e la supervisione continuano a 1 ms.
La perdita di sincronismo ripristina gli aggiornamenti a 1 ms. Il profilo
usato nel banco conserva il default di 1 ms e cinque verifiche di transizione.
La telemetria `loop_coherent_ms` di Assisted ha mostrato sette canali GPS
a 1 ms, sei Galileo E1 a 4 ms e due BeiDou B1C a 10 ms all'ultimo polling.
E1 e B1C seguono il codice primario, senza selettore analogo.

Una prova funzionale separata con `gps_coherent_ms=10` in un profilo
Hot temporaneo ha osservato sette PRN GPS passare da 1 a 10 ms e tutti
e sette fornire TOW valido a 10 ms. Galileo è rimasto a 4 ms e B1C a
10 ms. In 24,21 s di segnale si sono osservati 17 fix, il primo provvisorio
a 8,001 s e quello convenzionale a 13,001 s, zero perdite di PLL e zero gap.
Il confronto tra durate coerenti su segnali identici resta da eseguire.
Questa prova verifica l'attivazione del parametro e non stabilisce un
valore ottimale.

## Verifiche e lavoro residuo

- Windows x64 Release, 13/13 contratti CTest mirati, incluso il riuso slot
  dopo un gap e il completamento PVT. Test di tracking separato superato.
  Coperti rollover, HOW incoerente, scadenza separata dei dati ionosferici,
  mancato trasferimento Galileo→GPS, picchi laterali e salto di codice.
- SNTP su loopback, otto risposte accettate con offset imposto di +125 ms
  entro 50 ms, una risposta con origine alterata respinta.
- Edge headless, test della mappa con tile simulati e controllo del selettore
  GPS sulla GUI integrata. Build operativa con profiling e benchmark disattivi.
- Il controllo delle righe C modificate passa. Il controllo C globale
  continua a segnalare 103 rilievi su parti preesistenti
  di analisi, FFT, controllo, server e OSNMA. Verifiche native Linux e macOS
  e workflow CI sull'esatta revisione ancora pendenti.
- Da ripetere su più giorni e riferimenti indipendenti. Restano aperti la
  garanzia su ogni millisecondo, la qualifica del primo fix e delle ambiguità,
  le prove dinamiche e le modalità senza alcun riferimento radio iniziale.
