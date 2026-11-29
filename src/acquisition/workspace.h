/** @file workspace.h @brief Private native acquisition strategies and worker workspaces. */
#ifndef NGENE_ACQUISITION_WORKSPACE_H
#define NGENE_ACQUISITION_WORKSPACE_H
#include "ngene/acquisition.h"

int NgAcquisitionGpsWorkspace(const TNgStreamInfo *stream, TNgSearchFftMode mode, void **out,
                               TNgError *error);
int NgAcquisitionGalileoWorkspace(const TNgStreamInfo *stream, unsigned fftSize,
                                   TNgSearchFftMode mode, void **out, TNgError *error);
void NgAcquisitionGpsFree(void *context);
void NgAcquisitionGalileoFree(void *context);
extern const TNgAcquisitionStrategy ngGpsAcquisitionStrategy;
extern const TNgAcquisitionStrategy ngGalileoAcquisitionStrategy;
int NgAcquisitionBeidouWorkspace(const TNgStreamInfo *stream, void **out, TNgError *error);
extern const TNgAcquisitionStrategy ngBeidouAcquisitionStrategy;
/** Copy the completed Galileo or BeiDou coarse display grid from its workspace. */
void NgAcquisitionGalileoSearchSpace(void *context, TNgAcquisitionSearchSpace *space);

/** Rebuild the coarse diagnostic grid after publishing a confirmed search. */
int NgAcquisitionGalileoDisplay(void *context, unsigned prn, const TNgAcquisitionConfig *config,
                               TNgAcquisitionCancel cancel, void *cancelContext);

#endif
