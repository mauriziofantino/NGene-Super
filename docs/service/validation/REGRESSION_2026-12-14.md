# NGene EVO · Verifica delle regressioni del 14 dicembre 2026

Verifica sul working tree a partire da `0115e10`. Le ottimizzazioni restano sospese.
Le misure sono del singolo banco Windows x64 con la sua antenna. L'eseguibile
iniziale è stato conservato a parte. La sua provenienza esatta dal commit
non è stata certificata. I percorsi sotto `build/audit14` sono evidenze locali
escluse da Git e possono contenere la posizione dell'antenna.

## Risultati live

HackRF, L1, antenna power off, amp on, LNA 40 dB, VGA 34 dB, quattro worker
e budget di acquisizione 4. A 8,1838 Msps la banda è 7 MHz, a 16,3676 Msps
è 15 MHz. Venti canali principali salvo FGO con 26. EGNOS sul canale
ausiliario 65. In Assisted con prior si usa la mediana delle posizioni
qualificate di una sessione Cold precedente nello stesso sito, raggio 10 km,
incertezza Doppler 750 Hz salvo la prova dedicata alla fase. Le prove
online con prior partono senza orbite locali. SNTP abilitato esplicitamente
su time.windows.com. Le prove sono sequenziali e alcune coincidono con
build o test. I tempi indicano secondi di segnale. La prima posizione può
essere provvisoria. Il conteggio usa epoche uniche per campione.

| Prova locale | Msps | Durata s | Primo fix s | Fix | Qualificati | Max frame SBAS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| cold-before, binario iniziale | 16,3676 | 90 | 30,002 | 57 | 55 | 77 |
| assisted-baseline, binario iniziale senza prior | 16,3676 | 175 | 35,002 | 130 | 127 | 80 |
| assisted-online-bkg, LMS | 16,3676 | 100 | 9,001 | 33 | 24 | 27 |
| assisted-8m-offline, LMS | 8,1838 | 145 | 2,004 | 144 | 133 | 142 |
| assisted-8m-online-kalman, dinamico | 8,1838 | 125 | 10,012 | 115 | 115 | 119 |
| assisted-8m-phase-fgo, Doppler disattivato | 8,1838 | 110 | 9,011 | 83 | 82 | 89 |
| assisted-8m-online-dlr-final, LMS | 8,1838 | 160 | 4,006 | 156 | 151 | 141 |
| warm-8m-priority, sola priorità in acquisizione | 8,1838 | 63 | 51,053 | 5 | 5 | 21 |
| assisted-8m-online-dlr-check, LMS | 8,1838 | 63 | 6,008 | 57 | 54 | 52 |
| cold-8m-control | 8,1838 | 63 | 32,034 | 32 | 32 | 60 |
| assisted-offline-reuse | 8,1838 | 45 | 4,006 | 42 | 39 | — |

Le prime righe sono prove intermedie. Le ultime verificano il profilo DLR
aggiornato. La prova offline riusa anche SNTP ancora valido, con 23,4 ms di incertezza.
Le differenze di visibilità, carico e stato RF impediscono di
attribuire il delta di TTFF alla sola assistenza. I contatori di gap e perdite
software sono rimasti a zero. Il driver HackRF non misura tutte le eventuali
discontinuità hardware. Nessuna verifica di accuratezza assoluta live.

### EGNOS e PVT

- L'implementazione GEO da `51018bb` pubblicava gli stati del dispatcher
  nell'interfaccia dei canali, dove 1 significa acquisizione e 2 tracking.
  Nel binario iniziale erano già presenti frame validi e correzioni mentre
  il canale attivo risultava in acquisizione. Inoltre le brevi sospensioni
  per carico potevano scartare la cattura parziale. Ora si sospende il worker
  conservando la cattura. Generatori G2 per 121 e 136, soglie, raffinamenti,
  conferma e decoder SBAS restano invariati. Il test sintetico attraversa
  entrambi i PRN con sospensioni ogni 20 ms e successivo gap. Sul live
  il canale, il seed e il decoder concordano su 136 con Kalman e 121 con LMS.
  Fino a 9 e 10 GPS corretti rispettivamente. Il canale ausiliario segue
  un GEO alla volta.
