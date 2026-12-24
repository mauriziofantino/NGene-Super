/** @file test_pvt.c @brief Broadcast analytic derivatives and common-epoch LS regression. */
#include "ngene/pvt.h"
#include "receiver/navigation/ionosphere.h"
#include "receiver/tracking/assistance.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#define C 299792458.0
#define W 7.2921151467e-5

/** Independent default-atmosphere path generator in dry/wet zenith terms. */
static double Delay(double sineElevation)
{
    double factor = 1 - 0.00558 * 100.0 / 283.15;
    double dry =
        1e-6 * 77.604 * 287.054 * 1015.75 / 9.784 * pow(factor, 9.80665 / (287.054 * 0.00558));
    double wet = 1e-6 * 382000 * 287.054 / (9.784 * 3.57 - 0.00558 * 287.054) * 11.66 / 283.15 *
                 pow(factor, 3.57 * 9.80665 / (287.054 * 0.00558) - 1);
    return sineElevation > 0 ? (dry + wet) * 1.001 / sqrt(0.002001 + sineElevation * sineElevation)
                             : 0;
}

/** Compute DOP independently by inverting the fixture's ENU geometry Gram matrix. */
static void CheckDop(const TNgPvtSnapshot *s)
{
    double augmented[6][12] = {{0}};
    unsigned columns = 3, clock[3] = {0};
    const unsigned present[] = {s->gps, s->galileo, s->beidou};
    for (unsigned c = 0; c < 3; ++c) {
        if (present[c]) {
            clock[c] = columns++;
        }
    }
    for (unsigned k = 0; k < s->skyCount; ++k) {
        const TNgPvtSatelliteView *sky = &s->sky[k];
        double row[6] = {cos(sky->elevation) * sin(sky->azimuth),
                         cos(sky->elevation) * cos(sky->azimuth), sin(sky->elevation)};
        row[clock[sky->constellation - 1]] = -1;
        for (unsigned i = 0; i < columns; ++i) {
            for (unsigned j = 0; j < columns; ++j) {
                augmented[i][j] += row[i] * row[j];
            }
        }
    }
    for (unsigned i = 0; i < columns; ++i) {
        augmented[i][i + columns] = 1;
    }
    for (unsigned i = 0; i < columns; ++i) {
        const double scale = augmented[i][i];
        CHECK(scale > 1e-10);
        for (unsigned j = 0; j < 2 * columns; ++j) {
            augmented[i][j] /= scale;
        }
        for (unsigned k = 0; k < columns; ++k) {
            if (k == i) {
                continue;
            }
            const double factor = augmented[k][i];
            for (unsigned j = 0; j < 2 * columns; ++j) {
                augmented[k][j] -= factor * augmented[i][j];
            }
        }
    }
    double trace = 0;
    for (unsigned i = 0; i < columns; ++i) {
        trace += augmented[i][i + columns];
    }
    CHECK(fabs(s->gdop - sqrt(trace)) < 1e-8);
    CHECK(fabs(s->hdop - sqrt(augmented[0][columns] + augmented[1][columns + 1])) < 1e-8);
    CHECK(fabs(s->vdop - sqrt(augmented[2][columns + 2])) < 1e-8);
}

