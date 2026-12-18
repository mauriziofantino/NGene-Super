/** @file test_assistance.c @brief Cache lifetime, code-phase and observation qualification. */
#include "receiver/tracking/assistance_providers.h"
#include "ngene/config.h"
#include "common/platform/files.h"
#include "common/platform/platform.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

/** Verify the off-thread file handoff without a configured Internet provider. */
static int FeedSnapshot(void)
{
    static TNgTrackingSnapshot channels[64];
    static TNgAssistance writer;
    static TNgAssistance reader;
    char directory[384];
    CHECK(NgDirectoryPrepare("ngene-assistance-feed-test", directory, sizeof(directory)) == 0);
    NgDirectoryRemoveFile(directory, "navigation-import.txt");
    const double now = (double)time(NULL);
    NgAssistanceOpen(&writer, directory, 0);
    memcpy(writer.path, writer.importPath, sizeof(writer.path));
    channels[0].active = channels[0].pll = 1;
    channels[0].prn = 7;
    channels[0].constellation = NG_CONSTELLATION_GPS;
    channels[0].navigation.towValid = 1;
    channels[0].navigation.transmitTimeSeconds = 100000;
    channels[0].navigation.broadcast = Orbit(7, 0);
    NgAssistanceUpdate(&writer, channels, NULL, now);
    CHECK(NgAssistanceSave(&writer) == 0);
    NgAssistanceOpen(&reader, directory, 0);
    CHECK(!NgAssistanceBroadcast(&reader, NG_CONSTELLATION_GPS, 7, NG_GPS_L1_CA, now));
    NgAssistanceStartFeed(&reader, directory, NG_START_COLD);
    int imported = 0;
    for (unsigned attempt = 0; attempt < 400 && !imported; ++attempt) {
        imported = NgAssistancePollFeed(&reader);
        if (!imported) {
            NgSleepMs(10);
        }
    }
    NgAssistanceStopFeed(&reader);
    NgDirectoryRemoveFile(directory, "navigation-import.txt");
    CHECK(imported);
    CHECK(NgAssistanceBroadcast(&reader, NG_CONSTELLATION_GPS, 7, NG_GPS_L1_CA, now));
    return 0;
}

/** A clock-only publication must trigger new assisted acquisition predictions. */
static int ClockSnapshot(void)
{
    static TNgAssistance reader;
    char directory[384], path[448];
    CHECK(NgDirectoryPrepare("ngene-assistance-clock-test", directory, sizeof(directory)) == 0);
    snprintf(path, sizeof(path), "%s/assistance-time.txt", directory);
    FILE *input = fopen(path, "w");
    CHECK(input != NULL);
    const double measured = NgAssistanceHostTime();
    CHECK(measured > 0);
    fprintf(input, "NGTIME1\n%.17g 0.125 0.001 30\n", measured);
    CHECK(fclose(input) == 0);
    NgAssistanceOpen(&reader, directory, 0);
    NgAssistanceStartFeed(&reader, directory, NG_START_COLD);
    int changed = 0;
    for (unsigned attempt = 0; attempt < 400 && !reader.clock.measuredUnix; ++attempt) {
        changed |= NgAssistancePollFeed(&reader);
        if (!reader.clock.measuredUnix) {
            NgSleepMs(10);
        }
    }
    const int repeated = NgAssistancePollFeed(&reader);
    NgAssistanceStopFeed(&reader);
    CHECK(changed && !repeated);
    CHECK(reader.clock.measuredUnix == measured);
    CHECK(NgAssistanceNow(&reader, measured + 0.25) == measured + 0.375);
    snprintf(path, sizeof(path), "%s/assistance-providers.json", directory);
    input = fopen(path, "w");
    CHECK(input != NULL);
    fputs("{\"version\":1,\"providers\":[]}\n", input);
    CHECK(fclose(input) == 0);
    memset(&reader, 0, sizeof(reader));
    NgAssistanceOpen(&reader, directory, 1);
    NgAssistanceStartFeed(&reader, directory, NG_START_ASSISTED);
    const double startupMeasurement = reader.clock.measuredUnix;
    NgAssistanceStopFeed(&reader);
    NgDirectoryRemoveFile(directory, "assistance-time.txt");
    NgDirectoryRemoveFile(directory, "assistance-providers.json");
    NgDirectoryRemoveFile(directory, "assistance-status.json");
    CHECK(startupMeasurement == measured);
    return 0;
}

