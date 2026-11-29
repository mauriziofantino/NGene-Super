/** @file decode-prompts.c @brief Run CNAV-2 FEC on recorded L1C prompt CSV. */
#include "ngene/gps_cnav2.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s PROMPTS.csv PRN\n", argv[0]);
        return 2;
    }
    char *end;
    const unsigned long prn = strtoul(argv[2], &end, 10);
    if (*end || prn == 0 || prn > NG_LEGACY_MAX_PRN) {
        return 2;
    }
    FILE *input = fopen(argv[1], "r");
    if (!input) {
        return 2;
    }
    char line[256];
    float symbols[4000];
    uint64_t sampleIndices[4000];
    unsigned count = 0;
    static const char csvHeader[] = "first_sample,pilot_i,pilot_q,data_i,data_q,doppler_hz";
    int valid =
        fgets(line, sizeof(line), input) && strncmp(line, csvHeader, sizeof(csvHeader) - 1) == 0;
    while (valid && fgets(line, sizeof(line), input)) {
        uint64_t sample;
        float pilotI, pilotQ, dataI, dataQ, doppler;
        if (count == sizeof(symbols) / sizeof(symbols[0]) ||
            sscanf(line, "%" SCNu64 ",%f,%f,%f,%f,%f", &sample, &pilotI, &pilotQ, &dataI, &dataQ,
                   &doppler) != 6 ||
            !isfinite(dataI) || (count && sample <= sampleIndices[count - 1])) {
            valid = 0;
            break;
        }
        symbols[count] = dataI;
        sampleIndices[count++] = sample;
    }
    valid = valid && !ferror(input);
    fclose(input);
    if (!valid || count < NG_GPS_CNAV2_SYMBOLS) {
        fprintf(stderr, "Expected the L1C replay prompt CSV with at least one frame\n");
        return 2;
    }

    unsigned attempts = 0, sf2 = 0, sf3 = 0, eligible = 0;
    TNgNavigationSnapshot navigation = {0};
    for (unsigned index = 0; index + NG_GPS_CNAV2_SYMBOLS < count; ++index) {
        unsigned toi;
        if (NgGpsCnav2Toi(symbols + index, 0, &toi) != NG_OK &&
            NgGpsCnav2Toi(symbols + index, 1, &toi) != NG_OK) {
            continue;
        }
        ++attempts;
        TNgGpsCnav2Frame frame;
        if (NgGpsCnav2Decode(symbols + index, &frame) == NG_OK) {
            sf2 += frame.sf2Valid != 0;
            sf3 += frame.sf3Valid != 0;
            printf("frame_offset=%u toi=%u sf2_valid=%d sf3_valid=%d\n", index, frame.toi,
                   frame.sf2Valid, frame.sf3Valid);
            const uint64_t boundary = sampleIndices[index + NG_GPS_CNAV2_SYMBOLS];
            if (NgGpsCnav2Navigation(&frame, (unsigned)prn, NG_GPS_L1C_PILOT, boundary,
                                     &navigation) == NG_OK &&
                frame.sf2Valid && navigation.towValid && navigation.broadcast.ephemeridesReceived &&
                !navigation.broadcast.eph.health && navigation.broadcast.clk.gpsL1cIscValid) {
                ++eligible;
                printf("end_sample=%" PRIu64 " gps_tow=%u ionosphere=%d\n", boundary,
                       navigation.towSeconds, navigation.broadcast.ionoReceived);
            }
        }
    }
    printf("symbols=%u bch_candidates=%u sf2_valid=%u sf3_valid=%u eligible_navigation=%u\n", count,
           attempts, sf2, sf3, eligible);
    TNgGpsCnav2Stream stream = {0};
    TNgNavigationSnapshot trackedNavigation = {0};
    unsigned synchronized = 0, trackedEligible = 0;
    for (unsigned index = 0; index < count; ++index) {
        TNgGpsCnav2Frame frame;
        uint64_t boundarySample;
        if (NgGpsCnav2Push(&stream, symbols[index], sampleIndices[index], &frame,
                           &boundarySample) != NG_OK) {
            continue;
        }
        ++synchronized;
        if (NgGpsCnav2Navigation(&frame, (unsigned)prn, NG_GPS_L1C_PILOT, boundarySample,
                                 &trackedNavigation) == NG_OK &&
            frame.sf2Valid && trackedNavigation.towValid &&
            trackedNavigation.broadcast.ephemeridesReceived &&
            !trackedNavigation.broadcast.eph.health &&
            trackedNavigation.broadcast.clk.gpsL1cIscValid) {
            ++trackedEligible;
        }
    }
    printf("stream_frames=%u stream_eligible=%u\n", synchronized, trackedEligible);
    return trackedEligible ? 0 : 1;
}
