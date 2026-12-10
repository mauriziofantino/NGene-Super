# Generatore digitale · fattibilità, accettazione e milestone

Proposta da discutere sulla base EVO `b202582`, 10 dicembre 2026. La [specifica della demo](GENERATORE_GNSS.md) descrive perimetro, componenti, scenario e flussi. I numeri di dimensionamento qui sotto sono calcoli. Le sole prestazioni osservate citate provengono da misure storiche del ricevitore. Nessun generatore EVO è stato qualificato in questa fase.

## Quale lavoro deve rispettare una deadline

| Strategia | Prima dello start | Durante il run | Quando conviene, limite da misurare |
| --- | --- | --- | --- |
| Tutto real-time | Validazione, allocazioni, apertura ingressi locali | Selezione epoche NAV, propagazione, bit e campioni lungo l'intero percorso | Utile per scenari modificabili durante il run. I picchi ai cambi di issue e messaggio gravano sulla stessa deadline dei campioni. |
| Precalcolo dello scenario e streaming | Tabelle di visibilità, geometria e messaggi per l'intera durata, traiettoria risolta | Interpolazione e sintesi dei soli blocchi richiesti | Run breve ripetibile, costo campione più prevedibile. Startup e memoria crescono con durata e satelliti. Serve un bound sull'errore d'interpolazione. |
| Ibrida con orizzonte limitato | Congelare archivio, traiettoria, seed e primo orizzonte di stati/bit | Un produttore prepara la finestra successiva, il sintetizzatore conserva fasi e avanza a indice di campione | Candidata se il costo del precalcolo completo diventa significativo. Misurare ritardo del produttore, contesa, heap massimo ed eventi a cavallo della finestra. |
| Offline, stesso motore | Preparazione uguale allo streaming | Produzione senza pacing e raw con sidecar e verità per epoca | Riferimento ripetibile, compatibile con FILE e strumenti terzi. Spazio e tempo di scrittura crescono con la durata. |

**Prova iniziale.** Misurare il flusso interamente in streaming, con geometria aggiornata a cadenza propria e sintesi SIMD per blocchi. Verificare insieme errore numerico, throughput e deadline. Se il costo dei modelli o i loro picchi impediscono di rispettare il budget, provare un orizzonte limitato e poi il precalcolo dello scenario completo, misurando anche memoria e tempo prima dello start.

### Percorso SIMD della sintesi

Partire dalle primitive EVO per codice e portante. Misurare separatamente
produzione delle repliche, somma I/Q e quantizzazione. Valutare buffer
contigui con I e Q separati, elaborazione a lotti e accumuli indipendenti
per campione, così il compilatore o i backend SIMD possono elaborare
più campioni per istruzione. Verificare che il compilatore vettorizzi
davvero il ciclo e misurare anche il costo dei buffer intermedi.

Usare il kernel scalare come riferimento. Per eventuali accumulatori
interi, definire scala, massimo numero di componenti, headroom e
arrotondamento finale prima di scegliere la larghezza. Verificare
fasi tra blocchi, resti di vettore, saturazione ed errore numerico.
Confrontare scalar, auto-vettorizzazione e backend nativi disponibili
sugli stessi carichi, includendo i sei canali ai due rate già misurati.
Registrare throughput, massimo per blocco e blocchi oltre budget.
Il benchmark attuale è la baseline scalare.


### Bilancio riproducibile

Per Fs coppie complesse/s, K componenti attive e blocco di N coppie, la sintesi diretta richiede circa Fs × K contributi complessi al secondo. Tempo disponibile per la consegna di un blocco D = N/Fs. Traffico in uscita = Fs × byte per coppia. Memoria payload della coda = profondità × N × byte per coppia, oltre ad accumulatori, stati per componente e overhead IPC. Il costo di propagazione/bit dipende dalla cadenza dei modelli, che può essere molto inferiore a Fs. Misurare con satelliti che cambiano contemporaneamente visibilità e subframe.