/** Compare a moving Doppler-driven estimate to the static model on the same epochs. */
static void Estimators(TNgTrackingSnapshot channels[64], const double receiver[3])
{
    TNgPvtEstimator staticFilter = {0}, dynamicFilter = {0}, graph = {0};
    TNgPvtSnapshot weighted, stationary, moving, smoothed;
    double initial[10], firstPosition = 0;
    for (unsigned index = 0; index < 10; ++index) {
        initial[index] = channels[index].navigation.transmitTimeSeconds;
    }
    for (unsigned methodIndex = 0; methodIndex < NG_PVT_METHOD_COUNT; ++methodIndex) {
        const TNgPvtMethod method = (TNgPvtMethod)methodIndex;
        TNgPvtMethod parsed = NG_PVT_METHOD_COUNT;
        CHECK(NgPvtParseMethod(NgPvtMethodName(method), &parsed) == NG_OK && method == parsed);
    }
    TNgPvtMethod parsed = NG_PVT_LMS;
    CHECK(NgPvtParseMethod("unknown", &parsed) == NG_ERROR && parsed == NG_PVT_LMS);
    TNgPvtSnapshot unweighted;
    channels[2].navigation.transmitTimeSeconds -= 12.0 / C;
    channels[2].cn0Valid = 1;
    channels[2].cn0DbHz = 30;
    NgPvtComputeWithIonosphere(channels, 7, 2400000, 2400000, 0, &unweighted);
    NgPvtComputeEstimated(NULL, NG_PVT_WEIGHTED_LMS, channels, 7, 2400000, 2400000, 0, 0, NULL,
                          &weighted);
    CHECK(unweighted.available);
    CHECK(weighted.available);
    double weightedError = 0, unweightedError = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        weightedError = hypot(weightedError, weighted.ecef[axis] - receiver[axis]);
        unweightedError = hypot(unweightedError, unweighted.ecef[axis] - receiver[axis]);
    }
    CHECK(weightedError < unweightedError);
    channels[2].cn0Valid = 0;
    for (unsigned step = 0; step < 9; ++step) {
        const uint64_t sample = 2400000u + 1200000u * step;
        const double nominalX = 6.0 * step;
        double dopplerOffset[10];
        const double codeBiasX = step == 8 ? 250.0 : step == 1 ? 3.0 : 0;
        for (unsigned index = 0; index < 10; ++index) {
            TNgTrackingSnapshot *channel = &channels[index];
            double satellite[3], velocity[3], clock, drift;
            CHECK(NgPvtSatellite(&channel->navigation.broadcast, channel->constellation,
                                 initial[index], satellite, velocity, &clock, &drift));
            double distance = 0;
            const double shift[3] = {nominalX + codeBiasX, -1.5 * step, 0.5 * step};
            double difference[3];
            for (unsigned axis = 0; axis < 3; ++axis) {
                difference[axis] = receiver[axis] - satellite[axis];
                distance += difference[axis] * difference[axis];
            }
            dopplerOffset[index] = -difference[0] / sqrt(distance) * 70.0 * 1575420000.0 / C;
            double projected = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                projected += difference[axis] * shift[axis] / sqrt(distance);
            }
            channel->navigation.transmitTimeSeconds = initial[index] - projected / C;
            channel->endSample = sample;
        }
        NgPvtComputeEstimated(NULL, NG_PVT_WEIGHTED_LMS, channels, 7, sample, 2400000, 0, 0, NULL,
                              &weighted);
        NgPvtComputeEstimated(&staticFilter, NG_PVT_KALMAN_STATIC, channels, 7, sample, 2400000, 0,
                              0, NULL, &stationary);
        if (step == 7) {
            TNgPvtEstimator responsiveFilter = staticFilter;
            const TNgPvtProcessNoise noise = {.staticPositionDensity = 10.0};
            TNgPvtSnapshot responsiveFix;
            NgPvtComputeConfigured(&responsiveFilter, NG_PVT_KALMAN_STATIC, &noise, channels, 7,
                                   sample, 2400000, 0, 0, NULL, &responsiveFix);
            CHECK(responsiveFix.available && responsiveFilter.processDensity == 10.0);
            CHECK(fabs(responsiveFix.ecef[0] - weighted.ecef[0]) < 1e-8);
        }
        TNgPvtEstimator dopplerFilter = dynamicFilter;
        TNgPvtEstimator dopplerGraph = graph;
        NgPvtComputeEstimated(&dynamicFilter, NG_PVT_KALMAN_DYNAMIC, channels, 7, sample, 2400000,
                              0, 0, NULL, &moving);
        NgPvtComputeEstimated(&graph, NG_PVT_FACTOR_GRAPH, channels, 7, sample, 2400000, 0, 0, NULL,
                              &smoothed);
        CHECK(smoothed.graphEpochs ==
              (step + 1 < NG_PVT_GRAPH_EPOCHS ? step + 1 : NG_PVT_GRAPH_EPOCHS));
        CHECK(weighted.available && stationary.available && moving.available && smoothed.available);
        CHECK(fabs(weighted.ecef[0] - (receiver[0] + nominalX + codeBiasX)) < 0.25);
        if (!step) {
            firstPosition = stationary.ecef[0];
        }
        if (step < 8) {
            CHECK(stationary.velocity[0] == 0 && fabs(moving.velocity[0] - 12) < 0.1);
            CHECK(fabs(moving.ecef[0] - (receiver[0] + nominalX)) < 2.5);
            CHECK(fabs(smoothed.ecef[0] - moving.ecef[0]) < 1e-6);
        } else {
            const double trueX = receiver[0] + nominalX;
            CHECK(fabs(moving.ecef[0] - trueX) < 0.1 * codeBiasX);
            CHECK(fabs(smoothed.ecef[0] - trueX) < 0.1 * codeBiasX);
        }
        if (step == 7) {
            TNgPvtSnapshot corrupted, protectedFix, graphFix;
            for (unsigned index = 0; index < 10; ++index) {
                channels[index].dopplerHz += dopplerOffset[index];
            }
            NgPvtComputeEstimated(NULL, NG_PVT_WEIGHTED_LMS, channels, 7, sample, 2400000, 0, 0,
                                  NULL, &corrupted);
            NgPvtComputeEstimated(&dopplerFilter, NG_PVT_KALMAN_DYNAMIC, channels, 7, sample,
                                  2400000, 0, 0, NULL, &protectedFix);
            NgPvtComputeEstimated(&dopplerGraph, NG_PVT_FACTOR_GRAPH, channels, 7, sample, 2400000,
                                  0, 0, NULL, &graphFix);
            CHECK(corrupted.velocityAvailable && protectedFix.velocityAvailable &&
                  graphFix.velocityAvailable);
            CHECK(fabs(graphFix.velocity[0] - 12.0) < 0.9 * 70.0);
            CHECK(fabs(corrupted.velocity[0] - 82.0) < 0.1);
            CHECK(fabs(protectedFix.velocity[0] - 12.0) < 0.6 * 70.0);
            for (unsigned index = 0; index < 10; ++index) {
                channels[index].dopplerHz -= dopplerOffset[index];
            }
            CHECK(stationary.ecef[0] - firstPosition > 12 &&
                  stationary.ecef[0] - firstPosition < 30);
        }
    }
    CHECK(graph.count == NG_PVT_GRAPH_EPOCHS && graph.graphPriorAvailable);
    for (unsigned index = 0; index < 10; ++index) {
        channels[index].epoch = 8;
    }
    NgPvtComputeEstimated(&graph, NG_PVT_FACTOR_GRAPH, channels, 8, graph.sample, 2400000, 0, 0,
                          NULL, &smoothed);
    CHECK(smoothed.available && graph.count == 1 && graph.epoch == 8 && !graph.graphPriorAvailable);
    CHECK(fabs(smoothed.ecef[0] - weighted.ecef[0]) < 1e-8);
    for (unsigned index = 0; index < 10; ++index) {
        channels[index].epoch = 7;
        channels[index].endSample = 2400000;
        channels[index].navigation.transmitTimeSeconds = initial[index];
    }
}

