/** @file pvt.c @brief Classic broadcast orbit, Earth rotation and iterative code/Doppler LS.
 * Adapted from pvt/pvt.c, leastSquares.c and pvtUtility.c, Mario Nicola, 2014.
 * Small C Householder QR replaces the Eigen boundary, retaining double arithmetic.
 *
 *
 * @details At one receiver sample, align validated transmit timestamps to a
 * common week-based scale and propagate each satellite in its native time
 * scale. Rotate satellite coordinates for the signal flight time. For
 * pseudorange \f$\rho_k\f$, satellite clock correction \f$\delta t_k\f$,
 * receiver code bias \f$b_{g(k)}\f$, troposphere \f$T_k\f$, ionosphere
 * \f$I_k\f$ and optional additive SBAS code correction \f$S_k\f$, the
 * linearized code residual is formed from
 * \f[
 * r_k=\rho_k+S_k+c\,\delta t_k
 *      -\lVert \mathbf x-\mathbf x_k\rVert-b_{g(k)}-T_k-I_k .
 * \f]
 * Use an independent code bias for each admitted constellation. Iterative
 * column-pivoted Householder QR estimates receiver position and biases.
 * A separate Doppler system estimates velocity and common clock drift.
 * Availability requires convergence and adequate rank. The resulting
 * residual and dilution metrics describe the solution geometry and fit.
 */
#include "ngene/pvt.h"
#include "receiver/navigation/ionosphere.h"
#include "ngene/beidou_observation.h"
#include <float.h>
#include <math.h>
#include <string.h>
#define NG_C 299792458.0
#define NG_OMEGA 7.2921151467e-5
#define NG_OMEGA_BDCS 7.2921150e-5
#define NG_PVT_COLUMNS (2u * NG_PVT_GRAPH_EPOCHS)
#define NG_PI 3.14159265358979323846

static const char *const methodNames[] = {"lms", "weighted_lms", "kalman_static", "kalman_dynamic",
                                          "factor_graph"};

int NgPvtCodeQualified(const TNgPvtSnapshot *solution)
{
    return solution && solution->available && solution->codeDegreesOfFreedom &&
           solution->dopAvailable && solution->gdop > 0 && solution->gdop <= 10 &&
           solution->residualRms >= 0 && solution->residualRms <= 15 &&
           !solution->motionInconsistent && !solution->rejectedCodes && !solution->provisionalCodes;
}

const char *NgPvtMethodName(TNgPvtMethod method)
{
    return (unsigned)method < NG_PVT_METHOD_COUNT ? methodNames[method] : "invalid";
}

int NgPvtParseMethod(const char *text, TNgPvtMethod *method)
{
    for (unsigned index = 0; index < NG_PVT_METHOD_COUNT; ++index) {
        if (strcmp(text, methodNames[index]) == 0) {
            *method = (TNgPvtMethod)index;
            return NG_OK;
        }
    }
    return NG_ERROR;
}

/** Relative observation weight with bounded influence and a neutral missing C/N0. */
static double ObservationWeight(const TNgTrackingSnapshot *channel, double elevation)
{
    const double cn0 = channel->cn0Valid && isfinite(channel->cn0DbHz) ? channel->cn0DbHz : 40.0;
    const double strength = pow(10.0, (fmax(30.0, fmin(46.0, cn0)) - 40.0) / 10.0);
    const double up = fmax(0.25, sin(elevation));
    return strength * up * up;
}

/** Signed week difference, including a reference across Sunday rollover. */
static double Week(double time)
{
    return time - 604800.0 * floor((time + 302400.0) / 604800.0);
}

/** Solve Kepler's equation and return the eccentric anomaly. */
static double EccentricAnomaly(double anomaly, double eccentricity)
{
    double estimate = anomaly;
    for (unsigned iteration = 0; iteration < 10; ++iteration) {
        const double previous = estimate;
        estimate = anomaly + eccentricity * sin(estimate);
        if (fabs(estimate - previous) < 1e-12) {
            break;
        }
    }
    return estimate;
}

/** Earth rotation in the native terrestrial frame of each broadcast. */
static double EarthRotation(unsigned system)
{
    return system == NG_CONSTELLATION_BEIDOU ? NG_OMEGA_BDCS : NG_OMEGA;
}

/** Broadcast Kepler/harmonic equations, analytic velocity, relativistic clock correction. */
static int Satellite(const TNgBroadcast *broadcast, unsigned constellation, int gpsL1c,
                     int searchOnly, double transmitTime, double position[3], double velocity[3],
                     double *clock, double *drift)
{
    const TNgOrbit *o = &broadcast->eph;
    const TNgBroadcastClock *c = &broadcast->clk;
    double dt, a, tk, n, m, e, dtr, nu, phi, u, r, inc, omega;
    double ed, nud, ud, rd, id, xp, yp, xpd, ypd, od;
    const int beidou = constellation == NG_CONSTELLATION_BEIDOU;
    const double earth = EarthRotation(constellation);
    const double relativity =
        constellation == NG_CONSTELLATION_GPS ? -4.442807633e-10 : -4.442807309e-10;
    if (!broadcast->ephemeridesReceived ||
        !NgConstellationPrnLimit((TNgConstellation)constellation) || !isfinite(transmitTime) ||
        !isfinite(o->sqrtA) || o->sqrtA < 4000 || o->sqrtA > 7000 || !isfinite(o->eccentricity) ||
        o->eccentricity < 0 || o->eccentricity >= 1 ||
        fabs(Week(transmitTime - o->toe)) > (searchOnly ? NG_ACQUISITION_ORBIT_AGE : 14400)) {
        return 0;
    }
    dt = Week(transmitTime - (gpsL1c ? o->toe : c->toc));
    *clock =
        (c->af[2] * dt + c->af[1]) * dt + c->af[0] - c->tGroupDelay + (gpsL1c ? c->gpsL1cIsc : 0);
    a = o->sqrtA * o->sqrtA;
    tk = Week(transmitTime - *clock - o->toe);
    n = sqrt((constellation == NG_CONSTELLATION_GPS ? 3.986005e14 : 3.986004418e14) / (a * a * a)) +
        o->deltaN;
    const double a0 = a, n0 = n;
    const double axisRate = beidou || gpsL1c ? o->axisRate : 0;
    const double motionRate = beidou || gpsL1c ? o->meanMotionRate : 0;
    if (beidou && (fabs(Week(transmitTime - c->toc)) > NG_BCNV1_MAX_BROADCAST_AGE ||
                   !isfinite(axisRate) || !isfinite(motionRate))) {
        return 0;
    }
    unsigned iteration = 0;
    if (gpsL1c) {
        a += axisRate * tk;
        if (!(a > 0) || !isfinite(a) || !isfinite(motionRate)) {
            return 0;
        }
    }
    do {
        if (beidou) {
            dt = Week(transmitTime - *clock - c->toc);
            tk = Week(transmitTime - *clock - o->toe);
            a = a0 + axisRate * tk;
            if (!(a > 0)) {
                return 0;
            }
        }
        m = fmod(o->meanAnomaly0 + (n0 + 0.5 * motionRate * tk) * tk + 2 * NG_PI, 2 * NG_PI);
        e = EccentricAnomaly(m, o->eccentricity);
        if (fabs(e - m - o->eccentricity * sin(e)) > 1e-10) {
            return 0;
        }
        dtr = relativity * o->eccentricity * (beidou ? sqrt(a) : o->sqrtA) * sin(e);
        if (beidou) {
            *clock = (c->af[2] * dt + c->af[1]) * dt + c->af[0] - c->tGroupDelay + dtr;
        }
    } while (++iteration < (beidou ? 3u : 1u));
    n = n0 + motionRate * tk;
    nu = atan2(sqrt(1 - o->eccentricity * o->eccentricity) * sin(e), cos(e) - o->eccentricity);
    phi = nu + o->omega;
    u = phi + o->capitalCuc * cos(2 * phi) + o->capitalCus * sin(2 * phi);
    r = a * (1 - o->eccentricity * cos(e)) + o->capitalCrc * cos(2 * phi) +
        o->capitalCrs * sin(2 * phi);
    inc = o->i0 + o->iDot * tk + o->capitalCic * cos(2 * phi) + o->capitalCis * sin(2 * phi);
    omega = o->capitalOmega0 + (o->capitalOmegaDot - earth) * tk - earth * o->toe;
    xp = r * cos(u);
    yp = r * sin(u);
    position[0] = xp * cos(omega) - yp * cos(inc) * sin(omega);
    position[1] = xp * sin(omega) + yp * cos(inc) * cos(omega);
    position[2] = yp * sin(inc);
    ed = n / (1 - o->eccentricity * cos(e));
    nud = sqrt(1 - o->eccentricity * o->eccentricity) * ed / (1 - o->eccentricity * cos(e));
    ud = nud * (1 + 2 * (o->capitalCus * cos(2 * phi) - o->capitalCuc * sin(2 * phi)));
    rd = axisRate * (1 - o->eccentricity * cos(e)) + a * o->eccentricity * sin(e) * ed +
         2 * (o->capitalCrs * cos(2 * phi) - o->capitalCrc * sin(2 * phi)) * nud;
    id = o->iDot + 2 * (o->capitalCis * cos(2 * phi) - o->capitalCic * sin(2 * phi)) * nud;
    xpd = rd * cos(u) - yp * ud;
    ypd = rd * sin(u) + xp * ud;
    od = o->capitalOmegaDot - earth;
    velocity[0] = (xpd - yp * cos(inc) * od) * cos(omega) -
                  (xp * od + ypd * cos(inc) - yp * sin(inc) * id) * sin(omega);
    velocity[1] = (xpd - yp * cos(inc) * od) * sin(omega) +
                  (xp * od + ypd * cos(inc) - yp * sin(inc) * id) * cos(omega);
    velocity[2] = ypd * sin(inc) + yp * cos(inc) * id;
    if (!beidou) {
        *clock += dtr;
    }
    const double sqrtAxis = beidou ? sqrt(a) : o->sqrtA;
    *drift = c->af[1] + 2 * c->af[2] * dt +
             relativity * o->eccentricity *
                 (sqrtAxis * cos(e) * ed + (beidou ? axisRate : 0) / (2 * sqrtAxis) * sin(e));
    return isfinite(position[0]) && isfinite(position[1]) && isfinite(position[2]) &&
           isfinite(*clock) && isfinite(velocity[0]) && isfinite(velocity[1]) &&
           isfinite(velocity[2]) && isfinite(*drift);
}