| Esempio calcolato, CI8 e sei segnali a componente singola | 2,048 Mcoppie/s | 16,368 Mcoppie/s |
| --- | ---: | ---: |
| Contributi satellite-campione/s | 12,288 milioni | 98,208 milioni |
| Dati del flusso | 4,096 MB/s | 32,736 MB/s |
| Coppie in un blocco da 1 ms | 2 048 | 16 368 |
| Payload per 8 blocchi da 1 ms | 32 768 byte | 261 888 byte |
| I/Q per 60 secondi offline | 245,76 MB | 1 964,16 MB |

Un esempio da 8 blocchi assorbe al massimo 8 ms di payload pieno e può aggiungere altrettanta latenza. Non corregge una produzione mediamente più lenta del consumo. Provare lotti di 1, 2 e 4 ms e includere un rate con numero non intero di coppie per millisecondo, conservando il conteggio cumulativo. Il RX può riassemblare le proprie finestre da 1 ms. Il banco tracking ha anche usato lotti da 4 ms. Latenza end-to-end comprende preparazione iniziale, prefill, sintesi, copia IPC, attesa in coda e dispatch RX. Riportare startup e latenza a regime separatamente.

Sul Mac M1 Pro in Release, il benchmark storico del solo tracking (12 canali GPS, tre tap, un worker) riportava 0,182 secondi CPU per secondo di segnale a 2,048 Msps e 0,446 a 16,368 Msps. Nel replay Windows citato nello stesso rapporto, una richiesta di sleep di 1 ms aveva un p95 di 14,62 ms con l'attesa ordinaria e 1,69 ms con waitable timer. Dunque una sleep per blocco sarebbe un'ipotesi fragile. Usare scadenze cumulative da indice di campione, prefill dichiarato e clock monotono del consumatore designato. Se il generatore detta il ritmo, disattivare un eventuale secondo pacing nel front-end virtuale. Registrare separatamente il tempo di calcolo e il ritardo di consegna. [Misure e condizioni originali](PERFORMANCE_REALTIME_2026-11-16.md).

**Esito dello studio.** Il confine di processo, la banda dei formati e il riuso C11 rendono praticabile provare lo streaming digitale senza file completo. Il costo per contributo TX, il jitter del trasporto e la contesa con PCPS/tracking restano incognite. Prima di scegliere SIMD o memoria condivisa, profilare i tre costi separatamente. Su un OS general purpose il massimo osservato è un dato sperimentale. Non costituisce un limite dimostrato al WCET.


## Prima misura del kernel EVO

Il target opzionale `ngene_synthesis_benchmark` si abilita con
`-DNGENE_SYNTHESIS_BENCHMARK=ON`. Riusa codice C/A, NCO e clock monotono
di EVO. Misura su un thread 1000 blocchi da 1 ms, sommando le componenti
I/Q in double. Include il calcolo dell'energia per consumare tutti i risultati.
Due esecuzioni Release su Windows x64, MSVC 19.52, Core i7-1355U:

| Mcoppie/s | Canali | Secondi reali per secondo di campioni | Blocchi di calcolo oltre 1 ms |
| ---: | ---: | ---: | ---: |
| 2,048 | 1 | 0,036–0,041 | 0 su 1000 |
| 2,048 | 6 | 0,199–0,204 | 0 su 1000 |
| 2,048 | 12 | 0,404–0,443 | 0 su 1000 |
| 16,368 | 1 | 0,296–0,356 | 0 su 1000 |
| 16,368 | 6 | 1,889–1,924 | 985–1000 su 1000 |
| 16,368 | 12 | 3,541–3,655 | 1000 su 1000 |

L'energia stampata coincide tra le due prove. Il margine a 2,048 Mcoppie/s
riguarda il kernel in memoria. Geometria, messaggi, rumore, quantizzazione,
trasporto, pacing e RX concorrente esulano dalla misura. Le verifiche
native Linux e macOS sono in sospeso.

