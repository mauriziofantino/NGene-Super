# Verifica Receiver e Zoom FFT, 8 dicembre 2026

Baseline Git `316b4be`. La GUI precedente è stata esaminata al commit
`273ea29`. Il percorso di dettaglio canale e i quattro grafici dei
correlatori erano già presenti. La baseline browser ha raggiunto il test
Zoom FFT numerico, dove è scaduta l'attesa; quel singolo esito non misura un
errore DSP. Il backend conserva una configurazione INI con revisione e usa
l'input condiviso per GNSS, Monitor e registrazione.

## Receiver

Il blocco dipendeva dallo stato della sessione RX condivisa. La GUI disabilitava
anche i `fieldset` operativi quando la sorgente era in streaming, indipendentemente
dallo stato del Receiver. Un `fieldset` disabilitato rende inattivi tutti i suoi
controlli. I moduli storici del Classic sono presentati in sezioni richiudibili
di riferimento. La loro indisponibilità dipende dallo schema operativo EVO.

| Condizione | Segnali, acquisizione, tracking e navigazione | Profilo completo | Impostazioni Monitor |
| --- | --- | --- | --- |
| Servizio connesso, RX fermo, SiGe anche assente | Modifica e validazione | Salvataggio con revisione, applicazione al successivo avvio | Modifica |
| RX attivo, Receiver fermo | Bozza modificabile e validabile | Salvataggio dopo stop RX; avvio GNSS sospeso se la sua bozza diverge | Modifica live |
| RX e Receiver attivi | Parametri di inizializzazione bloccati | Salvataggio dopo stop RX | Modifica live |
| Transizione, calibrazione o comando pendente | Blocco temporaneo | Blocco temporaneo | Blocco nelle transizioni RX e durante il comando |
| Errore di apertura o stop completato | Modifica e validazione | Salvataggio disponibile | Modifica |

I campi RF fissati dal profilo SiGe restano vincolati. I controlli che dipendono
dalle capacità effettive del dispositivo, come i passi di guadagno RTL-SDR e
bladeRF, richiedono la relativa interrogazione. I vincoli numerici e le
dipendenze sono controllati dal form e dal parser INI. Il salvataggio passa
attraverso `NgControlConfigure`, che valida il profilo e sostituisce atomicamente
`receiver.ini` a RX fermo. Lo stato della sessione e l'applicazione della bozza
sono indipendenti dalla scheda aperta.

Il dettaglio Channel usa il risultato confermato copiato quando `NgTrackingSeed`
aggancia l'assegnazione. Conserva PRN, epoca, campione, Doppler, fase di codice,
rapporto picco/soglia e conferme insieme allo snapshot del tracking. Il grafico
accetta solo una griglia che corrisponde a costellazione, PRN, epoca e primo
campione. L'archivio backend espone l'ultima griglia disponibile per PRN. Se
l'ha sostituita una ricerca successiva, i numeri del seed restano consultabili
e la griglia risulta indisponibile. La rimozione della pagina Acquisition
lascia il tab di impostazioni Acquisition e un reindirizzamento dei vecchi link
alla panoramica Channel. L'acquisizione avviene nel backend con le decisioni
GNSS esistenti.

## 1. Verifica teorica

