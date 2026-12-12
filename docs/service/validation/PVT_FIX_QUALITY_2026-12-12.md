# Riferimento UTC assistito e qualità del fix

12 dicembre 2026 · EVO cf00872 con gli incrementi locali · Windows x64, MSVC Release.

## Incrementi conservati

- In Warm e Assisted, un riferimento locale NGTIME1 viene caricato prima
  della prima previsione. La pubblicazione del solo orologio fa ricalcolare
  le finestre di acquisizione anche se l'insieme delle effemeridi è immutato.
  Il provider e il ricevitore condividono la lettura UTC frazionaria. SNTP
  confronta la durata misurata con orologio monotono e UTC per rilevare
  correzioni dell'orologio durante lo scambio. La stima include dispersione,
  ritardi non negativi e disaccordo dei due orologi.
- L'API restituisce code_degrees_of_freedom per ogni fix. La GUI mostra
  "Degraded" quando le osservabili di codice uguagliano il numero di
  incognite. Per le altre soluzioni indica l'esito del controllo sui
  residui. La stima e la disponibilità mantengono le regole del solver.
  Un controllo superato non equivale a integrità certificata.

La nuova lettura UTC serve la previsione assistita e la freschezza dei
dati. Non attribuisce UTC ai tick SDR. Entrambi i file HackRF e SiGe hanno
hardware_timestamp=false e solo un istante host intero di inizio
registrazione. Questo non vincola la latenza del primo campione. Anche
un timestamp hardware espresso in tick richiede un riferimento UTC
misurato e una gestione dell'epoch prima di poter inizializzare il range.

## Salto vicino all'ingresso del primo BeiDou

Nello storico SiGe 2, l'ingresso di C08 coincide con il passaggio da 7,61 a
55,31 m di errore a 160,006 s del file. L'errore sale a 69,19 m dopo un
secondo e scende a 1,85 m a 163,006 s, mentre C08 resta in uso. Il sistema
ha quattro GPS, un Galileo e un BeiDou, sei misure e sei incognite.

Nella ripetizione strumentata di SiGe 2, il primo ingresso di C08 avviene
a 142,006 s. L'errore sale da 8,86 a 50,08 m all'epoca successiva e scende
a 10,41 m a 145,006 s. Il banco ricalcola lo stesso LMS a ogni epoca,
togliendo BeiDou dagli stessi snapshot. Sulle 32 epoche con un solo BeiDou
e due soluzioni disponibili, lo spostamento massimo è 8,16 × 10⁻⁸ m.
Il salto rimane quindi anche nella soluzione GPS/Galileo. Il controllo
fornisce lo stesso esito su 16 epoche HackRF, entro 7,66 × 10⁻⁸ m,
compresa un'epoca a 136,09 m da LNIKS. Il test sintetico aggiunge un
errore di codice di 500 m al solo BeiDou e verifica la stessa proprietà.
Un singolo satellite di una nuova costellazione aggiunge una misura e
un bias libero, senza aggiungere informazione sulla posizione.

Con più misure BeiDou l'effetto può cambiare. In tre epoche di un altro
avvio SiGe 2, aggiungerne cinque riduce l'RMSE da 32,62 m a 6,90 m.
In una singola epoca SiGe 1 con quattro BeiDou, l'errore sale da 4,64 a
10,73 m. Queste prove supportano l'analisi per epoca e per PRN senza
giustificare esclusioni per costellazione o attese fisse.

### Osservabili e C32

- Il banco esterno aggiunge 263 righe complete di pseudorange, range a
  LNIKS, correzione di clock satellite, campioni di tracking e ancoraggio,
  Doppler e C/N0. Riporta il contrasto di codice rispetto alla mediana del
  sistema all'epoca. Con un solo PRN il contrasto è indefinito. Il contrasto
  non rimuove troposfera e ionosfera e non attribuisce da solo la colpa a
  un PRN. A 142–143 s, GPS G13 passa da −2,46 a −7,39 m rispetto alla sua
  costellazione, mentre G14 rimane a +17,33 e +16,72 m. La rotazione ECEF
  è stata confrontata con il termine di Sagnac al primo ordine, con
  differenza massima 0,069 mm nei campioni ispezionati.
- Ripetuto C32 sulla revisione corrente allo stesso campione 300.009.600
  del file RTL-SDR e con lo stesso TOW nominale. A Doppler fissato il cambio
  del seme produce 197,187–197,310 m di differenza, con spostamento
  dell'ancora di un campione. Cambiare soltanto il Doppler produce al più
  0,105 m. La differenza esiste prima del PVT. La correlazione di riferimento
  e l'associazione con eventuali salti G/E/C in altri avvii restano aperte.