int NgPvtSatellite(const TNgBroadcast *broadcast, unsigned constellation, double transmitTime,
                   double position[3], double velocity[3], double *clock, double *drift)
{
    return Satellite(broadcast, constellation, 0, 0, transmitTime, position, velocity, clock,
                     drift);
}

int NgPredictSearchOrbit(const TNgBroadcast *broadcast, unsigned constellation, double transmitTime,
                         double position[3], double velocity[3])
{
    double clock, drift;
    return (constellation == NG_CONSTELLATION_GPS || constellation == NG_CONSTELLATION_GALILEO) &&
           !broadcast->eph.health && !broadcast->eph.galileoDataValidity &&
           Satellite(broadcast, constellation, 0, 1, transmitTime, position, velocity, &clock,
                     &drift);
}

/** Column-pivoted Householder QR; no normal-equation squaring of the condition number. */
static int Solve(double matrix[64][NG_PVT_COLUMNS], double rightHandSide[64], unsigned rows,
                 unsigned columns, double solution[NG_PVT_COLUMNS],
                 double covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS])
{
    unsigned permutation[NG_PVT_COLUMNS];
    unsigned factorIndex;
    unsigned rowIndex;
    unsigned columnIndex;
    double permutedSolution[NG_PVT_COLUMNS] = {0};
    for (rowIndex = 0; rowIndex < columns; ++rowIndex) {
        permutation[rowIndex] = rowIndex;
    }
    double rankTolerance = 1e-10;
    if (rows < columns) {
        return 0;
    }
    for (factorIndex = 0; factorIndex < columns; ++factorIndex) {
        unsigned pivot = factorIndex;
        double maximum = 0, norm, alpha, beta;
        for (columnIndex = factorIndex; columnIndex < columns; ++columnIndex) {
            double value = 0;
            for (rowIndex = factorIndex; rowIndex < rows; ++rowIndex) {
                value = hypot(value, matrix[rowIndex][columnIndex]);
            }
            if (value > maximum) {
                maximum = value;
                pivot = columnIndex;
            }
        }
        if (!factorIndex) {
            rankTolerance = fmax(rankTolerance, DBL_EPSILON * rows * maximum);
        }
        if (!(maximum > rankTolerance) || !isfinite(maximum)) {
            return 0;
        }
        for (rowIndex = 0; rowIndex < rows; ++rowIndex) {
            double temp = matrix[rowIndex][factorIndex];
            matrix[rowIndex][factorIndex] = matrix[rowIndex][pivot];
            matrix[rowIndex][pivot] = temp;
        }
        {
            unsigned temp = permutation[factorIndex];
            permutation[factorIndex] = permutation[pivot];
            permutation[pivot] = temp;
        }
        norm = maximum;
        alpha = -copysign(norm, matrix[factorIndex][factorIndex]);
        beta = 1.0 / (norm * (norm + fabs(matrix[factorIndex][factorIndex])));
        matrix[factorIndex][factorIndex] -= alpha;
        for (columnIndex = factorIndex + 1; columnIndex <= columns; ++columnIndex) {
            double product = 0;
            for (rowIndex = factorIndex; rowIndex < rows; ++rowIndex) {
                product += matrix[rowIndex][factorIndex] * (columnIndex == columns
                                                                ? rightHandSide[rowIndex]
                                                                : matrix[rowIndex][columnIndex]);
            }
            product *= beta;
            for (rowIndex = factorIndex; rowIndex < rows; ++rowIndex) {
                if (columnIndex == columns) {
                    rightHandSide[rowIndex] -= product * matrix[rowIndex][factorIndex];
                } else {
                    matrix[rowIndex][columnIndex] -= product * matrix[rowIndex][factorIndex];
                }
            }
        }
        matrix[factorIndex][factorIndex] = alpha;
        for (rowIndex = factorIndex + 1; rowIndex < rows; ++rowIndex) {
            matrix[rowIndex][factorIndex] = 0;
        }
    }
    for (rowIndex = columns; rowIndex-- > 0;) {
        double value = rightHandSide[rowIndex];
        for (columnIndex = rowIndex + 1; columnIndex < columns; ++columnIndex) {
            value -= matrix[rowIndex][columnIndex] * permutedSolution[columnIndex];
        }
        permutedSolution[rowIndex] = value / matrix[rowIndex][rowIndex];
        if (!isfinite(permutedSolution[rowIndex])) {
            return 0;
        }
    }
    for (rowIndex = 0; rowIndex < columns; ++rowIndex) {
        solution[permutation[rowIndex]] = permutedSolution[rowIndex];
    }
    if (covariance) {
        double inverse[NG_PVT_COLUMNS][NG_PVT_COLUMNS] = {{0}};
        memset(covariance, 0, sizeof(inverse));
        for (columnIndex = 0; columnIndex < columns; ++columnIndex) {
            for (rowIndex = columns; rowIndex-- > 0;) {
                double value = rowIndex == columnIndex ? 1.0 : 0.0;
                for (factorIndex = rowIndex + 1; factorIndex < columns; ++factorIndex) {
                    value -= matrix[rowIndex][factorIndex] * inverse[factorIndex][columnIndex];
                }
                inverse[rowIndex][columnIndex] = value / matrix[rowIndex][rowIndex];
            }
        }
        for (rowIndex = 0; rowIndex < columns; ++rowIndex) {
            for (columnIndex = 0; columnIndex < columns; ++columnIndex) {
                for (factorIndex = 0; factorIndex < columns; ++factorIndex) {
                    covariance[permutation[rowIndex]][permutation[columnIndex]] +=
                        inverse[rowIndex][factorIndex] * inverse[columnIndex][factorIndex];
                }
            }
        }
    }
    return 1;
}

/** WGS84 iterative latitude and ellipsoid height; longitude uses atan2. */
static void Geodetic(const double position[3], double *latitude, double *longitude, double *height)
{
    const double e2 = 6.6943799901413165e-3;
    double horizontalRadius = hypot(position[0], position[1]),
           lat = atan2(position[2], horizontalRadius * (1 - e2)), radius;
    unsigned iteration;
    for (iteration = 0; iteration < 12; ++iteration) {
        radius = 6378137.0 / sqrt(1 - e2 * sin(lat) * sin(lat));
        lat = atan2(position[2] + e2 * radius * sin(lat), horizontalRadius);
    }
    radius = 6378137.0 / sqrt(1 - e2 * sin(lat) * sin(lat));
    *latitude = lat;
    *longitude = atan2(position[1], position[0]);
    *height = horizontalRadius * cos(lat) + position[2] * sin(lat) -
              radius * (1 - e2 * sin(lat) * sin(lat));
}