- La revisione `d1ba76d` ha introdotto l'elaborazione PVT asincrona rispetto
  a `70c7352`. Sono stati verificati invio, completamento, generazione,
  proprietà della cache, controllo dell'epoca e raccolta del risultato.
  Nei blocchi osservati il campione PVT continua ad avanzare. Nel test FGO
  intorno a 91 s il solver scarta un'epoca con dieci osservazioni, poi si
  perdono i tempi RF. A 96 s si contano 12 PLL e zero TOW utilizzabili.
  Nel test a 16,3676 Msps il ricevitore torna a produrre fix entro 96 s.
  Nessun deadlock riprodotto. La causa comune delle perdite di sincronismo
  resta da isolare. Un contatore software nullo non esclude un problema RF.
- Nel test LMS da 160 s il primo fix è a 4,566 s di parete. Cinque epoche
  provvisorie precedono 151 qualificate consecutive. La coda campionata
  dall'API raggiunge circa 16,4 ms. Senza reset periodici, `pvt.available`
  conserva l'esito grezzo, `current` richiede ricevitore attivo e dati entro
  2 s sia sul contatore di campioni sia dall'ultima pubblicazione monotona.
  `last_qualified` separa l'ultima posizione qualificata. Le righe in
  holdover non contribuiscono. GUI, mappa e lista canali verificano `current`.

### A-GNSS e Windows

- `d1ba76d` aveva reintrodotto Hot locale. Il profilo viene migrato ad
  Assisted. Per l'uso senza rete e i percorsi dei dati vedere
  [avvio assistito](../STARTUP_ASSISTANCE.md).
- Nel binario iniziale mancava il backend HTTP. Il manifest Windows
  include ora libcurl con TLS e libarchive. Nel test da 160 s SNTP ha
  risposto prima dell'acquisizione con incertezza di 27,7 ms. BKG ha reso
  1.797.343 byte, 191 aggiornamenti, 32 GPS e 24 Galileo validi. In 59 fix
  sono state usate orbite assistite. G30 è stato confermato con Doppler
  ristretto, G05, G10 e G12 con fase ristretta. La prova FGO conferma G12
  con zero righe Doppler saltate. La fase richiede una precedente soluzione
  RF qualificata e non anticipa da sola il primo fix. La FFT copre ancora
  il periodo completo. In Warm con limite zero, 10 GPS e 7 Galileo previsti,
  nessuna restrizione, nessuna conferma blu.
- Il prodotto giornaliero DLR per il giorno 348 restituiva HTTP 404. Il
  giorno concluso 347 ha restituito HTTP 200, 1.814.178 byte e zero
  aggiornamenti utilizzabili. Nella stessa sessione BKG ha fornito 172
  aggiornamenti, E16 è stato confermato con Doppler e G10 con fase.
  La distribuzione avviene al termine del giro dei provider e al successivo
  aggiornamento PVT. Un trasferimento lento può quindi ritardare la consegna.
- La prova locale `native_provider_loopback` usa il worker C, HTTP 404,
  RINEX gzip locale e HTTP, RTCM 1019 su NTRIP v2 e 1046 su v1. Il vecchio
  trattamento HTTP di ICY 200 OK restituiva zero byte. Ora la risposta
  v1 viene validata prima di decodificare RTCM. Nessuna prova del caster
  pubblico autenticato in assenza delle credenziali.
- Verificato `ngene.exe --web --port 4321` nella build Release multisdr
  con `captures/receiver.ini` contenente `type=b210`, frontend non supportato.
  Bootstrap e stato rispondono con console ferma e avviso a terminale.
  Profilo invariato byte per byte. Con `--config` esplicito l'errore resta
  bloccante. Il salvataggio esplicito può sostituire il vecchio profilo.

## Replay storici e controlli

Replay in tempo reale con `development/profiling/B8/replay.cjs` e riferimento
`development/profiling/TTFF/lniks.json`. Le prove sono Cold, prive di dati
di assistenza contemporanei. Nessun gap o campione perso.

| Cattura del 27 novembre | Riferimento | Risultato | RMS 3D prima → dopo |
| --- | --- | --- | --- |
| RTL-SDR 12:12:40, capture-1, 0–90 s, 216.000.000 campioni | binario iniziale | 25 fix in entrambe, TTFF 65,001 s, 57 → 55 frame SBAS | 7,59 → 7,09 m |
| HackRF 12:00:04, capture-2, 75–147 s, 1.178.467.200 campioni | archivio ttff70/async-hackrf-check | 30 fix in entrambe, TTFF 42,002 s | 54,66 → 51,26 m |

