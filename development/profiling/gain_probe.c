/* Optional stopped-device audit. Never linked into the operational receiver. */
#include "../../src/common/frontend/calibration.c"

/** Measure each physical state once using the production three-window ADC gates. */
static int Sweep(TNgConfig *config, const TNgFrontendCaps *caps, TNgError *error)
{
    TNgGainSweep sweep = {0};
    config->sampleRateHz = 16367600;
    config->bandwidthHz = 15000000;
    config->antennaPower = 0;
    puts("amp,lna,vga,early,late,accepted,rms,rails,gaussian,imbalance,dc,score,reasons");
    for (int amp = 0; amp <= 1; ++amp) {
        for (unsigned lna = 0; lna <= 40; lna += 8) {
            for (unsigned vga = 0; vga <= 62; vga += 2) {
                TNgGainCalibration result = {0};
                const TNgGainQuality *quality = &result.quality;
                int early;
                int late;
                HackrfPhysicalGains(caps->gainPolicy, lna, vga, &early, &late);
                if (sweep.seen[amp][early][late]) {
                    continue;
                }
                sweep.seen[amp][early][late] = 1;
                config->rfAmp = amp;
                config->lnaGainDb = lna;
                config->vgaGainDb = vga;
                result.capabilities = *caps;
                if (Try(config, &result, NULL, NULL, NULL, error) != NG_OK) {
                    fprintf(stderr, "%s\n", error->message);
                    return 1;
                }
                printf("%d,%u,%u,%d,%d,%d,%.7f,%.8f,%.7f,%.7f,%.7f,%.7f,%u\n", amp, lna, vga, early,
                       late, result.accepted, quality->rmsFraction, quality->clippedFraction,
                       quality->gaussianError, quality->iqImbalance, quality->dcFraction,
                       quality->score, quality->rejectionReasons);
                fflush(stdout);
            }
        }
    }
    return 0;
}

/** Preserve the original fixed probe and offer a full L1 sweep on explicit request. */
int main(int argc, char **argv)
{
    static const unsigned settings[][2] = {{0, 62},  {8, 54},  {24, 38}, {32, 30},
                                           {40, 22}, {40, 26}, {40, 30}, {40, 34},
                                           {40, 38}, {40, 42}, {40, 50}, {40, 62}};
    TNgConfig config;
    TNgFrontendCaps caps;
    TNgError error = {{0}};
    size_t k;
    NgConfigDefaults(&config);
    config.frontend = NG_FRONTEND_HACKRF;
    config.sampleRateHz = 16000000;
    config.centerFrequencyHz = UINT64_C(1575420000);
    config.signalFrequencyHz = config.centerFrequencyHz;
    config.rfAmp = 1;
    if (NgFrontendCapabilities(&config, &caps, &error) != NG_OK) {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }
    if (caps.gainPolicy < NG_GAIN_POLICY_HACKRF_MAX2837 ||
        caps.gainPolicy > NG_GAIN_POLICY_HACKRF_MAX2831) {
        fprintf(stderr, "Unsupported HackRF gain policy\n");
        return 1;
    }
    snprintf(config.serial, sizeof(config.serial), "%s", caps.deviceSerial);
    printf("model=%s\n", caps.deviceModel);
    if (argc == 2 && strcmp(argv[1], "--sweep") == 0) {
        return Sweep(&config, &caps, &error);
    }
    if (argc != 1) {
        fprintf(stderr, "Usage: ngene_gain_probe [--sweep]\n");
        return 2;
    }
    puts("lna,vga,early,late,total,accepted,rms,gaussian,imbalance,dc,score,reasons");
    for (k = 0; k < sizeof(settings) / sizeof(settings[0]); ++k) {
        TNgGainCalibration result = {0};
        int early, late;
        config.lnaGainDb = settings[k][0];
        config.vgaGainDb = settings[k][1];
        result.capabilities = caps;
        if (Try(&config, &result, NULL, NULL, NULL, &error) != NG_OK) {
            fprintf(stderr, "%s\n", error.message);
            return 1;
        }
        HackrfPhysicalGains(caps.gainPolicy, config.lnaGainDb, config.vgaGainDb, &early, &late);
        printf("%u,%u,%d,%d,%d,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%u\n", config.lnaGainDb,
               config.vgaGainDb, early, late, early + late, result.accepted,
               result.quality.rmsFraction, result.quality.gaussianError, result.quality.iqImbalance,
               result.quality.dcFraction, result.quality.score, result.quality.rejectionReasons);
        fflush(stdout);
    }
    return 0;
}
