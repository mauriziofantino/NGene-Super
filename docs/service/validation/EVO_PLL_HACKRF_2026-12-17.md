# HackRF, continuità I/Q e salti di Doppler

Windows x64, 17 dicembre 2026. Sorgente EVO `1577314`. La prova live usa
l'antenna sul tetto a Entracque indicata dall'utente, senza riferimento
di posizione. I tempi indicano coppie consegnate divise per la frequenza
nominale di campionamento. Non sono timestamp dell'ADC.

![Risposta di G15 e G14 nei due replay](EVO_PLL_HACKRF_2026-12-17.svg)

## Prima discontinuità nella registrazione del 17 dicembre

Ho ripreso la configurazione della [prova del 9 dicembre](EVO_HACKRF_TRACKING_2026-12-09.md)
per rendere confrontabili le misure. HackRF a 8,1838 MS/s, sintonia
1575,3815 MHz, IF +38,5 kHz, filtro 8 MHz, LNA 40 dB, VGA 26 dB, amplificatore
RF e alimentazione antenna spenti. Avvio cold, 16 canali, 4 worker,
CI8 prima del condizionamento, mixer preciso, GPS C/A a 1 ms e Galileo
E1-B a 4 ms. PLL e FLL a 15 Hz. Doppler filtrato a 200 ms.

Il file contiene 1.020.927.992 coppie in 132.414 finestre. L'indice
è consecutivo dall'origine, senza flag di gap. I contatori di overflow,
perdite note ed errori di trasporto sono a zero. Il contatore hardware
del binario operativo è indisponibile. Il confronto esatto dei byte rivela
due sequenze di campioni di ampiezza variabile ripetute a distanza di 16.384
coppie. La colonna del ritardo indica lo spostamento del massimo della
correlazione circolare C/A rispetto alla previsione, modulo 1 ms.

| Tempo (s) | Prima coppia ripetuta verificata | Coppie identiche verificate | Variazione comune del ritardo su G24, G12 e G15 |
|---:|---:|---:|---:|
| 53,0804135 | 434.399.488 | almeno 1.792 | circa −3.216 campioni |
| 108,5758850 | 888.563.328 | almeno 2.432 | circa −233 campioni |

La distanza fra copie, la lunghezza della ripetizione e lo spostamento
del picco sono tre misure distinte. Nessuna dà il numero assoluto di
campioni mancanti. Il primo episodio presenta altri spostamenti attorno a
53,097, 53,257 e 53,273 s. Il ritardo relativo si assesta a circa −1.440
campioni. Il picco continua a essere forte nella nuova posizione.
Un PLL locale non può produrre né una copia dei byte a monte del tracker
né questo spostamento comune del codice.

### Ordine delle decisioni su G15

Il replay isolato usa il tracker di EVO, le acquisizioni salvate e blocchi
di 8.184 coppie. Sui 94 confronti di G15, G24, G12 ed E03 con uguale
campione finale, lo scarto massimo fra Doppler filtrato del live e CSV
è inferiore a 0,000001 Hz. La tabella usa la fine del blocco elaborato,
con risoluzione di circa 1 ms.

| Tempo (s) | Evento | Doppler NCO (Hz) | Doppler pubblicato (Hz) |
|---:|---|---:|---:|
| 52,88 | Prima del salto, TOW valido | — | −566,24 |
| 53,080 | Discontinuità I/Q | — | — |
| 53,610 | Ingresso in holdover, TOW invalidato | −523,12 | −563,68 |
| 54,410 | Recupero a +22,5 Hz rispetto alla frequenza memorizzata | −500,62 | −563,68 |
| 59,000 | PLL attivo, senza TOW | −502,73 | −499,99 |

Già prima del salto G15 aveva accumulato 700 ms sotto soglia e conservava
una frequenza di fiducia vecchia. Il contatore raggiunge 1.100 ms.
G24 e G12 entrano in holdover a 54,388 e 54,490 s, E03 a 56,104 s.
Il live mostra dieci uscite dal PLL fra 53,625 e 56,285 s.
Il Doppler pubblicato si ferma durante l'holdover. La ripresa del filtro
dopo il recupero rende il salto visibile in ritardo.

### Perché compare il secondo livello a −500 Hz

