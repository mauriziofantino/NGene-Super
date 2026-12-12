# Confronto PVT su catture RF

12 dicembre 2026 · EVO cf00872559c387cc7d2ba8dc35a16949b80faebf · Windows x64, MSVC Release.

## Risultato

Il bias del centroide e la dispersione attorno al centroide misurano effetti
diversi. Sui 51 fix comuni della seconda cattura HackRF, LMS ha 13,01 m di
bias 3D e 58,58 m di dispersione. Kalman statico porta la dispersione a
18,33 m e il bias a 25,72 m. Kalman dinamico e FGO portano l’RMSE a circa
30,3 m, con bias di 21,74 m. Il centroide di tutti e tre i metodi temporali
rimane soprattutto sopra il riferimento.

Nella finestra HackRF a partire da 150 s, LMS ha 37,29 m di bias e 49,01 m
di dispersione. I tre metodi temporali scendono a 6,35–6,48 m di dispersione,
mentre il bias sale a 44,19–44,51 m. Dei circa 44 m di bias, 42 m sono
verticali. Nella ripetizione SiGe 2, il Kalman statico porta la dispersione
da 38,45 a 5,66 m e il bias da 12,75 a 21,52 m. Anche SiGe 1 mostra un
incremento del bias con i filtri. Qui però il centroide LMS è già a
0,81 m dal riferimento e la dispersione LMS è 12,02 m.

RTL-SDR fornisce un esito diverso. Sulle 67 epoche comuni, Kalman statico
riduce l’RMSE da 26,83 a 6,18 m. Il bias scende da 10,87 a 2,88 m.
Kalman dinamico e FGO hanno il bias minore, 1,38 m, e un RMSE di 7,18 m.
Sulle 40 epoche con GPS, Galileo e BeiDou, gli RMSE di LMS, LMS pesato,
Kalman statico, Kalman dinamico e FGO sono rispettivamente 7,21, 6,40,
2,70, 4,04 e 4,04 m. Sulle altre 27 epoche, GPS e Galileo, l’RMSE LMS
è 41,34 m. Il sottoinsieme a tre costellazioni si è verificato in altre
epoche del replay, quindi il confronto dei sottoinsiemi da solo non isola
l’effetto causale di BeiDou.

## Metodo

- Replay CI8 in tempo reale, a freddo, a partire dagli offset del file in
  tabella. RTL-SDR 2,4 Msps, SiGe 8,1838 Msps, HackRF 16,3676 Msps. I file
  conservano i parametri originali nei sidecar. Il profilo usa GPS L1 C/A,
  Galileo E1, BeiDou B1C, correzione ionosferica broadcast, 20 canali, 4 worker
  di tracking e budget di acquisizione di 4 core. L’assistenza è disattivata.
- Una copia di prova ricavata dalla revisione indicata esegue a ogni epoca
  le cinque chiamate a NgPvtComputeEstimated sugli stessi snapshot di
  tracking, con stato temporale indipendente per metodo. Il ramo del
  ricevitore pubblica LMS con lo stesso percorso della build operativa.
  Il confronto si appoggia all’output per epoca di questa copia, non al
  polling HTTP. Nessuna modifica al codice operativo.
- LNIKS, posizione indipendente dell’antenna fornita dall’utente, è il
  riferimento per le catture del 27 novembre. Le differenze ECEF sono
  ruotate in Est, Nord e Up. Bias 3D è la norma del vettore medio. Dispersione
  3D è l’RMS delle distanze dal centroide. RMSE 3D è l’RMS delle distanze
  dall’antenna. Per gli stessi fix si verifica l’identità
  RMSE² = bias² + dispersione². Il P95 usa il rango superiore.
- La cattura SiGe 1 è finalizzata come incompleta nei metadati. I primi
  120 s sono nel file e sono stati riletti integralmente senza gap. Per
  HackRF del 26 novembre manca un riferimento indipendente associato. La
  clip locale di circa 1,60 s resta fuori dalla matrice a freddo.
- Le registrazioni dei frontend sono state prese in momenti diversi. I
  risultati qualificano le finestre registrate. Le prove sono statiche e
  non coprono prestazioni in movimento o ricezione RF dal vivo.

## Disponibilità

| Finestra | Prove PVT | LMS | LMS pesato | Kalman statico | Kalman dinamico | FGO | Comuni | Stessa geometria | Tre costellazioni | Gap / persi |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RTL-SDR · 75–175 s | 100 | 67 | 67 | 67 | 67 | 67 | 67 | 67 | 40 | 0 / 0 |
| SiGe 1 · 0–120 s | 120 | 44 | 44 | 44 | 44 | 44 | 44 | 44 | 26 | 0 / 0 |
| SiGe 2 · 75–175 s, primo avvio | 100 | 0 | 4 | 4 | 4 | 4 | 0 | 0 | 0 | 0 / 0 |
| SiGe 2 · 75–175 s, ripetizione | 100 | 29 | 29 | 29 | 29 | 29 | 29 | 29 | 15 | 0 / 0 |
| HackRF 2 · 75–175 s | 100 | 51 | 51 | 51 | 51 | 51 | 51 | 51 | 0 | 0 / 0 |
| HackRF 1 · 150–250 s | 100 | 11 | 11 | 11 | 11 | 11 | 11 | 11 | 0 | 0 / 0 |
| HackRF 1 · 0–100 s | 100 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 / 0 |
| HackRF 26 novembre · 0–115 s | 115 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 / 0 |

