/** @file hackrf_continuity.h @brief HackRF RX continuity signature state. */
#ifndef NGENE_HACKRF_CONTINUITY_H
#define NGENE_HACKRF_CONTINUITY_H

#include <stddef.h>
#include <stdint.h>

/** @brief Observed repeat distance in interleaved CI8 bytes. */
#define NG_HACKRF_HISTORY_BYTES 32768u
/** @brief USB packet length used by the repeat detector, in bytes. */
#define NG_HACKRF_PACKET_BYTES 512u

/** @brief Zero-initialized, single-producer history for one HackRF RX run. */
typedef struct {
    /** Last at most NG_HACKRF_HISTORY_BYTES bytes at their stream positions modulo the lag. */
    unsigned char history[NG_HACKRF_HISTORY_BYTES];
    /** A fragment of the current aligned packet differs from the comparison packet. */
    int packetChanged;
    /** One-based first complex pair of the repeated packet, or zero until detected. */
    uint64_t repeatedPair;
} TNgHackrfContinuity;

/** @brief Check for exact aligned packet repeats at the observed HackRF lag.
 * @param continuity Producer-owned state, retained across callbacks in stream order.
 * @param samples Borrowed bytes for the duration of this call.
 * @param length Valid even byte count, within the borrowed buffer.
 * @param firstSample Zero-based first complex pair. Caller validates firstSample + length/2
 *        against overflow and counts successive delivered blocks contiguously from zero.
 * @return Nonzero on detection. End the run without publishing the rejected block.
 */
int NgHackrfRepeatedPacket(TNgHackrfContinuity *continuity, const unsigned char *samples,
                           size_t length, uint64_t firstSample);

#endif