La media del CI8 vale circa I = 1,16 e Q = 3,33 conteggi. Dopo il mixer,
una componente continua incontra le righe del codice C/A, ripetuto a
1 kHz. A −500 Hz il mixer lavora a 38.000 Hz. Il test indipendente mantiene
il codice sul vecchio ritardo e fissa il Doppler a −566,24 Hz. In finestre
da 200 ms tra 54,4 e 55,2 s il massimo dello spettro del prompt al quadrato
è a +66 Hz residui, riportati alla portante. Con la sola media I/Q di
ciascun blocco da 1 ms torna lo stesso massimo. L'ampiezza RMS del prompt
vale circa 0,136 conteggi con la sola media, 0,14 con i dati completi e
0,034 sottraendo la media. In quest'ultimo caso il massimo stabile sparisce.

Con il codice riallineato e la media rimossa, prompt da 0,5 ms mostrano
G15 fra −567 e −568 Hz mentre il tracker converge a −500 Hz. In un
secondo replay dal campione 434.399.488 sottraggo solo gli interi 1 e 3
da I e Q con saturazione. G15 non si riaggancia a −500 Hz e viene
rilasciato a 55,810 s. Anche G24 si perde. La rimozione della continua
evita questo falso recupero, ma non ripristina la sequenza temporale.

## Discriminatori e caso distinto del 9 dicembre

Per GPS L1 C/A e Galileo E1-B, [Complete](../../../src/receiver/tracking/tracking.c)
usa in successione FLL e PLL. Non somma i due errori come in un PLL
assistito da FLL. Per il prompt complesso z, dot e cross sono parte reale
e immaginaria di conj(z precedente) × z. Tranne che sul bordo ambiguo,
atan(cross/dot) dà la differenza di fase ridotta modulo π dell'equazione
6 fornita dall'utente. EVO cambia il segno e divide per 2π per avere
cicli. Con I o dot esattamente nullo l'errore del ramo relativo resta
zero. Su 127.452 coppie di fasi a passo di un grado, esclusi i bordi,
lo scarto massimo con il calcolo esplicito modulo π è 6,7 × 10⁻¹⁶ rad.

Il limite non ambiguo della misura FLL modulo π è ±1/(4T), con T fra
i centri dei prompt. Vale ±250 Hz a 1 ms e ±62,5 Hz a 4 ms. Il periodo
di ambiguità è rispettivamente 500 e 125 Hz. Un residuo di +117 Hz
si legge quindi +117 Hz a 1 ms e −8 Hz a 4 ms. Questo calcolo vale
per la misura differenziale, non per la banda di aggancio del PLL.
In prossimità di ±π/2 il Costas può saltare di quasi mezzo ciclo.
Nel PLL GPS a 1 ms il solo termine proporzionale può così cambiare
di circa 20 Hz. In G24 le differenze assolute fra errori successivi
oltre 0,25 cicli passano da 0 a 31 nei 100 ms prima e dopo il primo
evento. Questo conteggio comprende il rumore sul codice disallineato
e non identifica singoli slittamenti di ciclo.

Nella [cattura storica](EVO_HACKRF_TRACKING_2026-12-09.md) ho misurato
nuovamente lo spettro dei prompt GPS al quadrato, con media sottratta,
NCO fisso e integrazioni di 0,5 ms. G15, G14 e G10 cambiano insieme di
116–117 Hz fra circa 19,24 e 20,45 s. Il replay attuale di G14 mostra
due correzioni di `RecoverGpsCarrierStep` a 19,525 e 20,726 s, pari a
+117,5 e −115 Hz rispetto alle rispettive frequenze di fiducia. Il reticolo
di ricerca è di 2,5 Hz. Il salto era già nel segnale. La causa fisica
rimane aperta. Non è stato eseguito un confronto a parità di RF con IF
reale. Anche da IF reale si ottengono prompt I e Q e la medesima ambiguità
di polarità. Il contributo della continua dipende dalla catena RF e dalla
sintonia. Nessuna modifica alle soglie, agli anelli o all'acquisizione.

## Interventi sul trasporto e limiti

Il firmware collegato risponde `n_261030`, API USB 0x0113. Nel sorgente
di riferimento HackRF v2026.01.3 il buffer bulk è di 32.768 byte, pari
alla distanza misurata fra le copie. Questo indizio non localizza il
difetto nel firmware. Il ricevitore originale assegna gli indici a partire
dai byte ricevuti in callback. Un callback lungo il giusto numero di byte
può contenere dati errati.

