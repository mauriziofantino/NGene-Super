/** @file replay.c @brief Assisted L1C pilot search on recorded, zero-IF CI8. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include <sys/types.h>
#endif
#include "ngene/dsp/gps_l1c.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHIP_RATE 1023000.0
#define L1_HZ 1575420000.0
#define TWO_PI 6.2831853071795864769
#define GPS_CA_CHIPS 1023u
#define PERIODS 8u

/** Sum the powers of separate 10 ms correlations, allowing pilot overlay transitions. */
static double PilotPower(const TNgComplex *samples, size_t count, double chipsPerSample,
                         double phase, const int8_t *replica)
{
    double total = 0;
    size_t first = 0;
    const double period = NG_GPS_L1C_PRIMARY_LENGTH;
    for (unsigned block = 0; block < PERIODS; ++block) {
        const size_t end = (block + 1u) * count / PERIODS;
        double inPhase = 0, quadrature = 0;
        for (size_t sample = first; sample < end; ++sample) {
            const uint64_t index = (uint64_t)(phase * NG_GPS_L1C_SUBCHIPS);
            const int8_t sign = replica[index];
            inPhase += sign * samples[sample].i;
            quadrature += sign * samples[sample].q;
            phase += chipsPerSample;
            if (phase >= period) {
                phase -= period;
            }
        }
        first = end;
        total += inPhase * inPhase + quadrature * quadrature;
    }
    return total;
}

static int SeekSample(FILE *file, uint64_t sample)
{
    if (sample > INT64_MAX / 2) {
        return 1;
    }
#ifdef _WIN32
    return _fseeki64(file, (int64_t)(sample * 2), SEEK_SET);
#else
    return fseeko(file, (off_t)(sample * 2), SEEK_SET);
#endif
}

/** Follow the pilot with a Costas loop and write both real prompt components. */
static int Demodulate(FILE *file, FILE *output, uint64_t origin, double rate, double doppler,
                      double phase, const int8_t *pilot, const int8_t *data, int8_t *iq)
{
    const double period = NG_GPS_L1C_PRIMARY_LENGTH;
    double codeStep = CHIP_RATE * (1 + doppler / L1_HZ) / rate;
    const size_t skip = (size_t)ceil((period - phase) / codeStep);
    uint64_t sampleIndex = origin + skip;
    phase += skip * codeStep - period;
    double carrierPhase = 0;
    if (SeekSample(file, sampleIndex)) {
        return 1;
    }

    fprintf(output, "first_sample,pilot_i,pilot_q,data_i,data_q,doppler_hz\n");
    for (unsigned symbol = 0; symbol < 4000; ++symbol) {
        const size_t count = (size_t)ceil((period - phase) / codeStep);
        if (fread(iq, 2, count, file) != count) {
            return 1;
        }
        const double radiansPerSample = TWO_PI * doppler / rate;
        const double rotationI = cos(radiansPerSample), rotationQ = sin(radiansPerSample);
        double carrierI = cos(carrierPhase), carrierQ = sin(carrierPhase);
        double pilotI = 0, pilotQ = 0, dataI = 0, dataQ = 0;
        double earlyI = 0, earlyQ = 0, lateI = 0, lateQ = 0;
        const unsigned segments = NG_GPS_L1C_SUBCHIPS * NG_GPS_L1C_PRIMARY_LENGTH;
        for (size_t sample = 0; sample < count; ++sample) {
            const double mixedI = iq[2 * sample] * carrierI + iq[2 * sample + 1] * carrierQ;
            const double mixedQ = iq[2 * sample + 1] * carrierI - iq[2 * sample] * carrierQ;
            const unsigned index = (unsigned)(phase * NG_GPS_L1C_SUBCHIPS) % segments;
            const int pilotSign = pilot[index], dataSign = data[index];
            const int earlySign = pilot[(index + 2u) % segments];
            const int lateSign = pilot[(index + segments - 2u) % segments];
            pilotI += mixedI * pilotSign;
            pilotQ += mixedQ * pilotSign;
            dataI += mixedI * dataSign;
            dataQ += mixedQ * dataSign;
            earlyI += mixedI * earlySign;
            earlyQ += mixedQ * earlySign;
            lateI += mixedI * lateSign;
            lateQ += mixedQ * lateSign;
            phase += codeStep;
            const double nextI = carrierI * rotationI - carrierQ * rotationQ;
            carrierQ = carrierI * rotationQ + carrierQ * rotationI;
            carrierI = nextI;
        }
        fprintf(output, "%" PRIu64 ",%.6f,%.6f,%.6f,%.6f,%.6f\n", sampleIndex, pilotI / count,
                pilotQ / count, dataI / count, dataQ / count, doppler);
        sampleIndex += count;
        const double cost = atan2(pilotI < 0 ? -pilotQ : pilotQ, fabs(pilotI));
        carrierPhase = remainder(carrierPhase + count * radiansPerSample + 0.65 * cost, TWO_PI);
        doppler += 0.08 * cost / (TWO_PI * count / rate);
        codeStep = CHIP_RATE * (1 + doppler / L1_HZ) / rate;
        phase -= period;
        const double early = hypot(earlyI, earlyQ), late = hypot(lateI, lateQ);
        if (early + late > 0) {
            phase += 0.025 * (early - late) / (early + late);
        }
        /* The next integration begins at the nearest sample to the code epoch. */
        if (phase < 0) {
            phase = 0;
        }
    }
    return ferror(output) != 0;
}

