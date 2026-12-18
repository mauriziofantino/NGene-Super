/** @file hackrf_continuity.c @brief Exact repeat check for the observed HackRF RX signature. */
#include "common/frontend/hackrf_continuity.h"
#include <string.h>

/** @brief Compare a contiguous span with its lagged bytes and retain partial packet state. */
static int CompareSpan(TNgHackrfContinuity *continuity, const unsigned char *samples,
                       const unsigned char *lagged, size_t length, uint64_t firstSample)
{
    size_t packetBytesLeft =
        NG_HACKRF_PACKET_BYTES - (size_t)(firstSample % (NG_HACKRF_PACKET_BYTES / 2u)) * 2u;
    size_t offset = 0;
    while (offset < length) {
        size_t count = length - offset;
        if (count > packetBytesLeft) {
            count = packetBytesLeft;
        }
        if (!continuity->packetChanged && memcmp(samples + offset, lagged + offset, count) != 0) {
            continuity->packetChanged = 1;
        }
        offset += count;
        packetBytesLeft -= count;
        if (packetBytesLeft == 0) {
            if (!continuity->packetChanged) {
                continuity->repeatedPair =
                    firstSample + offset / 2u - NG_HACKRF_PACKET_BYTES / 2u + 1u;
                return 1;
            }
            continuity->packetChanged = 0;
            packetBytesLeft = NG_HACKRF_PACKET_BYTES;
        }
    }
    return 0;
}

/** @brief Compare inside the borrowed transfer when both copies are present.
 * @details The first lag of the stream cannot contain a repeat. Afterwards, lagged bytes
 * come from history at the start of each transfer, then from the same transfer. Save
 * only the tail needed by the next transfer. Packets may straddle either boundary.
 */
int NgHackrfRepeatedPacket(TNgHackrfContinuity *continuity, const unsigned char *samples,
                           size_t length, uint64_t firstSample)
{
    const size_t lagBytes = NG_HACKRF_HISTORY_BYTES;
    const uint64_t lagPairs = NG_HACKRF_HISTORY_BYTES / 2u;
    size_t offset = 0;
    size_t historyEnd = length < lagBytes ? length : lagBytes;
    if (firstSample < lagPairs) {
        size_t startupBytes = (size_t)(lagPairs - firstSample) * 2u;
        offset = startupBytes < length ? startupBytes : length;
    }
    while (offset < historyEnd) {
        size_t position = (size_t)((firstSample + offset / 2u) % lagPairs) * 2u;
        size_t count = historyEnd - offset;
        if (count > lagBytes - position) {
            count = lagBytes - position;
        }
        if (CompareSpan(continuity, samples + offset, continuity->history + position, count,
                        firstSample + offset / 2u)) {
            return 1;
        }
        offset += count;
    }
    if (offset < length && CompareSpan(continuity, samples + offset, samples + offset - lagBytes,
                                       length - offset, firstSample + offset / 2u)) {
        return 1;
    }

    size_t tailStart = length - historyEnd;
    size_t position = (size_t)((firstSample + tailStart / 2u) % lagPairs) * 2u;
    size_t firstCopy = lagBytes - position;
    if (firstCopy > historyEnd) {
        firstCopy = historyEnd;
    }
    memcpy(continuity->history + position, samples + tailStart, firstCopy);
    memcpy(continuity->history, samples + tailStart + firstCopy, historyEnd - firstCopy);
    return 0;
}
