# S3 · prova live Linux con SiGe e HackRF

Questo documento conserva le prove del ramo sperimentale diretto. Nel ramo
SDK attuale si omettono le opzioni `NGENE_HACKRF_RX_BACKEND`,
`NGENE_HACKRF_USB_QUEUE_DEPTH` e `NGENE_RTLSDR_RX_BACKEND`. Per riprodurre
la geometria SDK a 16 richieste usare `NGENE_HACKRF_PROVIDER=SOURCE` e
`NGENE_HACKRF_EXTENDED_QUEUE=ON`.

Una sola sorgente attiva per sessione. In entrambe le sessioni il ricevitore GNSS
di EVO elabora il flusso live. L'azione **Apply & start GNSS** salva il profilo,
apre RX e attiva GNSS. Le regolazioni e l'avvio della registrazione usano i
controlli della console esistente.

## Build e avvio sulla macchina Linux

Usare i sorgenti di questa consegna in una cartella separata. Occorrono un
compilatore C11, CMake 3.26 o successivo e gli header e la libreria di sviluppo
libusb 1.0. Questa build usa la variante HackRF diretta a 16 richieste e il
frontend nativo SiGe. Il firmware FX2 è già incluso nell'eseguibile.

```sh
cmake --preset linux-release -B build/s3-live-linux \
  -DNGENE_WITH_WEB=ON -DNGENE_WITH_HACKRF=ON -DNGENE_WITH_SIGE=ON \
  -DNGENE_HACKRF_RX_BACKEND=LIBUSB -DNGENE_HACKRF_USB_QUEUE_DEPTH=16 \
  -DNGENE_PROFILE_ACQUISITION_JOBS=OFF
cmake --build build/s3-live-linux --parallel --target ngene
```

Dalla stessa directory lanciare il servizio con una cartella per la prova.
Il file di avvio raccoglie versione, enumerazione USB e output del servizio.

```sh
run_dir="$PWD/build/s3-live-linux/evidence-$(date -u +%Y%m%dT%H%M%SZ)"
mkdir -p "$run_dir"
exe="$PWD/build/s3-live-linux/ngene"
{
  uname -srm
  getconf _NPROCESSORS_ONLN
  ldd "$exe"
  "$exe" --version
  "$exe" --list-devices
  stdbuf -oL -eL "$exe" --web --port 8090 --output-dir "$run_dir/receiver"
} 2>&1 | tee "$run_dir/service.log"
```

Per SiGe l'utente di esecuzione deve poter aprire sia l'identità FX2 di
avvio `1781:0b39` sia quella nativa `16c0:072f` dopo il caricamento
del firmware. `--list-devices` mostra la situazione prima dell'avvio RX.
Il seriale è facoltativo quando c'è un solo candidato del tipo selezionato.

Per aprire la console da un altro computer, dal computer del browser usare
`ssh -N -L 8090:127.0.0.1:8090 utente@host-linux` e aprire
`http://127.0.0.1:8090`. Usare lo stesso numero di porta sui due lati.

## Sequenza dalla UI

1. Aprire **System health → Start live log** prima della prima sessione.
   Lasciare la scheda visibile. Il log riusa la telemetria già ricevuta dal
   browser, con una riga al secondo e righe aggiuntive per le transizioni.
2. Usare **Load INI** nell’intestazione di EVO per caricare
   [sige-live-linux.ini](../../../development/profiling/SDR/sige-live-linux.ini)
   e controllare il tipo di sorgente nella scheda **RX front end** di
   **EVO configuration**. Il rate, la sintonia e l'IF SiGe sono
   fissi. Se necessario, indicare il seriale. **Apply & start GNSS** avvia
   acquisizione e tracking sullo stream. Verificare che **GNSS Receiver**
   risulti **Active**. Lasciare terminare i 120 secondi.