I massimi 3D del nuovo replay sono 13,47 m e 147,97 m. Una coppia di prove
non basta per concludere che l'accuratezza sia migliorata. La misura
`replay-lab.cjs async` è su copia separata intermedia senza modifiche al main
operativo. In 72.003 finestre HackRF, media 368,77 µs, p95 501 µs, massimo
4,729 ms, 56 finestre oltre 1 ms contro 88 nella misura archiviata.
La deadline rigida di 1 ms resta aperta.

Windows Release MSVC multisdr, 39/39 CTest, poi ripetuti i tre test di
assistenza e PVT dopo ulteriori assert. Edge headless con
`web_pvt_map.cjs`, `web_ui.cjs --assistance-only` e `web_modules.cjs` superati.
Linux GCC 14 Debian in Docker, Release web e file senza SDR, 33/33 CTest.
Verifica clang-format superata per i file C/H modificati. Il target completo
segnala violazioni in file preesistenti. CI nativa, macOS e Linux con SDR
restano da verificare. Per ripetere le prove RF vedere
[istruzioni del banco](../../../development/profiling/TTFF/README.md).

## Sessione pomeridiana e casi da riprodurre per i PLL

Binario di partenza `cd705db`, HackRF L1, IF zero, amp spento, LNA 40,
VGA 26. Nelle prove Cold si usano 20 canali con EGNOS, LMS e quattro
worker. Nelle ultime due prove si replica il profilo utente con 16 canali,
EGNOS disabilitato, quattro worker e monitor attivo. I campioni sono
nominali. I conteggi delle transizioni PLL sono derivati da snapshot
ogni circa 250 ms e includono rientri in FLL e holdover.

| Prova | Rate e filtro | Durata | Fix disponibili / qualificati | Uscite PLL osservate |
| --- | --- | ---: | ---: | ---: |
| cold-user-16m | 16 Msps, 15 MHz | 95 s | 0 / 0 | 117 |
| cold-user-8m | 8,1838 Msps, 7 MHz | 95 s | 67 / 67 | 2 |
| cold-user-repeat-16m | 16 Msps, 15 MHz | 95 s | 14 / 12 | 158 |
| cold-user-16m-bw7 | 16 Msps, 7 MHz | 90 s | 0 / 0 | 44 |
| assisted-user-profile-8m-online-cached, Kalman statico | 8,1838 Msps, 7 MHz | 145 s | 77 / 77 | 92 |
| assisted-user-profile-8m-online-cached-fgo | 8,1838 Msps, 7 MHz | 130 s | 12 / 0 | 251 |

- Tutte le prove riportano zero gap, drop o errori di trasporto software.
  Il contatore di perdite hardware della HackRF è indisponibile nel
  servizio. Al rate più basso la prova Cold ha prodotto 67 fix consecutivi
  a partire da 28,030 s. Le prove sono sequenziali. Il filtro da solo
  non ha recuperato il fix a 16 Msps e a 8,1838 Msps restano cadute.
- Kalman statico. Al campione 139.280.000 (17,019 s) il primo fix è qualificato.
  Intorno a 80 s di parete, si osserva 16 → 7 PLL in uno snapshot con nove
  Galileo che escono dal PLL. Nello snapshot successivo escono tre GPS.
  Il campione PVT 647.184.000 passa a zero TOW. Il fix riprende al campione
  696.336.000 e cade nuovamente al campione 819.216.000. In totale 52 epoche
  senza posizione dopo il primo fix. La coda di ingresso ha raggiunto 20
  blocchi su 128 senza overflow. Episodi, canali, Doppler, CN₀ e seed sono
  in `timeline.jsonl`. Il PVT continua a elaborare nuove epoche.
