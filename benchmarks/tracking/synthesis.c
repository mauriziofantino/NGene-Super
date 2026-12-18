/** @file synthesis.c @brief Measure code, carrier and summation in memory. */
#include "ngene/dsp/gps_ca.h"
#include "ngene/dsp/nco.h"
#include "common/platform/platform.h"
#include <stdio.h>
#include <string.h>

enum { NG_PROBE_CHANNELS = 12, NG_PROBE_MAX_PAIRS = 16368, NG_PROBE_BLOCKS = 1000 };

typedef struct {
    int8_t chips[NG_GPS_CA_LENGTH];
    TNgGpsCaNco code;
    TNgCarrierNco carrier;
} TNgProbeChannel;

static TNgNcoTable carrierTable;
static double sumI[NG_PROBE_MAX_PAIRS], sumQ[NG_PROBE_MAX_PAIRS];

/** Measure one second of nominal signal in one-millisecond blocks. */
static int Measure(unsigned pairsPerBlock, unsigned channelCount)
{
    TNgProbeChannel channels[NG_PROBE_CHANNELS];
    TNgError error = {0};
    const double sampleRate = 1000.0 * pairsPerBlock;
    double checksum = 0.0, maximumBlock = 0.0;
    unsigned overBudget = 0;
    for (unsigned index = 0; index < channelCount; ++index) {
        TNgProbeChannel *channel = &channels[index];
        if (NgGpsCaGenerate(index + 1, channel->chips, &error) != NG_OK ||
            NgGpsCaNcoInit(&channel->code, sampleRate, NG_GPS_CA_RATE_HZ, index, &error) != NG_OK ||
            NgNcoInit(&channel->carrier, sampleRate, 713.0 * index - 4000.0, 0.0, &error) !=
                NG_OK) {
            return 1;
        }
    }

    const double started = NgMonotonicSeconds();
    for (unsigned block = 0; block < NG_PROBE_BLOCKS; ++block) {
        const double blockStarted = NgMonotonicSeconds();
        memset(sumI, 0, pairsPerBlock * sizeof(*sumI));
        memset(sumQ, 0, pairsPerBlock * sizeof(*sumQ));
        for (unsigned index = 0; index < channelCount; ++index) {
            TNgProbeChannel *channel = &channels[index];
            NgGpsCaAccumulate(channel->chips, &channel->code, &carrierTable, &channel->carrier, 1.0,
                              sumI, sumQ, pairsPerBlock);
        }
        for (unsigned pair = 0; pair < pairsPerBlock; ++pair) {
            checksum += sumI[pair] * sumI[pair] + sumQ[pair] * sumQ[pair];
        }
        const double elapsed = NgMonotonicSeconds() - blockStarted;
        if (elapsed > maximumBlock) {
            maximumBlock = elapsed;
        }
        overBudget += elapsed > 0.001;
    }
    const double elapsed = NgMonotonicSeconds() - started;
    printf("%u,%u,%.6f,%.3f,%u,%.6f\n", pairsPerBlock * 1000, channelCount, elapsed,
           maximumBlock * 1000.0, overBudget, checksum);
    return !(checksum > 0.0 && elapsed > 0.0);
}

/** Run fixed, reproducible loads with no sample export or device access. */
int main(void)
{
    const unsigned blockSizes[] = {2048, 16368};
    const unsigned channelCounts[] = {1, 6, 12};
    NgNcoTableInit(&carrierTable);
    puts("pairs_per_second,channels,wall_seconds,max_block_ms,blocks_over_1ms,energy");
    for (unsigned rateIndex = 0; rateIndex < 2; ++rateIndex) {
        for (unsigned countIndex = 0; countIndex < 3; ++countIndex) {
            if (Measure(blockSizes[rateIndex], channelCounts[countIndex])) {
                return 1;
            }
        }
    }
    return 0;
}
