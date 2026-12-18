/** @file pluto.h @brief Internal USB ADALM-Pluto receive adapter. */
#ifndef NGENE_PLUTO_ADAPTER_H
#define NGENE_PLUTO_ADAPTER_H
#include "ngene/frontend.h"
/** Open the configured Pluto USB source and initialize the AD936x receive path. */
int NgPlutoOpen(const TNgConfig *config, TNgFrontend *frontend, TNgError *error);
/** Enumerate connected Pluto USB devices without starting reception. */
int NgPlutoList(FILE *output, TNgError *error);
#endif