## Accuratezza e dispersione

Le statistiche di posizione si riferiscono alle epoche comuni con gli stessi satelliti. Il primo avvio SiGe 2 compare a parte perché i suoi quattro fix pesati non hanno un fix LMS corrispondente. TTFF misurato dall’inizio del replay.

| Finestra | Metodo | Fix | TTFF (s) | Bias E/N/U (m) | Bias 3D | Disp. 3D | RMSE 3D | P95 3D | Max 3D | RMSE orizz. |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| RTL-SDR · 75–175 s | LMS | 67 | 33,00 | 0,98 / -3,00 / -10,40 | 10,87 | 24,53 | 26,83 | 63,17 | 78,50 | 8,77 |
| RTL-SDR · 75–175 s | LMS pesato | 67 | 33,00 | 0,78 / -2,80 / -9,13 | 9,58 | 24,90 | 26,69 | 64,69 | 78,09 | 8,68 |
| RTL-SDR · 75–175 s | Kalman statico | 67 | 33,00 | 2,22 / -0,02 / 1,82 | 2,88 | 5,46 | 6,18 | 10,08 | 36,51 | 2,97 |
| RTL-SDR · 75–175 s | Kalman dinamico | 67 | 33,00 | 1,20 / 0,56 / -0,39 | 1,38 | 7,04 | 7,18 | 12,03 | 36,51 | 2,78 |
| RTL-SDR · 75–175 s | FGO | 67 | 33,00 | 1,20 / 0,56 / -0,39 | 1,38 | 7,04 | 7,18 | 12,03 | 36,51 | 2,78 |
| SiGe 1 · 0–120 s | LMS | 44 | 76,01 | 0,75 / -0,18 / -0,25 | 0,81 | 12,02 | 12,05 | 23,42 | 31,60 | 6,28 |
| SiGe 1 · 0–120 s | LMS pesato | 44 | 76,01 | -0,94 / 0,49 / 0,93 | 1,41 | 11,88 | 11,96 | 21,35 | 28,69 | 6,00 |
| SiGe 1 · 0–120 s | Kalman statico | 44 | 76,01 | -2,71 / -0,93 / -4,79 | 5,59 | 3,66 | 6,68 | 10,79 | 11,15 | 3,36 |
| SiGe 1 · 0–120 s | Kalman dinamico | 44 | 76,01 | -1,73 / -1,41 / -3,24 | 3,93 | 5,12 | 6,46 | 10,93 | 11,18 | 3,14 |
| SiGe 1 · 0–120 s | FGO | 44 | 76,01 | -1,73 / -1,41 / -3,24 | 3,93 | 5,12 | 6,46 | 10,93 | 11,18 | 3,14 |
| SiGe 2 · 75–175 s, primo avvio | LMS pesato | 4 | 76,01 | -3,26 / -10,20 / -25,43 | 27,59 | 26,01 | 37,92 | 63,37 | 63,37 | 12,97 |
| SiGe 2 · 75–175 s, primo avvio | Kalman statico | 4 | 76,01 | -3,82 / -11,39 / -29,62 | 31,96 | 26,84 | 41,74 | 63,37 | 63,37 | 14,04 |
| SiGe 2 · 75–175 s, primo avvio | Kalman dinamico | 4 | 76,01 | -3,82 / -11,39 / -29,61 | 31,95 | 26,84 | 41,73 | 63,37 | 63,37 | 14,04 |
| SiGe 2 · 75–175 s, primo avvio | FGO | 4 | 76,01 | -3,82 / -11,39 / -29,61 | 31,95 | 26,84 | 41,73 | 63,37 | 63,37 | 14,04 |
| SiGe 2 · 75–175 s, ripetizione | LMS | 29 | 71,01 | 0,16 / -7,82 / -10,06 | 12,75 | 38,45 | 40,51 | 80,39 | 91,83 | 17,05 |
| SiGe 2 · 75–175 s, ripetizione | LMS pesato | 29 | 71,01 | 0,16 / -7,82 / -10,06 | 12,75 | 38,45 | 40,51 | 80,39 | 91,83 | 17,05 |
| SiGe 2 · 75–175 s, ripetizione | Kalman statico | 29 | 71,01 | -3,17 / -10,64 / -18,43 | 21,52 | 5,66 | 22,25 | 28,48 | 28,70 | 11,31 |
| SiGe 2 · 75–175 s, ripetizione | Kalman dinamico | 29 | 71,01 | -2,74 / -10,14 / -17,09 | 20,06 | 8,46 | 21,77 | 30,13 | 30,65 | 10,95 |
| SiGe 2 · 75–175 s, ripetizione | FGO | 29 | 71,01 | -2,75 / -10,18 / -17,18 | 20,16 | 8,28 | 21,79 | 30,13 | 30,65 | 10,96 |
| HackRF 2 · 75–175 s | LMS | 51 | 42,01 | 2,85 / 1,41 / 12,62 | 13,01 | 58,58 | 60,01 | 110,49 | 170,41 | 14,91 |
| HackRF 2 · 75–175 s | LMS pesato | 51 | 42,01 | 2,85 / 1,41 / 12,62 | 13,01 | 58,58 | 60,01 | 110,49 | 170,41 | 14,91 |
| HackRF 2 · 75–175 s | Kalman statico | 51 | 42,01 | 3,82 / 4,89 / 24,96 | 25,72 | 18,33 | 31,58 | 50,13 | 54,11 | 7,26 |
| HackRF 2 · 75–175 s | Kalman dinamico | 51 | 42,01 | 2,85 / 4,70 / 21,04 | 21,74 | 21,06 | 30,27 | 53,75 | 58,79 | 7,08 |
| HackRF 2 · 75–175 s | FGO | 51 | 42,01 | 2,85 / 4,70 / 21,03 | 21,74 | 21,05 | 30,26 | 53,75 | 58,79 | 7,08 |
| HackRF 1 · 150–250 s | LMS | 11 | 57,01 | -0,62 / 12,64 / 35,07 | 37,29 | 49,01 | 61,58 | 102,45 | 102,45 | 16,57 |
| HackRF 1 · 150–250 s | LMS pesato | 11 | 57,01 | -0,62 / 12,64 / 35,07 | 37,29 | 49,01 | 61,58 | 102,45 | 102,45 | 16,57 |
| HackRF 1 · 150–250 s | Kalman statico | 11 | 57,01 | 0,64 / 13,31 / 42,13 | 44,19 | 6,47 | 44,66 | 50,51 | 50,51 | 13,42 |
| HackRF 1 · 150–250 s | Kalman dinamico | 11 | 57,01 | 0,66 / 13,30 / 42,23 | 44,28 | 6,48 | 44,76 | 50,65 | 50,65 | 13,43 |
| HackRF 1 · 150–250 s | FGO | 11 | 57,01 | 0,74 / 13,32 / 42,47 | 44,51 | 6,35 | 44,96 | 50,65 | 50,65 | 13,44 |