Ho confrontato la libreria inclusa (0.9.2, libusb 1.0.30) con una variante
a 16 trasferimenti. Dimensione invariata di 262.144 byte, circa 16 ms
ciascuno. Il codice upstream richiede già RAW_IO se disponibile. La
variante di prova ha verificato esito 0, massimo 2.097.152 byte.
Le [decisioni sul flusso](../FRONTEND_STREAM_DECISIONS.md) descrivono
i controlli, le politiche di arresto e i limiti.

| Prova fisica a 8,1838 MS/s | Durata | Risultato |
|---|---:|---|
| RX diretta, coda 4, senza EVO | 100,9 s | 825.360.384 coppie, zero shortfall M0 e ripetizioni rilevate |
| RX con EVO e registrazione, coda 4 | 115 s | 940.990.440 coppie scritte, zero shortfall M0 e ripetizioni rilevate |
| Stessa configurazione, coda 16 | 115 s | 939.007.992 coppie scritte, zero shortfall M0 e ripetizioni rilevate |
| Pause di 80 ms, coda 4 | 2 × 8 s | 12 shortfall su 12 pause |
| Pause di 80 ms, coda 16 | 2 × 8 s | 0 shortfall su 12 pause |

La prova di carico usa solo RX fisica e una pausa nel callback ai blocchi
30, 90, 150, 210, 270 e 330, con M0 letto ogni secondo. Ordine 4, 16, 16,
4. Le pause con coda 4 causano perdite senza duplicati. In condizioni
normali il difetto iniziale non è ricomparso neppure con coda 4. La prova
dimostra il margine aggiuntivo contro i ritardi del processo host.
Resta da identificare lo stadio che ha prodotto le due ripetizioni iniziali.

In un'altra prova della prima build con coda 16, durante analisi concorrenti
su CPU e disco, l'ingresso nativo di EVO ha esaurito 512 slot dopo
87,031 s e segnalato 16.496 coppie scartate. Arresto esplicito, file
incompleto. La coda comune sovrascriveva il contatore di overflow nativo
e la GUI riportava zero. La build finale somma i rifiuti delle due code
e richiede per il lettore live la priorità del tracking. Le due code restano
finite. Un carico sostenuto superiore alla capacità del sistema può ancora
interrompere la ricezione.

Una DLL locale di laboratorio ha iniettato nel quarantesimo trasferimento
un pacchetto ripetuto a distanza di 32.768 byte. EVO ha segnalato la coppia
5.128.192 e respinto il trasferimento. In una seconda prova la DLL ha
ritardato di 350 ms il callback, causando un overrun fisico. Il ricevitore
ha riportato `firmware shortfalls=1, M0 error=1`. Nessun aggiornamento
flash, nessuna trasmissione. Il controllo M0 è armato in RAM e riportato
al limite predefinito alla chiusura. Le iniezioni restano fuori dalla build.

### SiGe e altri SDR

Ho esaminato la seconda registrazione SiGe del 27 novembre a 8,1838 MS/s
con spettro invertito, 2.455.138.304 coppie CI8. Nessuna ripetizione
esatta di blocchi allineati da 512 byte alle distanze di 512, 8.192,
32.768, 262.144 e 1.048.576 byte. Per G22, G17 e G15 ho cercato il massimo
su tutto il periodo C/A in 3.000 finestre da 5 ms, una ogni 100 ms,
con traslazione fissa e deriva del codice ricavata dal Doppler a 20 s.
I massimi spostamenti fra finestre successive sono 1, 2 e 2 campioni.
Nessun intervallo con spostamento superiore a un campione su tutti e tre.
La prova può perdere eventi brevi e spostamenti di interi periodi C/A.

Il SiGe controlla l'alternanza dei marker I/Q. La perdita di coppie intere
può lasciare intatti i marker. La coda di letture passa da 128 a 512 con
blocchi invariati di 8.192 byte, da circa 64 a 256 ms nominali. Il test ABI
verifica le richieste già pendenti prima dell'avvio FX2, il riuso oltre un
giro completo, i marker, la disconnessione e la cancellazione. Manca
la prova fisica del SiGe. RTL-SDR e bladeRF beneficiano delle verifiche
del lettore comune. Le loro librerie native non sono state modificate.

