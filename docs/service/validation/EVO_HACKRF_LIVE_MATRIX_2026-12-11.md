# HackRF live, continuità I/Q, navigazione e PVT — 11 dicembre 2026

Windows x64, HackRF One seriale `0000000000000000675c62dc309f6bcf`.
La matrice usa il binario operativo locale NGene EVO 0.6.4 in
`build/ui-modules-sdr`, SHA-256
`2AEDF4DADDDBB89F59A7B5A3076DA02692EC56D3FC40CD2FF2A9D3656C132F8C`.
La verifica strumentata usa il sorgente EVO `c318c81`, con copie temporanee
dei soli file diagnostici sotto `build/`.

## Percorso dei campioni

1. Il callback libhackrf riceve I/Q CI8 interlacciato. Il driver valida
   la lunghezza, assegna l'indice sommando le coppie già consegnate e copia
   il buffer USB nella coda nativa prima di restituirlo. L'indice conta
   ciò che arriva al callback. Non è un timestamp emesso dal dispositivo.
2. Il worker comune acquisisce uno slot nativo, copia CI8 in CI8 e rilascia
   lo slot. La conversione da CU8 RTL-SDR sottrae esattamente 128, mentre
   bladeRF SC8 Q7 conserva i byte e può fornire metadati temporali
   dal dispositivo. Questi frontend condividono la coda comune.
3. Il ricevitore usa il condizionatore bypass. Controlla indice, epoca e
   flag di gap, quindi assembla le finestre senza interpolare campioni.
   Il ring centrale conserva ogni finestra finché tutti i consumer
   hanno terminato. Ogni canale riceve gli stessi campioni e metadati.
4. L'acquisizione e il tracking usano la IF digitale calcolata come
   frequenza del segnale meno sintonia. Il decoder trae simboli e TOW
   dai prompt. La PVT richiede PLL, TOW, effemeridi e allineamento
   all'epoca di misura, poi valuta geometria, convergenza e residui.

Punti verificati nel codice:
[adattatore](../../../src/common/frontend/hackrf.c),
[ingress](../../../src/common/frontend/ingress.c),
[worker comune](../../../src/common/frontend/common.c),
[ring](../../../src/common/stream/ring.c),
[receiver](../../../src/receiver/core/receiver.c),
[tracking](../../../src/receiver/tracking/tracking.c),
[PVT](../../../src/receiver/navigation/pvt.c).

La coda nativa e il ring comune hanno ciascuno 128 slot nel profilo
provato. Il campo web `ingress_overflow_events` riflette il ring comune
perché `Common.Stats` sostituisce lo snapshot nativo. Il messaggio
dell'adattatore conserva il picco della coda nativa. Entrambe le code
preservano gli slot non ancora rilasciati. Con la policy `stop`, la
saturazione nativa interrompe l'acquisizione dei campioni e la saturazione
del ring comune termina il run dopo l'attesa prevista. Una discontinuità
nel dispositivo o prima del callback può sfuggire all'indicizzazione host.

## Metodo

Il riferimento E1/L1 era sempre 1575,420 MHz. Offset positivi indicano
una sintonia sopra il segnale e una IF digitale negativa. Tutti i run
della matrice hanno richiesto 65 s, profilo multiconstellazione con GPS L1 C/A
e 16 slot condivisi,
quattro worker di tracking, LNA 40 dB, VGA 26 dB, RF amp e bias spenti.
La matrice ha usato 1,75 MHz a 2,4 MS/s, 3,5 MHz a 4,092 MS/s e 5 MHz
alle tre velocità superiori. Il filtro rimane uguale al variare della
sintonia per ciascuna velocità. I run sono in successione con avvio a
freddo. La durata è destinata a uno screening e la variabilità temporale
impedisce di isolare completamente gli effetti della sintonia.

Gli snapshot sono campionati ogni 200 ms circa. Si conta un evento
collettivo per ogni gruppo di almeno tre uscite dal PLL entro un secondo
dalla prima uscita del gruppo.
Un'uscita può conservare lo slot in recupero. Il minimo e la mediana dei
PLL escludono i primi 20 s. Nelle tabelle la colonna PVT indica il primo
e l'ultimo snapshot con fix. Una PVT persa è il passaggio da soluzione
disponibile a indisponibile durante lo stesso run.

