# S3 · prova live Linux con SiGe e HackRF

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
Le verifiche native Linux e macOS e quelle RF restano aperte.