3. A ricevitore fermo caricare
   [hackrf-live-linux.ini](../../../development/profiling/SDR/hackrf-live-linux.ini).
   Il profilo imposta la stessa geometria EVO e lo stesso rate e centro
   nominali di SiGe. Il filtro HackRF è 8 MHz e i guadagni iniziali sono
   16 dB LNA e 20 dB VGA. Tararli dalla UI per l'antenna usata e avviare
   di nuovo con **Apply & start GNSS**. Il log riporta il profilo salvato
   e la revisione applicata.
4. Per una prova aggiuntiva con carico concorrente, durante una sessione
   con GNSS attivo usare **Recording & replay → Start recording** e
   fermare la registrazione dopo 10–20 s. Attivare anche **Signal
   Monitoring** se si vuole misurare il caso con i plot. Il log riporta
   quando registrazione e monitoraggio entrano in funzione. A questo rate
   l'I/Q CI8 usa circa 16,4 MB/s. Il file `.meta.ini` associato alla
   registrazione riporta il completamento e le perdite note.
5. Con l'ultimo RX fermo, usare **Stop live log → Download JSON** in
   **System health**. Il JSON è disponibile anche dopo un errore RX e
   include l'ultimo stato ricevuto, le code, gli errori, lo stato dei
   canali e la qualifica del PVT. Un'interruzione della telemetria o una
   scheda nascosta lascia una discontinuità nella cronologia del browser.
   Una ricarica della pagina azzera il log in memoria.

Per l'analisi inviare **`ngene-live-*.json` e `service.log`**. Se si
registra, aggiungere il sidecar `.meta.ini`. Il JSON include gli INI
applicati e può contenere seriali e percorsi locali. Esclude i campioni
I/Q e le coordinate PVT.

## Lettura dei risultati

Cercare crescita regolare delle coppie elaborate con `receiver_active=true`.
Verificare il messaggio finale e distinguere overflow, scarti, errori di
trasporto e arresto a tempo. SiGe può riportare un gap iniziale di durata
ignota per allineamento dei marker. Un gap successivo o un errore di marker
richiedono diagnosi. Controllare il picco della coda comune nei due profili
e il picco della coda nativa quando disponibile. Confrontare lo stato
dei canali e del PVT a parità di antenna, profilo GNSS e carico.

Le due radio usano front-end RF e ADC diversi. Il log valuta la stabilità
operativa e gli eventi osservabili. Per qualificare la continuità fisica
serve un riferimento indipendente. La prova Linux con dispositivi reali
è in attesa dei risultati dell'operatore.

## Evidenza locale

Windows x64 Release, base EVO `9832b22` e sorgenti di questa consegna.
Sono passati sette contratti CTest, inclusi SiGe e HackRF USB simulati,
flusso comune, replay, ciclo del controller e runtime libusb unico.
La build minima SiGe più HackRF diretto ha passato i tre contratti USB
e di pacchetto applicabili. Il test browser `tests/web_live_validation.cjs` ha salvato entrambi i
profili live e ha usato un replay deterministico per verificare
l'avvio GNSS dalla UI, la registrazione concorrente, il fermo
ordinato e il download del JSON anche dopo un errore d'ingresso,
sia in MultiSDR sia nella build minima. Il controllo di layout sui blocchi C modificati
passa. Il target di layout globale segnala difformità preesistenti.
Le verifiche native Linux e macOS e quelle RF restano aperte per questa
consegna storica.

## HackRF su CLKIN e RTL-SDR E4000 · 22 dicembre 2026

EVO `f183183` con le modifiche locali di calibrazione e GUI. Gentoo x86-64,
GCC 15.2.1, libusb 1.0.30. HackRF One MAX2839 e RTL-SDR E4000 collegate alla
stessa antenna LNIKS. La verifica del clock ha riportato `CLKIN status: clock
signal detected` con il PortaPack H2 scollegato. La build per questa
configurazione usa libusb direttamente per HackRF, con 16 richieste RX, e
librtlsdr per E4000. `ldd` conferma che l'eseguibile carica libusb e librtlsdr.
Il backend RTL diretto ha riconosciuto e rifiutato l'E4000 con un messaggio
dedicato. Per la prova fisica del backend RTL diretto serve un R820T.