Nella build diagnostica si confrontano i CRC-32C dei byte dal callback
all'uscita del ring centrale, a blocchi di 524.288 coppie. La potenza,
il DC e gli estremi ADC sono stimati su una coppia ogni 16 prima della
coda nativa. Il firmware M0 è interrogato circa una volta al secondo.
La prova può evidenziare alterazioni di byte fra i punti strumentati,
shortfall rilevati dal firmware e variazioni di potenza I/Q. La copertura
firmware è limitata a quanto espongono quei contatori e la metrica di
potenza è a banda larga. Un tono stretto, un impulso più breve della
finestra o una variazione del riferimento richiedono misure ulteriori.

## Matrice senza strumentazione


| MS/s | Offset kHz | Filtro MHz | Durata s | PLL min/mediana | Eventi collettivi | PVT |
| ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 2,4 | -150 | 1,75 | 64,6 | 10/16 | 3 | — |
| 2,4 | 0 | 1,75 | 64,7 | 5/15 | 7 | — |
| 2,4 | +150 | 1,75 | 64,7 | 3/13 | 10 | — |
| 4,092 | -500 | 3,5 | 64,5 | 7/15 | 7 | — |
| 4,092 | 0 | 3,5 | 64,5 | 10/16 | 0 | 62,1–64,5 s |
| 4,092 | +500 | 3,5 | 64,4 | 6/12 | 4 | — |
| 8,1838 | -500 | 5 | 64,5 | 2/8 | 9 | — |
| 8,1838 | 0 | 5 | 64,7 | 3/12 | 15 | — |
| 8,1838 | +500 | 5 | 7,8 | — | 0 | stop per overflow |
| 12 | -500 | 5 | 64,7 | 9/16 | 0 | — |
| 12 | 0 | 5 | 64,8 | 14/16 | 0 | 39,0–51,8 s |
| 12 | +500 | 5 | 64,9 | 12/14 | 0 | — |
| 16,3676 | -500 | 5 | 64,7 | 1/16 | 2 | — |
| 16,3676 | 0 | 5 | 64,8 | 15/16 | 0 | 47,2–64,8 s |
| 16,3676 | +500 | 5 | 64,8 | 0/1 | 2 | — |

## Prove diagnostiche e confronto del filtro

| MS/s | Offset kHz | Filtro MHz | Durata s | PLL min/mediana | Eventi collettivi | CRC uguali | Shortfall M0 | Picco potenza dB | PVT |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 8,1838 | 0 | 5 | 114,5 | 3/7 | 9 | 1792/1792 | 0 | 0,75 | — |
| 8,1838 | 0 | 5 | 64,5 | 3/10 | 0 | 1010/1010 | 0 | 0,56 | — |
| 8,1838 | 0 | 5 | 134,7 | 4/16 | 9 | 2105/2105 | 0 | 0,72 | — |
| 8,1838 | +500 | 5 | 74,6 | 4/15 | 0 | 1167/1167 | 0 | 0,71 | — |
| 12 | 0 | 5 | 159,3 | 2/9 | 3 | 3650/3650 | 4 | 0,83 | 70,2–159,3 s |
| 16,3676 | 0 | 5 | 94,6 | 3/7 | 0 | 2961/2961 | 0 | 0,81 | — |
| 16,3676 | 0 | 15 | 94,5 | 1/7 | 2 | 2960/2960 | 1 | 1,56 | 63,0–80,9 s |

## Misura DC ai guadagni provati

Quattro catture CI8 da 3 s, 8,1838 MS/s, 1575,420 MHz e filtro 5 MHz.
Si escludono i primi 100 ms. Le statistiche sono mediane su finestre da
10 ms. DC e RMS sono espressi in conteggi ADC complessi.

| LNA / VGA dB | DC | RMS senza DC | DC / RMS dB | Coppie agli estremi ADC |
| --- | ---: | ---: | ---: | ---: |
| 40 / 26 | 3,32 | 10,40 | -9,90 | 0 |
| 32 / 34 | 3,32 | 9,03 | -8,65 | 0 |
| 24 / 42 | 2,95 | 9,22 | -9,90 | 0 |
| 40 / 26 | 3,30 | 10,44 | -9,94 | 0 |

## Risultati

- **Overflow software distinto.** Il run operativo a 8,1838 MS/s e
  +500 kHz si è fermato dopo 7,736 s di ingresso, con coda nativa a
  128/128 slot e 19.072 coppie conteggiate come scartate. Il ring comune
  mostrava 24 slot di picco e zero overflow. La ripetizione strumentata
  è arrivata a 75 s, con zero shortfall, zero alterazioni di CRC e
  nessuno stop. Il singolo stop è quindi insufficiente per attribuire il
  problema alla sintonia.
