/** @file atmosphere.c @brief Re-solve identical local RF epochs outside the receiver. */
#include "ngene/pvt.h"
#include "src/common/platform/platform.h"
#include <stdio.h>
#include <string.h>

/** Match the development-only hooks inserted by replay-lab.cjs. */
extern int ngLabTropo;

/** @brief Read native snapshots from the same compiler and receiver revision.
 * @details These captures contain no SBAS input. Retain the same measured
 * signals for each solution, including any rejection by the production solver.
 * Emit the applied per-line delays and the unfiltered code residuals in metres.
 */
int main(int argc, char **argv)
{
    static const char *names[] = {"both",     "tropo",  "iono",    "neither", "noBds",
                                  "weighted", "static", "dynamic", "graph"};
    static TNgTrackingSnapshot channels[64], subset[64];
    static TNgPvtEstimator estimators[10];
    uint64_t epoch, sample;
    double rate;
    FILE *stream = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!stream) {
        return 1;
    }
    while (fread(&epoch, sizeof(epoch), 1, stream) == 1) {
        if (fread(&sample, sizeof(sample), 1, stream) != 1 ||
            fread(&rate, sizeof(rate), 1, stream) != 1 ||
            fread(channels, sizeof(*channels), 64, stream) != 64) {
            return 2;
        }
        memcpy(subset, channels, sizeof(subset));
        for (unsigned slot = 0; slot < 64; ++slot) {
            if (subset[slot].constellation == NG_CONSTELLATION_BEIDOU) {
                subset[slot].active = 0;
            }
        }
        for (unsigned trial = 0; trial < sizeof(names) / sizeof(*names); ++trial) {
            TNgPvtSnapshot fix;
            ngLabTropo = trial != 2 && trial != 3;
            const int ionosphere = trial != 1 && trial != 3;
            const TNgPvtMethod method = trial == 5   ? NG_PVT_WEIGHTED_LMS
                                        : trial >= 6 ? (TNgPvtMethod)(trial - 4)
                                                     : NG_PVT_LMS;
            const double start = NgMonotonicSeconds();
            NgPvtComputeEstimated(&estimators[trial], method, trial == 4 ? subset : channels, epoch,
                                  sample, rate, ionosphere, 0, NULL, &fix);
            const double seconds = NgMonotonicSeconds() - start;
            if (!fix.available) {
                continue;
            }
            fprintf(stderr, "%s,%llu,%.3f\n", names[trial], (unsigned long long)sample,
                    1e6 * seconds);
            printf("%s,%llu,%.17g,%.17g,%.17g,%.9g,%u,%.9g,%d", names[trial],
                   (unsigned long long)sample, fix.latitude, fix.longitude, fix.height, fix.gdop,
                   fix.codeDegreesOfFreedom, fix.residualRms, NgPvtCodeQualified(&fix));
            for (unsigned row = 0; row < fix.skyCount; ++row) {
                const TNgPvtSatelliteView *view = &fix.sky[row];
                printf(",%c%02u:%.9g:%.9g:%.9g:%.9g", " GEC"[view->constellation], view->prn,
                       view->ionosphere, view->troposphere, view->codeResidual, view->elevation);
            }
            putchar('\n');
        }
    }
    return ferror(stream) || fclose(stream) || fflush(stdout);
}
