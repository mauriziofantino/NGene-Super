/** @file gps_l1c.h @brief GPS L1C primary, overlay and ideal baseband replicas. */
#ifndef NGENE_DSP_GPS_L1C_H
#define NGENE_DSP_GPS_L1C_H

#include "ngene/dsp/search.h"

#define NG_GPS_L1C_PRIMARY_LENGTH 10230u
#define NG_GPS_L1C_OVERLAY_LENGTH 1800u
#define NG_GPS_L1C_SUBCHIPS 12u

/** Generate both 10 ms primary codes and the 18 s pilot overlay for GPS PRNs 1..32.
 * Zero bits map to +1. Output arrays must be distinct and are untouched on error. */
int NgGpsL1cGenerate(unsigned prn, int8_t pilot[NG_GPS_L1C_PRIMARY_LENGTH],
                     int8_t data[NG_GPS_L1C_PRIMARY_LENGTH],
                     int8_t overlay[NG_GPS_L1C_OVERLAY_LENGTH], TNgError *error);

/** Evaluate a primary replica at a phase in twelfths of a chip.
 * The output has unit magnitude. Apply data/overlay signs separately. */
int8_t NgGpsL1cDataAt(const int8_t chips[NG_GPS_L1C_PRIMARY_LENGTH], uint64_t phase);
int8_t NgGpsL1cPilotAt(const int8_t chips[NG_GPS_L1C_PRIMARY_LENGTH], uint64_t phase);

#endif