- **Perdita di campioni nel dispositivo.** A 12 MS/s, filtro 5 MHz,
  sintonia centrata, il contatore M0 passa da 0 a 2 e poi 4 shortfall
  fra circa 73 e 75 s. Il buffer firmware risulta il punto che segnala
  la perdita. Nel sorgente firmware upstream del provider, il ramo RX
  `rx_shortfall` scatta quando manca spazio per i prossimi 32 byte
  prodotti da SGPIO. Il massimo di 964.256 byte equivale a circa
  40,2 ms di CI8 al rate impostato. Il contatore non localizza il
  campione esatto né la causa della mancata evacuazione del buffer.
  Tutti i 3.650 CRC confrontati coincidono e gli indici host risultano
  continui. Tra 73,98 e 76,08 s si osservano 14 uscite dal PLL in due
  gruppi. Lo snapshot passa da 15 a 3 PLL, zero TOW validi e quattro
  effemeridi ancora presenti. La PVT diventa indisponibile a 76,28 s.
  Il solver registra zero osservazioni al campione 912.048.000 e il
  fix torna a 146,26 s.
- **Altri episodi con campioni host integri.** A 8,1838 MS/s e sintonia
  centrata si osservano nove gruppi collettivi in circa 115 s.
  Corrispondono tutti i 1.792 CRC verificati, senza salti degli indici,
  trasferimenti corti, shortfall M0 o clipping nei campioni esaminati.
  In prossimità delle cadute la potenza I/Q varia da −0,22 a +0,44 dB
  rispetto alla mediana del run. Questa misura rende poco plausibile
  l'accecamento per un burst a banda larga con saturazione in questo
  run. Restano compatibili un disturbo stretto o breve e una perturbazione
  di fase o del riferimento a monte del callback.
- **Filtro 5 contro 15 MHz.** A 16,3676 MS/s, 1575,420 MHz e guadagni
  invariati, la potenza I/Q mediana cresce da 96,2 a 202,3 conteggi
  ADC al quadrato (+3,23 dB). Il run a 15 MHz ha raggiunto la PVT, poi
  ha riportato un breve shortfall firmware di 544 byte e 15 uscite
  dal PLL in due gruppi tra 80,11 e 82,25 s. La PVT è sparita a
  81,23 s. Il run a 5 MHz non ha mostrato eventi collettivi,
  ma non ha raggiunto la PVT nei 95 s. L'ordine stop/start e un solo
  run per filtro impediscono di attribuire le differenze al filtro.
- **PVT persa con 16 PLL ancora attivi.** Nel primo run operativo
  a 12 MS/s il fix è sparito a 52,03 s. Nove canali erano ancora in
  PLL con TOW ed effemeridi e la PVT riportava otto satelliti contro
  cinque nello snapshot precedente. Il ramo del solver non era
  strumentato in quel run. È un episodio distinto dal caso in cui
  sono venute meno le osservazioni, e la causa specifica resta aperta.
- **DC.** La coppia 24/42 dB riduce il DC assoluto da circa 3,32
  a 2,95 conteggi, ma riduce anche l'RMS. Il DC relativo resta circa
  −9,9 dB, come a 40/26 dB. La coppia 32/34 dB peggiora il rapporto
  in queste catture. Il centro segnale rimane 1575,420 MHz in tutte
  le prove. La sintonia sposta il DC rispetto al segnale e cambia
  la porzione del segnale trasmessa dal filtro.

La cattura grezza aggiuntiva a 8,1838 MS/s contiene 529.841.024 coppie
continue. La stima spettrale da 6 kHz a 1 MHz per lato, con FFT Hann da
4.096 bin e finestre di osservazione da 100 ms, fornisce un controllo
di fondo. Nessun evento collettivo è caduto in quella cattura,
quindi costituisce un controllo di fondo. La ripetizione di 135 s ha
registrato 1.103.773.312 coppie e nove gruppi collettivi, con 2.105 CRC
uguali, zero shortfall in 134 letture e zero clipping campionato.
Nelle 161 finestre attorno alle cadute la potenza integrata da 6 kHz
a 1 MHz per lato varia fra −0,36 e +0,33 dB rispetto alla mediana
di riferimento. Nelle finestre lontane dalle cadute, esclusi i primi
10 s, varia fra −0,38 e +0,52 dB. Il massimo incremento in un bin
è 4,19 dB attorno alle cadute e 5,42 dB nei controlli. La misura
non individua un burst di energia nella banda esaminata associato alle
cadute. Restano fuori dalla misura le frequenze entro 6 kHz dal DC,
quelle oltre 1 MHz e impulsi che cadono fra gli spezzoni FFT.