/** @brief Exercise a direct RINEX import and the live native worker with no subprocess. */
static int NativeRinex(void)
{
    static TNgAssistance reader;
    char directory[384], path[448], epoch[24];
    CHECK(NgDirectoryPrepare("ngene-assistance-rinex-test", directory, sizeof(directory)) == 0);
    NgDirectoryRemoveFile(directory, "navigation-import.txt");
    const time_t now = time(NULL);
    const time_t native = now - 60 + 18;
    const struct tm *calendar = gmtime(&native);
    CHECK(calendar && strftime(epoch, sizeof(epoch), "%Y %m %d %H %M %S", calendar) == 19);
    const double toe = fmod((double)native - 315964800.0, 604800.0);
    snprintf(path, sizeof(path), "%s/test.rnx", directory);
    FILE *rinex = fopen(path, "w");
    CHECK(rinex);
    fprintf(rinex, "%-20sN%-39sRINEX VERSION / TYPE\n", "     4.00", "");
    fprintf(rinex, "%60sEND OF HEADER\n", "");
    fprintf(rinex, "> EPH G07 LNAV\nG07 %s%19.12E%19.12E%19.12E\n", epoch, 0.0001, 0.0, 0.0);
    const double row[][4] = {{7, 0, 0, 0},        {0, 0.01, 0, 5153.0}, {toe, 0, 0, 0},
                             {0.95, 0, 0, -8e-9}, {0, 0, 0, 0},         {0, 0, 0, 7},
                             {0, 0, 0, 0}};
    for (unsigned index = 0; index < sizeof(row) / sizeof(row[0]); ++index) {
        fprintf(rinex, "    %19.12E%19.12E%19.12E%19.12E\n", row[index][0], row[index][1],
                row[index][2], row[index][3]);
    }
    fprintf(rinex, "> ION G07 LNAV\nG07 %s%19.12E%19.12E%19.12E\n", epoch, 9e-9, 0.0, 0.0);
    fprintf(rinex, "    %19.12E%19.12E%19.12E%19.12E\n    %19.12E\n", 0.0, 0.0, 0.0, 0.0, 0.0);
    CHECK(fclose(rinex) == 0);
    snprintf(path, sizeof(path), "%s/assistance-providers.json", directory);
    FILE *config = fopen(path, "w");
    CHECK(config);
    fputs("{\"version\":1,\"providers\":[{\"enabled\":true,\"name\":\"Local fixture\","
          "\"protocol\":\"rinex\",\"file\":\"test.rnx\"}]}",
          config);
    CHECK(fclose(config) == 0);
    NgAssistanceOpen(&reader, directory, 0);
    NgAssistanceStartFeed(&reader, directory, NG_START_WARM);
    int imported = 0;
    for (unsigned attempt = 0; attempt < 400 && !imported; ++attempt) {
        imported = NgAssistancePollFeed(&reader);
        if (!imported) {
            NgSleepMs(10);
        }
    }
    CHECK(imported);
    uint64_t importBytes = 0;
    for (unsigned attempt = 0; attempt < 400; ++attempt) {
        if (NgRegularFile(reader.importPath, &importBytes) == 0 && importBytes > 0) {
            break;
        }
        NgSleepMs(10);
    }
    NgAssistanceStopFeed(&reader);
    CHECK(reader.records[0][6].broadcast.eph.iode2 == 7);
    CHECK(reader.records[0][6].broadcast.eph.toe == toe);
    CHECK(reader.records[0][6].broadcast.ionoReceived);
    CHECK(reader.records[0][6].broadcast.iono.alphaGps[0] == 9e-9);
    CHECK(importBytes > 0);
    NgDirectoryRemoveFile(directory, "test.rnx");
    NgDirectoryRemoveFile(directory, "assistance-providers.json");
    NgDirectoryRemoveFile(directory, "assistance-status.json");
    NgDirectoryRemoveFile(directory, "navigation-import.txt");
    return 0;
}

