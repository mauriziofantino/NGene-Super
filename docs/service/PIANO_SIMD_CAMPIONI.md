# Catena campioni EVO e piano di vettorizzazione

Verifica del 7 dicembre 2026 sul sorgente `6e5a313`. L'unità di lavoro è una coppia I/Q, un bin FFT, un tap o uno stato del decoder, a seconda dello stadio. La priorità proposta tiene conto di quante volte il ricevitore esegue lo stadio. Il peso CPU effettivo dipende da formato, segnale, opzioni e numero di canali.

## Evidenza sul codice compilato

Ho ricompilato le unità di acquisizione GPS e Galileo, tracking, DSP di ricerca, analisi RF e B-CNAV1 con MSVC x64 19.44, C11, `/O2 /Ob2 /DNDEBUG /MD /Qvec-report:2`, senza abilitare i backend FFT sperimentali. C5002 sotto indica un ciclo che questo compilatore non ha auto-vettorizzato. Il responso riguarda il ciclo indicato. Un corpo può comunque chiamare una primitiva SIMD. Per ripetere da un prompt sviluppatore x64, dalla radice EVO, usare una directory di build scrivibile per gli oggetti.

```powershell
$vecDir = 'build/simd-audit'
New-Item -ItemType Directory -Force $vecDir | Out-Null
Push-Location $vecDir
try {
    cl /nologo /c /O2 /Ob2 /DNDEBUG /MD /std:c11 /utf-8 /Qvec-report:2 /I../../include /I../../src ../../src/receiver/acquisition/gps.c ../../src/receiver/acquisition/galileo.c ../../src/receiver/tracking/tracking.c ../../src/common/dsp/search.c ../../src/monitoring/analysis.c ../../src/receiver/navigation/beidou_bcnv1.c
} finally {
    Pop-Location
}
```

| Ciclo | Evidenza x64 | Opportunità |
|---|---|---|
| PCPS float, `src/receiver/acquisition/gps.c:308,314` e `galileo.c:353,359` | C5002 sul prodotto coniugato e sulla potenza | Bin indipendenti, stessa aritmetica per bin. Primo candidato in acquisizione. |
| PCPS intera, `src/common/dsp/search.c:510,536,558,583,594` | C5002 sulla rotazione, sul prodotto e massimo, sulla riscalatura e sull'accumulo di potenza | Separare i formati. Valutare il riuso dei coefficienti arrotondati tra periodi dello stesso Doppler e confrontare ricalcolo del prodotto con scratch a 64 bit. |
| Replica BOC, `src/receiver/acquisition/galileo.c:68` | C5002 su fase, doppio fmod e lettura dei chip | Calcolare fasi indipendenti in parallelo. Qualificare l'indice esatto anche al bordo di chip, mezzo chip e periodo. |
| Tracking nativo, `src/receiver/tracking/tracking.c:881` e `src/common/dsp/search.c:1103` | C5002 su estrazione dei componenti e prefisso | Dispatch del formato una volta per blocco. Vettorizzare widening e prodotto, accumulare I e Q in due corsie double in ordine temporale. |
| Tracking GPS L1C, `src/receiver/tracking/tracking.c:570,580` | C5002 sia sul ciclo campione sia sul ciclo tap | Tap indipendenti sullo stesso campione. Mantenere un accumulatore per tap e componente, inclusi prompt dati e bordi del codice. |
| Decoder B-CNAV1, `src/receiver/navigation/beidou_bcnv1.c:141` | C5002 sul minimo di Convolve, C5001 su un ciclo adiacente a riga 168 | Vettorizzare somma e minimo interi gestendo la permutazione XOR. Cronometrare il decoder soft completo. |
| Statistiche RF, `src/monitoring/analysis.c:571` | C5002 sul ciclo delle statistiche centrate | Somme, quadrati allargati, min/max, zeri e clipping in parallelo. Gli incrementi dell'istogramma possono collidere sullo stesso bin. |

## Percorso completo e rami

