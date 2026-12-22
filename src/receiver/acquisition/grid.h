/** @file grid.h @brief Compatibility of a complete code period with the coarse FFT grid. */
#ifndef NGENE_ACQUISITION_GRID_H
#define NGENE_ACQUISITION_GRID_H
#include "ngene/types.h"

/** Largest coarse acquisition grid, independent of the diagnostic FFT length. */
#define NG_ACQUISITION_MAX_FFT_SIZE 16384u

/** Validate the acquisition FFT length and at least one native complex pair per cell. */
int NgAcquisitionValidateGrid(const char *signal, uint32_t rateHz, unsigned periodMs, size_t size,
                              TNgError *error);

#endif