/** Classic Hopfield default atmosphere, positive code delay in metres. */
static double Troposphere(double elevation, double height)
{
    double base = 1 - 0.00558 * height / 283.15;
    double dry = 1e-6 * 77.604 * 287.054 * 1015.75 / 9.784;
    double wet = 1e-6 * 382000 * 287.054 / (9.784 * 3.57 - 0.00558 * 287.054) * 11.66 / 283.15;
    if (base <= 0) {
        return 0;
    }
    dry *= pow(base, 9.80665 / (287.054 * 0.00558));
    wet *= pow(base, 3.57 * 9.80665 / (287.054 * 0.00558) - 1);
    return (dry + wet) * 1.001 / sqrt(0.002001 + sin(elevation) * sin(elevation));
}

/** Convert calendar days since the GST origin to the month used by NeQuick. */
static int GalileoMonth(double daysSinceGst)
{
    static const unsigned monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int year = 1999;
    /* GST starts on 22 August 1999. */
    unsigned day = (unsigned)floor(daysSinceGst + 233.0);
    for (;;) {
        const unsigned leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
        if (day < 365 + leap) {
            for (unsigned month = 0; month < 12; ++month) {
                unsigned days = monthDays[month] + (month == 1 ? leap : 0);
                if (day < days) {
                    return (int)month + 1;
                }
                day -= days;
            }
        }
        day -= 365 + leap;
        ++year;
    }
}

/** GPS LNAV Klobuchar L1 group delay, metres; coefficients must be parity validated. */
static double GpsIonosphere(const TNgBroadcast *b, double latitude, double longitude,
                            double azimuth, double elevation, double tow)
{
    double el = elevation / NG_PI, phi = 0.0137 / (el + 0.11) - 0.022;
    double subLat = fmax(-0.416, fmin(0.416, latitude / NG_PI + phi * cos(azimuth)));
    double subLon = longitude / NG_PI + phi * sin(azimuth) / cos(NG_PI * subLat);
    double magnetic = subLat + 0.064 * cos(NG_PI * (subLon - 1.617));
    double local = fmod(tow + 43200.0 * subLon + 86400.0, 86400.0);
    double period = b->iono.betaGps[0] +
                    magnetic * (b->iono.betaGps[1] +
                                magnetic * (b->iono.betaGps[2] + magnetic * b->iono.betaGps[3]));
    double amplitude =
        b->iono.alphaGps[0] +
        magnetic * (b->iono.alphaGps[1] +
                    magnetic * (b->iono.alphaGps[2] + magnetic * b->iono.alphaGps[3]));
    double x, delay;
    period = fmax(72000.0, period);
    amplitude = fmax(0.0, amplitude);
    x = 2 * NG_PI * (local - 50400.0) / period;
    delay = fabs(x) >= 1.57 ? 5e-9 : 5e-9 + amplitude * (1 - x * x / 2 + x * x * x * x / 24);
    return NG_C * (1 + 16 * pow(0.53 - el, 3)) * delay;
}

/** Align native code time to one receiver sample and derive a nominal GPST label. */
static int Align(const TNgTrackingSnapshot *tracking, uint64_t epoch, uint64_t sample,
                 double sampleRate, double *native, double *common, double *rangeRate)
{
    const TNgNavigationSnapshot *nav = &tracking->navigation;
    const TNgBroadcast *b = &nav->broadcast;
    const unsigned system = tracking->constellation;
    const int gpsL1c = system == NG_CONSTELLATION_GPS && tracking->gpsSignal != NG_GPS_L1_CA;
    if (!tracking->active || tracking->holdover || !tracking->pll || tracking->epoch != epoch ||
        !nav->towValid || !b->ephemeridesReceived || b->eph.health || b->eph.galileoDataValidity ||
        !NgSatellitePrnValid((TNgConstellation)system, tracking->prn) ||
        (gpsL1c &&
         ((tracking->gpsSignal != NG_GPS_L1C_PILOT && tracking->gpsSignal != NG_GPS_L1C_DATA) ||
          !b->clk.gpsL1cIscValid || !isfinite(b->clk.gpsL1cIsc))) ||
        ((system != NG_CONSTELLATION_GPS || gpsL1c) && b->satelliteId &&
         (unsigned)b->satelliteId != tracking->prn) ||
        sample < tracking->endSample ||
        (double)(sample - tracking->endSample) > (system == NG_CONSTELLATION_BEIDOU || gpsL1c
                                                      ? ceil(0.01 * sampleRate)
                                                      : 0.01 * sampleRate) ||
        !isfinite(nav->transmitTimeSeconds) || !(tracking->codeRateHz > 0) ||
        !isfinite(tracking->codeRateHz) || !isfinite(tracking->dopplerHz)) {
        return 0;
    }
    *native = nav->transmitTimeSeconds + (double)(sample - tracking->endSample) / sampleRate *
                                             tracking->codeRateHz / 1023000.0;
    *common = *native + (system == NG_CONSTELLATION_BEIDOU ? NG_BDT_TO_GPST_SECONDS : 0);
    *rangeRate = -tracking->dopplerHz * NG_C / 1575420000.0;
    return isfinite(*native) && isfinite(*rangeRate);
}

/**
 * @brief Fit a common time displacement separately from each range clock.
 * @details A displacement dt shifts both labels, leaving c(tRx - tTx)
 * unchanged. It changes the satellite model by (dR/dt - c * drift) dt.
 * Solve this extra column with the same pivoted QR as conventional PVT.
 * No prior position observation is added. Only the time displacement is
 * returned, so the selected estimator must solve the measured codes anew.
 */
unsigned NgPvtRefineCodeEpoch(const TNgTrackingSnapshot channels[64], uint64_t selected,
                              uint64_t epoch, uint64_t sample, double sampleRate,
                              const double receiver[3], double reception, double *offset)
{
    unsigned clockColumn[2] = {0};
    unsigned columns = 4;
    unsigned rows = 0;
    for (unsigned slot = 0; slot < 64; ++slot) {
        if (!(selected & (UINT64_C(1) << slot))) {
            continue;
        }
        const unsigned system = channels[slot].constellation;
        if (system != NG_CONSTELLATION_GPS && system != NG_CONSTELLATION_GALILEO) {
            return 0;
        }
        if (!clockColumn[system - 1]) {
            clockColumn[system - 1] = columns++;
        }
        ++rows;
    }
    if (rows <= columns) {
        return 0;
    }
    double state[NG_PVT_COLUMNS] = {receiver[0], receiver[1], receiver[2]};
    for (unsigned iteration = 0; iteration < 5; ++iteration) {
        double matrix[64][NG_PVT_COLUMNS] = {{0}}, rhs[64], step[NG_PVT_COLUMNS];
        double covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS];
        double latitude, longitude, height;
        Geodetic(state, &latitude, &longitude, &height);
        unsigned row = 0;
        for (unsigned slot = 0; slot < 64; ++slot) {
            if (!(selected & (UINT64_C(1) << slot))) {
                continue;
            }
            const TNgTrackingSnapshot *channel = &channels[slot];
            const unsigned system = channel->constellation;
            const unsigned bias = clockColumn[system - 1];
            double native, transmit, rate, satellite[3], velocity[3], clock, drift;
            if (!Align(channel, epoch, sample, sampleRate, &native, &transmit, &rate) ||
                !NgPvtSatellite(&channel->navigation.broadcast, system, native + state[3],
                                satellite, velocity, &clock, &drift)) {
                return 0;
            }
            const double range = hypot(hypot(state[0] - satellite[0], state[1] - satellite[1]),
                                       state[2] - satellite[2]);
            if (!(range > 1e7 && range < 4e7)) {
                return 0;
            }
            const double rotation =
                NG_OMEGA / NG_C * (satellite[0] * state[1] - satellite[1] * state[0]);
            matrix[row][3] = -NG_C * drift;
            for (unsigned axis = 0; axis < 3; ++axis) {
                matrix[row][axis] = (state[axis] - satellite[axis]) / range;
                matrix[row][3] -= matrix[row][axis] * velocity[axis];
            }
            matrix[row][bias] = 1;
            const double up = -matrix[row][0] * cos(latitude) * cos(longitude) -
                              matrix[row][1] * cos(latitude) * sin(longitude) -
                              matrix[row][2] * sin(latitude);
            const double delay = up > 0 ? Troposphere(asin(fmin(1, up)), height) : 0;
            rhs[row] = NG_C * (Week(reception - transmit) + clock) -
                       (range + rotation + delay + state[bias]);
            ++row;
        }
        if (!Solve(matrix, rhs, rows, columns, step, covariance)) {
            return 0;
        }
        double trace = 0;
        double largest = 0;
        for (unsigned column = 0; column < columns; ++column) {
            state[column] += step[column];
            if (!isfinite(state[column])) {
                return 0;
            }
            if (column != 3) {
                trace += covariance[column][column];
                largest = fmax(largest, fabs(step[column]));
            }
        }
        /* The common epoch variance has units s²/m². Exclude it from GDOP,
         * retaining its impact on all the metre-valued unknowns. */
        if (largest < 0.01 && fabs(step[3]) < 1e-5 && fabs(state[3]) <= 2.0 && trace > 0 &&
            trace <= 100) {
            *offset = state[3];
            return rows;
        }
    }
    return 0;
}