int main(int argc, char **argv)
{
    if (argc != 7 && argc != 8) {
        fprintf(stderr,
                "Usage: %s CI8 SAMPLE_RATE PRN FIRST_SAMPLE CA_DOPPLER CA_PHASE [PROMPTS.csv]\n",
                argv[0]);
        return 2;
    }
    const double rate = strtod(argv[2], NULL);
    const unsigned prn = (unsigned)strtoul(argv[3], NULL, 10);
    const uint64_t origin = strtoull(argv[4], NULL, 10);
    const double doppler = strtod(argv[5], NULL);
    const double caPhase = strtod(argv[6], NULL);
    int8_t pilot[NG_GPS_L1C_PRIMARY_LENGTH], data[NG_GPS_L1C_PRIMARY_LENGTH];
    int8_t overlay[NG_GPS_L1C_OVERLAY_LENGTH];
    if (!(rate >= 1e6 && rate <= 50e6) || !isfinite(doppler) ||
        !(caPhase >= 0 && caPhase < GPS_CA_CHIPS) ||
        NgGpsL1cGenerate(prn, pilot, data, overlay, NULL) != NG_OK) {
        fprintf(stderr, "Invalid sample rate, GPS seed or PRN\n");
        return 2;
    }
    const size_t count = (size_t)(rate * 0.01 * PERIODS);
    int8_t *iq = malloc(2 * count);
    TNgComplex *wiped = malloc(count * sizeof(*wiped));
    int8_t *replica = malloc(NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS);
    int8_t *dataReplica = NULL;
    FILE *file = fopen(argv[1], "rb");
    int status = 1;
    if (!iq || !wiped || !replica || !file || SeekSample(file, origin)) {
        fprintf(stderr, "Cannot allocate or open the input window\n");
        goto done;
    }
    for (unsigned index = 0; index < NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS; ++index) {
        replica[index] = NgGpsL1cPilotAt(pilot, index);
    }

    const double chipsPerSample = CHIP_RATE * (1 + doppler / L1_HZ) / rate;
    const double period = NG_GPS_L1C_PRIMARY_LENGTH;
    const double rotation = TWO_PI * doppler / rate;
    const double rotationI = cos(rotation), rotationQ = sin(rotation);
    double bestPhase = 0;
    printf("prn,first_sample,doppler_hz,phase_chips,peak_to_other_epochs\n");
    for (unsigned window = 0; window < 3; ++window) {
        if (fread(iq, 2, count, file) != count) {
            fprintf(stderr, "Input is shorter than the three acquisition windows\n");
            goto done;
        }
        double carrierI = 1, carrierQ = 0;
        for (size_t sample = 0; sample < count; ++sample) {
            const double mixedI = iq[2 * sample] * carrierI + iq[2 * sample + 1] * carrierQ;
            const double mixedQ = iq[2 * sample + 1] * carrierI - iq[2 * sample] * carrierQ;
            wiped[sample] = (TNgComplex){(float)mixedI, (float)mixedQ};
            const double nextI = carrierI * rotationI - carrierQ * rotationQ;
            carrierQ = carrierI * rotationQ + carrierQ * rotationI;
            carrierI = nextI;
        }
        double powers[10] = {0}, phases[10] = {0}, background = 0;
        unsigned winner = 0;
        for (unsigned epoch = 0; epoch < 10; ++epoch) {
            /* C/A gives the primary phase modulo 1 ms; each L1C epoch is a separate hypothesis. */
            const double center = caPhase + epoch * GPS_CA_CHIPS + window * count * chipsPerSample;
            for (int offset = -8; offset <= 8; ++offset) {
                const double phase = fmod(center + offset * 0.125 + period, period);
                const double power = PilotPower(wiped, count, chipsPerSample, phase, replica);
                if (power > powers[epoch]) {
                    powers[epoch] = power;
                    phases[epoch] = phase;
                }
            }
            if (powers[epoch] > powers[winner]) {
                winner = epoch;
            }
            background += powers[epoch];
        }
        bestPhase = phases[winner];
        printf("%u,%" PRIu64 ",%.2f,%.6f,%.3f\n", prn, origin + window * count, doppler, bestPhase,
               background > powers[winner] ? powers[winner] * 9 / (background - powers[winner])
                                           : 0);
    }
    status = 0;
    if (argc == 8) {
        dataReplica = malloc(NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS);
        if (!dataReplica) {
            status = 1;
            goto done;
        }
        for (unsigned index = 0; index < NG_GPS_L1C_PRIMARY_LENGTH * NG_GPS_L1C_SUBCHIPS; ++index) {
            dataReplica[index] = NgGpsL1cDataAt(data, index);
        }
        FILE *output = fopen(argv[7], "w");
        if (!output) {
            status = 1;
            goto done;
        }
        status = Demodulate(file, output, origin + 2 * count, rate, doppler, bestPhase, replica,
                            dataReplica, iq);
        if (fclose(output)) {
            status = 1;
        }
        if (status) {
            fprintf(stderr, "Could not complete the 40 s prompt output\n");
        }
    }
done:
    if (file) {
        fclose(file);
    }
    free(replica);
    free(dataReplica);
    free(wiped);
    free(iq);
    return status;
}