Prova successiva con accumulo C/A a lotti da 64 campioni e array I/Q distinti: a sei canali, 0,132 s a 2,048 Mcoppie/s e 1,293 s a 16,368 Mcoppie/s. A 2,048 Mcoppie/s nessun blocco ha superato 1 ms. L'energia stampata coincide con la baseline alla precisione del report. Il disassemblato MSVC x64 di NgGpsCaAccumulate contiene addpd per sommare I e Q. Campionamento del codice e rotazione della portante restano chiamate per campione.

## Protocollo di validazione

| Livello | Esperimento | Evidenza da conservare |
| --- | --- | --- |
| 1 · Modelli | Stessa effemeride broadcast e stessa epoca in RTKLIB e in EVO. Confrontare posizione/velocità satellite, clock e drift, gestendo esplicitamente TGD e relatività. Confrontare WGS84/ECEF con CartConvert. Esercitare rollover di settimana, conversione UTC, utente fermo, moto rettilineo, sosta, attraversamento antimeridiano. Per iono/tropo usare esempi pubblicati o calcolo indipendente e casi zero. Per C/N0 usare tono calibrato e potenza di rumore misurata nella banda dichiarata. | Tabelle con versioni, unità, datum, epoca, errore e contributi. Un prodotto preciso IGS SP3/CLK dà un controllo esterno di plausibilità su epoche compatibili. Tenere distinto lo scarto fisico broadcast–preciso dall'errore numerico sul medesimo modello. [RTKLIB](https://github.com/tomojitakasu/RTKLIB/blob/master/src/ephemeris.c) · [CartConvert](https://geographiclib.sourceforge.io/html/CartConvert.1.html) · [prodotti IGS](https://www.igs.org/products/). |
| 2 · Numerica e messaggi | Confrontare chip, bit, TOW, parità, contenuto SF1–3 e transizioni ai confini con vettori ICD e decoder indipendente. Misurare segno Doppler con tono, continuità di fase/codice e potenza/PSD. Ripetere seed e variante scalare con blocchi/suddivisioni differenti. Confrontare eventuale SIMD con riferimento, inclusi saturazione e code di lunghezza dispari. | Golden vector con provenienza, hash I/Q e rapporto per componente. Ordinamento di somma e sequenza casuale deterministici indipendentemente dal numero di worker. |
| 3 · Loopback | Due scenari, statico e moto rettilineo. Avviare Cold e conservare I/Q, PRN acquisiti, picchi e Doppler, tracking, TOW/parità, issue, osservabili, TTFF in secondi di segnale, fix alle epoche comuni, errori E/N/U e velocità. Ripetere con la stessa sequenza tramite FILE e tramite sorgente virtuale. | Confronto side-by-side e classificazione delle perdite. Per pseudorange separare bias di clock comune, ad esempio con differenze tra satelliti, e riportare anche il bias stimato. Separare fix orizzontale, verticale, 3D e disponibilità. |
| 4 · Indipendente | Far consumare lo stesso I/Q a GNSS-SDR con profilo e versione congelati. Confrontare decodifica, osservabili e soluzione con la traiettoria imposta. Far leggere i dati NAV originali all'oracolo con un parser distinto dall'import EVO. Controllare anche per-satellite, così un errore comune di orbita non si nasconde nel fix. | File di input firmati con hash, configurazioni, RINEX/osservabili esportati, errori per epoca. Un esito EVO↔EVO da solo non chiude questo livello. [Osservabili GNSS-SDR](https://gnss-sdr.org/docs/sp-blocks/observables/). |
| 5 · Prestazioni | Sullo stesso host ripetere RX solo su file già generato, generatore solo verso destinazione che conta i campioni, poi loopback concorrente. Eseguire anche un RX su replay fisso con generatore indipendente sotto carico, per isolare la sola contesa. Incrociare Fs, 1/4/6/8/12 segnali quando il dataset lo consente, blocchi, worker, UI/diagnostica e profilo statico/dinamico. | Istogrammi per blocco, p50/p95/p99/massimo, CPU per processo e thread, RSS, profondità e massimi delle code, conteggi, latenze, deadline, caduta prestazionale RX. Portare il carico oltre il punto sostenibile e verificare errore esplicito, indice e teardown. |
| 6 · Hardware futuro | Solo prerequisiti: decisione separata sul banco, dispositivi identificati, isolamento condotto e schermato verificato, responsabile, autorizzazioni e procedura di arresto. | Revisione del banco prima di ogni eventuale prova. Il completamento della demo digitale si decide ai livelli 1–5. |

**Manifest di benchmark.** Fissare commit, build Release, compilatore/ISA, OS nativo, CPU/core disponibili, regime energetico, processi concorrenti, rate, dataset/seed, geometria, durata, formato, profilo RX, profondità/prefill, numero di worker e clock. Eseguire repliche A/B alternate sullo stesso input con acquisizione a freddo e un tratto a regime. Come protocollo iniziale usare almeno cinque coppie e un run prolungato oltre i transitori di cache, registrando la durata effettiva. Estendere il campione se la dispersione impedisce di discriminare una regressione. Su Windows, Linux e macOS pubblicare i risultati per la revisione esatta, separando x86/ARM e benchmark nativi da emulazione. Gli strumenti di riferimento sono esterni ai binari EVO.

## KPI e criteri proposti per l'accettazione

Prima delle ottimizzazioni congelare lo scenario, la finestra valutabile, le tolleranze e gli script di confronto. Per ogni soglia dipendente dall'host o dal ricevitore conservare valore, unità, misura di baseline e responsabile dell'approvazione. Una soglia mancante lascia il relativo criterio aperto. Il primo run non può fungere insieme da calibrazione e da prova finale.

| Grandezza | Minimo della demo e metodo per fissare il limite | Evoluzione |
| --- | --- | --- |
| Posizione/velocità simulate | Nel caso statico spostamento e velocità attesi zero. Nel rettilineo confrontare posizione e velocità ECEF a ogni epoca con la soluzione analitica indipendente. Limiti per asse = precisione dichiarata delle coordinate d'ingresso + errore massimo ammesso di interpolazione/arrotondamento, misurati separatamente. | Curvatura, accelerazione, jerk e profili lunghi. |
| Tempo e continuità dei campioni | Indice successivo = indice iniziale + coppie consegnate. Totale esattamente pari alla convenzione di durata dichiarata, zero buchi, duplicazioni o riordini. Confini di chip/bit entro il primo campione che rappresenta la transizione (intervallo 1/Fs). TOW e settimana decodificati devono coincidere con il vettore atteso. | Scale multiple, offset intersistema e più domini di clock. |
| Riproducibilità e qualità I/Q | A parità di build, profilo numerico e seed, stesso hash offline/streaming, inclusi cambi di blocco. Zero clipping nello scenario ideale dimensionato. Per C/N0 nominale confrontare target e stima indipendente entro l'intervallo di confidenza dell'estimatore misurato con la stessa durata/banda. | Tolleranza cross-ISA dichiarata e validata per varianti numeriche. |
| Osservabili e accuratezza PVT | Calcolare bias e RMS/p95/max per errore di distanza, Doppler, posizione 3D e velocità alle stesse epoche. Fissare prima del collaudo il budget di distanza da errori modello, quantizzazione NAV, banda, C/N0 e precisione del ricevitore di riferimento. Proiettarlo nella geometria del caso con la matrice di osservazione per ottenere limiti E/N/U e 3D. Per velocità ripetere con l'errore range-rate. Confrontare separatamente ogni decoder con la verità. | Altre geometrie, soglie per profili dinamici e degradati. |
| Fix e continuità PVT | Almeno un fix Cold per entrambi i ricevitori nel caso nominale ridondante. Dopo l'intervallo di assestamento prefissato misurare fix validi / epoche previste. Per il caso ideale continuativo richiedere 100% nella finestra qualificata, con RMS e massimo entro budget. Nel degradato registrare perdita, latenza e riaggancio rispetto all'evento atteso. | Distribuzioni di TTFF e probabilità di servizio su più seed e livelli C/N0. |
| Throughput, deadline e jitter | Per lo streaming dichiarato sostenibile, coppie prodotte/tempo a regime ≥ Fs in prova senza pacing. Con pacing, zero consegne oltre la deadline di consumo dopo prefill e zero perdite. Pubblicare margine misurato, scostamento dal tempo previsto, massimi di calcolo e consegna, saturazione di coda. | Determinare frontiera rate × segnali per piattaforma e margine minimo per l'uso prolungato. |
| CPU media/massima e memoria | Riportare core equivalenti (secondi CPU/secondi reali) medi e massimo su intervallo dichiarato, memoria residente media e picco in byte, massimo di coda e memoria per canale. Congelare il budget host dopo RX solo, riservare la capacità RX osservata sotto carico. Dopo il prefill nessuna crescita con la durata oltre i buffer e la variabilità misurata. | Dimensionare per più costellazioni, preview e orizzonti di preparazione. |
| Regressione RX e scalabilità | A pari file e impostazioni, zero nuovi gap RX, deadline perse o degrado PVT oltre la banda di ripetibilità A/B fissata sul baseline. Pubblicare incremento CPU/RSS, p99 di servizio RX, throughput/satellite aggiunto e primo carico fallito. Ricevitore solo deve superare la suite esistente sulla revisione in prova. | CPU budget, IPC a copia ridotta o SIMD solo dopo identificazione del collo di bottiglia. |

I 34,55–34,60 m RMS osservati nel replay storico Windows descrivono quella registrazione e la sua geometria. Usarli come soglia assoluta della demo mescolerebbe errori del ricevitore, input e riferimento. La misura in metri della nuova prova verrà dall'oracolo e dal budget congelato. [Confronto storico per epoca](PERFORMANCE_REALTIME_2026-11-16.md).

## Milestone verificabili

La validazione indipendente inizia con i dati di M1 e prosegue in ogni incremento. Aspettare M10 per provarla renderebbe ambigua la diagnosi di segnale, messaggio e PVT. La UI cartografica completa, il secondo sistema e l'hardware si possono discutere dopo il collaudo della demo CLI. Complessità relativa: bassa per sola documentazione o integrazione limitata, media per un confine verificabile, alta per modelli, segnali o prestazioni end-to-end.

| Milestone e obiettivo | Prerequisiti e componenti | Deliverable, prova e criterio di chiusura | Rischio principale · complessità |
| --- | --- | --- | --- |
| M0 · Consolidare A-GNSS | Stato di Cold/Warm, cache, test, report Hot | [Registro tecnico](STARTUP_ASSISTANCE.md), evidenza storica e temi sospesi tracciati. Completata la parte documentale. | Confondere esperimento e prodotto · bassa |
| M1 · Inventario e dati | M0, fonti EVO, riferimento locale, input NAV e specifiche | Inventario in questo studio. Per chiudere la preparazione sperimentale selezionare epoca/risorse con hash e costruire vettori da oracolo separato. | Dataset privo di copertura o campi NAV · media |
| M2 · Approvare architettura | M1, Base/DSP/Navigation, frontend e schema scenario | Decidere processo, contratti, sample clock e trasporto. Riesaminare su carta EOF, cambio epoca, blocco parziale e consumatore lento. | Accoppiamento RX o latenza nascosta · media |
| M3 · Scenario Manager | M2, geodesia, tempo, manifest e navigazione congelata | Importare e riesportare uno statico e un rettilineo. Ripetizione offline e rifiuto di tempi/quote ambigui e copertura mancante. | Datum e rollover · media |
| M4 · Modelli e verità | M1/M3, propagatore, traiettoria, ritardi e clock | Tabelle per epoca e satellite. Superare L1 e congelare budget di errore prima dell'integrazione. | Doppia applicazione di clock, ritardo o rotazione · alta |
| M5 · Motore digitale GPS | M4, C/A, LNAV, NCO, somma, rumore, quantizzazione | Produrre I/Q a blocchi e su file. Chip/bit e SF decodificati indipendentemente, test L2 e dati nominali ripetibili. | Bit validi ma temporalmente incoerenti · alta |
| M6 · Loopback | M2/M5, destinazione locale e sorgente virtuale, pipeline RX | Cold fino al PVT. L3 più confronto file/stream, indice esatto, stop, EOF e rifiuto blocchi danneggiati. | Stallo, perdita di lease o doppio pacing · alta |
| M7 · Real-time e coesistenza | M5/M6, profili RX solo/TX solo/concorrente | Matrice L5, margini per host e primo carico fallito. Ottimizzare solo il costo dimostrato e ripetere L2/L3. | Code che nascondono il sovraccarico · alta |
| M8 · Interfaccia scenario | M3, CLI di riferimento, workspace riservato e mappa | Selezione statica, waypoint, quota/velocità, durata, import/export e riapertura con rete assente. Stesso manifest risolto ottenuto da CLI e UI. | Dipendenza da tile/DEM o perdita del datum · media |
| M9 · Estensione multi-costellazione | M4–M7, ICD, dataset e oracolo per nuovo segnale | Prima coppia proposta GPS/Galileo. Mostrare entrambe le scale temporali, componenti e osservabili corretti prima del PVT misto. Richiede approvazione dedicata. | Errori comuni cancellati dal bias intersistema · alta |
| M10 · Accettazione indipendente | M1/M4–M7 per la demo, ricevitori e piattaforme scelti | Raccogliere L1–L5 e KPI congelati. La demo GPS si chiude con questo verbale anche se UI avanzata e M9 sono successive. | Esiti non confrontabili per versione o geometria · media |
| M11 · Studio banco hardware | Solo dopo decisione dedicata, laboratorio e responsabile | Dossier dei prerequisiti L6. Fuori dall'accettazione software. | Isolamento o capability non dimostrati · da stimare con il laboratorio |

## Decisioni da discutere prima dello sviluppo

1. **Portata della demo.** Approvare GPS L1 C/A con LNAV per il primo fix Cold, uno statico e un rettilineo. Stabilire copertura delle pagine accessorie LNAV e primo dataset con geometria utile. Un segnale parziale va identificato nel manifest.
2. **Piattaforma e capacità minima.** Quale host nativo qualifica il real-time e con quanti satelliti, Fs, durata e carico RX concomitante? Il dimensionamento proposto parte da sei segnali e 2,048 Mcoppie/s. Gli altri rate e sistemi restano punti della matrice di scalabilità.
3. **Isolamento e formato.** Approvare processo separato, pipe locale e CI8 a IF zero per la prima prova. Il confronto con file deve poter usare lo stesso artefatto I/Q e un secondo ricevitore.
4. **Criterio di accuratezza.** Concordare baseline indipendente, banda simulata, scenari ideale/nominale, obiettivi in metri e m/s e finestra di continuità prima di congelare i budget M4. Un vincolo applicativo più severo può cambiare Fs o la scelta del formato.
5. **Editor e priorità successive.** Decidere se la demo da presentare richiede già la mappa o se bastano CLI e coordinate manuali. Scegliere quando valutare Galileo, import GPX/KML e sfondi offline. Le future funzioni Hot e differenziali seguono una discussione distinta.
