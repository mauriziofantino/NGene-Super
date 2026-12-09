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