int NgPvtObserve(const TNgTrackingSnapshot *channel, uint64_t epoch, uint64_t sample,
                 double sampleRate, double receiverTow, TNgPvtObservation *observation)
{
    TNgPvtObservation next = {0};
    if (!channel || !observation || !(sampleRate > 0) || !isfinite(sampleRate) ||
        !isfinite(receiverTow)) {
        return NG_ERROR;
    }
    if (!Align(channel, epoch, sample, sampleRate, &next.nativeTransmitTow, &next.commonTransmitTow,
               &next.rangeRate)) {
        return NG_END;
    }
    double position[3], velocity[3], clock, drift;
    if (!Satellite(&channel->navigation.broadcast, channel->constellation,
                   channel->constellation == NG_CONSTELLATION_GPS &&
                       channel->gpsSignal != NG_GPS_L1_CA,
                   0, next.nativeTransmitTow, position, velocity, &clock, &drift)) {
        return NG_END;
    }
    next.pseudorange = NG_C * Week(receiverTow - next.commonTransmitTow);
    next.commonTransmitTow -=
        NG_BDT_WEEK_SECONDS * floor(next.commonTransmitTow / NG_BDT_WEEK_SECONDS);
    next.nativeTransmitTow -=
        NG_BDT_WEEK_SECONDS * floor(next.nativeTransmitTow / NG_BDT_WEEK_SECONDS);
    next.dopplerHz = channel->dopplerHz;
    next.prn = channel->prn;
    next.constellation = channel->constellation;
    next.epoch = epoch;
    next.sample = sample;
    *observation = next;
    return NG_OK;
}

/**
 * Screen a converged, equally weighted fit in metres. Only a unique single-row
 * exclusion is retried and the reduced fit still needs residual redundancy.
 */
static int CheckCodeResiduals(double design[64][NG_PVT_COLUMNS], double residuals[64],
                              unsigned rows, unsigned columns, double sum, unsigned *outlier)
{
    const double limitSquared = 40.0 * 40.0;
    const unsigned degreesOfFreedom = rows - columns;
    double matrix[64][NG_PVT_COLUMNS];
    double covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS];
    double rhs[64], step[NG_PVT_COLUMNS];
    *outlier = rows;
    if (!isfinite(sum)) {
        return 0;
    }
    if (!degreesOfFreedom || sum <= limitSquared * degreesOfFreedom) {
        return 1;
    }
    if (degreesOfFreedom < 2) {
        return 0;
    }
    memcpy(matrix, design, rows * sizeof(matrix[0]));
    memcpy(rhs, residuals, rows * sizeof(rhs[0]));
    if (!Solve(matrix, rhs, rows, columns, step, covariance)) {
        return 0;
    }
    for (unsigned rowIndex = 0; rowIndex < rows; ++rowIndex) {
        double residualVariance = 1.0;
        for (unsigned columnIndex = 0; columnIndex < columns; ++columnIndex) {
            for (unsigned covarianceIndex = 0; covarianceIndex < columns; ++covarianceIndex) {
                residualVariance -= design[rowIndex][columnIndex] *
                                    covariance[columnIndex][covarianceIndex] *
                                    design[rowIndex][covarianceIndex];
            }
        }
        if (residualVariance > 1e-8 &&
            sum - residuals[rowIndex] * residuals[rowIndex] / residualVariance <=
                limitSquared * (degreesOfFreedom - 1)) {
            if (*outlier != rows) {
                return 0;
            }
            *outlier = rowIndex;
        }
    }
    return *outlier != rows;
}