| Percorso operativo | Copertura e lavoro residuo |
|---|---|
| Frontend, replay, ring, recording | Il bypass di conditioning inoltra la vista. A parità di formato prevalgono trasferimento, copia e I/O. `stream/convert.c` ha SSE2 e NEON per i formati supportati e coda scalare. `frontend/sige_decode.c` decodifica già vettorialmente, con verifica scalare dei marker nel ramo NEON. Possibile confronto vettoriale dei marker mantenendo sincronizzazione, byte pendente e segnalazione del gap. Misurare prima il costo sul frontend interessato. |
| Cattura di acquisizione e preparazione | `acquisition/acquisition.c:542` legge due volte per coppia tramite NgIqComponent e scrive complessi float. È possibile condividere con il tracking il caricamento per formato. In Prepare di GPS e Galileo restano media della cattura, sottrazione DC, inversione Q, compressione su intervalli a estremi interi ed eventuale wipe della sottoportante. Con IF presente il prodotto usa già NgSearchMix. Valutare più celle indipendenti in parallelo quando gli intervalli hanno lunghezza diversa. Preparazione riusata per origine/epoca, da misurare separatamente per cattura e per PRN. |
| Ricerca coarse, rifiniture e conferma | GPS C/A ed EGNOS condividono la strategia GPS. Galileo E1, BeiDou B1C e GPS L1C usano il percorso BOC con repliche e configurazioni specifiche. NgSearchCarrier e NgSearchMix hanno SSE2/NEON. NgSearchCode vettorizza la fase GPS nel ramo Q32 ammesso, con letture dei chip scalari e fallback al generatore per la fase razionale. Per GridPower e NativePower il prodotto codice/campione in NgSearchCorrelate è già SIMD. Restano generazione BOC, preparazione dei campioni, energia nativa e letture multiple del buffer. Misurare separatamente ricerca coarse, rifinitura Doppler, rifinitura codice e ogni finestra di conferma. La riduzione del massimo della mappa deve conservare il primo indice vincente a parità e la stima di rumore deve conservare la soglia. |
| FFT | La FFT float di ricerca contiene butterfly SSE2/NEON, la Q14 ha kernel dedicati x86 e ARM, la INT32 ha un percorso SSE2 e varianti selezionabili AVX2/NEON. Le opzioni di build e la CPU decidono il percorso effettivo. Separare bit reversal, primi/ultimi stadi, conversioni, preparazione piano e butterfly. Per Q14 e INT32 conservare scala per stadio, segni, divisione e headroom. Riusare il laboratorio F4 prima di ampliare un backend già sperimentato. |
| Tracking CI8 e misura C/N₀ | NgSearchMixPrefixCi8 e la variante Lanes combinano portante, rotazione e prefisso con percorsi SSE2/NEON. Nella variante Arithmetic il prodotto è vettoriale, ma ricorrenza della portante, quantizzazione a coefficiente, parte degli arrotondamenti e prefisso hanno lavoro seriale. Le modalità a portante quadrata o mixer quantizzato possono richiedere un secondo mixing per il prompt di riferimento C/N₀. Includerlo nel costo per canale. Provare per prima la vettorizzazione dei dati indipendenti mantenendo le sequenze di coefficienti delle modalità esistenti. |
| Correlatori di tracking | GPS C/A, Galileo, BeiDou ed EGNOS riusano il prefisso. NgTrackingCorrelateRuns localizza il cambio chip, corregge i bordi ambigui e somma differenze di prefissi per intervallo. Gli accessi irregolari e le lunghezze differenti limitano il guadagno tra corsie. Misurare insieme i tre tap operativi, gli eventuali tap osservati, le due sonde Galileo e il prompt dati BeiDou. Tentare tap indipendenti solo se il costo misurato lo giustifica. L1cTaps usa invece un ciclo diretto per campione con tre tap ordinari o tutti i tap osservati. NgTrackingReplica genera vettori per i test e non figura tra i chiamanti diretti del tracking operativo. Analogamente NgNcoRotate/F64 offre rotazioni scalari a LUT, ma nei sorgenti del ricevitore non risulta chiamata dal mixer operativo. |
| Monitor e calibrazione | DC e potenza intera hanno già SSE2/NEON. NgIqCenterBlock stima la media e sottrae, NgIqSubtractDc applica l'offset già disponibile. NgIqMoments lavora su CI8 e non sostituisce le statistiche su campioni centrati int32. Nel monitor misurare finestratura/conversione a Q14 o float, potenza del ramo FFT alternativo, medie temporali per bin e riduzione per visualizzazione. La wavelet riusa FFT e moltiplicazione SIMD, con conversione d'ingresso e riduzione d'uscita a parte. NgGainAnalyze ha passaggi per livelli, quadrati e istogrammi. Separare costo occasionale di calibrazione e costo periodico del monitor. |
| Prompt, navigazione, osservabili e PVT | I discriminatori DLL/FLL/PLL e i filtri aggiornano stati dipendenti dall'integrazione precedente. Verificare prima il parallelismo tra canali. Tra i decoder, candidati sono Convolve di B-CNAV1 (fino a 39.321.600 valutazioni per SF2 soft), ACS del Viterbi Galileo e SBAS per stati indipendenti. Conservare tie-break, sentinel e traceback. In GPS CNAV-2 separare deinterleaving e costo del LDPC sparso con aggiornamenti dipendenti. Osservabili, effemeridi e soluzione PVT lavorano a cadenza inferiore e servono anche a verificare gli effetti a valle. Valutare SIMD tra satelliti soltanto con evidenza di carico in questa fase. |