/** @brief Exercise a valid RTCM broadcast for each supported system and a damaged frame. */
static int NativeRtcm(void)
{
    static const unsigned char gps[] = {
        0xd3, 0x00, 0x3d, 0x3f, 0xb1, 0x59, 0x02, 0x3f, 0xfe, 0x35, 0x89, 0x2b, 0xff, 0x00,
        0x02, 0xff, 0xff, 0xf5, 0x35, 0xff, 0xf0, 0xff, 0xfc, 0x00, 0x00, 0x00, 0xc8, 0x00,
        0x00, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0xa1, 0x0c, 0x00, 0x00, 0x89, 0x2b, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x26, 0x25, 0xa0, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x64, 0xff, 0xff, 0xfd, 0xfe, 0x00, 0x0b, 0x91, 0x04};
    static const unsigned char galileo[] = {
        0xd3, 0x00, 0x3f, 0x41, 0x65, 0x96, 0x43, 0x20, 0x14, 0xff, 0xfe, 0x49, 0x30, 0x00,
        0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x04, 0xb0,
        0x00, 0x00, 0x00, 0x3d, 0x09, 0x00, 0x00, 0x02, 0xa8, 0x00, 0x00, 0x02, 0x49, 0x30,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x2f, 0xff, 0xff, 0xff, 0xd8, 0x0f, 0x00, 0x28, 0x48, 0xf5};
    static TNgAssistance reader;
    unsigned validFrames;
    const double now = 1797077100.0;
    unsigned char damaged[sizeof(gps)];
    memcpy(damaged, gps, sizeof(damaged));
    damaged[sizeof(damaged) - 1] ^= 1;
    CHECK(NgAssistanceImportRtcm(&reader, damaged, sizeof(damaged), now, 18, 7200, &validFrames) ==
          0);
    CHECK(validFrames == 0);
    CHECK(NgAssistanceImportRtcm(&reader, gps, sizeof(gps), now, 18, 7200, &validFrames) == 1);
    CHECK(validFrames == 1);
    CHECK(reader.records[0][4].broadcast.eph.iode2 == 53);
    CHECK(reader.records[0][4].broadcast.clk.iodc == 309);
    CHECK(reader.records[0][4].broadcast.eph.toe == 561840);
    CHECK(reader.records[0][4].broadcast.eph.sqrtA == 5153.5);
    CHECK(NgAssistanceImportRtcm(&reader, galileo, sizeof(galileo), now, 18, 7200, &validFrames) ==
          1);
    CHECK(validFrames == 1);
    CHECK(reader.records[1][21].broadcast.eph.iode2 == 800);
    CHECK(reader.records[1][21].broadcast.eph.toe == 561780);
    CHECK(reader.records[1][21].broadcast.eph.sqrtA == 5440.0);
    return 0;
}