/** A single BeiDou row adds a free clock but no position information. */
static void CheckSingletonBeiDou(TNgTrackingSnapshot channels[64])
{
    TNgPvtSnapshot conventional, mixed;
    const unsigned disabled[] = {5, 6, 8, 9};
    for (unsigned index = 0; index < sizeof(disabled) / sizeof(disabled[0]); ++index) {
        channels[disabled[index]].active = 0;
    }
    channels[7].active = 0;
    NgPvtCompute(channels, 7, 2400000, 2400000, &conventional);
    channels[7].active = 1;
    const double transmitTime = channels[7].navigation.transmitTimeSeconds;
    channels[7].navigation.transmitTimeSeconds -= 500.0 / C;
    NgPvtCompute(channels, 7, 2400000, 2400000, &mixed);
    channels[7].navigation.transmitTimeSeconds = transmitTime;
    for (unsigned index = 0; index < sizeof(disabled) / sizeof(disabled[0]); ++index) {
        channels[disabled[index]].active = 1;
    }
    CHECK(conventional.available && mixed.available && mixed.beidou == 1);
    CHECK(conventional.codeDegreesOfFreedom == 0 && mixed.codeDegreesOfFreedom == 0);
    CHECK(hypot(hypot(mixed.ecef[0] - conventional.ecef[0], mixed.ecef[1] - conventional.ecef[1]),
                mixed.ecef[2] - conventional.ecef[2]) < 0.001);
}

/** Exercise true modulo-code phases before bit sync, with a 2 km position error,
 * a fractional-second epoch error and no RF time labels or broadcast records. */
static void CheckCoarseTime(const TNgTrackingSnapshot measured[64], const double receiver[3])
{
    static TNgTrackingSnapshot phases[64], attempt[64];
    static TNgAssistance assistance;
    memset(&assistance, 0, sizeof(assistance));
    strcpy(assistance.path, "in-memory-test");
    const double now = 1760000000;
    NgAssistanceUpdate(&assistance, measured, NULL, now);
    memcpy(assistance.manualPosition, receiver, sizeof(assistance.manualPosition));
    assistance.manualPosition[0] += 2000;
    assistance.manualRadiusMetres = 10000;
    memcpy(phases, measured, sizeof(phases));
    for (unsigned slot = 0; slot < 10; ++slot) {
        TNgTrackingSnapshot *channel = &phases[slot];
        const double period = channel->constellation == NG_CONSTELLATION_GPS ? 0.001 : 0.004;
        const double time = channel->navigation.transmitTimeSeconds;
        channel->codePhaseChips = (time - period * floor(time / period)) * 1023000;
        channel->mainPeakVerified = 1;
        memset(&channel->navigation, 0, sizeof(channel->navigation));
    }
    TNgTrackingConfig profile = {0};
    profile.startMode = NG_START_ASSISTED;
    const TNgPvtSnapshot empty = {.epoch = 7, .sample = 2400000};
    for (TNgPvtMethod method = NG_PVT_LMS; method < NG_PVT_METHOD_COUNT; ++method) {
        TNgPvtSnapshot fix = empty;
        TNgCodeHistory history = {0};
        profile.pvtMethod = method;
        /* Back-propagate measured code with independent carrier Doppler. */
        memcpy(attempt, phases, sizeof(attempt));
        fix.sample -= 480000;
        for (unsigned slot = 0; slot < 10; ++slot) {
            TNgTrackingSnapshot *channel = &attempt[slot];
            const double length = channel->constellation == NG_CONSTELLATION_GPS ? 1023 : 4092;
            channel->endSample = fix.sample;
            const double phase = channel->codePhaseChips - 0.2 * channel->dopplerHz / 1540;
            channel->codePhaseChips = phase - length * floor(phase / length);
        }
        NgAssistanceResolveCodes(&assistance, &history, attempt, &profile, 2400000, now + 0.19,
                                 NULL, &fix);
        CHECK(!fix.available && history.trialSample == fix.sample);
        TNgCodeHistory displaced = history;
        displaced.trialPosition[0] += 110;
        fix = empty;
        memcpy(attempt, phases, sizeof(attempt));
        NgAssistanceResolveCodes(&assistance, &displaced, attempt, &profile, 2400000, now + 0.39,
                                 NULL, &fix);
        CHECK(!fix.available && !displaced.pending[0].prn);
        memcpy(attempt, phases, sizeof(attempt));
        NgAssistanceResolveCodes(&assistance, &history, attempt, &profile, 2400000, now + 0.39,
                                 NULL, &fix);
        CHECK(fix.available && fix.coarseTime && fix.provisionalCodes == 10);
        CHECK(fix.method == method && !NgPvtCodeQualified(&fix) && !history.trusted.available);
        CHECK(fix.codeDegreesOfFreedom == (fix.gps && fix.galileo ? 4u : 5u));
        for (unsigned axis = 0; axis < 3; ++axis) {
            CHECK(fabs(fix.ecef[axis] - receiver[axis]) < 2);
        }
        /* The first label resolves the common ambiguity. A disagreement of
         * one primary on a different channel must still block reuse. */
        TNgCodeHistory conflict = history;
        TNgPvtSnapshot audit = empty;
        memcpy(attempt, measured, sizeof(attempt));
        for (unsigned slot = 0; slot < 10; ++slot) {
            attempt[slot].codePhaseChips = phases[slot].codePhaseChips;
            attempt[slot].navigation.transmitTimeSeconds += 0.012;
        }
        NgAssistanceValidateCodes(&history, attempt, 2400000, &audit);
        CHECK(audit.confirmedCodes == 9 && !audit.rejectedCodes && !history.blocked);
        audit = empty;
        attempt[1].navigation.transmitTimeSeconds += 0.004;
        NgAssistanceValidateCodes(&conflict, attempt, 2400000, &audit);
        CHECK(audit.rejectedCodes == 1 && conflict.blocked);
    }
    TNgCodeHistory history = {0};
    TNgPvtSnapshot fix = empty;
    memcpy(attempt, phases, sizeof(attempt));
    NgAssistanceResolveCodes(&assistance, &history, attempt, &profile, 2400000, now + 7201, NULL,
                             &fix);
    CHECK(!fix.available);
    for (unsigned slot = 5; slot < 10; ++slot) {
        attempt[slot].holdover = 1;
    }
    NgAssistanceResolveCodes(&assistance, &history, attempt, &profile, 2400000, now, NULL, &fix);
    CHECK(!fix.available);
}