/** Align observations to one sample, then solve one code-clock bias per active system. */
static void ComputePreferredGps(const TNgTrackingSnapshot channels[64], uint64_t epoch,
                                uint64_t sample, double sampleRate, int broadcastIonosphere,
                                int preferGpsL1c, const TNgSbasCorrections *sbas,
                                unsigned excludedChannel, TNgPvtMethod method, TNgPvtEpochFix *fix,
                                TNgPvtSnapshot *solution)
{
    double satellite[64][3], velocity[64][3], clocks[64], drifts[64], tx[64], rates[64], code[64];
    double nativeTx[64], rangeCorrection[64] = {0};
    const TNgBroadcast *broadcasts[64];
    TNgGpsSignal gpsSignals[64];
    uint64_t selectedGpsPrns = 0;
    unsigned ionosphereCorrected[3], egnosIonoCount = 0;
    unsigned systems[64], prns[64], n = 0, k, j, iteration, cols = 3;
    unsigned counts[NG_CONSTELLATION_COUNT] = {0}, clockColumn[NG_CONSTELLATION_COUNT] = {0};
    double nominal = 0, pos[NG_PVT_COLUMNS] = {0}, matrix[64][NG_PVT_COLUMNS], rhs[64];
    double covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS];
    const int weighted = method != NG_PVT_LMS;
    int applyWeights = 0;
    const unsigned maxIterations = weighted ? 40u : 20u;
    double correction[NG_PVT_COLUMNS];
    double design[64][NG_PVT_COLUMNS], residuals[64], weights[64];
    unsigned channelIndices[64];
    double lat = 0, lon = 0, height = 0, residual = 0;
    memset(solution, 0, sizeof(*solution));
    solution->method = method;
    solution->epoch = epoch;
    solution->sample = sample;
    if (!(sampleRate > 0) || !isfinite(sampleRate)) {
        return;
    }
    /* Admit preferred GPS signals first. The second pass considers GPS fallback only. */
    for (k = 0; k < 128 && n < 64; ++k) {
        const TNgTrackingSnapshot *t = &channels[k % 64];
        const TNgBroadcast *b = &t->navigation.broadcast;
        const int gps = t->constellation == NG_CONSTELLATION_GPS;
        const int gpsL1c = gps && t->gpsSignal != NG_GPS_L1_CA;
        const int fallback = gps && (gpsL1c != (preferGpsL1c != 0));
        double native, time;
        if (k % 64 == excludedChannel || fallback != (k >= 64)) {
            continue;
        }
        if (!Align(t, epoch, sample, sampleRate, &native, &time, &rates[n])) {
            continue;
        }
        const uint64_t gpsPrnBit = gps ? UINT64_C(1) << (t->prn - 1) : 0;
        if (selectedGpsPrns & gpsPrnBit) {
            continue;
        }
        if (!Satellite(b, t->constellation, gpsL1c, 0, native, satellite[n], velocity[n],
                       &clocks[n], &drifts[n])) {
            continue;
        }
        if (n) {
            time = tx[0] + Week(time - tx[0]);
        }
        TNgSbasCorrection sbasCorrection;
        if (sbas && gps && !gpsL1c &&
            NgSbasRead(sbas, t->prn, (unsigned)b->eph.iode2, (double)sample / sampleRate, native,
                       &sbasCorrection)) {
            for (unsigned axis = 0; axis < 3; ++axis) {
                satellite[n][axis] += sbasCorrection.position[axis];
                velocity[n][axis] += sbasCorrection.velocity[axis];
            }
            clocks[n] += sbasCorrection.clock;
            drifts[n] += sbasCorrection.drift;
            rangeCorrection[n] = sbasCorrection.range;
            ++solution->egnosCorrected;
        }
        tx[n] = time;
        nativeTx[n] = native;
        systems[n] = t->constellation;
        gpsSignals[n] = gps ? t->gpsSignal : NG_GPS_L1_CA;
        selectedGpsPrns |= gpsPrnBit;
        broadcasts[n] = b;
        prns[n] = t->prn;
        channelIndices[n] = k % 64;
        if (!n || time > nominal) {
            nominal = time;
        }
        counts[t->constellation - 1]++;
        n++;
    }
    solution->satellites = n;
    solution->gps = counts[NG_CONSTELLATION_GPS - 1];
    solution->galileo = counts[NG_CONSTELLATION_GALILEO - 1];
    solution->beidou = counts[NG_CONSTELLATION_BEIDOU - 1];
    for (k = 0; k < NG_CONSTELLATION_COUNT; ++k) {
        if (counts[k]) {
            clockColumn[k] = cols++;
        }
    }
    if (n < cols) {
        return;
    }
    nominal += 0.07;
    solution->towSeconds = fmod(nominal + 604800.0, 604800.0);
    for (k = 0; k < n; ++k) {
        code[k] = NG_C * (nominal - tx[k]) + rangeCorrection[k];
    }
    for (iteration = 0; iteration < maxIterations; ++iteration) {
        egnosIonoCount = 0;
        memset(ionosphereCorrected, 0, sizeof(ionosphereCorrected));
        if (iteration) {
            Geodetic(pos, &lat, &lon, &height);
        }
        memset(matrix, 0, sizeof(matrix));
        for (k = 0; k < n; ++k) {
            double rotated[3], range, angle, elevation = 0, tropo = 0, iono = 0;
            unsigned clockIndex = clockColumn[systems[k] - 1];
            range = hypot(hypot(satellite[k][0] - pos[0], satellite[k][1] - pos[1]),
                          satellite[k][2] - pos[2]);
            for (j = 0; j < 2; ++j) {
                angle = EarthRotation(systems[k]) * range / NG_C;
                rotated[0] = cos(angle) * satellite[k][0] + sin(angle) * satellite[k][1];
                rotated[1] = -sin(angle) * satellite[k][0] + cos(angle) * satellite[k][1];
                rotated[2] = satellite[k][2];
                range = hypot(hypot(rotated[0] - pos[0], rotated[1] - pos[1]), rotated[2] - pos[2]);
            }
            if (!(range > 0) || !isfinite(range)) {
                return;
            }
            for (j = 0; j < 3; ++j) {
                matrix[k][j] = (pos[j] - rotated[j]) / range;
            }
            matrix[k][clockIndex] = 1;
            if (iteration && fabs(height) < 1e6) {
                double up = -matrix[k][0] * cos(lat) * cos(lon) -
                            matrix[k][1] * cos(lat) * sin(lon) - matrix[k][2] * sin(lat);
                elevation = asin(fmax(-1, fmin(1, up)));
                if (elevation > 0) {
                    tropo = Troposphere(elevation, height);
                }
                if (elevation > 0 &&
                    (sbas || (broadcastIonosphere && broadcasts[k]->ionoReceived))) {
                    double east = matrix[k][0] * sin(lon) - matrix[k][1] * cos(lon);
                    double north = matrix[k][0] * sin(lat) * cos(lon) +
                                   matrix[k][1] * sin(lat) * sin(lon) - matrix[k][2] * cos(lat);
                    const double azimuth = atan2(east, north);
                    const TNgBroadcast *broadcast = broadcasts[k];
                    const int sbasIono = systems[k] == NG_CONSTELLATION_GPS &&
                                         gpsSignals[k] == NG_GPS_L1_CA &&
                                         NgSbasIonosphere(sbas, (double)sample / sampleRate, lat,
                                                          lon, azimuth, elevation, &iono);
                    if (sbasIono) {
                        ++egnosIonoCount;
                    } else if (broadcastIonosphere && broadcast->ionoReceived &&
                               systems[k] == NG_CONSTELLATION_GPS) {
                        iono = GpsIonosphere(broadcast, lat, lon, azimuth, elevation, tx[k]);
                    } else if (broadcastIonosphere && broadcast->ionoReceived &&
                               systems[k] == NG_CONSTELLATION_GALILEO && broadcast->wnValid &&
                               broadcast->wn >= 0 && broadcast->wn < 4096) {
                        const double rxLlh[3] = {lat, lon, height};
                        double satelliteLlh[3];
                        const double utc =
                            7.0 * broadcast->wn + (broadcast->tow + Week(tx[k] - broadcast->tow) -
                                                   broadcast->iono.utcLeap) /
                                                      86400.0;
                        Geodetic(rotated, &satelliteLlh[0], &satelliteLlh[1], &satelliteLlh[2]);
                        iono = NgNeQuickE1(broadcast->iono.alphaGal, GalileoMonth(utc),
                                           24 * (utc - floor(utc)), rxLlh, satelliteLlh);
                    } else if (broadcastIonosphere && broadcast->ionoReceived &&
                               systems[k] == NG_CONSTELLATION_BEIDOU && broadcast->wnValid) {
                        const double bdt = nativeTx[k];
                        const double mjd = 53736.0 + 7.0 * broadcast->wn +
                                           (bdt - broadcast->iono.utcLeap) / 86400.0;
                        iono = NgBdgimDelay(broadcast->iono.alphaBds, mjd, lat, lon, azimuth,
                                            elevation);
                    }
                }
            }
            if (iono > 0) {
                ++ionosphereCorrected[systems[k] - 1];
            }
            if (applyWeights) {
                weights[k] = sqrt(ObservationWeight(&channels[channelIndices[k]], elevation));
            }
            solution->sky[k].ionosphere = iono;
            solution->sky[k].troposphere = tropo;
            rhs[k] = code[k] + NG_C * clocks[k] - range - pos[clockIndex] - tropo - iono;
        }
        memcpy(design, matrix, n * sizeof(design[0]));
        memcpy(residuals, rhs, n * sizeof(residuals[0]));
        if (applyWeights) {
            for (k = 0; k < n; ++k) {
                for (j = 0; j < cols; ++j) {
                    matrix[k][j] *= weights[k];
                }
                rhs[k] *= weights[k];
            }
        }
        if (!Solve(matrix, rhs, n, cols, correction, NULL)) {
            return;
        }
        for (j = 0; j < cols; ++j) {
            pos[j] += correction[j];
        }
        double maximumClockStep = 0;
        for (j = 3; j < cols; ++j) {
            maximumClockStep = fmax(maximumClockStep, fabs(correction[j]));
        }
        if (hypot(hypot(correction[0], correction[1]), correction[2]) < 1e-4 &&
            maximumClockStep < 1e-4) {
            if (weighted && !applyWeights) {
                /* Establish a terrestrial estimate before weighting by elevation. */
                applyWeights = 1;
                continue;
            }
            break;
        }
    }
    if (iteration == maxIterations) {
        return;
    }
    for (unsigned rowIndex = 0; rowIndex < n; ++rowIndex) {
        for (unsigned columnIndex = 0; columnIndex < cols; ++columnIndex) {
            residuals[rowIndex] -= design[rowIndex][columnIndex] * correction[columnIndex];
        }
        residual += residuals[rowIndex] * residuals[rowIndex];
    }
    unsigned outlier;
    if (!CheckCodeResiduals(design, residuals, n, cols, residual, &outlier)) {
        return;
    }
    if (outlier != n) {
        if (excludedChannel == 64) {
            ComputePreferredGps(channels, epoch, sample, sampleRate, broadcastIonosphere,
                                preferGpsL1c, sbas, channelIndices[outlier], method, fix, solution);
        }
        return;
    }
    if (fix) {
        double zero[64] = {0}, unused[NG_PVT_COLUMNS];
        double weightedResidualPower = 0;
        for (k = 0; k < n; ++k) {
            const double whitenedResidual = weights[k] * residuals[k];
            weightedResidualPower += whitenedResidual * whitenedResidual;
            for (j = 0; j < cols; ++j) {
                design[k][j] *= weights[k];
            }
        }
        if (!Solve(design, zero, n, cols, unused, covariance)) {
            return;
        }
        /* Estimate excess code noise only with redundancy. Keep the nominal 3 m
         * standard deviation as a floor because residuals cannot reveal common bias. */
        const double codeVariance =
            n > cols ? fmax(9.0, weightedResidualPower / (double)(n - cols)) : 9.0;
        for (unsigned axis = 0; axis < 3; ++axis) {
            fix->position[axis] = pos[axis];
            fix->positionVariance[axis] = fmax(1.0, codeVariance * covariance[axis][axis]);
        }
    }
    Geodetic(pos, &solution->latitude, &solution->longitude, &solution->height);
    if (!isfinite(solution->height) || fabs(solution->height) > 1e6) {
        return;
    }
    memcpy(solution->ecef, pos, sizeof(solution->ecef));
    if (solution->gps) {
        solution->clockGps = pos[clockColumn[NG_CONSTELLATION_GPS - 1]];
    }
    if (solution->galileo) {
        solution->clockGalileo = pos[clockColumn[NG_CONSTELLATION_GALILEO - 1]];
    }
    if (solution->beidou) {
        solution->clockBeidou = pos[clockColumn[NG_CONSTELLATION_BEIDOU - 1]];
    }
    solution->codeDegreesOfFreedom = n - cols;
    solution->residualRms = sqrt(residual / n);
    memcpy(solution->ionosphereCorrected, ionosphereCorrected, sizeof(ionosphereCorrected));
    solution->egnosIonosphereCorrected = egnosIonoCount;
    solution->available = 1;
    memset(matrix, 0, sizeof(matrix));
    for (k = 0; k < n; ++k) {
        double rotated[3], rotatedVelocity[3], angle;
        double range = hypot(hypot(satellite[k][0] - pos[0], satellite[k][1] - pos[1]),
                             satellite[k][2] - pos[2]);
        for (j = 0; j < 2; ++j) {
            angle = EarthRotation(systems[k]) * range / NG_C;
            rotated[0] = cos(angle) * satellite[k][0] + sin(angle) * satellite[k][1];
            rotated[1] = -sin(angle) * satellite[k][0] + cos(angle) * satellite[k][1];
            rotated[2] = satellite[k][2];
            range = hypot(hypot(rotated[0] - pos[0], rotated[1] - pos[1]), rotated[2] - pos[2]);
        }
        angle = EarthRotation(systems[k]) * range / NG_C;
        rotatedVelocity[0] = cos(angle) * velocity[k][0] + sin(angle) * velocity[k][1];
        rotatedVelocity[1] = -sin(angle) * velocity[k][0] + cos(angle) * velocity[k][1];
        rotatedVelocity[2] = velocity[k][2];
        rhs[k] = rates[k] + NG_C * drifts[k];
        for (j = 0; j < 3; ++j) {
            double unit = (rotated[j] - pos[j]) / range;
            matrix[k][j] = -unit;
            rhs[k] -= unit * rotatedVelocity[j];
        }
        matrix[k][clockColumn[systems[k] - 1]] = 1;
        {
            TNgPvtSatelliteView *view = &solution->sky[k];
            double east =
                matrix[k][0] * sin(solution->longitude) - matrix[k][1] * cos(solution->longitude);
            double north = matrix[k][0] * sin(solution->latitude) * cos(solution->longitude) +
                           matrix[k][1] * sin(solution->latitude) * sin(solution->longitude) -
                           matrix[k][2] * cos(solution->latitude);
            double up = -matrix[k][0] * cos(solution->latitude) * cos(solution->longitude) -
                        matrix[k][1] * cos(solution->latitude) * sin(solution->longitude) -
                        matrix[k][2] * sin(solution->latitude);
            view->assistedOrbit = channels[channelIndices[k]].assistedOrbit;
            solution->startupAssistance |= view->assistedOrbit != 0;
            view->codeResidual = residuals[k];
            view->prn = prns[k];
            view->constellation = systems[k];
            view->gpsSignal = gpsSignals[k];
            view->azimuth = atan2(east, north);
            if (view->azimuth < 0) {
                view->azimuth += 2 * NG_PI;
            }
            view->elevation = asin(fmax(-1, fmin(1, up)));
        }
    }
    solution->skyCount = n;
    {
        double geometry[64][NG_PVT_COLUMNS], zero[64] = {0};
        double geometryCovariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS], unused[NG_PVT_COLUMNS];
        double enu[3][3] = {
            {-sin(solution->longitude), cos(solution->longitude), 0},
            {-sin(solution->latitude) * cos(solution->longitude),
             -sin(solution->latitude) * sin(solution->longitude), cos(solution->latitude)},
            {cos(solution->latitude) * cos(solution->longitude),
             cos(solution->latitude) * sin(solution->longitude), sin(solution->latitude)}};
        double variance[3] = {0}, trace = 0;
        memcpy(geometry, matrix, sizeof(geometry));
        if (Solve(geometry, zero, n, cols, unused, geometryCovariance)) {
            for (k = 0; k < 3; ++k) {
                for (j = 0; j < 3; ++j) {
                    for (unsigned axis = 0; axis < 3; ++axis) {
                        variance[k] += enu[k][j] * geometryCovariance[j][axis] * enu[k][axis];
                    }
                }
            }
            for (k = 0; k < cols; ++k) {
                trace += geometryCovariance[k][k];
            }
            solution->hdop = sqrt(fmax(0, variance[0] + variance[1]));
            solution->vdop = sqrt(fmax(0, variance[2]));
            solution->gdop = sqrt(fmax(0, trace));
            solution->dopAvailable =
                isfinite(solution->hdop) && isfinite(solution->vdop) && isfinite(solution->gdop);
        }
    }
    /* Doppler uses one common clock drift, independent of the code-bias columns. */
    for (k = 0; k < n; ++k) {
        matrix[k][3] = 1;
    }
    if (weighted) {
        for (k = 0; k < n; ++k) {
            for (j = 0; j < 4; ++j) {
                matrix[k][j] *= weights[k];
            }
            rhs[k] *= weights[k];
        }
    }
    if (Solve(matrix, rhs, n, 4, correction, fix ? covariance : NULL)) {
        if (fix) {
            fix->velocityAvailable = 1;
            for (unsigned axis = 0; axis < 3; ++axis) {
                fix->velocity[axis] = correction[axis];
                fix->velocityVariance[axis] = fmax(0.01, 0.09 * covariance[axis][axis]);
            }
        }
        memcpy(solution->velocity, correction, sizeof(solution->velocity));
        solution->clockDrift = correction[3];
        solution->velocityAvailable = 1;
    }
}

