# HackRF live e perdite collettive di tracking — 9 dicembre 2026

## Configurazione e metodo

Windows x64, NGene EVO 0.6.4, sorgente alla revisione `a935869` con gli
aggiornamenti locali della GUI. La prova principale ha usato il binario
Release operativo, SHA-256
`5DBC652140C609E49DD5B0F0C045F6481D4BF039FEF39E3EE36AE5447E955995`.

Parametri RF dello screenshot: 8,1838 Msps nominali, sintonia 1575,3815 MHz,
centro segnale 1575,4200 MHz, IF digitale +38,5 kHz, LNA 40 dB, VGA 26 dB,
amplificatore e alimentazione antenna spenti. Il filtro automatico ha
selezionato 8 MHz. Per le impostazioni GNSS non mostrate nello screenshot,
il profilo ha usato i default del binario: 16 slot condivisi, 4 worker di
tracking, GPS L1 C/A e nessuna soglia C/N₀ di rilascio. Il profilo effettivo è
salvato in `effective.json`. La prova principale ha lasciato spenti
registrazione e monitor spettrale e ha acquisito snapshot WebSocket ogni
200 ms circa.

## Run principale

Dalle 10:07:47 alle 10:17:46 CET, 599,54 s, 4.906.416.000 coppie elaborate
e 2.938 snapshot in stato running. Un solo run, una sola epoca del flusso,
58 assegnazioni di tracking terminate, 57 con PLL attivo nell'ultima
osservazione della stessa assegnazione. Zero gap contati, zero coppie
scartate dall'ingress, zero overflow software e zero errori di trasporto.
Picco della coda di ingresso 30/128 blocchi e della ring comune 1 blocco.

| Tempo trascorso | Evento osservato |
| --- | --- |
| 23,65–23,87 s | 5 perdite in 217 ms: G17, G19, G20, E7 ed E10. |
| 26,54–31,79 s | Nessun canale in PLL per circa 5 s dopo la perdita degli ultimi due GPS attivi. |
| 304,45–305,06 s | 11 perdite in circa 615 ms a regime. Restano 5 canali in PLL, poi 2 a 315,19 s. |
| 458,85–459,28 s | 14 perdite in circa 432 ms, con passaggio da 16 a 2 PLL attivi. |
| 599,33 s | Ultimo snapshot, 16 canali in PLL. |

Prima dell'episodio a 304 s i prompt GPS passano da errori di fase
contenuti a oscillazioni molto più ampie. Il modulo dei prompt più forti
e il C/N₀ restano apprezzabili. Il M2/M4 stima il C/N₀ dalla potenza e
può quindi restituire un valore alto anche con fase di portante instabile.
Il processo rimane running durante gli episodi.

Gli indici HackRF di EVO avanzano sulle coppie consegnate al callback.
Il run principale misura la continuità software su tali coppie.
Il firmware può scartare coppie a monte senza lasciare un buco negli
indici del callback. In questo binario i contatori hardware HackRF sono
riportati come non supportati.


## Causa del ritorno in acquisizione

La build diagnostica locale ha conservato 40,15 s del secondo live.
La registrazione pre-condizionamento si è interrotta con un errore del
recorder dopo 328.367.360 coppie. I dati precedenti sono leggibili e
indicizzati da campione 0. I 40 letture M0, circa uno al secondo,
hanno restituito zero shortfall e zero errori del dispositivo. Nessun
canale è stato rilasciato dal ramo di discontinuità locale.

A 19,353–19,425 s di segnale il rapporto PLL dei GPS G15, G13, G10 e
G14 è sceso sotto 0,4. A 20,353–20,425 s gli stessi quattro tracker
hanno raggiunto `failureMs=1100` e sono stati rilasciati. G15 e G14
indicavano ancora 47,75 e 45,73 dB-Hz. Una correlazione indipendente
sul CI8 mostra un aumento delle variazioni di fase già prima del
rilascio, con ampiezze prompt mediane simili. La potenza I/Q media
integrata tra 19,35 e 20,35 s varia di circa +0,002 dB rispetto
all'intervallo 18,75–19,10 s. Queste misure localizzano il degrado della
fase e la decisione di rilascio, senza identificare l'origine fisica
del transitorio.

Il replay a un worker ha riprodotto il rilascio di G5 allo stesso
campione del live, 66.781.495 (8,160 s), per lo stesso ramo e con
C/N₀ pari a circa 36,9 dB-Hz. Tra 8,109 e 8,192 s il replay ha perso
11 GPS. L'insieme dei satelliti acquisiti prima del transitorio era
diverso tra le due esecuzioni. Il gruppo di perdite è quindi
riproducibile anche senza dispositivo attivo durante l'elaborazione
e senza il pool di più tracker.

La cronologia attribuisce il timeout PLL e il rilascio verso
`NG_CHANNEL_ACQUISITION` al commit `062ecdc` (`PVT test 2`,
15 novembre 2026). In `Complete` il contatore cresce di 100 ms
per ogni controllo sotto soglia e si azzera oltre 0,8. Nell'intervallo
fra le due soglie conserva il debito. Oltre 1.000 ms viene azzerato
`snapshot.active`. `Track` ora restituisce nominalmente
`NG_CHANNEL_HOLDOVER`, transizione introdotta da `76909c4`.
`Refresh` cancella subito lo slot inattivo e lo rimette in
`NG_CHANNEL_ACQUISITION` alla fine dello stesso blocco. La lavorazione
in holdover non avviene. La supervisione NCO e il recupero a caldo
Classic sono indicati come incompleti nella migrazione di EVO.