## Sequenza di lavoro e criteri di accettazione

1. **Baseline di ricevitore.** Eseguire replay fisso con stesso hash di cattura e configurazione. Registrare CPU, ISA selezionata, compilatore, flag FP, worker, canali effettivamente attivi, tap osservati, formato, frequenza di campionamento e modalità FFT/mixer. Raccogliere tempo CPU per stadio, latenza p50/p95/p99 per blocco, backlog, gap, ricerche completate e rapporto fra tempo di elaborazione e durata del segnale. Coprire acquisizione a freddo, tracking stabile e acquisizione concorrente al tracking, con monitor acceso e spento. Stabilire l'ordine degli interventi sul tempo attribuibile in questi scenari.
2. **Primi prototipi isolati.** Partire dal prodotto spettrale e potenza PCPS float, dalla conversione nativa a complesso float e dai tap GPS L1C. Confrontare implementazione corrente, scalare di riferimento e singolo backend candidato. Riutilizzare SSE2 su x86 e NEON su ARM64, aggiungendo AVX2 tramite dispatch solo per i kernel per cui dà un vantaggio. Usare code scalari e buffer con il solo allineamento promesso dalle API.
3. **Secondo gruppo guidato dalle misure.** Affrontare PCPS intera, replica BOC, NativePower e mixer CI8 quantizzato in ordine di peso sul profilo scelto. Per PCPS intera verificare prodotti a 64 bit, divisione con troncamento verso zero e lround ai mezzi interi. Per BOC confrontare l'intera sequenza di indici e segni. Per il prefisso confrontare ogni coppia I/Q. Per la correlazione float preservare i punti di conversione float/double e l'ordine delle somme del backend di riferimento. Misurare anche il costo di scratch, copie e traffico di cache.
4. **Rami specialistici.** Provare separatamente Convolve su frame puliti, correggibili e rifiutati, registrando quanti entrano nel soft e quanti sweep richiedono. Per il monitor separare tempi di finestra, FFT, statistiche e pubblicazione. Un incremento di throughput del decoder o del monitor va valutato nello scenario in cui quel ramo è attivo.
5. **Correttezza prima del cronometro.** Usare conteggi 0 dove ammesso, 1, larghezza SIMD ±1, blocchi interrotti o disallineati, tutti i formati supportati dal kernel, rail inclusi −128 e −32768, estremi Q11, inversione spettrale, IF zero e non nulla, Doppler dei due segni, cambi di epoca, wrap di fase, chip e mezzo chip. Confrontare bit per bit indici, segni, risultati interi, saturazioni, stati finali e decisioni. Per float/double con lo stesso ordine richiedere uguaglianza sul backend di confronto. Ogni differenza va localizzata prima dell'integrazione, senza allargare a posteriori le tolleranze dei test. In acquisizione verificare mappa, picco, rumore, soglia e voti M-su-N anche vicino alla soglia.
6. **Misura riproducibile.** Usare benchmarks/tracking, benchmarks/fft e development/profiling/F2b, F4, F6, B3 e L1C secondo lo stadio. Il throughput generico da solo non isola L1C o il tracking non-CI8. Aggiungere i casi mancanti al banco isolato. Eseguire warm-up, poi almeno 10 coppie A/B alternando l'ordine, a carico e scheduling controllati. Riportare mediana del rapporto appaiato e dispersione, ns/coppia per il percorso campioni, ns/bin per PCPS e ms/frame per decoder. Misurare separatamente piani caldi, avvio e annullamento di una ricerca. Confrontare uno e più worker con lo stesso lavoro consegnato.
7. **Promozione.** Accettare il candidato se supera le verifiche di precisione, il vantaggio si ripete oltre la variabilità e si osserva sullo stadio completo nel profilo destinatario, senza peggiorare sistematicamente latenza di coda, continuità o concorrenza col tracking. Su replay confrontare E/P/L, C/N₀, lock, TOW, CRC, pseudorange ed epoche PVT comuni. Usare una posizione nota per misurare accuratezza. Ripetere i test nativi Windows e Linux x86-64 e macOS ARM64, incluse ISA di fallback. Riservare l'RF live alla verifica finale dei gap e del carico sostenuto. Tenere sonde e benchmark nelle build di sviluppo.

