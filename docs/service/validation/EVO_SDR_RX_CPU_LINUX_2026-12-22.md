# Trasporto SDR e costo CPU su Linux

22 dicembre 2026 · EVO `f183183` con le modifiche della campagna CLKIN.
Gentoo x86-64, GCC 15.2.1, Xeon E3-1241 v3, libusb 1.0.30. HackRF One r9
con firmware 2026.01.3, API 1.10 e clock esterno rilevato su CLKIN.
HackRF e RTL-SDR E4000 erano presenti sullo stesso hub USB 2.0. Il banco ha
usato una radio alla volta.

## Percorsi nel ricevitore

| SDR | Adattatore con SDK | Adattatore libusb di EVO | Copertura |
| --- | --- | --- | --- |
| HackRF One | libhackrf, callback RX e coda nativa EVO | Controlli vendor e letture bulk asincrone. La pubblicazione segue l'ordine di invio delle richieste. | A/B fisico sulla stessa radio |
| RTL2832U | librtlsdr, callback RX. Supporta anche la regolazione IF dell'E4000. | Inizializzazione demodulatore, controllo tuner R820T e bulk ordinato CU8. | Misura SDK dell'E4000. Il percorso diretto è stato verificato con i contratti USB simulati e richiede un R820T per l'A/B fisico. |
| bladeRF | libbladeRF, `bladerf_sync_rx` con formato nativo e timestamp di campionamento. | Candidato da implementare. | Per sostituire lo SDK serve preservare formato, timestamp, gestione dei timeout e dei campioni mancanti. |
| ADALM-Pluto | libiio 0.x, contesto USB, refill e conversione dei canali I/Q secondo il formato IIO. | Candidato da implementare. | Per sostituire libiio serve coprire i controlli IIO, il formato dei canali e la chiusura del flusso. |
| SiGe | Profilo fisso su FX2. | Percorso libusb indipendente già presente, con decodifica dei marker SiGe. | Nessun confronto SDK previsto per questo banco. |

HackRF e RTL-SDR usano lo stesso ingresso nativo e lo stesso lettore comune
EVO dopo la consegna del payload. Entrambi i percorsi HackRF producono CI8.
Le protezioni osservabili riguardano errori USB, ripetizioni I/Q riconosciute,
eventi firmware e overflow delle code. HackRF e RTL-SDR in questi profili
non dispongono di un timestamp dispositivo per ogni campione. I contatori
del banco misurano il trasporto osservato dall'host.

## Metodo

Il [banco RX](../../../development/profiling/SDR/rx_probe_linux.c) usa
`NgFrontendOpen` e `NgReceiverRunEx` con bypass, senza canali GNSS,
registrazione, monitoraggio o server HTTP. Il [driver di misura](../../../development/profiling/SDR/rx_cpu_linux.py)
raccoglie CPU utente e kernel del processo con `wait4`, comprensive dei
worker USB e della coda comune. Il costo normalizzato è il tempo CPU
totale in ms diviso per le coppie elaborate in milioni. Il run è valido
se termina regolarmente, elabora entro la tolleranza del 1% sulle coppie attese e
riporta zero gap, perdite software ed errori di trasporto.

Per HackRF si alternano gli eseguibili con la stessa geometria di
16 richieste da 262.144 byte, stessi profili, analoga build Release e
stessa libusb di sistema. Il confronto SDK usa libhackrf 2026.01.3 compilata
dal provider EVO con la patch di profondità della coda. La libreria
upstream ne usa quattro. I rate di 16 e 8,1838 MS/s usano rispettivamente
filtri da 15 e 8 MHz, LNA/VGA 16/20 dB e amplificatore spento. Per RTL E4000
si usa librtlsdr 2.0.3 a 2,4 MS/s con RF/IF a 21,5/45 dB.

I log Linux sono in `build/sdr-cpu-evidence`. Ogni prova conserva profilo,
stdout, contatori e CPU. La prova breve con il CLI è esplorativa, dato che
quel percorso attiva anche i worker GNSS.

## Risultati HackRF a parità di coda

Tre sessioni da 25 s per backend e per rate, in ordine alternato. La CPU
riporta la mediana del tempo utente più kernel del processo. Il conto
CPU esclude il lavoro del kernel eseguito fuori dai thread del processo.

