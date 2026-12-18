# S3 · Salti di portante comuni della HackRF su Linux

18 dicembre 2026. Sorgente EVO `864fb54`. Gentoo x86-64, GCC 15.2,
libusb 1.0.30. HackRF One e SiGe ricevono la stessa antenna. Le sessioni
usano eseguibili e cartelle di lavoro isolati. La sonda viene collegata
soltanto all'eseguibile di prova.

## Ricezione live e PVT

Entrambi i frontend sono stati provati a 8,1838 MS/s, sintonia 1575,3815 MHz,
IF +38,5 kHz. Filtro HackRF da 8 MHz. La colonna PVT riporta i secondi
qualificati dopo i primi 120 s. La verifica riguarda la disponibilità
del fix.

| Frontend | Avvio e configurazione | Durata live | PVT qualificato |
| --- | --- | ---: | ---: |
| HackRF diretta | Cold, LNA/VGA 16/20 dB, CI8 in registrazione | 251 s | 96,0 / 130,8 s |
| HackRF diretta | Cold, LNA/VGA 40/22 dB, CI8 in registrazione | 300 s | 141,0 / 180,2 s |
| SiGe | Cold, CI8 in registrazione | 267 s | 146,5 / 146,5 s |
| HackRF diretta | Cold, LNA/VGA 16/20 dB, senza registrazione | 600 s | 71,0 / 479,7 s |
| SiGe | Cold, senza registrazione | 420 s | 299,8 / 299,8 s |
| HackRF diretta | Assisted, Kalman statico, EGNOS, senza registrazione | 300 s | 127,0 / 179,8 s |
| SiGe | Assisted, Kalman statico, EGNOS, senza registrazione | 300 s | 179,8 / 179,8 s |

Le due sessioni Assisted sono partite dalla stessa cache di navigazione.
Aumentare il guadagno, togliere la registrazione e cambiare avvio ed
estimatore lasciano riproducibili le cadute della HackRF. Il SiGe non
ha mostrato uscite dal PLL nelle sessioni isolate dopo il warm-up. Le
registrazioni a guadagno basso e SiGe sono terminate su errore del writer,
rispettivamente dopo circa 251 e 267 s. La perdita del fix si riproduce
anche senza coinvolgere il writer.

## Continuità dei campioni durante il guasto

La build sperimentale intercetta le chiamate ai confini dei moduli con
`--wrap` del linker. Conserva in RAM un'impronta per ogni intervallo di
8.192 coppie allineato per indice, più una coda di 134.217.728 coppie
CI8 e gli osservabili dei tracker. Scrive i risultati dopo lo stop.
Con la HackRF diretta, in Cold a guadagno 16/20, a 167,2 s sei satelliti
perdono il TOW e tre Galileo perdono anche il PLL.

| Confronto di stadio | Intervalli confrontati | Impronte diverse |
| --- | ---: | ---: |
| Callback USB → lettura ring nativo | 169.232 | 0 |
| Lettura ring nativo → ingresso ring comune | 169.232 | 0 |
| Ingresso → lettura ring comune | 169.216 | 0 |
| Lettura ring comune → consegna al ricevitore | 169.216 | 0 |
| Ricevitore → consegna batch ai tracker | 169.055 | 0 |

Zero indici mancanti all'interno degli intervalli sovrapposti, zero
duplicati e zero salti di indice nei sei stadi di questa sessione.
Le differenze alle estremità riflettono avvio dei tracker e chiusura
delle code. Sulle catture HackRF precedenti, anche il confronto esatto
dei byte nei blocchi allineati da 512 B ha trovato zero copie agli
undici ritardi esaminati. I due test riguardano il contenuto consegnato
al callback e le ripetizioni esaminate. La HackRF non espone timestamp
ADC per individuare ogni possibile perdita hardware silenziosa.

## Misura indipendente del segnale e replay

La correlazione indipendente del CI8 stima una variazione di portante per
circa 1,25 s attorno al campione 1.356.252.796, prima della perdita di TOW.
Il fit del ritardo di codice separa la tendenza di fondo dalla rampa in
quel solo intervallo. Il modello a rampa riduce l'errore RMS rispetto ai
soli salti ai bordi su tutti e cinque i satelliti.

| Satellite | Variazione della portante | Variazione della pendenza del ritardo |
| --- | ---: | ---: |
| G07 | −117,22 Hz | +0,614 coppie/s |
| G15 | −117,43 Hz | +0,613 coppie/s |
| E02 | +7,95 Hz modulo 125 Hz | +0,589 coppie/s |
| E11 | +8,18 Hz modulo 125 Hz | +0,498 coppie/s |
| E30 | +8,22 Hz modulo 125 Hz | +0,629 coppie/s |

La variazione di circa 0,074 ppm ricavata dalla portante corrisponde a
circa 0,61 coppie/s a 8,1838 MS/s. Il salto compare già nell'I/Q e il
codice deriva per la durata del salto. Questa coppia di osservazioni
sostiene l'ipotesi di una variazione del riferimento comune di sintonia
e clock ADC. La rampa continua è osservabile nei campioni prima dei
PLL. La conferma richiede una misura indipendente del riferimento.

