/** @file workspace.h @brief Private native acquisition strategies and worker workspaces. */
#ifndef NGENE_ACQUISITION_WORKSPACE_H
#define NGENE_ACQUISITION_WORKSPACE_H
#include "ngene/acquisition.h"

/** RF-derived transmit phase at one common sample, never extrapolated across a gap. */
typedef struct {
    uint64_t epoch, sample, valid; /**< Continuity, anchor index and predicted PRN mask. */
    double phase[32];              /**< GPS C/A or E1 primary phase in chips. */
    double radius; /**< Conservative half-width including propagation uncertainty [chips]. */
} TNgCodeWindows;

/** Copy a fresh code prediction under the runner mutex. NULL runner is allowed. */
void NgAcquisitionCodeWindows(TNgAcquisition *acquisition, const TNgCodeWindows *windows);

/** Re-arm unresolved PRNs once when a new common carrier offset is accepted. */
void NgAcquisitionRecenterWindows(TNgAcquisition *acquisition, uint64_t visible,
                                  const double dopplerHz[NG_SATELLITE_MAX_PRN],
                                  const double rangeMetres[NG_SATELLITE_MAX_PRN],
                                  const double uncertaintyHz[NG_SATELLITE_MAX_PRN]);

/** Publish the first actual restriction of a running coarse search. */
void NgAcquisitionReportRestriction(const TNgAcquisitionCapture *capture, unsigned prn);

/** Compute inclusive circular FFT delay bounds. Noise estimation still uses every cell. */
int NgAcquisitionDelayBounds(const TNgAcquisitionCapture *capture, unsigned prn, double period,
                             size_t size, size_t *first, size_t *last);

int NgAcquisitionGpsWorkspace(const TNgStreamInfo *stream, TNgSearchFftMode mode, void **out,
                              TNgError *error);
int NgAcquisitionGalileoWorkspace(const TNgStreamInfo *stream, unsigned fftSize,
                                  TNgSearchFftMode mode, void **out, TNgError *error);
void NgAcquisitionGpsFree(void *context);
void NgAcquisitionGalileoFree(void *context);
extern const TNgAcquisitionStrategy ngGpsAcquisitionStrategy;
/** Build private PRN 121/136 spectra for the unchanged PCPS search. */
int NgAcquisitionEgnosWorkspace(const TNgStreamInfo *stream, void **out, TNgError *error);
extern const TNgAcquisitionStrategy ngGalileoAcquisitionStrategy;
int NgAcquisitionBeidouWorkspace(const TNgStreamInfo *stream, void **out, TNgError *error);
extern const TNgAcquisitionStrategy ngBeidouAcquisitionStrategy;
int NgAcquisitionL1cWorkspace(const TNgStreamInfo *stream, void **out, TNgError *error);
int NgAcquisitionSearchL1c(void *context, const TNgAcquisitionCapture *capture, unsigned prn,
                           const TNgAcquisitionConfig *config, TNgAcquisitionCancel cancel,
                           void *cancelContext, const TNgAcquisitionResult *seed,
                           TNgAcquisitionResult *result, TNgError *error);
/** Copy the coarse display map from a Galileo or BeiDou workspace. */
void NgAcquisitionGalileoSearchSpace(void *context, TNgAcquisitionSearchSpace *space);

/** Maximize coherent power over the unknown signs of the primary prompts.
 * Fix the first sign positive since global inversion leaves power unchanged.
 * Count is 1, 2 or 4. Only refinement uses this statistic, with no noise test. */
static inline double NgRefinementPower(const double *inPhase, const double *quadrature,
                                       unsigned count)
{
    double best = 0;
    for (unsigned hypothesis = 0; hypothesis < (1u << (count - 1)); ++hypothesis) {
        double sumI = inPhase[0], sumQ = quadrature[0];
        for (unsigned period = 1; period < count; ++period) {
            const double sign = hypothesis & (1u << (period - 1)) ? -1 : 1;
            sumI += sign * inPhase[period];
            sumQ += sign * quadrature[period];
        }
        const double power = sumI * sumI + sumQ * sumQ;
        if (power > best) {
            best = power;
        }
    }
    return best;
}

#endif