Nella
[prova precedente](EVO_HACKRF_TRACKING_2026-12-09.md), la cattura
pre-condizionamento riprodotta in replay mostrava invece una variazione
comune da circa +117 Hz accompagnata da una rampa del ritardo di codice.
La firma è compatibile con una variazione del riferimento condiviso
tra RF e ADC. Per identificare quella causa fisica serve un riferimento
RF indipendente o un frontend parallelo nella stessa finestra temporale.

Nel complesso i sette run diagnostici producono 15.645 confronti CRC
senza divergenze. Le interrogazioni M0 valide sono 737. La presenza
di quattro shortfall nel run a 12 MS/s e di uno nel run a 16,3676 MS/s
identifica perdite prima del callback, pur in presenza di indici host
continui. Gli altri casi richiedono un meccanismo distinto o una misura
della continuità con un riferimento RF indipendente.

Artefatti sotto `build/hackrf-matrix-20261211-092723`. Le tabelle derivano
da `summary.json`, `navigation.json`, `iq-gains.json` e
`iq-validation.json` nei singoli run. La strumentazione su copie locali
usa l'hash del binario
`DE8B38B86B06FB7EC857E6FB4B5FAC59584B1817DB9EB24FE656C5E3A855B93C`.
La build diagnostica ha richiesto la copia locale della DLL RTL-SDR
dopo un errore di quoting nel post-build Windows. Durante le misure HackRF, libRTL-SDR e Windows rilevavano zero dongle.
Il confronto è stato eseguito dopo aver collegato la RTL-SDR.

Su Windows passano sette test mirati, inclusi gli adattatori HackRF
e RTL-SDR con dispositivi simulati, ingress/replay CI8 e CU8, flusso
comune, tracking, demodulazione e PVT. La convalida RF riguarda la
HackRF fisica. Le misure usano un solo esemplare e il polling di
diagnostica introduce transazioni USB di controllo durante i run
strumentati. La causa della saturazione del buffer firmware rimane
da distinguere fra disponibilità del trasporto e scheduling host.





## Confronto live RTL-SDR

Windows, RTL2838UHIDIR seriale `00000001`, tuner Elonics E4000. Tre prove
sequenziali da 105 s richiesti con il binario operativo usato nella
matrice HackRF. Stesso sample rate nominale di 2,4 MS/s, banda richiesta
di 1,75 MHz, stesso centro E1/L1, stesse finestre e profilo GNSS. Tuner
RTL in guadagno automatico, bias spento, correzione PPM a zero. Il formato
nativo CU8 entra nella stessa catena comune dopo conversione esatta a CI8.
Le antenne e la scena RF dei due dispositivi non sono state controllate
in ricezione simultanea. Durante questi run libhackrf non enumerava
una HackRF.

| Offset sintonia kHz | IF digitale kHz | Durata s | PLL min/mediana | Eventi collettivi | PVT |
| ---: | ---: | ---: | ---: | ---: | --- |
| −150 | +150 | 103,9 | 1/8 | 9 | Fix da 97,22 s, perso a 100,28 s |
| 0 | 0 | 103,7 | 1/15 | 1 | Fix da 55,22 s, perso a 72,26 s, recuperato a 85,25 s |
| +150 | −150 | 103,9 | 0/5 | 2 | Nessun fix |

In tutti e tre i run zero gap, coppie scartate, overflow ed errori di
trasporto riportati da EVO. Picco della coda comune 9/128 slot. I
contatori di continuità del dispositivo risultano non supportati.
Come per HackRF, l'indice dell'adattatore RTL-SDR conta le coppie
consegnate al callback e non localizza eventuali perdite precedenti.

Nel run centrato, tutte le 13 uscite del gruppo a 72,04–72,47 s
riguardano GPS e conservano inizialmente l'assegnazione. I PLL scendono
da 15 a 2. Quando la PVT diventa indisponibile, i canali con TOW valido
scendono da 11 a 3 mentre 15 conservano effemeridi. Il fix ricompare
circa 13 s dopo. Il sintomo collettivo si riproduce con il secondo
frontend. La prova non mette sullo stesso piano questo episodio e le
perdite già misurate dai contatori firmware HackRF.

Artefatti RTL-SDR sotto `build/rtlsdr-live-20261211-101057`, con profili
effettivi, `summary.json`, `navigation.json` e snapshot dei singoli run.

La ripetizione a −150 kHz con registrazione pre-condizionamento si è
conclusa con 297.204.224 coppie CI8. La cattura in questo punto avviene
dopo la conversione comune CU8→CI8. Sei gruppi collettivi, con un minimo
di zero e una mediana di 12 PLL attivi dopo 20 s. Due perdite di PVT
a 38,13 e 71,11 s. Nell'ultimo snapshot prima di ciascuna transizione
e nel primo successivo risultavano ancora 16 PLL, con TOW ed effemeridi
disponibili sui canali già usati. La caduta collettiva osservata segue
entrambe le transizioni PVT. Il run non identifica il ramo del solver.