I file della prova sono in `build/hackrf-live-10m-20261209-100746/`.
`timeline.csv` e `summary.json` riassumono il live principale.
`trace/receiver.log` e `replay-serial/receiver.log` registrano il ramo
e il campione di ogni rilascio. Le copie C strumentate e i runner
risiedono sotto `build/`. La build operativa non è stata strumentata.

## Correlazione fra portante e codice, 11 dicembre 2026

Il riesame della cattura CI8 pre-condizionamento a 8,1838 Msps trova due
intervalli con frequenza residua comune ai GPS. Il tempo è riferito
all'indice delle coppie I/Q nel file.

| Intervallo approssimato | Incremento di portante | Deriva aggiuntiva del picco C/A |
| --- | ---: | --- |
| 19,24–20,45 s | +116–117 Hz su G15, G14, G10 | +0,59, +0,57, +0,69 campioni/s |
| 31,47–32,27 s | circa +117 Hz su G14, G17, G10, G5, G12 | +0,46, +0,55, +0,68, +0,80, +0,48 campioni/s |

I Doppler residui provengono dal picco spettrale del prompt complesso
elevato al quadrato, con frequenza riportata alla portante. Per il codice
si usa un correlatore C/A indipendente con finestre non coerenti di 48 ms,
interpolazione parabolica fra tap separati da un campione e un fit del
ritardo costituito da deriva di fondo più rampa limitata all'evento.
Il modello con rampa ha residui RMS inferiori al modello con soli salti
ai bordi su tutti gli otto tracciati. Nel primo intervallo, la stima del
picco differisce al massimo di 0,037 campioni quando si usa una portante
fissa al posto di quella corretta durante l'evento.

Un rallentamento frazionario comune dell'oscillatore RF e del clock ADC
di 0,074 ppm produce uno spostamento positivo di circa 116,5 Hz a L1 e
una deriva positiva di circa 0,605 campioni/s a 8,1838 Msps. I segni e gli
ordini di grandezza misurati sono compatibili con questa ipotesi. La
firma distingue una variazione della scala temporale da un semplice
salto del solo LO o da un singolo blocco mancante. L'origine fisica
rimane da misurare sul riferimento o con un tono RF indipendente. Le
40 interrogazioni M0 del run hanno riportato zero shortfall, e gli
indici dell'adattatore contano solo le coppie arrivate al callback.
[Schema a blocchi HackRF One](https://hackrf.readthedocs.io/en/stable/hardware_components.html).

Il replay della stessa cattura con un worker, sul binario Windows Release
in build/agnss-validation-msvc/Release/ngene.exe, ha elaborato 328.367.360
coppie senza gap, overflow o errori di trasporto. Fra 31,71 e 32,64 s gli
snapshot del primo replay a tempo reale mostrano sei uscite dal PLL
(G10, G14, G12, G5, E7, G13). Un'uscita dal PLL comprende il ritorno in FLL
o l'holdover e può conservare l'assegnazione. Le assegnazioni dipendono
dal momento di esecuzione dei job di acquisizione. SHA-256 del binario
6A3D15B9B7E1E967AC115AC1CB856F7D0B417392FAC2AC72AD46EFA26E982268.

### Frequenza di campionamento e banda RF

A 16,3676 Msps il flusso CI8 vale 32,7352 MB/s, il doppio rispetto
a 8,1838 Msps. Con banda automatica, i profili osservati passano da 8 a
15 MHz. Frequenza di campionamento e filtro possono quindi influenzare
rispettivamente trasporto e carico di elaborazione, e la potenza fuori
dalla banda utile che raggiunge l'ADC.

Nelle registrazioni fisiche del 28 novembre con un altro esemplare
HackRF, a parità di sample rate, sintonia e guadagni, il percentile 95
della deviazione standard I nelle prime 11.500 finestre nominali da
1 ms passa da 22,81 conteggi ADC con filtro da 15 MHz a 7,53 con
filtro da 5 MHz. Le finestre sopra 15 conteggi passano da 1.196 a zero.
Le componenti più forti fuori DC durante gli impulsi del run a 15 MHz
sono intorno a −5 e −6 MHz. Sono registrazioni stop/start e questa
misura descrive la sensibilità al filtro in quel setup. I dati non
attribuiscono il salto di +117 Hz della cattura del 9 dicembre alla
larghezza di banda.

Due replay a tempo reale dei primi 120 s delle catture del 27 novembre
(capture-2 HackRF e SiGe) usano lo stesso binario, due worker, 16 slot e
lo stesso budget di acquisizione. Tra 30 e 120 s, su snapshot ogni
circa 200 ms, la HackRF a 16,3676 Msps mostra minimo/mediana 10/16 PLL,
due uscite isolate e nessuna caduta collettiva. La SiGe a 8,1838 Msps
mostra 11/14 PLL e zero uscite osservate. Entrambi i replay arrivano
a fine file selezionato con zero gap, overflow o errori di trasporto.
Le catture sono state registrate in tempi diversi, con i rispettivi
profili RF, e il replay non esercita il trasporto USB. La frequenza
delle cadute in funzione del sample rate rimane da misurare in live
con filtro, guadagni e sintonia fissi.

Script, configurazioni, log e risultati del riesame sono sotto
build/frontend-tracking-study-20261210/. I JSON timing-model.json,
timing-model-31s.json e event-31s-carrier.json contengono le stime
per satellite. Il primo replay SiGe a tempo reale si è interrotto per
idle timeout ed è stato ripetuto fino alla fine del segmento impostato.
Le enumerazioni libhackrf e PnP di Windows hanno rilevato zero HackRF
disponibili durante il riesame.