## Interpretazione

Nei 62 fix comuni delle due finestre HackRF del 27 novembre con fix,
il confronto appaiato usa quattro GPS e un Galileo. Cinque misure
determinano tre coordinate e due bias di orologio. Il sistema può
restituire un residuo quasi nullo anche con una posizione lontana dal
riferimento. Nella finestra 150–250 s, il picco LMS è di 102,45 m a
211,005 s del file, con errore verticale di 99,31 m e VDOP 13,35.
LMS e LMS pesato coincidono numericamente in queste epoche.

Il Kalman e il grafo ricevono soluzioni d’epoca pesate. Un errore
persistente a monte può sopravvivere al filtraggio o diventare dominante
quando le oscillazioni si attenuano. Kalman dinamico e FGO coincidono entro
1,1 × 10⁻⁸ m su RTL-SDR e SiGe 1. Sulle finestre con differenze, lo
scostamento massimo osservato è di 2,73 m in HackRF 1. L’RMSE di FGO non
emerge come sistematicamente migliore di quello del Kalman dinamico. La
causa fisica dei bias nelle singole osservabili resta da isolare.

Nel primo replay appaiato SiGe 2, LMS emette zero fix e gli altri metodi
quattro. Nella ripetizione con lo stesso profilo e la stessa finestra,
tutti arrivano a 29. Il replay separato con eseguibile operativo e LMS
ne osserva 47. Per HackRF 2 il conteggio LMS è 51 in entrambi gli avvii,
ma solamente dieci campioni condividono anche gli stessi satelliti tra
i due avvii. Questo effetto motiva l’uso degli stessi snapshot per il
confronto degli stimatori. I conteggi appaiati includono ogni tentativo PVT
e quelli dei replay operativi sono deduplicati dal polling.

## Evidenze e riproduzione

- In build/pvt-rf-cf00872/ ogni cartella paired-* conserva gli SHA-256
  degli ingressi, il profilo effettivo, la timeline e i record PVT_PAIR.
  fixes-enu.csv contiene gli scarti per epoca. metrics.json contiene
  statistiche per tutti i fix, per epoche comuni, per eguale geometria
  e per combinazione di costellazioni.
- paired-bank.diff, build-paired.cmd e run-paired.ps1 conservano le
  modifiche della copia di prova, la build e la matrice di replay.
  analyze.cjs, check-paired.cjs, tables.cjs e plots.cjs ricostruiscono le
  metriche, verificano l’LMS appaiato contro l’LMS pubblicato nello stesso
  processo e generano tabelle e grafici.
- CTest mirati PVT, contratto replay e ciclo di vita del controller, 3/3.
  Il test browser del modulo ricevitore ha superato anche la selezione
  dell’estimatore. La build di prova ha prodotto un eseguibile funzionante.
  Il post-build di raccolta DLL si è fermato sul quoting di cmd.exe e le
  prove si sono svolte con il runtime già disponibile sul sistema.