L'analisi di tutte le coppie registrate in finestre di 10 ms non osserva
campioni agli estremi ADC. Nelle finestre attorno alle sei cadute,
la potenza senza DC resta fra −0,13 e +0,15 dB rispetto alla mediana
dei controlli. La misura spettrale in 122 finestre da 100 ms prossime
alle cadute fornisce −0,02–+0,16 dB integrati nella banda esaminata
entro 1 MHz dalla IF, con esclusione di ±6 kHz dal DC. Gli intervalli
di controllo dopo 10 s comprendono variazioni più ampie. Queste
misure non evidenziano un aumento di potenza associato alle cadute
in quella cattura.

Il replay a tempo reale, con lo stesso binario e profilo GNSS, ha
elaborato tutte le 297.204.224 coppie senza gap, overflow o errori.
Tutti i sei gruppi live ricompaiono nei medesimi intervalli della
registrazione, con scarto massimo di 60 ms fra gli indici riportati
dagli snapshot. Il primo gruppo inizia per entrambi allo snapshot
del campione 92.416.000. Nel gruppo maggiore, attorno a 71,5 s,
12 dei 15 PRN che escono dal PLL in live escono anche nel replay.
Il riuso degli stessi campioni riproduce il sintomo senza trasporto
USB live. La cattura può già contenere effetti RF, variazioni del
riferimento o tratti mancanti a monte del callback. Il replay usa
inoltre lo stesso DSP e non isola una sua eventuale risposta
deterministica. Dati del confronto in `replay-comparison.json`.

## Profilo operativo dopo il collegamento della HackRF

Due avvii sequenziali con la stessa HackRF, il binario operativo della matrice,
sintonia centrata e guadagni 40/26 dB. L'utente riferisce di aver aggiornato il
firmware. La versione installata non è stata interrogata in queste prove.

| MS/s | Filtro MHz | Durata s | PLL minimo/mediana dopo 20 s | Primo fix s | Perdite PVT | Fix finale |
| ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 4,092 | 3,5 | 149,82 | 10/15 | 51,07 | 1 | sì, 12 satelliti |
| 16,3676 | 5 | 179,87 | 0/12 | 98,11 | 2 | no |

A 4,092 MS/s la PVT è mancata da 132,04 a 142,16 s. Al primo snapshot senza
fix erano ancora presenti 14 PLL e 14 effemeridi, con zero TOW validi.
Entrambe le prove hanno riportato zero gap, overflow ed errori di trasporto.
Il profilo GPS HackRF distribuito adotta la prima configurazione come
mitigazione per questo setup. Il parsing del profilo distribuito restituisce
la stessa configurazione effettiva del run, salvo la directory di output.
Le prove sequenziali non isolano frequenza, filtro o variazioni della scena RF.
La precisione assoluta della PVT non è stata misurata.
Snapshot, configurazioni e riepiloghi in `build/hackrf-remedy-a8bc2490/`.

## Windows con le correzioni al recupero del tracking

Build Release MultiSDR con le modifiche locali, SHA-256
`FDC2C5BA9BDC16F25FA1A148813B810B507040531E164CE76D45653D5899B27C`.
Prova sulla stessa HackRF One con profilo `config/gps-hackrf.ini`,
4,092 MS/s, 3,5 MHz e sintonia centrata. In 154,86 s, primo fix a
21,11 s e nessuna perdita PVT successiva. Minimo e mediana di 16 PLL
dopo 20 s, 13 satelliti in PVT alla fine. Zero gap, overflow ed errori
di trasporto riportati, ring comune a 25 slot su 128 di picco.
I cinque test Windows di tracking, demodulazione GPS e Galileo, PVT
e adattatore HackRF simulato passano. Linux e macOS rimangono da eseguire
sulla stessa revisione. Snapshot live e configurazione effettiva in
`build/hackrf-recovery-19a94f30/`.

La stessa build in replay a un worker ha elaborato 328.367.360 coppie
della cattura HackRF del 9 dicembre, con zero gap, overflow ed errori
di trasporto. Il transitorio storico resta osservabile. Sei GPS escono
dal PLL nello snapshot a 31,817 s e sei a 32,642 s. I canali risultano
ancora attivi nei due snapshot. I dati del replay sono nella sottocartella
`replay` e la prova live stabile non dimostra l'eliminazione del
transitorio o delle sue conseguenze sulla disponibilità del TOW.
