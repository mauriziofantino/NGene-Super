/** @file gps_cnav2.h @brief GPS L1C CNAV-2 frame channel decoding. */
#ifndef NGENE_GPS_CNAV2_H
#define NGENE_GPS_CNAV2_H
#include "ngene/tracking.h"

#define NG_GPS_CNAV2_SYMBOLS 1800u
#define NG_GPS_CNAV2_TOI_SYMBOLS 52u
#define NG_GPS_CNAV2_SYNC_SYMBOLS (NG_GPS_CNAV2_SYMBOLS + NG_GPS_CNAV2_TOI_SYMBOLS)

typedef struct {
    unsigned toi;             /**< TOI of the following frame. */
    uint8_t sf2[75], sf3[35]; /**< CRC-validated bits packed MSB first. */
    int sf2Valid, sf3Valid;   /**< Each subframe is checked independently. */
} TNgGpsCnav2Frame;

/** One assignment's consecutive 10 ms data prompts and their start samples. */
typedef struct {
    float symbols[NG_GPS_CNAV2_SYNC_SYMBOLS];
    uint64_t samples[NG_GPS_CNAV2_SYNC_SYMBOLS];
    unsigned next, count;
} TNgGpsCnav2Stream;

/** Decode a TOI header with unique closest BCH codeword for the given polarity.
 * A positive prompt represents bit zero before any polarity inversion. */
int NgGpsCnav2Toi(const float symbols[NG_GPS_CNAV2_TOI_SYMBOLS], int inverted, unsigned *toi);

/** Decode an aligned frame using binary LDPC and a separate CRC for each subframe.
 * Return NG_OK when at least one payload is valid, NG_END for an undecodable frame. */
int NgGpsCnav2Decode(const float symbols[NG_GPS_CNAV2_SYMBOLS], TNgGpsCnav2Frame *frame);

/** Ingest one soft data prompt. Zero the stream on assignment, loss or a signal gap.
 * On NG_OK, frameEndSample is the start sample of the following frame. */
int NgGpsCnav2Push(TNgGpsCnav2Stream *stream, float prompt, uint64_t firstSample,
                   TNgGpsCnav2Frame *frame, uint64_t *frameEndSample);

/** Update one L1C channel's navigation snapshot from a decoded frame.
 * boundarySample is the exclusive end sample of the frame in that channel's epoch.
 * The caller resets the snapshot on assignment or continuity changes. */
int NgGpsCnav2Navigation(const TNgGpsCnav2Frame *frame, unsigned prn, TNgGpsSignal signal,
                         uint64_t boundarySample, TNgNavigationSnapshot *navigation);

#endif