| Fs (MS/s) | libhackrf, s CPU | Diretto, s CPU | libhackrf, ms/milione di coppie (min–max) | Diretto, ms/milione di coppie (min–max) | Differenza del diretto |
| --- | ---: | ---: | ---: | ---: | ---: |
| 16 | 0,693 | 0,653 | 1,732 (1,604–1,738) | 1,632 (1,543–1,670) | −5,8% |
| 8,1838 | 0,359 | 0,382 | 1,758 (1,718–1,858) | 1,870 (1,844–1,894) | +6,4% |

Tutte le 12 sessioni sono terminate regolarmente, con zero gap,
perdite software o errori di trasporto segnalati. A 16 MS/s sono state
elaborate 399.916.672 coppie per sessione e a 8,1838 MS/s 204.480.504.
Il primo completamento conteneva 131.072 coppie (256 KiB) in tutte le
sessioni. Il bilancio tra coppie ricevute, elaborate e scartate alla
chiusura torna in ogni prova. I picchi delle due code erano
9 blocchi al rate maggiore e 17 al rate minore per entrambi i backend.
I contratti USB simulati verificano anche ordine dei completamenti,
contenuto dei buffer e cancellazione.

Il diretto resta un percorso praticabile sulla HackRF One Linux provata.
Il vantaggio CPU cambia segno tra i due profili e gli intervalli si
sovrappongono a entrambi i rate. Si mantengono le due opzioni HackRF
e i provider degli altri SDR.

### SDK di sistema

La libhackrf 2026.01.3 installata sul PC Linux usa quattro richieste.
Nelle due sessioni di controllo a 16 MS/s ha usato 0,682 s CPU su 25 s
come mediana, cioè 1,705 ms per milione di coppie (1,633–1,777), con
zero gap, perdite software o errori di trasporto segnalati. Il confronto
principale usa invece la stessa profondità su entrambi i backend.

### RTL-SDR E4000

Due sessioni da 25 s a 2,4 MS/s con banda automatica e librtlsdr.
La mediana è 0,185 s CPU per sessione, pari a 3,093 ms per milione
di coppie (3,017–3,169). Entrambe hanno elaborato 59.899.904 coppie con
zero gap, perdite software o errori di trasporto segnalati. Lo SDK ha
allocato 15 buffer USB zero-copy. La prima consegna conteneva 256 KiB e
i due picchi di coda erano 55 blocchi. Il backend diretto ha identificato
fisicamente E4000 e ha rifiutato la sessione indicando il backend SDK.
La CPU del percorso diretto resta da misurare su un R820T.

I contratti Linux per HackRF diretto, controllo e ownership RTL2832U e
adattatore librtlsdr sono passati.


## Riproduzione storica

Le opzioni `LIBUSB` qui sotto si riferiscono alla revisione della campagna,
non al ramo SDK successivo. Il confronto richiede una copia del ramo diretto
archiviato e i sorgenti del banco. I test sul solo SDK restano riproducibili
sul ramo attuale omettendo il selettore del backend.

```sh
probe="$PWD/development/profiling/SDR/rx_probe_linux.cmake"
cmake --preset linux-release -B build/cpu-hackrf-sdk \
  -DCMAKE_PROJECT_NGene_INCLUDE="$probe" -DNGENE_WITH_HACKRF=ON \
  -DNGENE_HACKRF_RX_BACKEND=SDK -DNGENE_HACKRF_PROVIDER=SOURCE \
  -DNGENE_HACKRF_EXTENDED_QUEUE=ON -DNGENE_WITH_RTLSDR=ON
cmake --preset linux-release -B build/cpu-hackrf-direct \
  -DCMAKE_PROJECT_NGene_INCLUDE="$probe" -DNGENE_WITH_HACKRF=ON \
  -DNGENE_HACKRF_RX_BACKEND=LIBUSB -DNGENE_HACKRF_USB_QUEUE_DEPTH=16 \
  -DNGENE_WITH_RTLSDR=ON
cmake --build build/cpu-hackrf-sdk --target rx_probe_linux
cmake --build build/cpu-hackrf-direct --target rx_probe_linux
python3 development/profiling/SDR/rx_cpu_linux.py \
  --source hackrf --rate 16000000 --seconds 25 --rounds 3 \
  --output build/cpu-hackrf-16m \
  build/cpu-hackrf-sdk/rx_probe_linux build/cpu-hackrf-direct/rx_probe_linux
```

## Ripetizione sul solo adattatore nativo

Il banco `rx_native_probe_linux` apre `NgFrontendOpenNative`,
consuma le viste della coda nativa, controlla indice, epoca e flag di gap
e le rilascia. Il payload resta nel buffer nativo. Il binario
evita il lettore comune, il ricevitore GNSS, il monitor e la registrazione.