```sh
cmake --preset linux-release -B build/rx-clock-e4000 \
  -DNGENE_WITH_WEB=ON -DNGENE_WITH_HACKRF=ON -DNGENE_HACKRF_RX_BACKEND=LIBUSB \
  -DNGENE_HACKRF_USB_QUEUE_DEPTH=16 -DNGENE_WITH_RTLSDR=ON \
  -DNGENE_RTLSDR_RX_BACKEND=SDK -DNGENE_PROFILE_ACQUISITION_JOBS=OFF
cmake --build build/rx-clock-e4000 --parallel --target ngene
```

La calibrazione E4000 ha completato 756 combinazioni RF/IF e ha selezionato
21,5 dB RF e 45 dB IF in entrambe le scansioni, da circa 89 s ciascuna. La prima scansione HackRF a 16 MS/s si interrompeva con
`HackRF USB firmware shortfalls=1, M0 error=1`. Con i tentativi limitati sulle
misure interrotte, la scansione con RTL-SDR e build concorrenti ha proposto
40/20 dB con amplificatore spento. Ha misurato 177 regolazioni e ne ha
scartate 75 per continuità I/Q. Ripetendo la prova a radio singola, tutte le
252 regolazioni fisiche sono state misurate in 35,1 s senza scarti. La
regolazione accettata in questa seconda scansione era 40/36 dB con
amplificatore acceso. Le impostazioni della prova PVT a 4,092 MHz sono
quelle della prima scansione.

### PVT a freddo

Le sessioni da 180 s usano `config/gps-hackrf.ini` e
`config/gps-rtlsdr.ini` con i guadagni misurati, Kalman statico e registrazione
disattivata. Il tempo del primo fix qualificato è misurato da richiesta di avvio.
L'RMSE è calcolato in ECEF sul riferimento LNIKS, contando ogni epoca
qualificata una sola volta dal polling a 4 Hz.

| Sorgente | Fs (MHz) | Primo fix qualificato | Epoche qualificate | RMSE 3D | Gap / campioni persi / errori USB |
| --- | ---: | ---: | ---: | ---: | --- |
| RTL-SDR E4000 via SDK | 2,4 | 38,2 s | 142 | 3,44 m | 0 / 0 / 0 |
| HackRF diretta con CLKIN | 4,092 | 36,4 s | 101 | 20,68 m | 0 / 0 / 0 |

A 4,092 MHz, la HackRF ha pubblicato sette epoche con quattro osservazioni e zero gradi di
libertà. Nelle altre 44 epoche disponibili ma non qualificate, il residuo RMS
del codice ha superato 15 m. G21 aveva il residuo assoluto più alto in 36 di
queste 44 epoche. Il risultato individua un contributo da esaminare nelle
osservabili. La qualifica e il calcolo PVT usano le regole già presenti.

### Ripetizione del profilo HackRF storico

Prova a freddo da 300 s, HackRF diretta con CLKIN, Fs 8,1838 MHz, sintonia
1,5753815 GHz, IF +38,5 kHz, filtro 8 MHz e LNA/VGA 16/20 dB con
amplificatore spento. Profilo `development/profiling/SDR/hackrf-live-linux.ini`,
LMS e registrazione disattivata, come nel confronto storico. Il primo fix
qualificato è arrivato a 41,5 s. Sono state osservate 259 epoche qualificate
fino al termine, con RMSE 3D di 4,93 m e mediana di 4,27 m. Nessun gap,
campione perso o errore di trasporto è stato segnalato. La perdita del fix
osservata nella campagna precedente non è ricomparsa in questa sessione.

Sul PC Linux, la copia isolata e i log della prova si trovano sotto
`build/rx-clock-review/`. Ogni cartella PVT contiene `applied.ini`,
`status.ndjson`, `service.log` e `summary.json`. Le regressioni mirate Linux e
Windows hanno superato i contratti USB, calibrazione e PVT applicabili.
I test browser Windows hanno verificato le unità, il profilo SiGe fisso e
il ciclo di calibrazione. Il test browser generale si ferma più avanti con
HTTP 404 nel download dell'indice della registrazione. La verifica nativa
macOS resta aperta.