Il riferimento di Collins trasla la banda con una moltiplicazione complessa,
filtra prima della riduzione del rate e applica una FFT ai campioni trattenuti.
Nell'esempio il filtro opera in più stadi con overlap-save. EVO usa una sola
convoluzione FIR simmetrica, calcola solo gli output trattenuti e include in
ogni burst l'intera estensione del filtro. Il principio è equivalente al
filtraggio lineare complesso seguito da ricampionamento intero. I parametri
del filtro e la banda utile sono specifici di EVO.
[A. R. Collins, Zoom FFT](https://www.arc.id.au/ZoomFFT.html)

Dato un ingresso di complessi `x[n]` a frequenza `Fs`, centro `fc`, fattore
`D` e FIR `h[l]` di lunghezza `L=24D+1` per `D>1`:

```text
y[m] = sum_l h[l] x[mD+l] exp(-j 2π fc (mD+l)/Fs)
Fs' = Fs/D
f[k] = fc + (k-N/2) Fs'/N, k ordinato dopo FFT shift
hop = floor(N (100-overlap_percent)/100)
M = N + (Welch_segments-1) hop
capture = (M-1)D + L
Tobs ≈ N/Fs' per ogni spettro Welch
Δf = Fs'/N
ENBW = Fs' sum(w²) / sum(w)²
```

Per `D=1` il percorso standard usa `capture=M` senza FIR. Nessuna
interpolazione, sovracampionamento aggiunto, zero-padding o ricampionamento
razionale. Con Hann periodica, ENBW è circa 1,5 bin e i primi zeri del lobo
principale sono a ±2 bin. La capacità di separare due segnali dipende anche
da ampiezze relative, posizione fra i bin e rumore. Il filtro Blackman-sinc
ha cutoff `0,45 Fs'`, guadagno unitario al centro e, sul riferimento
numerico, −0,888 dB a `0,4 Fs'` e lobo massimo inferiore a −75 dB per
`|f-fc|≥0,6 Fs'`. I residui della transizione si ripiegano nella parte
ombreggiata. La banda utile è larga `0,8 Fs'`. Un residuo DC dentro la
banda si trova a `-fc` dopo il mixer e torna a 0 Hz sull'asse I/Q originale.

### Tempi a 8,1838 Msps, un segmento Hann

| D | N validi = NFFT | Fs' (Hz) | Coppie acquisite | Tobs (ms) | Δf (Hz) | ENBW (Hz) | Banda utile (kHz) | Raccolta minima (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 16384 | 8183800 | 16384 | 2,002 | 499,500 | 749,249 | 8183,80¹ | 2,002 |
| 2 | 16384 | 4091900 | 32815 | 4,004 | 249,750 | 374,625 | 3273,52 | 4,010 |
| 4 | 16384 | 2045950 | 65629 | 8,008 | 124,875 | 187,312 | 1636,76 | 8,019 |
| 8 | 16384 | 1022975 | 131257 | 16,016 | 62,437 | 93,656 | 818,38 | 16,039 |
| 16 | 4096 | 511487,5 | 65905 | 8,008 | 124,875 | 187,312 | 409,19 | 8,053 |
| 32 | 4096 | 255743,75 | 131809 | 16,016 | 62,437 | 93,656 | 204,59 | 16,106 |

¹ Intera banda numerica I/Q. La banda RF dipende dal frontend.
Con 4 segmenti a sovrapposizione 50%, N=16384 e D=4, M=40960 e
servono 163933 coppie, circa 20,03 ms di ingresso. I 124,875 Hz e i
187,312 Hz rimangono riferiti a ogni singolo segmento. Il limite di 262144
coppie esclude alcune combinazioni FFT, Welch e D. La raccolta minima
precede il calcolo e il polling. Il rate impostato pone un tetto alle
partenze dei burst e può superare il rate effettivo delle osservazioni.

## 2. Verifica del percorso eseguito

- La sorgente SiGe apre con libusb il dispositivo FX2 o nativo prima di
  attivare il flusso. Il decoder passa I/Q nativo firmato alla ring comune.
  File replay accetta CI8 o i formati a maggiore precisione previsti dal
  profilo. Monitor copia burst completi nella coda dedicata. I buchi,
  cambi di epoca/formato e revisioni invalidano capture incompatibili.
  I worker operano fuori dal thread che distribuisce i blocchi GNSS.
- `src/monitoring/analysis.c` applica a entrambe le modalità una stima fissa
  del valore medio, per punto di prelievo e formato. Usa il primo burst
  utile per inizializzarla. Una variazione successiva può lasciare DC
  residua. Il nuovo snapshot PSD espone offset I/Q e numero di coppie
  della stima, indipendentemente dalla corsia istogramma.
- `src/monitoring/zoom_fft.c` memorizza i coefficienti mixer-FIR per centro,
  rate e decimazione. Separa la fase di ciascun tap dalla fase dell'output
  `mD`. La fase scorre per l'intero burst a prescindere dai confini dei
  blocchi. Riparte a fase arbitraria all'inizio del prossimo burst
  indipendente. La PSD perde la fase assoluta e questa ripartenza è
  appropriata. Il ritardo di gruppo è `(L-1)/(2Fs)`. La convoluzione
  usa solo dati completi. Nessun transitorio di inizializzazione entra
  nei segmenti.
- La finestra periodica quantizzata Q15 e la FFT configurata lavorano
  su N campioni pieni per segmento. Le medie Welch e temporali agiscono
  sulla potenza lineare. La normalizzazione compensa il guadagno
  coerente della finestra, le scale numeriche della FFT e il fondo
  scala nativo. Il percorso Q14 contiene una divisione interna per N,
  con guadagno di ingresso misurato e compensato nel ramo zoom.
  Il mixer ha modulo unitario. La risposta del FIR rimane visibile.
  dBFS/Hz usa un ulteriore divisore pari all'ENBW. Un bin con potenza
  nulla è riportato a −200 dB. Il campione DC non viene azzerato dopo
  la FFT.
- Lo snapshot trasmette al massimo 1024 gruppi consecutivi con il massimo
  di ciascun gruppo. È una rappresentazione per intervalli con informazione
  sul picco nativo separata, non una curva a risoluzione piena. Le frequenze
  mostrate possono essere riferite al centro hardware, al centro segnale
  o alla frequenza RF. La GUI indica attesa o errore quando mancano dati
  validi e pulisce spettro, riepilogo, picco e storia al cambio profilo o
  a un avvio fallito. Uno stop ordinario può conservare l'ultima
  osservazione, indicata come congelata.

## 3. Verifica sperimentale

`tests/zoom_fft_reference.cjs` usa il servizio Windows Release MultiSDR. Il
riferimento offline miscela prima i campioni in double, esegue la convoluzione
esplicita, decima e applica una FFT radix-2 indipendente. Verifica anche le
componenti dominanti nella banda interna contro una FFT non decimata della
stessa durata, tenendo conto del ritardo di gruppo. Il confronto a parità di
profilo usa Hann periodica Q15 in entrambe le catene. Una prima versione del
test usava la Hann simmetrica e rilevava fino a 0,68 dB di differenza vicino
ai lobi laterali a ×32. L'allineamento alla finestra periodica effettivamente
documentata dal codice ha corretto il confronto, senza rilassare la soglia.

- Sintetico CI8, 2,097152 Msps, blocchi da 2097 coppie. Provati i campioni
  nulli, una DC fissa, un gradino di DC, toni positivi e negativi, centro
  esatto, toni vicini di ampiezza diversa, toni fra bin, segnale forte
  fuori banda e rumore. Confronti fino a ×32. Errore massimo osservato
  sotto 0,001 dB per gruppi sopra −80 dBFS/bin con float, picchi entro
  il bin di riferimento. Soglia prescritta 0,15 dB. La prova della
  risposta richiede ondulazione inferiore a 1 dB e stopband sotto −65 dB.
- DC costante +23/−13 rimossa dal preprocessing. Ingresso a zero e DC
  costante producono entrambi −200 dBFS/bin, con offset stimato e numero
  di campioni diversi dall'assenza di ingresso. Dopo il gradino di +6 ADC,
  la DC residua è −26,581 dBFS/bin in standard, zoom centrato e zoom
  decentrato con DC in banda. In transizione è −32,466 dBFS/bin.
  Fuori banda il residuo ripiegato è −126,953 dBFS/bin, circa
  100,4 dB sotto la componente originale.
- Acquisizione I/Q SiGe reale del 27 novembre, riprodotta da file.
  Confrontati 16384 punti full-band e zoom ×4 a 0 e 250 kHz sui rispettivi
  intervalli I/Q confrontati col riferimento. Errore massimo circa
  0,00051 dB sopra −80 dBFS/bin. Le prove sintetiche e replay usano la
  stessa registrazione per ciascuna coppia EVO/riferimento.
- SiGe scollegato a 16384 punti. L'apertura fallisce con
  `SiGe USB device not found`. Ricevuti zero campioni, sequenza PSD zero,
  trama vuota. Nessun artefatto a 0 Hz riprodotto. Lo screenshot con
  124,87 Hz è compatibile con le impostazioni del profilo SiGe a ×4,
  senza evidenza che l'origine dei campioni fosse un SiGe collegato.
  L'origine dello spettro storico resta indeterminata.
- Nei run di riferimento la ring ha raggiunto 0–1 blocchi e non si
  sono rilevate perdite note di campioni. In una prova 16K ×4 è stato
  saltato un burst diagnostico. Le osservazioni singole hanno mostrato
  qualche millisecondo di calcolo e picchi dell'ordine di 10–15 ms.
  L'età REST include la raccolta ed è influenzata dal polling.
  Le misure sono separate da una prova degli obblighi temporali su USB.

Per riprodurre, impostare `NGENE_EXECUTABLE` al binario web MultiSDR,
`NGENE_TEST_SIGE_ABSENT=1` quando il dispositivo è scollegato e
`NGENE_SIGE_REPLAY` al percorso del file CI8 reale.
`NGENE_ZOOM_EVIDENCE` consente di salvare in CSV i bin raggruppati EVO
e di riferimento. Eseguire `node tests/zoom_fft_reference.cjs` dalla radice EVO.

## Limiti della verifica

La verifica numerica indipendente è in float. Le modalità intere sono
esercitate dai test C e dalle transizioni browser, con una dinamica
dipendente dalla quantizzazione. Il replay reale è una sezione limitata
della registrazione SiGe. Restano da misurare live la transizione
fisica USB, la FC/PSD sotto overload controllato, la distribuzione
dei tempi GNSS per blocco da 1 ms e le altre sorgenti reali. Linux e
macOS richiedono i rispettivi job nativi sullo stesso sorgente.

## Esito integrato su Windows

Il binario Release MultiSDR è stato compilato e i runtime DLL sono stati
raccolti con lo script CMake del progetto eseguito separatamente. La
combinazione di comandi annidati generata da Ninja per il post-link falliva
in questa installazione di CMD. La modifica è limitata alla directory
locale di build.

- CTest completo: 32/35. I tre fallimenti riguardano il fixture SDK MSBuild
  (accesso negato alla cartella temporanea) e due script PowerShell
  bloccati dalla policy locale. La ripetizione dei 32 test eseguibili è
  passata, inclusi analisi, FFT, tracking, acquisizione e controller SiGe.
- Il controllo C segnala quattro violazioni preesistenti nei file
  `src/service/web/osnma_access.c` e `src/service/web/osnma_access.h`. Le righe nuove e
  modificate non hanno prodotto segnalazioni.
- Edge headless, test workspace e moduli superati. Il test moduli verifica
  la mappa PRN 7 durante tracking, una bozza Receiver mentre trasmette
  solo Monitor, il blocco dell'avvio GNSS con quella bozza, cambio viste
  e source, salvataggio del numero di canali con SiGe scollegato,
  il fallimento di avvio, il ritorno in configurazione e la ricarica
  del valore salvato.
- Nel replay GPS a 2,4 Msps il test integrato ha misurato circa 6,2% di
  un core per sola PSD e 100,8% per GNSS + Monitor, da confrontare
  con 98,9% per solo GNSS nello stesso script. Nessuna perdita nota
  nei tratti campionati. I gap sono presenti nel replay ciclico.
  Sono misure a finestre brevi su questo host, senza un benchmark
  A/B prestazionale completo sulla stessa configurazione.
- Screenshot e confronti in `build/evo-review/`, tra cui
  `workspace-journey-real-session.png`, `workspace-tracking.png`,
  `tracking-acquisition.png`, `receiver-configuration-receiver.png`,
  `monitor-sige-absent.png`, `zoom-comparison.svg` e i CSV.

I file di produzione modificati sono i template e i moduli Web, l'export
di stato HTTP, il metadato PSD e lo snapshot del seed di tracking. I test
aggiornati coprono l'UI e la persistenza del seed, con uno script dedicato
al riferimento spettrale. Non è stato aggiunto profiling al programma
operativo. La suite non include misure live con SiGe collegato né
esecuzioni native Linux e macOS.


## 4. Confronto delle tre FFT su SiGe, 9 dicembre 2026

A 16384 punti, il replay CI8 SiGe del 27 novembre ha riprodotto il picco
artificiale della scaled a +499,50 Hz con le divisioni troncate. Il picco
del gruppo che parte da 0 Hz era a −59,051 dBFS/bin, contro −74,368 dBFS/bin
per float. L'arrotondamento al più vicino con parità in caso di mezzo passo
(compreso in `e7f10dc`) aveva ridotto il livello a −72,527 dBFS/bin. La
conversione a guadagno fisso lasciava ancora molto margine Q14 inutilizzato
a banda intera quando i campioni SiGe occupavano solo pochi livelli ADC.

La scaled a banda intera usa ora un guadagno binario comune a tutti i
segmenti Welch del burst. Il massimo modulo delle componenti centrate
determina il guadagno, così i campioni restano entro ±16384. La PSD
compensa il quadrato del guadagno. La FFT continua a dividere per due a
ogni stadio. L'offset DC rimane la stima del preprocessore e il gruppo
centrale conserva la potenza effettivamente calcolata.

Replay Windows Release, 8,1838 Msps, Hann, stesso burst iniziale per i
tre modi. I valori sono i massimi nei gruppi di 16 bin che partono da 0 Hz.

| Decimazione | Segmenti Welch | Float | Integer precise | Integer scaled | Scaled − float |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | −74,642 | −74,642 | −74,647 | −0,005 dB |
| 1 | 4 | −74,368 | −74,368 | −74,379 | −0,011 dB |
| 4 | 1 | −77,524 | −77,524 | −77,541 | −0,017 dB |
| 4 | 4 | −79,834 | −79,835 | −79,863 | −0,029 dB |

A banda intera e quattro segmenti, tutte e tre le FFT individuano il
picco nativo a −4,0919 MHz, con 0,004 dB di differenza scaled–float.
Sui 1024 gruppi pubblicati, a banda intera lo scarto assoluto massimo
rispetto a float è 0,001 dB per precise e 0,061 dB per scaled (95º
percentile scaled 0,027 dB). A zoom ×4, i massimi rispettivi sono 0,002
e 0,484 dB (95º percentile scaled 0,090 dB).
Nel sintetico a coppie I/Q opposte e quattro segmenti, il gruppo centrale
della scaled scende da −81,278 a −114,391 dBFS/bin. Float restituisce
−117,849 dBFS/bin sullo stesso gruppo. La quantizzazione per stadio
rimane visibile nei minimi spettrali profondi.

`FullBandScaledNoise` in `tests/test_analysis.c` verifica il rumore CI8
debole a media zero, con soglia sui gruppi adiacenti a DC e confronto del
livello del picco con float. Restano da verificare SiGe live e i job
nativi Linux e macOS sulle modifiche del 9 dicembre. Su Windows passano
`analysis_worker_contract`, `fft_integer_contract` e il confronto con il
riferimento offline in `tests/zoom_fft_reference.cjs`. Il controllo layout
dei due file C modificati passa; il target globale segnala violazioni
preesistenti nei file FFT e Web.