### Verifica della build con le protezioni

La prova Windows da 120 s (`checked/`) ha scritto 980.139.920 coppie.
File completo, nessuna perdita nota, nessun gap, overflow o errore di trasporto.
Picco della coda comune 178/512. Nessuna ripetizione alle cinque distanze
controllate. La prova non riproduce esattamente il carico concorrente della
prova interrotta. SHA-256 di ngene.exe
`1BE6F119E92E58B171EE83C43E6A4C285C197D217EA23E43FED2C52FF8C9D974`,
di hackrf.dll
`3FAD8E66C64B27D65F5C505434D10B6A4C068B7BFD892E7F7F3676288DE44AF0`.

Restano uscite dal PLL e salti individuali. Su G23, a 66,044 s di replay,
`RecoverGpsCarrierStep` porta il NCO da +8,48 a +135,99 Hz con ritorno
in FLL. La correzione è +137,5 Hz rispetto a −1,51 Hz memorizzati.
Il Doppler filtrato rimane inizialmente a +0,18 Hz. G23 non aveva TOW.
Tra 65,5 e 67 s il massimo sul codice di G23 a frequenza fissa e media
rimossa resta vicino a −230 Hz. La sola media, con integrazione di 1 ms,
genera un massimo a 0 Hz nello spettro al quadrato, come il segnale non
centrato prima del recupero. G12 e G22 variano entro 1 Hz nella misura
indipendente. La continuità del trasporto non esclude un falso aggancio.
Non sono state introdotte rimozione DC né nuove decisioni di tracking.

Dopo aver reso la coda estesa selezionabile anche su Linux, una seconda build
Windows con gli stessi parametri ha completato una verifica RF di 12 s
(`smoke/`, 98.181.112 coppie, zero gap). I nove test Windows di tracking, replay, scheduling, flusso comune, enumerazione HackRF e adattatori HackRF, SiGe, RTL-SDR e bladeRF sono passati. La prova Linux e macOS rimane
da eseguire. Il controllo clang-format sui sei file C modificati passa.
Il controllo complessivo del repository segnala violazioni già presenti
anche in `tests/test_fft.c`.

### Materiale per la ripetizione locale

- Cartella `build/phase-entracque-20261217/` (abbreviata in `$lab`).
  In ogni prova con registrazione, `live.ini`, `effective.json`, `status.jsonl`,
  il CI8, il suo indice e i metadati identificano profilo e sequenza.
  I dati RF e i programmi temporanei di misura non fanno parte del pacchetto.
- SHA-256 del primo eseguibile Windows
  `EB5744F937A758489D43A6A786BA733D7D2D6C7DF494AF121108B33E7B0C1BFD`.
  SHA-256 della prima registrazione
  `5B6CA0FCCDDC432334616A5407B8DFF75DA2F15C09A8FFCA907D28681BBC9E6E`.
- `trace.c` include il sorgente del tracker fuori dalla build del ricevitore.
  `replay.cjs` usa il seed salvato e il campione iniziale dell'assegnazione.
  `delay.cjs` cerca il ritardo con correlazione circolare a 8.192 punti
  per ms e somma di potenze. `probe.cjs` cerca la frequenza su griglia a
  1 Hz senza retroazione, con il solo riferimento iniziale dal tracker.
- `direct8.log`, `base/`, `raw/` (profondità 16), `stall-base.log`,
  `stall-raw.log`, `fault/`, `verified/` (overflow) e `checked/`
  (verifica finale) conservano le prove distinte.

```powershell
$lab = 'build/phase-entracque-20261217'
$sige = 'captures/sige-gnss-20261127-122048/capture-2'
node "$lab/scan.cjs" $sige $lab "$lab/base" "$lab/raw" "$lab/checked"
node "$lab/delay.cjs" $lab 53.04 53.36 52.9 4 1 4 24 12 15
node "$lab/probe.cjs" $lab 54.4 55.2 52.9 1 0 200 24 12 15
node "$lab/dc-only.cjs" $lab 54.4 55.2 52.9 1 1 200 24 12 15
$env:SHIFT = '1440'
node "$lab/offset.cjs" $lab 54.4 55.2 52.9 0.5 1 200 24 12 15
node "$lab/sige.cjs" $sige 0 300 20 100 1 5 22 17 15
```