void NgPvtComputePreferredGps(const TNgTrackingSnapshot channels[64], uint64_t epoch,
                              uint64_t sample, double sampleRate, int broadcastIonosphere,
                              int preferGpsL1c, const TNgSbasCorrections *sbas,
                              TNgPvtSnapshot *solution)
{
    ComputePreferredGps(channels, epoch, sample, sampleRate, broadcastIonosphere, preferGpsL1c,
                        sbas, 64, NG_PVT_LMS, NULL, solution);
}

void NgPvtComputeAugmented(const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                           double sampleRate, int broadcastIonosphere,
                           const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution)
{
    NgPvtComputePreferredGps(channels, epoch, sample, sampleRate, broadcastIonosphere, 0, sbas,
                             solution);
}

void NgPvtComputeWithIonosphere(const TNgTrackingSnapshot channels[64], uint64_t epoch,
                                uint64_t sample, double rate, int broadcastIonosphere,
                                TNgPvtSnapshot *solution)
{
    NgPvtComputeAugmented(channels, epoch, sample, rate, broadcastIonosphere, NULL, solution);
}

/** Preserve the existing solver entry point with broadcast corrections enabled. */
void NgPvtCompute(const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                  double sampleRate, TNgPvtSnapshot *solution)
{
    NgPvtComputeWithIonosphere(channels, epoch, sample, sampleRate, 1, solution);
}

/** Append two correlated equations after triangular whitening of their covariance. */
static void WhitenPair(double matrix[64][NG_PVT_COLUMNS], double rhs[64], unsigned row,
                       unsigned columns, double positionVariance, double crossVariance,
                       double velocityVariance)
{
    const double positionScale = sqrt(positionVariance);
    const double coupling = crossVariance / positionScale;
    const double velocityScale = sqrt(velocityVariance - coupling * coupling);
    rhs[row] /= positionScale;
    rhs[row + 1] = (rhs[row + 1] - coupling * rhs[row]) / velocityScale;
    for (unsigned column = 0; column < columns; ++column) {
        matrix[row][column] /= positionScale;
        matrix[row + 1][column] =
            (matrix[row + 1][column] - coupling * matrix[row][column]) / velocityScale;
    }
}

/** Continuous white acceleration model. Spectral density is in m^2/s^3. */
static void MotionNoise(double interval, double accelerationDensity, double noise[3])
{
    noise[2] = accelerationDensity * interval;
    noise[1] = noise[2] * interval / 2.0;
    noise[0] = noise[2] * interval * interval / 3.0;
}

/**
 * @brief Propagate the packed covariance of one ECEF axis.
 * @details For state (position, velocity), \f$P^- = FPF^T + Q\f$ with
 * \f$F_{00}=F_{11}=1, F_{01}=\Delta t, F_{10}=0\f$.
 * @param covariance Packed elements (position variance, cross term, velocity variance).
 * @param interval Elapsed receiver time [s].
 * @param accelerationDensity Acceleration process spectral density [m^2/s^3].
 */