/** Create a diverse healthy circular-orbit constellation and exact synthetic transmit times. */
static void Fixture(unsigned mask, int rollover)
{
    TNgTrackingSnapshot channels[64] = {0};
    TNgPvtSnapshot solution;
    double reference = rollover ? 0.025 : 345600.025;
    double lat = 0.7853981633974483, lon = 0.13962634015954636;
    double radius = 6378137.0 / sqrt(1 - 6.6943799901413165e-3 * sin(lat) * sin(lat));
    double receiver[3] = {(radius + 100) * cos(lat) * cos(lon),
                          (radius + 100) * cos(lat) * sin(lon),
                          (radius * (1 - 6.6943799901413165e-3) + 100) * sin(lat)};
    unsigned k, j, active[3], count = 0;
    const double biases[3] = {0, 35, -47};
    unsigned nextPrn[3] = {1, 1, 1};
    for (unsigned system = 0; system < 3; ++system) {
        if (mask & (1u << system)) {
            active[count++] = system;
        }
    }
    for (k = 0; k < 10; k++) {
        TNgTrackingSnapshot *t = &channels[k];
        TNgBroadcast *b = &t->navigation.broadcast;
        double tx = reference - 0.08, position[3], velocity[3], clock, drift, rotated[3],
               range = 24000000;
        t->active = t->pll = t->navigation.towValid = b->ephemeridesReceived = 1;
        const unsigned system = active[k * count / 10];
        const double timeOffset = system == 2 ? 14 : 0;
        const double earth = system == 2 ? 7.2921150e-5 : W;
        const double codeBias = biases[system];
        tx -= timeOffset;
        t->constellation = system + 1;
        t->prn = nextPrn[system]++;
        t->epoch = 7;
        t->endSample = 2400000;
        t->codeRateHz = 1023000;
        b->eph.sqrtA = sqrt(system == 2 ? 27906100.0 : 26560000.0);
        b->eph.axisRate = system == 2 ? -0.3 : 0;
        b->eph.meanMotionRate = system == 2 ? 3e-12 : 0;
        b->eph.i0 = 0.95;
        b->eph.eccentricity = 0.01;
        b->eph.toe = rollover ? 604000 : 345000;
        b->clk.toc = b->eph.toe;
        b->eph.meanAnomaly0 = (double)k * 2.1;
        b->eph.capitalOmega0 = (double)k * 1.7;
        b->clk.af[0] = 1e-5 * (k + 1);
        b->clk.af[1] = 1e-11 * (k + 1);
        for (j = 0; j < 20; j++) {
            double angle, sine;
            CHECK(NgPvtSatellite(b, t->constellation, tx, position, velocity, &clock, &drift));
            angle = earth * range / C;
            rotated[0] = cos(angle) * position[0] + sin(angle) * position[1];
            rotated[1] = -sin(angle) * position[0] + cos(angle) * position[1];
            rotated[2] = position[2];
            range = hypot(hypot(rotated[0] - receiver[0], rotated[1] - receiver[1]),
                          rotated[2] - receiver[2]);
            sine = ((rotated[0] - receiver[0]) * cos(lat) * cos(lon) +
                    (rotated[1] - receiver[1]) * cos(lat) * sin(lon) +
                    (rotated[2] - receiver[2]) * sin(lat)) /
                   range;
            tx = reference - timeOffset + clock - (range + Delay(sine) + codeBias) / C;
        }
        t->navigation.transmitTimeSeconds = fmod(tx + 604800, 604800);
        /* Independently check analytic orbital derivatives against central differences. */
        {
            double xp[3], xm[3], scratch[3], cp, cm, d;
            unsigned axis;
            CHECK(NgPvtSatellite(b, t->constellation, tx + 0.05, xp, scratch, &cp, &d));
            CHECK(NgPvtSatellite(b, t->constellation, tx - 0.05, xm, scratch, &cm, &d));
            for (axis = 0; axis < 3; axis++) {
                CHECK(fabs((xp[axis] - xm[axis]) / 0.1 - velocity[axis]) < 0.01);
            }
            CHECK(fabs((cp - cm) / 0.1 - drift) < 1e-12);
        }
        {
            double rate = 0, angle = earth * range / C, vs[3];
            vs[0] = cos(angle) * velocity[0] + sin(angle) * velocity[1];
            vs[1] = -sin(angle) * velocity[0] + cos(angle) * velocity[1];
            vs[2] = velocity[2];
            for (j = 0; j < 3; j++) {
                rate += (rotated[j] - receiver[j]) / range *
                        (vs[j] - (j == 0   ? 12
                                  : j == 1 ? -3
                                           : 1));
            }
            t->dopplerHz = -(rate + 0.7 - C * drift) * 1575420000.0 / C;
        }
    }
    NgPvtCompute(channels, 7, 2400000, 2400000, &solution);
    CHECK(solution.available && solution.velocityAvailable && solution.satellites == 10);
    CHECK(solution.dopAvailable && solution.skyCount == 10);
    CHECK(solution.residualRms < 0.02);
    CHECK(solution.codeDegreesOfFreedom == 10 - 3 - count);
    double squaredResidual = 0;
    for (unsigned row = 0; row < solution.skyCount; ++row) {
        CHECK(solution.sky[row].ionosphere == 0);
        CHECK(fabs(solution.sky[row].troposphere - Delay(sin(solution.sky[row].elevation))) <
              0.001);
        squaredResidual += solution.sky[row].codeResidual * solution.sky[row].codeResidual;
    }
    CHECK(fabs(solution.residualRms - sqrt(squaredResidual / solution.skyCount)) < 1e-10);
    CheckDop(&solution);
    if (mask <= 3) {
        CheckCoarseTime(channels, receiver);
    }
    if (mask == 7 && !rollover) {
        CheckSingletonBeiDou(channels);
        Estimators(channels, receiver);
    }
    if (mask == 3 && !rollover) {
        /* Galileo model parameters can only correct Galileo lines of sight. */
        static TNgTrackingSnapshot mixed[64];
        memcpy(mixed, channels, sizeof(mixed));
        for (unsigned slot = 0; slot < 10; ++slot) {
            if (mixed[slot].constellation == NG_CONSTELLATION_GALILEO) {
                TNgBroadcast *model = &mixed[slot].navigation.broadcast;
                model->wn = 1422;
                model->wnValid = model->ionoReceived = 1;
                model->iono.alphaGal[0] = 100;
            }
        }
        TNgPvtSnapshot separate;
        NgPvtCompute(mixed, 7, 2400000, 2400000, &separate);
        CHECK(separate.available && separate.ionosphereCorrected[1] > 0);
        CHECK(!separate.ionosphereCorrected[0] && !separate.ionosphereCorrected[2]);
        for (unsigned row = 0; row < separate.skyCount; ++row) {
            if (separate.sky[row].constellation != NG_CONSTELLATION_GALILEO) {
                CHECK(separate.sky[row].ionosphere == 0);
            }
        }
    }
    if (mask == 1 || mask == 3) {
        TNgPvtSnapshot refit;
        double transmitTime = channels[2].navigation.transmitTimeSeconds;
        channels[2].navigation.transmitTimeSeconds -= 500.0 / C;
        NgPvtCompute(channels, 7, 2400000, 2400000, &refit);
        CHECK(refit.available && refit.satellites == 9 && refit.skyCount == 9);
        CHECK(refit.residualRms < 0.02);
        CHECK(hypot(hypot(refit.ecef[0] - solution.ecef[0], refit.ecef[1] - solution.ecef[1]),
                    refit.ecef[2] - solution.ecef[2]) < 0.05);
        channels[2].navigation.transmitTimeSeconds = transmitTime;
    }
    CHECK(solution.hdop > 0 && solution.vdop > 0 && solution.gdop > 0);
    CHECK(solution.gdop * solution.gdop >=
          solution.hdop * solution.hdop + solution.vdop * solution.vdop);
    if (mask & 1u) {
        TNgPvtSnapshot corrected;
        for (k = 0; k < 10; ++k) {
            if (channels[k].constellation == 1) {
                channels[k].navigation.broadcast.ionoReceived = 1;
                channels[k].navigation.broadcast.iono.betaGps[0] = 72000;
            }
        }
        NgPvtCompute(channels, 7, 2400000, 2400000, &corrected);
        CHECK(corrected.available && fabs(corrected.clockGps - solution.clockGps) > 0.1);
        if (mask == 1) {
            static TNgTrackingSnapshot aided[64];
            TNgAssistance assistance = {0};
            strcpy(assistance.path, "in-memory-test");
            const double now = 1760000000;
            NgAssistanceUpdate(&assistance, channels, &corrected, now);
            memcpy(aided, channels, sizeof(aided));
            for (unsigned slotIndex = 0; slotIndex < 10; ++slotIndex) {
                memset(&aided[slotIndex].navigation.broadcast, 0,
                       sizeof(aided[slotIndex].navigation.broadcast));
            }
            TNgPvtSnapshot early;
            NgPvtCompute(aided, 7, 2400000, 2400000, &early);
            CHECK(!early.available);
            CHECK(NgAssistanceApplyBroadcast(&assistance, aided, 7, now));
            NgAssistanceApplyIono(&assistance, aided, now);
            NgPvtCompute(aided, 7, 2400000, 2400000, &early);
            CHECK(early.available && early.satellites == corrected.satellites);
            CHECK(early.startupAssistance && !corrected.startupAssistance);
            CHECK(early.ionosphereCorrected[0] == corrected.ionosphereCorrected[0]);
            CHECK(early.ionosphereCorrected[0] > 0);
            for (unsigned row = 0; row < early.skyCount; ++row) {
                const TNgPvtSatelliteView *view = &early.sky[row];
                CHECK(view->assistedOrbit);
                const double argument = 0.53 - view->elevation / 3.141592653589793;
                const double expected =
                    view->elevation > 0 ? C * 5e-9 * (1 + 16 * argument * argument * argument) : 0;
                CHECK(fabs(view->ionosphere - expected) < 0.001);
            }
            CHECK(memcmp(early.ecef, corrected.ecef, sizeof(early.ecef)) == 0);
            TNgCodeWindows windows[2];
            NgAssistanceCodeWindows(&assistance, &early, now, windows);
            CHECK(windows[0].valid && !windows[1].valid);
            for (unsigned slot = 0; slot < 10; ++slot) {
                unsigned prn = aided[slot].prn;
                if (windows[0].valid & (UINT64_C(1) << (prn - 1))) {
                    double time = aided[slot].navigation.transmitTimeSeconds;
                    double phase = remainder(time, 0.001) * 1023000;
                    CHECK(fabs(remainder(windows[0].phase[prn - 1] - phase, 1023)) <
                          windows[0].radius);
                }
                aided[slot].holdover = 1;
            }
            NgPvtCompute(aided, 7, 2400000, 2400000, &early);
            CHECK(!early.available && !early.startupAssistance);
            NgAssistanceCodeWindows(&assistance, &early, now, windows);
            CHECK(!windows[0].valid && !windows[1].valid);
            for (unsigned slot = 0; slot < 10; ++slot) {
                aided[slot].holdover = 0;
            }
            /* Cached orbits alone cannot supply conventional per-channel TOW. */
            for (unsigned slotIndex = 1; slotIndex < 10; ++slotIndex) {
                aided[slotIndex].navigation.towValid = 0;
            }
            NgAssistanceApplyBroadcast(&assistance, aided, 7, now);
            NgPvtCompute(aided, 7, 2400000, 2400000, &early);
            CHECK(!early.available);

            /* A single GPS HOW and the other nine real modulo-code phases.
             * Start without a radius, then try a non-unique position bound. */
            TNgCodeHistory history = {0};
            TNgTrackingConfig profile = {0};
            profile.broadcastIonosphere = 1;
            profile.startMode = NG_START_ASSISTED;
            memcpy(assistance.manualPosition, receiver, sizeof(receiver));
            for (unsigned slot = 0; slot < 10; ++slot) {
                TNgTrackingSnapshot *channel = &aided[slot];
                channel->mainPeakVerified = channel->navigation.bitSynchronized = 1;
                channel->navigation.towValid = 0;
                channel->integrations = 2000;
                const double time = channel->navigation.transmitTimeSeconds;
                channel->codePhaseChips = (time * 1000 - floor(time * 1000)) * 1023;
                channel->navigation.transmitTimeSeconds = 0;
            }
            aided[0].navigation.howValid = 1;
            aided[0].navigation.howNextTow = rollover ? 0u : 345600u;
            aided[0].navigation.howElapsedMs =
                (unsigned)lround(4800 +
                                 1000 * remainder(channels[0].navigation.transmitTimeSeconds -
                                                      aided[0].navigation.howNextTow,
                                                  604800.0) -
                                 aided[0].codePhaseChips / 1023);
            assistance.manualRadiusMetres = 100000;
            NgAssistanceResolveCodes(&assistance, &history, aided, &profile, 2400000, now, NULL,
                                     &early);
            CHECK(!early.available);
            assistance.manualRadiusMetres = 1000;
            static TNgTrackingSnapshot phases[64];
            memcpy(phases, aided, sizeof(phases));
            const TNgStartMode modes[] = {NG_START_WARM, NG_START_ASSISTED};
            for (size_t modeIndex = 0; modeIndex < sizeof(modes) / sizeof(modes[0]); ++modeIndex) {
                for (TNgPvtMethod method = NG_PVT_LMS; method < NG_PVT_METHOD_COUNT; ++method) {
                    TNgTrackingConfig startupProfile = profile;
                    startupProfile.startMode = modes[modeIndex];
                    startupProfile.pvtMethod = method;
                    TNgCodeHistory startup = {0};
                    TNgPvtSnapshot provisional = early;
                    aided[0].navigation.howValid = 0;
                    NgAssistanceResolveCodes(&assistance, &startup, aided, &startupProfile, 2400000,
                                             now, NULL, &provisional);
                    CHECK(!provisional.available);
                    CHECK((startup.trialSample != 0) ==
                          (startupProfile.startMode == NG_START_ASSISTED));
                    memcpy(aided, phases, sizeof(phases));
                    provisional = early;
                    NgAssistanceResolveCodes(&assistance, &startup, aided, &startupProfile, 2400000,
                                             now, NULL, &provisional);
                    CHECK(provisional.available && provisional.startupAssistance &&
                          provisional.method == method && provisional.provisionalCodes == 10);
                    if (method == NG_PVT_FACTOR_GRAPH) {
                        CHECK(provisional.graphEpochs == 1);
                    }
                    memcpy(aided, phases, sizeof(phases));
                }
            }
            /* An RF fix with four GPS rows should not block an assisted fix
             * with redundant code. A qualified RF fix still takes precedence. */
            for (unsigned slot = 0; slot < 4; ++slot) {
                aided[slot].navigation = channels[slot].navigation;
            }
            TNgCodeHistory augmentedHistory = {0};
            TNgPvtSnapshot augmented;
            NgPvtCompute(aided, 7, 2400000, 2400000, &augmented);
            CHECK(augmented.available && augmented.satellites == 4 &&
                  augmented.codeDegreesOfFreedom == 0);
            NgAssistanceResolveCodes(&assistance, &augmentedHistory, aided, &profile, 2400000, now,
                                     NULL, &augmented);
            CHECK(augmented.available && augmented.startupAssistance &&
                  augmented.satellites == 10 && augmented.provisionalCodes == 6 &&
                  augmented.codeDegreesOfFreedom == 6);
            memcpy(aided, phases, sizeof(phases));
            TNgPvtSnapshot qualified = corrected;
            TNgCodeHistory unusedHistory = {0};
            NgAssistanceResolveCodes(&assistance, &unusedHistory, aided, &profile, 2400000, now,
                                     NULL, &qualified);
            CHECK(qualified.available && !qualified.provisionalCodes);
            /* A valid orbit cannot extend the lifetime of an expired ionosphere model. */
            for (unsigned slot = 0; slot < 10; ++slot) {
                aided[slot].navigation.broadcast.ionoReceived = 0;
                assistance.records[0][slot].ionoUnix = now - 7201;
            }
            TNgCodeHistory expired = {0};
            TNgPvtSnapshot withoutIono = early;
            NgAssistanceResolveCodes(&assistance, &expired, aided, &profile, 2400000, now, NULL,
                                     &withoutIono);
            CHECK(withoutIono.available && withoutIono.ionosphereCorrected[0] == 0);
            for (unsigned slot = 0; slot < 10; ++slot) {
                assistance.records[0][slot].ionoUnix = now;
            }
            memcpy(aided, phases, sizeof(phases));
            /* A second HOW one primary period off must veto this epoch. */
            aided[1].navigation.howValid = 1;
            aided[1].navigation.howNextTow = aided[0].navigation.howNextTow;
            aided[1].navigation.howElapsedMs =
                (unsigned)lround(4801 +
                                 1000 * remainder(channels[1].navigation.transmitTimeSeconds -
                                                      aided[1].navigation.howNextTow,
                                                  604800.0) -
                                 aided[1].codePhaseChips / 1023);
            TNgCodeHistory conflict = {0};
            TNgPvtSnapshot rejected = early;
            NgAssistanceResolveCodes(&assistance, &conflict, aided, &profile, 2400000, now, NULL,
                                     &rejected);
            CHECK(!rejected.available && rejected.rejectedCodes == 1 && conflict.blocked);
            memcpy(aided, phases, sizeof(phases));
            NgAssistanceResolveCodes(&assistance, &history, aided, &profile, 2400000, now, NULL,
                                     &early);
            CHECK(early.available && early.provisionalCodes == 10);
            CHECK(fabs(early.height - corrected.height) < 0.2);
            for (unsigned slot = 0; slot < 10; ++slot) {
                CHECK(fabs(remainder(aided[slot].navigation.transmitTimeSeconds -
                                         channels[slot].navigation.transmitTimeSeconds,
                                     604800.0)) < 3e-10);
            }
            TNgPvtSnapshot check = {0};
            check.epoch = 7;
            aided[1].navigation.transmitTimeSeconds += 0.001;
            NgAssistanceValidateCodes(&history, aided, 2400000, &check);
            CHECK(check.confirmedCodes == 9 && check.rejectedCodes == 1 && history.blocked);
            check.sample = 2400000;
            NgAssistanceResolveCodes(&assistance, &history, phases, &profile, 2400000, now, NULL,
                                     &check);
            CHECK(!check.available);
            NgAssistanceValidateCodes(&history, channels, 2400000, &corrected);
            CHECK(!history.blocked && history.trusted.available);
            TNgPvtSnapshot displaced = corrected;
            displaced.sample += 2400000;
            for (unsigned axis = 0; axis < 3; ++axis) {
                displaced.ecef[axis] += corrected.velocity[axis];
            }
            displaced.ecef[1] += 150;
            NgAssistanceValidateCodes(&history, channels, 2400000, &displaced);
            CHECK(displaced.motionInconsistent && !NgPvtCodeQualified(&displaced));
            CHECK(history.trusted.sample == corrected.sample);
            displaced.ecef[1] -= 150;
            displaced.gdop = 13;
            NgAssistanceValidateCodes(&history, channels, 2400000, &displaced);
            CHECK(!displaced.motionInconsistent && !NgPvtCodeQualified(&displaced));
            CHECK(history.trusted.sample == corrected.sample);
            /* Only a fresh independent clock can bridge loss of every HOW. */
            phases[0].navigation.howValid = 0;
            history.trusted.sample = 0;
            history.trusted.towSeconds -= 1 - history.trusted.clockDrift / C;
            check = (TNgPvtSnapshot){0};
            check.epoch = 7;
            check.sample = 2400000;
            NgAssistanceResolveCodes(&assistance, &history, phases, &profile, 2400000, now, NULL,
                                     &check);
            CHECK(check.available && check.provisionalCodes == 10);
            CHECK(fabs(check.height - corrected.height) < 0.2);
        }
        for (k = 0; k < 10; ++k) {
            channels[k].navigation.broadcast.ionoReceived = 0;
        }
    }
    if (mask & 1u) {
        TNgPvtSnapshot biased, augmented;
        TNgSbasCorrections sbas = {0};
        sbas.count = 1;
        sbas.prn[0] = channels[0].prn;
        sbas.fast[0].valid = sbas.orbit[0].valid = 1;
        sbas.fast[0].range = 30;
        sbas.orbit[0].iode = 73;
        channels[0].navigation.broadcast.eph.iode2 = 73;
        channels[0].navigation.transmitTimeSeconds += 30 / C;
        NgPvtCompute(channels, 7, 2400000, 2400000, &biased);
        NgPvtComputeAugmented(channels, 7, 2400000, 2400000, 1, &sbas, &augmented);
        CHECK(biased.available && biased.residualRms > 1);
        CHECK(augmented.available && augmented.egnosCorrected == 1);
        CHECK(augmented.residualRms < 0.02);
        channels[0].navigation.transmitTimeSeconds -= 30 / C;
        for (unsigned band = 0; band < 9; ++band) {
            TNgSbasIonoBand *grid = &sbas.ionosphere[band];
            grid->count = 201;
            for (unsigned point = 0; point < grid->count; ++point) {
                grid->mask[point] = (uint8_t)point;
                grid->delay[point] = 41;
            }
        }
        sbas.count = 0;
        NgPvtComputeAugmented(channels, 7, 2400000, 2400000, 0, &sbas, &augmented);
        CHECK(augmented.available && augmented.egnosIonosphereCorrected > 0);
        CHECK(augmented.egnosIonosphereCorrected == augmented.ionosphereCorrected[0]);
        CHECK(fabs(augmented.clockGps - solution.clockGps) > 0.1);
    }
    const unsigned admitted[] = {solution.gps, solution.galileo, solution.beidou};
    const double clocks[] = {solution.clockGps, solution.clockGalileo, solution.clockBeidou};
    for (unsigned system = 0; system < 3; ++system) {
        CHECK((admitted[system] > 0) == ((mask & (1u << system)) != 0));
        if (admitted[system]) {
            CHECK(fabs((clocks[system] - clocks[active[0]]) -
                       (biases[system] - biases[active[0]])) < 0.2);
        }
    }
    for (k = 0; k < solution.skyCount; k++) {
        const TNgPvtSatelliteView *sky = &solution.sky[k];
        const double earth = sky->constellation == 3 ? 7.2921150e-5 : W;
        double position[3], velocity[3], clock, drift, range = 24000000, rotated[3];
        CHECK(sky->prn == channels[k].prn && sky->constellation == channels[k].constellation);
        CHECK(NgPvtSatellite(&channels[k].navigation.broadcast, sky->constellation,
                             channels[k].navigation.transmitTimeSeconds, position, velocity, &clock,
                             &drift));
        for (j = 0; j < 3; j++) {
            double angle = earth * range / C;
            rotated[0] = cos(angle) * position[0] + sin(angle) * position[1];
            rotated[1] = -sin(angle) * position[0] + cos(angle) * position[1];
            rotated[2] = position[2];
            range = hypot(hypot(rotated[0] - receiver[0], rotated[1] - receiver[1]),
                          rotated[2] - receiver[2]);
        }
        double dx = rotated[0] - receiver[0], dy = rotated[1] - receiver[1],
               dz = rotated[2] - receiver[2];
        double east = -sin(lon) * dx + cos(lon) * dy;
        double north = -sin(lat) * cos(lon) * dx - sin(lat) * sin(lon) * dy + cos(lat) * dz;
        double az = atan2(east, north);
        if (az < 0) {
            az += 6.283185307179586;
        }
        double up = cos(lat) * cos(lon) * dx + cos(lat) * sin(lon) * dy + sin(lat) * dz;
        CHECK(fabs(sky->azimuth - az) < 1e-7 && fabs(sky->elevation - asin(up / range)) < 1e-7);
    }
    CHECK(hypot(hypot(solution.ecef[0] - receiver[0], solution.ecef[1] - receiver[1]),
                solution.ecef[2] - receiver[2]) < 0.2);
    CHECK(fabs(solution.velocity[0] - 12) < 1e-5 && fabs(solution.velocity[1] + 3) < 1e-5 &&
          fabs(solution.velocity[2] - 1) < 1e-5);
    CHECK(fabs(solution.clockDrift - 0.7) < 1e-5);
    if (mask == 1u) {
        TNgPvtSnapshot preferred;
        for (unsigned index = 0; index < 10; ++index) {
            TNgTrackingSnapshot *l1c = &channels[10 + index];
            *l1c = channels[index];
            l1c->gpsSignal = index % 2 ? NG_GPS_L1C_DATA : NG_GPS_L1C_PILOT;
            l1c->navigation.broadcast.clk.gpsL1cIscValid = index != 0;
            const double isc = ((double)index - 4) * 5e-9;
            l1c->navigation.broadcast.clk.gpsL1cIsc = isc;
            l1c->navigation.transmitTimeSeconds += isc;
        }
        NgPvtComputePreferredGps(channels, 7, 2400000, 2400000, 1, 0, NULL, &preferred);
        CHECK(preferred.available && preferred.gps == 10);
        for (unsigned index = 0; index < 10; ++index) {
            CHECK(preferred.sky[index].gpsSignal == NG_GPS_L1_CA);
        }
        NgPvtComputePreferredGps(channels, 7, 2400000, 2400000, 1, 1, NULL, &preferred);
        CHECK(preferred.available && preferred.gps == 10 && preferred.skyCount == 10);
        CHECK(preferred.residualRms < 0.02);
        CHECK(preferred.sky[9].prn == 1 && preferred.sky[9].gpsSignal == NG_GPS_L1_CA);
        for (unsigned index = 0; index < 9; ++index) {
            CHECK(preferred.sky[index].gpsSignal == channels[11 + index].gpsSignal);
        }
        for (unsigned index = 11; index < 20; ++index) {
            channels[index].navigation.broadcast.ionoReceived = 1;
        }
        NgPvtComputePreferredGps(channels, 7, 2400000, 2400000, 1, 1, NULL, &preferred);
        CHECK(preferred.available && preferred.ionosphereCorrected[0] > 0);
        NgPvtComputePreferredGps(channels, 7, 2400000, 2400000, 0, 1, NULL, &preferred);
        CHECK(preferred.available && preferred.ionosphereCorrected[0] == 0);
        memset(&channels[10], 0, 10 * sizeof(channels[0]));
    }
    if (count == 3) {
        TNgTrackingSnapshot same = channels[0];
        for (k = 0; k < 10; ++k) {
            const unsigned system = channels[k].constellation;
            channels[k] = same;
            channels[k].constellation = system;
            channels[k].prn = k + 1;
        }
        NgPvtCompute(channels, 7, 2400000, 2400000, &solution);
        CHECK(!solution.available && solution.satellites == 10);
    }
    for (k = 0; k < 10; k++) {
        channels[k].epoch = 8;
    }
    NgPvtCompute(channels, 7, 2400000, 2400000, &solution);
    CHECK(!solution.available);
    channels[0].epoch = 7;
    NgPvtCompute(channels, 7, 2400000, 2400000, &solution);
    CHECK(!solution.available);
}

