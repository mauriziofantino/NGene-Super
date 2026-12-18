# Avvii Cold, Warm e Hot in NGene EVO

> Report storico. Per il comportamento attuale, con Hot rimosso e A-GNSS
> disabilitato, vedere [Partenza assistita](STARTUP_ASSISTANCE.md).

L'analisi confronta il codice pubblicato su `gui/restyle` al commit `b2fbcf8` con il working tree locale. La differenza rilevante è il filtro sulla fase di codice nella PCPS. La rimozione di quel filtro è al momento locale.

## Comportamento per modalità

| Modalità | Acquisizione | Primo PVT |
| --- | --- | --- |
| **Cold** | Cerca i PRN nell'ordine ordinario, con la griglia completa di Doppler e ritardo. Parte dai dati radio. | Usa TOW, orbita, clock e correzioni disponibili via radio. Alla chiusura può salvare quanto ricevuto. |
| **Warm** | Con posizione precedente ed effemeridi fresche dà precedenza ai satelliti previsti visibili, ordinati per distanza. Se è impostato un limite positivo di incertezza Doppler, prova inizialmente meno bin Doppler per i PRN assistiti. | Usa il TOW live di ciascun canale utilizzato e abbina le effemeridi e il clock più recenti disponibili. Applica anche i coefficienti ionosferici validi, quando abilitati. |
| **Hot** | Nel working tree usa la stessa acquisizione di Warm. | Tenta prima lo stesso PVT di Warm. Se fallisce e il limite di posizione è positivo, può tentare un PVT aggiuntivo risolvendo l'ambiguità del periodo intero di codice per canali già in tracking. |

Warm e Hot caricano subito la cache locale e avviano in background il tentativo di aggiornamento HTTPS da IGS/BKG. Per le effemeridi, il confronto fra file, cache e radio considera sia `toe` sia `toc`. A parità di generazione il PVT preferisce il dato radio. I coefficienti ionosferici scadono separatamente. Con entrambi i limiti impostati a zero, le impostazioni predefinite, Hot e Warm si comportano allo stesso modo e usano tutta la griglia Doppler.

## Dove si può risparmiare in acquisizione

La PCPS calcola **tutti i ritardi del periodo di codice per ogni bin Doppler visitato**. Nel working tree il massimo misurato su quella griglia guida il raffinamento se supera la soglia coarse. Seguono il raffinamento Doppler, il raffinamento del codice e la conferma.

Il commit pubblicato applicava una finestra di fase **dopo** aver calcolato l'intera riga PCPS. Quel filtro poteva scartare un picco già calcolato e non riduceva il costo delle FFT. Il working tree rimuove quel filtro e i relativi dati di assistenza.

| Informazione | Effetto sul costo o sul tempo |
| --- | --- |
| Priorità dei PRN visibili | Può ridurre il lavoro prima di agganciare abbastanza satelliti. |
| Intervallo Doppler più stretto | Riduce il numero di righe PCPS e quindi il numero di FFT del primo tentativo. Se il tentativo fallisce, un tentativo successivo può usare la griglia completa. |
| Orbita e clock già disponibili | Permette di tentare il fix appena ci sono abbastanza osservazioni temporali. Il beneficio atteso è sul tempo al primo fix. |

## Che cosa fa davvero il PVT Hot

Il PVT Hot usa la **fase di codice misurata dal tracking**, un **TOW live della stessa costellazione**, la posizione precedente e le effemeridi per stimare la differenza di distanza, corretta per il clock dei satelliti. Da questa differenza ricava un tempo di trasmissione approssimativo per il canale senza TOW. Sceglie il periodo intero che porta la fase misurata più vicino a quel tempo.

La stima prodotta per filtrare la PCPS nel commit pubblicato era un percorso separato. Il PVT calcola internamente la propria previsione temporale e usa le misure del tracking. Il candidato deve superare il limite sull'errore differenziale e i controlli del PVT, inclusi residui, ridondanza e distanza dall'ultima posizione. Questa funzione può ridurre l'attesa del TOW sui singoli canali. Non riduce il lavoro dell'acquisizione.

## Evidenza

Lo speedup di acquisizione e il tempo al primo fix su RF non sono stati misurati per questa modifica. I punti di ingresso sono il [coarse GPS](../../src/receiver/acquisition/gps.c), il [coarse Galileo e BeiDou](../../src/receiver/acquisition/galileo.c), la [selezione del percorso PVT](../../src/receiver/tracking/bank.c) e la [ricostruzione del tempo di codice](../../src/receiver/tracking/assistance.c).