static void PredictCovariance(double covariance[3], double interval, double accelerationDensity)
{
    double noise[3];
    MotionNoise(interval, accelerationDensity, noise);
    covariance[0] += interval * (2 * covariance[1] + interval * covariance[2]) + noise[0];
    covariance[1] += interval * covariance[2] + noise[1];
    covariance[2] += noise[2];
}

/**
 * @brief Replace the oldest node and its outgoing transition with a Gaussian boundary prior.
 * @details QR combines only the old boundary prior and the outgoing node's unary factors.
 * The posterior is projected through the motion factor, yielding the marginal of the
 * next node before its own observations. This is equivalent to integrating out the
 * outgoing node for a Gaussian chain. Its final Huber weight is frozen at elimination.
 * @param estimator Caller-owned working copy of a full graph.
 * @retval 1 The new boundary prior was constructed.
 * @retval 0 The boundary system was rank deficient.
 */
static int MarginalizeOldest(TNgPvtEstimator *estimator)
{
    const TNgPvtEpochFix *oldest = &estimator->fixes[0];
    const double interval = estimator->fixes[1].interval;
    for (unsigned axis = 0; axis < 3; ++axis) {
        double matrix[64][NG_PVT_COLUMNS] = {{0}}, rhs[64] = {0};
        double result[NG_PVT_COLUMNS], covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS];
        double *boundary = estimator->graphPrior[axis];
        double *packed = estimator->graphCovariance[axis];
        unsigned rows = 0;
        if (estimator->graphPriorAvailable) {
            matrix[0][0] = matrix[1][1] = 1;
            rhs[0] = boundary[0] - oldest->position[axis];
            rhs[1] = boundary[1];
            WhitenPair(matrix, rhs, 0, 2, packed[0], packed[1], packed[2]);
            rows = 2;
        }
        matrix[rows++][0] = sqrt(estimator->graphOldestWeight / oldest->positionVariance[axis]);
        if (oldest->velocityAvailable || !estimator->graphPriorAvailable) {
            matrix[rows][1] =
                oldest->velocityAvailable
                    ? sqrt(estimator->graphOldestVelocityWeight / oldest->velocityVariance[axis])
                    : 0.1;
            rhs[rows] = oldest->velocityAvailable ? oldest->velocity[axis] * matrix[rows][1] : 0;
            ++rows;
        }
        if (!Solve(matrix, rhs, rows, 2, result, covariance)) {
            return 0;
        }
        boundary[0] = oldest->position[axis] + result[0] + interval * result[1];
        boundary[1] = result[1];
        packed[0] = covariance[0][0];
        packed[1] = covariance[0][1];
        packed[2] = covariance[1][1];
        PredictCovariance(packed, interval, estimator->processDensity);
    }
    estimator->graphPriorAvailable = 1;
    return 1;
}

/**
 * @brief Downweight position and Doppler innovations independently before the Kalman update.
 * @details The squared standardized innovation is the sum of residual squared divided by
 * predicted plus measurement variance over the three ECEF axes. A norm above four
 * inflates the corresponding observation covariance by norm/4. The bounded-influence
 * update retains an observation with reduced information and uses the nominal covariance
 * of the other observation type. The initial epoch uses its nominal covariance.
 * @param estimator The previous accepted state and covariance.
 * @param fix Current epoch observation. Its covariance is adjusted in place.
 */
static void RobustKalmanObservation(const TNgPvtEstimator *estimator, TNgPvtEpochFix *fix)
{
    if (!estimator->count) {
        return;
    }
    const int stationary = estimator->method == NG_PVT_KALMAN_STATIC;
    const double interval = fix->interval;
    double positionNormSquared = 0, velocityNormSquared = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double (*covariance)[2] = estimator->covariance[axis];
        const double *state = estimator->state[axis];
        double predicted[3] = {covariance[0][0], covariance[0][1], covariance[1][1]};
        double position = state[0];
        if (stationary) {
            predicted[0] += estimator->processDensity * interval;
        } else {
            PredictCovariance(predicted, interval, estimator->processDensity);
            position += interval * state[1];
            if (fix->velocityAvailable) {
                const double residual = fix->velocity[axis] - state[1];
                velocityNormSquared +=
                    residual * residual / (predicted[2] + fix->velocityVariance[axis]);
            }
        }
        const double residual = fix->position[axis] - position;
        positionNormSquared += residual * residual / (predicted[0] + fix->positionVariance[axis]);
    }
    const double positionScale = fmax(1.0, sqrt(positionNormSquared) / 4.0);
    const double velocityScale = fmax(1.0, sqrt(velocityNormSquared) / 4.0);
    for (unsigned axis = 0; axis < 3; ++axis) {
        fix->positionVariance[axis] *= positionScale;
        fix->velocityVariance[axis] *= velocityScale;
    }
}

/** One square-root Kalman update from weighted epoch position and optional Doppler velocity. */
static int KalmanAxis(TNgPvtEstimator *estimator, const TNgPvtEpochFix *fix, unsigned axis)
{
    double matrix[64][NG_PVT_COLUMNS] = {{0}}, rhs[64] = {0};
    double result[NG_PVT_COLUMNS], covariance[NG_PVT_COLUMNS][NG_PVT_COLUMNS];
    const int stationary = estimator->method == NG_PVT_KALMAN_STATIC;
    const double interval = fix->interval;
    const double origin = fix->position[axis];
    double *state = estimator->state[axis];
    double (*prior)[2] = estimator->covariance[axis];
    if (!estimator->count) {
        state[0] = origin;
        state[1] = !stationary && fix->velocityAvailable ? fix->velocity[axis] : 0;
        prior[0][0] = fix->positionVariance[axis];
        prior[1][1] = fix->velocityAvailable ? fix->velocityVariance[axis] : 100.0;
        return 1;
    }
    unsigned rows = 2;
    if (stationary) {
        const double sigma = sqrt(prior[0][0] + estimator->processDensity * interval);
        matrix[0][0] = 1.0 / sigma;
        rhs[0] = (state[0] - origin) / sigma;
        matrix[1][0] = 1.0 / sqrt(fix->positionVariance[axis]);
    } else {
        double predicted[3] = {prior[0][0], prior[0][1], prior[1][1]};
        PredictCovariance(predicted, interval, estimator->processDensity);
        matrix[0][0] = matrix[1][1] = 1.0;
        rhs[0] = state[0] - origin + interval * state[1];
        rhs[1] = state[1];
        WhitenPair(matrix, rhs, 0, 2, predicted[0], predicted[1], predicted[2]);
        matrix[rows++][0] = 1.0 / sqrt(fix->positionVariance[axis]);
        if (fix->velocityAvailable) {
            matrix[rows][1] = 1.0 / sqrt(fix->velocityVariance[axis]);
            rhs[rows] = fix->velocity[axis] * matrix[rows][1];
            ++rows;
        }
    }
    if (!Solve(matrix, rhs, rows, stationary ? 1u : 2u, result, covariance)) {
        return 0;
    }
    state[0] = origin + result[0];
    state[1] = stationary ? 0 : result[1];
    for (unsigned row = 0; row < 2; ++row) {
        for (unsigned column = 0; column < 2; ++column) {
            prior[row][column] = covariance[row][column];
        }
    }
    return 1;
}

/** Solve the whole finite graph by QR. Unary factors encode the GNSS epoch
 * solutions. Binary factors encode position/velocity propagation and its
 * process covariance. A broad velocity prior anchors a missing first Doppler. */