Le priorità sono ipotesi da verificare. Questa analisi ha misurato la copertura del compilatore; i rapporti di accelerazione e le latenze dei nuovi kernel richiedono i prototipi e i replay descritti sopra.

## Riferimenti nel repository

- [Aritmetiche correnti](ARITMETICHE_EVO_ATTUALI.md) e [piano sulle aritmetiche](PIANO_ARITMETICHE.md)
- [Contratti tracking e misure precedenti](TRACKING.md)
- [Laboratorio di preparazione e acquisizione](../../development/profiling/F2b/README.md) e [risultati FFT e PCPS](../../development/profiling/F4/README.md)
- [Banco tracking](../../benchmarks/tracking/README.md), [replay L1C](../../development/profiling/L1C/README.md) e [matrice replay](../../development/profiling/F6/README.md)

## Implementazione e qualifica

La base A/B è una copia isolata di EVO al commit `6e5a313` con i backend
ordinari attivi. Entrambi gli eseguibili usano lo stesso banco per pilotare il
tracking. Il confronto delle mappe usa il codice PCPS di ciascuna revisione.
Il test locale contro le espressioni scalari copre anche code SIMD, slice
disallineate, inversione Q, rail e segno dello zero.

| Intervento | Implementazione |
|---|---|
| PCPS float | Prodotto spettrale con coniugato e accumulo di potenza in double per bin su SSE2 e NEON. Chiamanti GPS ed EGNOS e strategia comune a Galileo, BeiDou e L1C. |
| Lettura nativa | Widening SIMD per CI8, CU8, CI16 e Q11 nella cattura di acquisizione e nel tracking non-CI8. Inversione Q dopo il widening per conservare il rail negativo. Il prefisso tiene I e Q in due corsie double con ordine temporale invariato. |
| Correlazione L1C | Ogni tap somma I e Q in parallelo. Il prompt dati, l'indice della replica e l'ordine dei campioni seguono EVO. |
| Mixer CI8 quantizzato | Packing e arrotondamento a otto bit dentro le corsie SIMD con bias distinto per i prodotti negativi. I coefficienti e il prefisso seguono la sequenza di riferimento. |
| B-CNAV1 | Convoluzione min-plus con blocchi di quattro metriche e permutazione XOR. L'aggiunta e il minimo restano interi. |

La prima raccolta dei tempi è stata interrotta per carico concorrente
dell'host. I tempi parziali sono esclusi. La ripetizione del benchmark e la
scelta dei successivi interventi guidati dal profilo restano aperte. Tra
questi rientrano PCPS intera, replica BOC, correlazione per intervalli,
monitor RF e altri decoder. La priorità dipende dalle quote misurate sulla
catena corrente e dal margine recuperabile.

```powershell
powershell -NoProfile -File development/profiling/compare-simd-evo.ps1 `
    -BaselineBin <baseline-bin> -CandidateBin <candidate-bin> `
    -Output <output> -CorrectnessOnly
```