/** Exercise measured time, cached orbit and known primary phase without RF hardware. */
int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--providers-loopback") == 0) {
        static TNgAssistance feed;
        NgAssistanceOpen(&feed, argv[2], 1);
        NgAssistanceStartFeed(&feed, argv[2], NG_START_ASSISTED);
        int firstOrbitReported = 0;
        for (unsigned attempt = 0; attempt < 1200; ++attempt) {
            NgAssistancePollFeed(&feed);
            if (!firstOrbitReported && feed.records[0][6].broadcast.eph.iode2 == 7) {
                puts("First provider orbit ready");
                fflush(stdout);
                firstOrbitReported = 1;
            }
            uint64_t importBytes = 0;
            if (feed.records[0][4].broadcast.eph.iode2 == 53 &&
                feed.records[1][21].broadcast.eph.iode2 == 800 &&
                feed.records[0][6].broadcast.eph.iode2 == 7 &&
                feed.records[0][7].broadcast.eph.iode2 == 7 &&
                NgRegularFile(feed.importPath, &importBytes) == 0 && importBytes > 0) {
                NgAssistanceStopFeed(&feed);
                return 0;
            }
            NgSleepMs(10);
        }
        NgAssistanceStopFeed(&feed);
        fprintf(stderr, "Missing loopback broadcast records\n");
        return 1;
    }
    if (argc == 3 && strcmp(argv[1], "--sntp-loopback") == 0) {
        char *end;
        const unsigned long port = strtoul(argv[2], &end, 10);
        CHECK(!*end && port > 0 && port < 65536);
        TNgAtomicInt stop = {0};
        TNgAssistTime clock;
        CHECK(NgAssistanceSntp("127.0.0.1", (unsigned)port, 2, 60, &stop, &clock));
        CHECK(fabs(clock.offsetSeconds - 0.125) < 0.05);
        CHECK(clock.uncertaintySeconds > 0 && clock.uncertaintySeconds < 0.1);
        CHECK(clock.validSeconds == 120);
        puts("Native SNTP loopback accepted the expected UTC offset");
        return 0;
    }
    CHECK(argc == 1);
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
    CHECK(roundTrip.tracking.startMode == NG_START_ASSISTED);
    CHECK(roundTrip.tracking.assistanceDopplerHz == 750);
    saved = fopen(configPath, "w+");
    CHECK(saved != NULL);
    fputs("[navigation]\nstart_mode=hot_local\n", saved);
    rewind(saved);
    NgConfigDefaults(&roundTrip);
    CHECK(NgConfigRead(saved, &roundTrip, &error) == NG_OK);
    fclose(saved);
    remove(configPath);
    CHECK(roundTrip.tracking.startMode == NG_START_ASSISTED);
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
    double halfWidth;
    double largerWidth;
    CHECK(NgAssistancePredictWindow(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now, 300,
                                    &doppler, &range, &halfWidth));
    CHECK(halfWidth == 0);
    config.tracking.assistancePositionRadiusM = 100;
    NgAssistanceSetPosition(&loaded, &config.tracking);
    CHECK(NgAssistancePredictWindow(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now, 300,
                                    &doppler, &range, &halfWidth));
    CHECK(halfWidth > 300);
    config.tracking.assistancePositionRadiusM = 10000;
    NgAssistanceSetPosition(&loaded, &config.tracking);
    CHECK(NgAssistancePredictWindow(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, now, 300,
                                    &doppler, &range, &largerWidth));
    CHECK(largerWidth > halfWidth);
    /* Two orbital revolutions bring this synthetic orbit back above the receiver.
     * A broader first-pass prediction must not enable an observation. */
    config.tracking.startMode = NG_START_ASSISTED;
    loaded.livePosition = 0;
    config.tracking.assistanceUseCachedPosition = 1;
    NgAssistanceSetPosition(&loaded, &config.tracking);
    const double historical = now + 2 * 43082;
    CHECK(NgAssistanceSearchOnly(&loaded, NG_CONSTELLATION_GPS, 2, historical));
    CHECK(!NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, historical));
    CHECK(NgAssistancePredictWindow(&loaded, NG_CONSTELLATION_GPS, 2, NG_GPS_L1_CA, historical, 300,
                                    &doppler, &range, &halfWidth));
    CHECK(halfWidth > largerWidth);
    CHECK(!NgAssistanceSearchOnly(&loaded, NG_CONSTELLATION_GPS, 2, now + 604800));
    loaded.records[0][1].broadcast.eph.health = 1;
    CHECK(!NgAssistanceSearchOnly(&loaded, NG_CONSTELLATION_GPS, 2, historical));
    loaded.records[0][1].broadcast.eph.health = 0;
    /* A third independent PLL must agree before the oscillator can re-centre
     * an acquisition. Duplicate PRNs and holdover do not vote. */
    static TNgTrackingSnapshot locked[64];
    double offset = 0;
    for (unsigned index = 0; index < 3; ++index) {
        const unsigned prn = index + 1;
        locked[index] = channels[0];
        locked[index].prn = prn;
        locked[index].integrations = 200;
        if (index == 2) {
            loaded.records[0][index] = loaded.records[0][0];
            loaded.records[0][index].broadcast = Orbit(prn, 0.2);
        }
        CHECK(NgAssistancePredict(&loaded, NG_CONSTELLATION_GPS, prn, NG_GPS_L1_CA, now, &doppler,
                                  &range));
        locked[index].dopplerHz = doppler + 899 + index;
    }
    CHECK(NgAssistanceCarrierOffset(&loaded, locked, 7, sample, sampleRate, now, &offset));
    CHECK(fabs(offset - 900) < 1e-6);
    locked[2].dopplerHz += 300;
    CHECK(!NgAssistanceCarrierOffset(&loaded, locked, 7, sample, sampleRate, now, &offset));
    locked[2] = locked[1];
    CHECK(!NgAssistanceCarrierOffset(&loaded, locked, 7, sample, sampleRate, now, &offset));
    memset(&loaded.records[0][2], 0, sizeof(loaded.records[0][2]));
    loaded.clock = (TNgAssistTime){now, 0.125, 0.01, 5};
    CHECK(NgAssistanceNow(&loaded, now) == now + 0.125);
    CHECK(NgAssistanceNow(&loaded, now + 5) == now + 5);
    memset(&loaded.clock, 0, sizeof(loaded.clock));
    TNgPvtObservation observation;
    memset(&channels[1].navigation.broadcast, 0, sizeof(channels[1].navigation.broadcast));
    CHECK(NgPvtObserve(&channels[1], 7, sample, sampleRate, 100000.08, &observation) == NG_END);
    CHECK(!NgAssistanceApplyBroadcast(&loaded, channels, 7, now + 7201));
    CHECK(NgAssistanceApplyBroadcast(&loaded, channels, 7, now));
    CHECK(NgPvtObserve(&channels[1], 7, sample, sampleRate, 100000.08, &observation) == NG_OK);
    CHECK(fabs(observation.nativeTransmitTow - 100000.005) < 1e-9);
    channels[1].navigation.towValid = 0;
    memset(&channels[1].navigation.broadcast, 0, sizeof(channels[1].navigation.broadcast));
    channels[1].codePhaseChips = 500.0;
    CHECK(!NgAssistanceApplyBroadcast(&loaded, channels, 7, now));
    NgAssistanceApplyIono(&loaded, channels, now);
    CHECK(channels[1].navigation.broadcast.ionoReceived);
    CHECK(channels[1].navigation.broadcast.iono.alphaGps[0] == 9.0e-9);
    CHECK(!channels[1].navigation.towValid);
    CHECK(NgPvtObserve(&channels[1], 7, sample, sampleRate, 100000.08, &observation) == NG_END);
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
    CHECK(FeedSnapshot() == 0);
    CHECK(ClockSnapshot() == 0);
    TNgTrackingConfig positioning = {0};
    positioning.assistancePositionRadiusM = 10000;
    positioning.assistanceUseCachedPosition = 1;
    NgAssistanceSetPosition(&loaded, &positioning);
    loaded.position[0] = 6378137;
    loaded.position[1] = loaded.position[2] = 0;
    loaded.positionUnix = now;
    CHECK(NgAssistanceBoundedPosition(&loaded, now) == loaded.position);
    CHECK(!NgAssistanceBoundedPosition(&loaded, now + 7201));
    positioning.startMode = NG_START_ASSISTED;
    NgAssistanceSetPosition(&loaded, &positioning);
    CHECK(NgAssistanceBoundedPosition(&loaded, now + 172800) == loaded.position);
    CHECK(!NgAssistanceBoundedPosition(&loaded, now - 1));
    CHECK(!NgAssistanceBroadcast(&loaded, NG_CONSTELLATION_GPS, 1, NG_GPS_L1_CA, now + 172800));
    positioning.assistancePositionRadiusM = 0;
    NgAssistanceSetPosition(&loaded, &positioning);
    CHECK(!NgAssistanceBoundedPosition(&loaded, now));
    CHECK(NativeRinex() == 0);
    CHECK(NativeRtcm() == 0);
    puts(
        "navigation assistance cache, RF/web generations, age, orbit, phase and ionosphere passed");
    return 0;
}