static int GraphAxis(const TNgPvtEstimator *estimator, unsigned axis,
                     const double positionWeights[NG_PVT_GRAPH_EPOCHS],
                     const double velocityWeights[NG_PVT_GRAPH_EPOCHS],
                     double state[NG_PVT_GRAPH_EPOCHS][3][2])
{
    double matrix[64][NG_PVT_COLUMNS] = {{0}}, rhs[64] = {0};
    double result[NG_PVT_COLUMNS];
    const unsigned nodes = estimator->count;
    const double origin = estimator->fixes[nodes - 1].position[axis];
    unsigned rows = 0;
    if (estimator->graphPriorAvailable) {
        const double *boundary = estimator->graphPrior[axis];
        const double *covariance = estimator->graphCovariance[axis];
        matrix[0][0] = matrix[1][1] = 1;
        rhs[0] = boundary[0] - origin;
        rhs[1] = boundary[1];
        WhitenPair(matrix, rhs, 0, 2 * nodes, covariance[0], covariance[1], covariance[2]);
        rows = 2;
    }
    for (unsigned node = 0; node < nodes; ++node) {
        const TNgPvtEpochFix *fix = &estimator->fixes[node];
        const unsigned position = 2 * node, velocity = position + 1;
        matrix[rows][position] = sqrt(positionWeights[node] / fix->positionVariance[axis]);
        rhs[rows] = (fix->position[axis] - origin) * matrix[rows][position];
        ++rows;
        if (fix->velocityAvailable || (node == 0 && !estimator->graphPriorAvailable)) {
            matrix[rows][velocity] = fix->velocityAvailable
                                         ? sqrt(velocityWeights[node] / fix->velocityVariance[axis])
                                         : 0.1;
            rhs[rows] = fix->velocityAvailable ? fix->velocity[axis] * matrix[rows][velocity] : 0;
            ++rows;
        }
        if (node) {
            double noise[3];
            MotionNoise(fix->interval, estimator->processDensity, noise);
            matrix[rows][position - 2] = -1;
            matrix[rows][velocity - 2] = -fix->interval;
            matrix[rows][position] = 1;
            matrix[rows + 1][velocity - 2] = -1;
            matrix[rows + 1][velocity] = 1;
            WhitenPair(matrix, rhs, rows, 2 * nodes, noise[0], noise[1], noise[2]);
            rows += 2;
        }
    }
    if (!Solve(matrix, rhs, rows, 2 * nodes, result, NULL)) {
        return 0;
    }
    for (unsigned node = 0; node < nodes; ++node) {
        state[node][axis][0] = origin + result[2 * node];
        state[node][axis][1] = result[2 * node + 1];
    }
    return 1;
}

/** Apply separate Huber weights to 3-D code and Doppler factors. */
static int OptimizeGraph(TNgPvtEstimator *estimator)
{
    const double huberThreshold = 3.0;
    double positionWeights[NG_PVT_GRAPH_EPOCHS];
    double velocityWeights[NG_PVT_GRAPH_EPOCHS];
    double state[NG_PVT_GRAPH_EPOCHS][3][2];
    for (unsigned node = 0; node < estimator->count; ++node) {
        positionWeights[node] = 1;
        velocityWeights[node] = 1;
    }
    for (unsigned iteration = 0; iteration < 4; ++iteration) {
        estimator->graphOldestWeight = positionWeights[0];
        estimator->graphOldestVelocityWeight = velocityWeights[0];
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!GraphAxis(estimator, axis, positionWeights, velocityWeights, state)) {
                return 0;
            }
        }
        double maximumChange = 0;
        for (unsigned node = 0; node < estimator->count; ++node) {
            const TNgPvtEpochFix *fix = &estimator->fixes[node];
            double normSquared = 0;
            double velocityNormSquared = 0;
            for (unsigned axis = 0; axis < 3; ++axis) {
                const double residual = state[node][axis][0] - fix->position[axis];
                normSquared += residual * residual / fix->positionVariance[axis];
                if (fix->velocityAvailable) {
                    const double velocityResidual = state[node][axis][1] - fix->velocity[axis];
                    velocityNormSquared +=
                        velocityResidual * velocityResidual / fix->velocityVariance[axis];
                }
            }
            const double weight = huberThreshold / fmax(huberThreshold, sqrt(normSquared));
            maximumChange = fmax(maximumChange, fabs(weight - positionWeights[node]));
            positionWeights[node] = weight;
            const double velocityWeight =
                huberThreshold / fmax(huberThreshold, sqrt(velocityNormSquared));
            maximumChange = fmax(maximumChange, fabs(velocityWeight - velocityWeights[node]));
            velocityWeights[node] = velocityWeight;
        }
        if (maximumChange < 0.001) {
            break;
        }
    }
    memcpy(estimator->state, state[estimator->count - 1], sizeof(estimator->state));
    return 1;
}

/** Select the process density in the units of the active motion model. */
static double ProcessDensity(TNgPvtMethod method, const TNgPvtProcessNoise *noise)
{
    if (method == NG_PVT_KALMAN_STATIC) {
        return noise && noise->staticPositionDensity > 0 ? noise->staticPositionDensity : 0.0004;
    }
    const double density = !noise                          ? 0
                           : method == NG_PVT_FACTOR_GRAPH ? noise->graphAccelerationDensity
                                                           : noise->dynamicAccelerationDensity;
    return density > 0 ? density : 4.0;
}

/** Solve one epoch with the profile's motion model and private temporal state. */
void NgPvtComputeConfigured(TNgPvtEstimator *estimator, TNgPvtMethod method,
                            const TNgPvtProcessNoise *noise, const TNgTrackingSnapshot channels[64],
                            uint64_t epoch, uint64_t sample, double sampleRate,
                            int broadcastIonosphere, int preferGpsL1c,
                            const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution)
{
    TNgPvtEpochFix fix = {0};
    const int temporal = method > NG_PVT_WEIGHTED_LMS && method < NG_PVT_METHOD_COUNT;
    if ((unsigned)method >= NG_PVT_METHOD_COUNT || (temporal && !estimator)) {
        memset(solution, 0, sizeof(*solution));
        solution->method = method;
        return;
    }
    ComputePreferredGps(channels, epoch, sample, sampleRate, broadcastIonosphere, preferGpsL1c,
                        sbas, 64, method, temporal ? &fix : NULL, solution);
    if (!temporal) {
        if (estimator) {
            memset(estimator, 0, sizeof(*estimator));
        }
        return;
    }
    if (!(sampleRate > 0) || !isfinite(sampleRate)) {
        return;
    }
    const double processDensity = ProcessDensity(method, noise);
    if (estimator->epoch != epoch || estimator->method != method ||
        estimator->processDensity != processDensity || sample < estimator->sample ||
        (double)(sample - estimator->sample) / sampleRate > 5.0) {
        memset(estimator, 0, sizeof(*estimator));
    }
    if (method == NG_PVT_FACTOR_GRAPH) {
        solution->graphEpochs = estimator->count;
    }
    if (!solution->available) {
        return;
    }
    if (estimator->count && sample == estimator->sample) {
        solution->available = solution->velocityAvailable = 0;
        return;
    }
    fix.interval =
        estimator->count ? fmax(0.001, (double)(sample - estimator->sample) / sampleRate) : 0;
    TNgPvtEstimator next = *estimator;
    next.method = method;
    next.processDensity = processDensity;
    next.epoch = epoch;
    next.sample = sample;
    if (method == NG_PVT_FACTOR_GRAPH) {
        if (next.count == NG_PVT_GRAPH_EPOCHS) {
            if (!MarginalizeOldest(&next)) {
                solution->available = solution->velocityAvailable = 0;
                return;
            }
            memmove(next.fixes, next.fixes + 1, (NG_PVT_GRAPH_EPOCHS - 1) * sizeof(next.fixes[0]));
            --next.count;
        }
        next.fixes[next.count++] = fix;
    }
    if (method == NG_PVT_FACTOR_GRAPH) {
        if (!OptimizeGraph(&next)) {
            solution->available = solution->velocityAvailable = 0;
            return;
        }
    } else {
        RobustKalmanObservation(&next, &fix);
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (!KalmanAxis(&next, &fix, axis)) {
                solution->available = solution->velocityAvailable = 0;
                return;
            }
        }
    }
    for (unsigned axis = 0; axis < 3; ++axis) {
        solution->ecef[axis] = next.state[axis][0];
        solution->velocity[axis] = next.state[axis][1];
    }
    Geodetic(solution->ecef, &solution->latitude, &solution->longitude, &solution->height);
    if (!isfinite(solution->height) || fabs(solution->height) > 1e6) {
        solution->available = solution->velocityAvailable = 0;
        return;
    }
    solution->velocityAvailable =
        solution->velocityAvailable || (method != NG_PVT_KALMAN_STATIC && estimator->count > 0);
    if (!next.count) {
        next.count = 1;
    }
    if (method == NG_PVT_FACTOR_GRAPH) {
        solution->graphEpochs = next.count;
    }
    *estimator = next;
}

/** Keep the default motion model for callers without a receiver profile. */
void NgPvtComputeEstimated(TNgPvtEstimator *estimator, TNgPvtMethod method,
                           const TNgTrackingSnapshot channels[64], uint64_t epoch, uint64_t sample,
                           double sampleRate, int broadcastIonosphere, int preferGpsL1c,
                           const TNgSbasCorrections *sbas, TNgPvtSnapshot *solution)
{
    NgPvtComputeConfigured(estimator, method, NULL, channels, epoch, sample, sampleRate,
                           broadcastIonosphere, preferGpsL1c, sbas, solution);
}
