/** @file test_assistance.c @brief Cache lifetime, code-phase and observation qualification. */
#include "tracking/assistance.h"
#include "ngene/config.h"
#include "platform/files.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "line %d: %s\n", __LINE__, #condition);                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

/** Build a circular test orbit above an equatorial receiver. */
static TNgBroadcast Orbit(unsigned prn, double anomaly)
{
    TNgBroadcast broadcast = {0};
    broadcast.satelliteId = (int)prn;
    broadcast.ephemeridesReceived = broadcast.ionoReceived = 1;
    broadcast.iono.alphaGps[0] = 9.0e-9;
    broadcast.eph.sqrtA = sqrt(26560000.0);
    broadcast.eph.toe = broadcast.clk.toc = 100000;
    broadcast.eph.capitalOmega0 = 7.2921151467e-5 * broadcast.eph.toe;
    broadcast.eph.capitalOmegaDot = 7.2921151467e-5;
    broadcast.eph.meanAnomaly0 = anomaly;
    return broadcast;
}

/** Exercise measured time, cached orbit and known primary phase without RF hardware. */
int main(void)
{
    TNgConfig config, roundTrip;
    TNgError error = {{0}};
    const char *configPath = "ngene-assistance-config-test.ini";
    FILE *input = fopen(configPath, "w+");
    CHECK(input != NULL);
    fputs("[navigation]\nstart_mode=hot\nassistance_doppler_hz=750\n"
          "assistance_position_m=2500\n",
          input);
    rewind(input);
    NgConfigDefaults(&config);
    CHECK(NgConfigRead(input, &config, &error) == NG_OK);
    fclose(input);
    FILE *saved = fopen(configPath, "w+");
    CHECK(saved != NULL);
    CHECK(NgConfigWrite(saved, &config, &error) == NG_OK);
    rewind(saved);
    NgConfigDefaults(&roundTrip);
    CHECK(NgConfigRead(saved, &roundTrip, &error) == NG_OK);
    fclose(saved);
    remove(configPath);
    CHECK(roundTrip.tracking.startMode == NG_START_HOT);
    CHECK(roundTrip.tracking.assistanceDopplerHz == 750);
    CHECK(roundTrip.tracking.assistancePositionM == 2500);
    static TNgTrackingSnapshot channels[64];
    static TNgAssistance stored, loaded, cold, imported;
    const double now = 1760000000;
    const double sampleRate = 8183800;
    const uint64_t sample = 8183800;
    const char *directory = "ngene-assistance-fixture";
    char absolute[384];
    CHECK(NgDirectoryPrepare(directory, absolute, sizeof(absolute)) == 0);
    NgDirectoryRemoveFile(absolute, "navigation-cache.txt");
    NgDirectoryRemoveFile(absolute, "navigation-import.txt");
    NgAssistanceOpen(&stored, absolute, 1);
    TNgPvtSnapshot fix = {0};
    fix.available = 1;
    fix.ecef[0] = 6378137.0;
    channels[0].active = channels[0].pll = channels[0].mainPeakVerified = 1;
    channels[0].epoch = 7;
    channels[0].endSample = sample;
    channels[0].constellation = NG_CONSTELLATION_GPS;
    channels[0].codeRateHz = 1023000.0;
    channels[0].prn = 1;
    channels[0].navigation.transmitTimeSeconds = 100000.005;
    channels[0].navigation.towValid = 1;
    channels[0].navigation.broadcast = Orbit(1, 0);
    channels[1] = channels[0];
    channels[1].prn = 2;
    channels[1].navigation.broadcast = Orbit(2, 0.4);
    NgAssistanceUpdate(&stored, channels, &fix, now);
    CHECK(NgAssistanceSave(&stored) == 0);
    NgAssistanceOpen(&loaded, absolute, 1);
    NgAssistanceOpen(&cold, absolute, 0);
    CHECK(cold.positionUnix == 0);
    CHECK(!NgAssistanceBroadcast(&cold, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now));
    CHECK(loaded.position[0] == fix.ecef[0] && loaded.positionUnix == now);
    CHECK(NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now + 60));
    CHECK(!NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1C_PILOT, now + 60));
    CHECK(!NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now + 7201));
    double doppler, range;
    CHECK(
        NgAssistancePredict(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now, &doppler, &range));
    CHECK(isfinite(doppler));
    TNgPvtObservation observation;
    memset(&channels[1].navigation.broadcast, 0, sizeof(channels[1].navigation.broadcast));
    CHECK(NgPvtObserve(&channels[1], 7, sample, sampleRate, 100000.08, &observation) == NG_END);
    CHECK(!NgAssistanceApplyBroadcast(&loaded, channels, 7, now + 7201));
    CHECK(NgAssistanceApplyBroadcast(&loaded, channels, 7, now));
    CHECK(NgPvtObserve(&channels[1], 7, sample, sampleRate, 100000.08, &observation) == NG_OK);
    CHECK(fabs(observation.nativeTransmitTow - 100000.005) < 1e-9);
    channels[1].navigation.towValid = 0;
    memset(&channels[1].navigation.broadcast, 0, sizeof(channels[1].navigation.broadcast));
    TNgAcquisitionCodeHint hints[NG_SATELLITE_MAX_PRN];
    NgAssistanceCodeHints(&loaded, channels, NG_CONSTELLATION_GPS, 7, sample, sampleRate, now,
                          1000.0, 1000.0, hints);
    CHECK(hints[1].sample == sample && hints[1].widthChips > 0);
    channels[1].codePhaseChips = fmod(hints[1].phaseChips + 1023.0, 1023.0);
    CHECK(NgAssistanceAlign(&loaded, channels, 7, sample, sampleRate, now, 0) == 0);
    CHECK(!channels[1].navigation.towValid);
    CHECK(NgAssistanceAlign(&loaded, channels, 7, sample, sampleRate, now, 1000.0) == 1);
    CHECK(channels[1].navigation.towValid && channels[1].navigation.broadcast.ephemeridesReceived);
    CHECK(channels[1].navigation.broadcast.ionoReceived);
    CHECK(channels[1].navigation.broadcast.iono.alphaGps[0] == 9.0e-9);
    CHECK(
        fabs(remainder(channels[1].navigation.transmitTimeSeconds * 1023000.0 - hints[1].phaseChips,
                       1023.0)) < 0.001);
    channels[1].navigation.towValid = 0;
    /* A web record can carry a newer generation even when its reference predates
     * the last RF reception. After another RF update, a restart keeps the RF record. */
    imported = stored;
    snprintf(imported.path, sizeof(imported.path), "%s/navigation-import.txt", absolute);
    TNgAssistRecord *webRecord = &imported.records[0][0];
    webRecord->unixSeconds = now - 60;
    webRecord->nativeTow = 99940.005;
    webRecord->broadcast.eph.toe = webRecord->broadcast.clk.toc = 100060;
    CHECK(NgAssistanceSave(&imported) == 0);

    memset(&loaded, 0, sizeof(loaded));
    NgAssistanceOpen(&loaded, absolute, 1);
    CHECK(loaded.records[0][0].broadcast.eph.toe == 100060);
    NgAssistanceUpdate(&loaded, channels, &fix, now + 30);
    CHECK(loaded.records[0][0].broadcast.eph.toe == 100060);
    /* The PVT must use the same winner while retaining the sample-anchored RF TOW. */
    TNgTrackingSnapshot received = channels[0];
    CHECK(NgAssistanceApplyBroadcast(&loaded, channels, 7, now + 30));
    CHECK(channels[0].navigation.broadcast.eph.toe == 100060);
    CHECK(channels[0].navigation.transmitTimeSeconds == received.navigation.transmitTimeSeconds);
    channels[0] = received;

    /* A later toe cannot make a simultaneous regression in toc acceptable. */
    channels[0].navigation.transmitTimeSeconds = 100090.005;
    channels[0].navigation.broadcast.eph.toe = 100090;
    channels[0].navigation.broadcast.clk.toc = 100030;
    NgAssistanceUpdate(&loaded, channels, NULL, now + 90);
    CHECK(loaded.records[0][0].broadcast.eph.toe == 100060);
    CHECK(loaded.records[0][0].broadcast.clk.toc == 100060);
    channels[0].navigation.transmitTimeSeconds = 100120.005;
    channels[0].navigation.broadcast.eph.toe = channels[0].navigation.broadcast.clk.toc = 100120;
    NgAssistanceUpdate(&loaded, channels, &fix, now + 120);
    CHECK(loaded.records[0][0].broadcast.eph.toe == 100120);
    CHECK(NgAssistanceSave(&loaded) == 0);
    memset(&loaded, 0, sizeof(loaded));
    NgAssistanceOpen(&loaded, absolute, 1);
    CHECK(loaded.records[0][0].broadcast.eph.toe == 100120);
    CHECK(loaded.records[0][0].broadcast.ionoReceived);
    /* A fresh health warning prevents resurrection from the import on restart. */
    channels[0].navigation.broadcast.eph.health = 1;
    NgAssistanceUpdate(&loaded, channels, NULL, now + 120);
    CHECK(NgAssistanceSave(&loaded) == 0);
    memset(&loaded, 0, sizeof(loaded));
    NgAssistanceOpen(&loaded, absolute, 1);
    CHECK(!NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 1, NG_GPS_L1_CA, now + 120));

    /* Broadcast Klobuchar is usable on another PRN and expires independently. */
    channels[2] = channels[0];
    channels[2].prn = 3;
    memset(&channels[2].navigation.broadcast, 0, sizeof(channels[2].navigation.broadcast));
    NgAssistanceApplyIono(&loaded, channels, now + 7201);
    CHECK(!channels[2].navigation.broadcast.ionoReceived);
    NgAssistanceApplyIono(&loaded, channels, now + 120);
    CHECK(channels[2].navigation.broadcast.ionoReceived);
    CHECK(channels[2].navigation.broadcast.iono.alphaGps[0] == 9.0e-9);
    NgDirectoryRemoveFile(absolute, "navigation-import.txt");
    NgDirectoryRemoveFile(absolute, "navigation-cache.txt");
    puts(
        "navigation assistance cache, RF/web generations, age, orbit, phase and ionosphere passed");
    return 0;
}