- I test esistenti di orbita, clock e derivata broadcast passano, compreso
  il riferimento indipendente del caso BeiDou. Il banco a posizione fissa
  condivide il modello di orbita/clock operativo. Non costituisce una
  verifica indipendente completa di TGD, BGD, ISC e relatività sui dati RF.

## Replay operativo prima e dopo

Tutti gli avvii in tabella sono cold. Conteggio di fix deduplicato dal
polling a 200 ms. I tempi sono secondi di segnale dall'inizio della
finestra. H/V/3D indicano gli errori rispetto a LNIKS. La soglia
diagnostica di 100 m è un conteggio di errori osservati e non un tasso
di ambiguità errate convalidato.

| Finestra | Versione | Fix | TTFF | Errore primo fix 3D | RMSE H/V/3D | P95 3D | Oltre 100 m | CPU ricevitore |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| SiGe 1, 0–120 s | Base | 91 | 29,005 | 39,67 m | 11,18 / 25,28 / 27,65 m | 56,39 m | 3 | 229,42 s |
| SiGe 1, 0–120 s | Dopo | 91 | 29,005 | 39,67 m | 7,92 / 17,28 / 19,01 m | 34,08 m | 1 | 313,19 s |
| HackRF 1, 150–250 s | Base | 8 | 57,005 | 39,17 m | 46,48 / 203,43 / 208,68 m | 566,44 m | 2 | 273,59 s |
| HackRF 1, 150–250 s | Dopo | 11 | 57,005 | 39,17 m | 16,51 / 58,41 / 60,70 m | 102,39 m | 1 | 148,72 s |

In tutte le prove zero gap e zero perdite. La prova SiGe 2 a 75–175 s
ha dato zero fix in entrambi gli avvii della prima iterazione. Il confronto
del codice non cambia il solver Cold e le assegnazioni di tracking
variano tra avvii. Le differenze di RMSE, disponibilità e CPU della tabella
non sono attribuibili agli incrementi. I replay hanno condiviso la macchina
con altre prove. La coda osservata al massimo è circa 128 ms in HackRF.
Il test del pianificatore è passato. Questi risultati non attestano una
latenza entro 1 ms per ciascuna finestra di elaborazione.

## Inizializzazione e passi ancora da qualificare

I 70 ms stabiliscono l'origine nominale della soluzione corrente.
Usarli insieme a una HOW di riferimento conserva un ancoraggio ricevuto
via radio, ma per inserire altri PRN occorre dimostrare la scelta univoca
del periodo intero e associare la fase allo stesso campione. Per GPS
L1 C/A una scelta per arrotondamento richiede un errore totale inferiore
a metà del periodo di 1 ms. Il bilancio deve comprendere epoca SDR,
latency, incertezza della posizione e del modello di range. Con il solo
timestamp host dei replay non c'è evidenza per abilitare l'inizializzazione
senza HOW. La cache A-GNSS già alimenta la previsione e le effemeridi
eleggibili.

Il raffinamento ricorsivo dell'epoca SDR e l'ingresso anticipato di nuovi
satelliti restano da qualificare con osservabili indipendenti e incertezza
validata. I replay non dimostrano un beneficio per un nuovo schema di
pesatura o esclusione. Lo stesso vale per il filtro a livello di singola
misura e il fallback di un fix ad ambiguità assistite. I fix continuano
a usare TOW misurato e la soluzione convenzionale quando manca assistenza.

## Verifiche e artefatti

- Windows x64, sei CTest mirati superati in 2,39 s a macchina libera.
  Una prova del controller durante replay concorrenti aveva raggiunto
  il timeout. Il fixture browser PVT con tile mock ha verificato entrambe
  le etichette di qualità. Il server SNTP locale ha accettato otto
  risposte con offset noto +125 ms entro la tolleranza del test di 50 ms
  e ha rifiutato il timestamp originate contraffatto.
- WSL restituisce E_ACCESSDENIED. Nessuna verifica nativa Linux o macOS.
  Il controllo di formattazione globale segnala violazioni preesistenti.
  Il post-build Ninja di raccolta DLL presenta il problema di quoting
  Windows già noto. La raccolta è stata eseguita direttamente con
  StageRuntime.cmake.
- I replay, SHA-256, profili effettivi, timeline, metriche e residui sono
  in build/fix-optimization/ e build/fix-bds-ablation/. La copia di prova
  separata contiene la strumentazione. Il binario operativo ha il profiling
  di acquisizione disattivato.