Nel replay isolato entrambi i rami usano le stesse inizializzazioni,
gli stessi tracker, la stessa rimozione della media I/Q e lo stesso formato
CI16. Nel ramo compensato la rotazione usa la frequenza e gli estremi
dell'evento già misurati. Il ramo di riferimento perde temporaneamente
l'aggancio su tutti e cinque i satelliti. Il ramo compensato mantiene
i cinque PLL durante l'evento. Il replay verifica la causa immediata
della perdita di tracking. La compensazione usa informazioni a
posteriori sulla portante e sugli estremi dell'evento. Due precedenti
catture HackRF della stessa campagna mostrano spostamenti comuni nei
GPS di segno positivo, circa +165 Hz a guadagno 16/20 e +59 Hz a guadagno
40/22. Un valore di compensazione fisso non descrive gli episodi misurati.

## Verifiche di configurazione e limite della misura

A 8,000 MS/s, tenendo fissi sintonia, filtro e guadagni, la HackRF diretta
non ha prodotto un PVT qualificato in 360 s. Il passaggio a libhackrf
2026.01.3, a 8,1838 MS/s, ha dato lo stesso esito in una prova di 360 s.
In quella sessione la perdita degli ultimi due TOW è avvenuta a 262,8 s.
La perdita dopo circa 166 s del run diretto descritta sopra precede
l'avvolgimento del contatore M0 a 4 GiB. Le altre prove che hanno
attraversato il limite non mostrano un evento ripetibile allo stesso indice.
Il confronto tra callback e tracker ha dato impronte identiche per 351.583
intervalli a 8 MS/s e 359.660 intervalli con libhackrf.

La prova simultanea con SiGe è terminata a 49 s con timeout SiGe. Le due
radio condividono lo stesso hub USB 2.0 e la causa dello stallo non è stata
isolata. La stabilità SiGe si fonda sulle prove con una radio attiva.

Durante RX diretto e via SDK, la HackRF One r9 con firmware `n_261211` (API 1.13)
ha riportato CLKIN presente. Il registro 29 della PLL A valeva `0x26`,
coerente con la configurazione upstream per il riferimento a 10 MHz.
A radio libera, anche `hackrf_clock -i` ha rilevato il clock. Le
letture identificano il ramo configurato e la presenza del segnale.
Origine, livello e stabilità del riferimento applicato restano da misurare.

Una seconda prova diretta in Assisted/Kalman statico ha riprodotto la
perdita a 255,2 s. I satelliti con TOW sono passati da 15 a zero mentre
23 PLL risultavano ancora agganciati dopo l'evento. La lettura M0 circa
0,30 s dopo il trigger riportava zero shortfall e zero errori con RX
attivo. Tutte le 127 letture M0 in RX hanno riportato gli stessi esiti.
Il rilevatore CLKIN è rimasto a 1. Le 257.103 impronte confrontabili fino
alla consegna ai tracker coincidevano attraverso tutti gli stadi.
La correlazione del CI8 rileva circa −162 Hz su G08 e −38 Hz modulo
125 Hz sui tre Galileo esaminati. Il salto comincia circa 2,6 s prima
dell'azzeramento dei TOW.

La verifica fisica restante è un confronto a parità di INI e di
backend tra i due riferimenti, con riavvio RX dopo ogni cambio. Almeno
una prova deve riprodurre il salto di portante prima della sostituzione.
La prova con riferimento alternativo deve superare la durata della
replica e mantenere TOW/PVT con la stessa antenna. In parallelo la
lettura M0 durante RX va correlata allo stesso intervallo. Lo shortfall
letto a sessione chiusa compare in IDLE, al termine del conteggio dei
byte. Le letture in RX coprono l'evento e la finestra successiva fino
allo stop.

La documentazione del costruttore descrive la selezione del
[riferimento CLKIN](https://hackrf.readthedocs.io/en/stable/external_clock_interface.html).
Il [firmware upstream v2026.01.3](https://github.com/greatscottgadgets/hackrf/blob/v2026.01.3/firmware/common/si5351c.c)
mostra la differenza di divisore per il riferimento a 10 MHz sulle revisioni r9 e successive.

## Evidenze e riproducibilità

La cartella isolata Linux della campagna contiene `service.log`, `applied.ini`,
`status.ndjson`, impronte per stadio, trace M0, CI8 attorno agli eventi
e misure del replay. La build diagnostica è caricata con
`-DCMAKE_PROJECT_NGene_INCLUDE=<cartella-di-prova>/rx_audit.cmake`.
L'eseguibile di prova scrive le evidenze in `NGENE_RX_AUDIT_DIR` al
termine del processo. La build Release Linux ordinaria ha passato 37
contratti su 38. Il test di configurazione del finto SDK Windows
risolveva il pacchetto HackRF di Gentoo. L'esecuzione dello stesso
fixture con la ricerca confinata al finto SDK è passata.