- FGO. Il primo fix è al campione 491.536.000 (60,062 s). Le prime due
  soluzioni usano quattro Galileo, zero gradi di libertà del codice,
  GDOP 40,98–41,06. Il residuo quasi nullo è quello di un sistema con
  tante misure quante incognite. Da 62 a 71 s si usano cinque Galileo,
  GDOP 32,20–33,00. A 72 s si perdono tutti i TOW. Nessuna delle dodici
  posizioni soddisfa il criterio di qualifica. Distanza rispetto alla
  mediana delle ultime posizioni dello stesso run di 16–21 m nelle
  prime due epoche, 0,5–8,9 m nelle dieci successive. Questa distanza
  descrive solo il transitorio interno. La finestra FGO contiene fino a
  cinque epoche e al primo nodo manca il vincolo di moto fra epoche.
  La vista PVT ora espone quante epoche effettive contiene la finestra.
  Il filtro, le soglie e la presentazione della validità mantengono
  i criteri esistenti.
- L'analisi PLL dedicata può partire dagli scatti di 80 e 100 s della
  prova Kalman e dai decadimenti delle due prove 16 Msps. I log locali
  non contengono i campioni I/Q. Per risalire al disturbo fisico servono
  campioni pre-condizionamento e un riferimento di misura indipendente.
  Le firme RF misurate il 9 dicembre sono riportate nel
  [report HackRF](EVO_HACKRF_TRACKING_2026-12-09.md).
- Con last fix e raggio 10 km, limite 750 Hz e provider BKG/SNTP
  la GUI live ha mostrato 15 celle blu e una rossa. La copia del profilo
  originale è in `build/audit14/receiver-before-agps-bounds.ini`.
  Il profilo utente conserva rate, guadagni e metodo PVT.

Nel replay HackRF 75–147 s con riferimento LNIKS, FGO e LMS danno
30 fix e TTFF 42,002 s. Con FGO, RMS 3D di 14,52 m sui primi cinque
fix e 5,47 m sui 25 rimanenti. I primi cinque hanno tutti sei misure e
GDOP 17,40. Il replay e il live descrivono cause concorrenti nella fase
iniziale, geometria e lunghezza della finestra. Per isolare i due effetti
serve una serie a osservabili e seed identici.


## Ordine degli eventi durante le cadute del fix

Rilettura del 15 dicembre dei log HackRF a 8,1838 Msps, confrontando i
campioni consecutivi della stessa assegnazione e dello stesso epoch.

- Kalman statico, `assisted-user-profile-8m-online-cached/timeline.jsonl`.
  Tra 100,79 e 101,06 s di parete, G06 e G29 rimangono in PLL mentre
  il Doppler filtrato diminuisce di 44,0 e 43,1 Hz. I canali con TOW
  passano da 8 a 1. La prima pubblicazione senza posizione arriva a
  101,87 s, al campione PVT 819.216.000.
- Nello stesso log, a 80,13 s il PLL passa da 16 a 7 canali e il TOW
  scende da 9 a 0. Il salto di 35,5 Hz di G25 compare nello snapshot
  a 80,66 s, insieme alla pubblicazione senza posizione.
- FGO, `assisted-user-profile-8m-online-cached-fgo/timeline.jsonl`.
  Tra 72,00 e 72,26 s il TOW scende da 5 a 0. La prima pubblicazione
  senza posizione arriva a 72,53 s. Lo snapshot di perdita del TOW
  mostra variazioni Doppler fino a 1,2 Hz tra assegnazioni comparabili.

I contatori di gap e campioni persi sono a zero in queste finestre.
Gli snapshot sono distanziati di circa 0,27 s e il PVT pubblica
separatamente. L'ordine interno agli snapshot e la causa fisica restano
da verificare sullo stesso flusso I/Q, allineando frequenza NCO,
Doppler filtrato, stato PLL/holdover e TOW al contatore di campioni.

## Mappa PVT

Il selettore conserva traccia, centro, stato del FIX e preferenza nel browser.
OpenStreetMap raster e OpenFreeMap Liberty, Positron e 3D usano la rete solo
quando la vista PVT mostra il rispettivo sfondo. Track only visualizza le
soluzioni locali senza interrogare cartografia. MapLibre GL JS e il worker
vengono serviti dalla console locale. I test Edge esercitano cambi di stile
mentre arrivano nuove epoche, perdita di fix e reset di sessione. Con dati
OpenFreeMap reali, il rendering di edifici e marker è stato verificato su
un punto di prova pubblico a Torino. La prova usa un punto pubblico, separato dalla ricezione RF. Il pacchetto installa la licenza MapLibre.