/** Check the Galileo Annex E vectors and the constant BDGIM harmonic. */
static void CheckIonosphere(void)
{
    const double radians = 3.14159265358979323846 / 180.0;
    const double e1 = 1575420000.0;
    const double gal[] = {2.580271, 0.127628236, 0.0252748384};
    const double rx[] = {39.14 * radians, 141.13 * radians, 117.0};
    const double sv1[] = {-13.93 * radians, 165.14 * radians, 20181976.50};
    const double sv2[] = {36.64 * radians, 85.59 * radians, 20015444.79};
    const double stec1 = NgNeQuickE1(gal, 4, 0, rx, sv1) * e1 * e1 / 40.3e16;
    const double stec2 = NgNeQuickE1(gal, 4, 0, rx, sv2) * e1 * e1 / 40.3e16;
    CHECK(fabs(stec1 - 36.44) < 0.2);
    CHECK(fabs(stec2 - 14.24) < 0.2);
    const double bds1[9] = {40.0}, bds2[9] = {48.0};
    const double a = NgBdgimDelay(bds1, 60000.5, 0.7, 0.2, 0.4, 1.2);
    const double b = NgBdgimDelay(bds2, 60000.5, 0.7, 0.2, 0.4, 1.2);
    const double sine = 6378.0 / 6778.0 * cos(1.2);
    CHECK(fabs(b - a - 8.0 * 40.28e16 / (e1 * e1 * sqrt(1 - sine * sine))) < 1e-10);
}

/** Check GPS-only, mixed biases, rollover and invalid-generation rejection. */
int main(void)
{
    CheckIonosphere();
    for (unsigned mask = 1; mask < 8; ++mask) {
        Fixture(mask, 0);
        Fixture(mask, 1);
    }
    puts("broadcast derivatives, all seven constellation sets and week rollover passed");
    return 0;
}