Il run scarta 400 ms di preriscaldamento e misura 5 s di flusso attivo.
Il tempo CPU si legge da `CLOCK_PROCESS_CPUTIME_ID`, con il contributo
del thread lettore misurato separatamente tramite
`CLOCK_THREAD_CPUTIME_ID`. Apertura, preriscaldamento e chiusura restano
fuori dalla finestra CPU. Il denominatore è il numero di coppie I/Q
consumate durante la finestra. Per HackRF si conserva la geometria di
16 richieste da 256 KiB per entrambi i backend. La coda nativa ha
blocchi di 16.384 coppie e 128 slot.

La portante resta a 1,5753815 GHz; le variabili sono Fs e il filtro
HackRF associato a ciascun rate. Per ogni rate HackRF si eseguono
dieci coppie adiacenti SDK/diretto, cinque per ordine, e per ogni rate
E4000 dieci prove SDK. L'ordine dei rate cambia da un blocco al
successivo con seme fisso. I processi sono vincolati alle CPU logiche
2 e 3, su due core fisici distinti. Una sola radio riceve per volta.

Si salvano tutti i trial, inclusi quelli eventualmente falliti.
La misura primaria usa tutte le sessioni con flusso valido. Si segnalano i trial oltre 0,25 core di CPU utente esterna, stimata da `/proc/stat` sottraendo il tempo utente del processo. I tick kernel, IRQ e softirq e i cambi di contesto sono
registrati a parte. La politica del governor e i normali processi Linux
restano attivi durante le misure.

```sh
cmake --build build/cpu-hackrf-sdk --target rx_native_probe_linux
cmake --build build/cpu-hackrf-direct --target rx_native_probe_linux
taskset -c 2,3 python3 development/profiling/SDR/rx_native_cpu_linux.py \
  --sdk build/cpu-hackrf-sdk/rx_native_probe_linux \
  --direct build/cpu-hackrf-direct/rx_native_probe_linux \
  --rounds 10 --seconds 5 --output build/cpu-native-matrix
```

### Risultati sul solo adattatore

Tutti i 90 trial sono validi, con zero gap, perdite software ed errori
di trasporto segnalati. Il carico utente esterno stimato ha raggiunto
al massimo 0,0172 core. Nessuna prova ha superato il limite di
segnalazione da 0,25 core. Anche la verifica di sensibilità con
limite più stretto, 0,05 core, conserva tutti i trial. Non è stato
scartato alcun risultato CPU.

| HackRF Fs (MS/s) | SDK, ms CPU per milione di coppie (min–max) | Diretto, ms CPU per milione di coppie (min–max) | Differenza appaiata mediana del diretto | Intervallo bootstrap 95% |
| --- | ---: | ---: | ---: | ---: |
| 4,092 | 1,188 (1,161–1,197) | 1,447 (1,432–1,450) | +21,8% | +20,7%…+23,2% |
| 8,1838 | 1,184 (1,169–1,193) | 1,272 (1,259–1,286) | +7,5% | +7,1%…+8,3% |
| 16 | 1,178 (1,165–1,192) | 1,262 (1,252–1,275) | +7,1% | +6,5%…+7,7% |

Il diretto ha consumato più CPU in 30 coppie su 30. A 16 MS/s il
tempo mediano del processo era 94,35 ms con SDK e 101,07 ms con diretto.
Il thread lettore era a circa 9 ms con entrambi. Gli intervalli
bootstrap ricampionano le dieci coppie di ciascun rate, con 10.000
ricampionamenti. Il precedente banco includeva il lettore comune e
il ciclo del ricevitore. Questa misura circoscrive il confronto
ad adattatore, dispatcher USB e coda nativa.

| RTL-SDR E4000 Fs (MS/s) | SDK, ms CPU per milione di coppie (min–max) | SDK, ms CPU per finestra di 5 s |
| --- | ---: | ---: |
| 1,024 | 1,037 (1,012–1,053) | 5,42 |
| 2,048 | 0,890 (0,789–0,907) | 9,21 |
| 2,4 | 0,892 (0,868–0,908) | 10,76 |

Per E4000 i risultati misurano il costo assoluto di librtlsdr.
Il confronto diretto richiede un tuner supportato da quel backend.
I dati per trial sono conservati sul PC Linux in
`build/sdr-cpu-evidence/native-matrix-10/{results.json,trials.csv}`.
