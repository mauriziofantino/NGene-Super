/** @file assistance_providers.h @brief Native assistance provider internals. */
#ifndef NG_TRACKING_ASSISTANCE_PROVIDERS_H
#define NG_TRACKING_ASSISTANCE_PROVIDERS_H
#include "receiver/tracking/assistance.h"
#include "common/platform/platform.h"

typedef struct TNgNativeProviders TNgNativeProviders;
typedef void (*TNgAssistancePublish)(void *context, const TNgAssistance *cache);

/** @brief Create state owned by the assistance worker. Returns NULL on allocation failure. */
TNgNativeProviders *NgNativeProvidersCreate(void);
/** @brief Free state after all pending refreshes have returned. Accepts NULL. */
void NgNativeProvidersDestroy(TNgNativeProviders *state);
/** @brief Refresh due providers on the background worker.
 * @param state Worker-owned provider schedule.
 * @param directory Absolute receiver profile path.
 * @param mode Active receiver start mode.
 * @param timeOnly Nonzero to poll SNTP alone during the initial UTC pass.
 * @param stop Atomic cancellation flag, retained until the worker joins.
 * @param cache Worker-owned import cache.
 * @param publish Optional callback after a provider updates the import cache.
 * @param context Borrowed callback context.
 * @return Nonzero if at least one orbit was added or updated.
 */
int NgNativeProvidersPoll(TNgNativeProviders *state, const char *directory, TNgStartMode mode,
                          TNgAtomicInt *stop, TNgAssistance *cache, int timeOnly,
                          TNgAssistancePublish publish, void *context);
/** @brief Import supported broadcast orbit and clock records from NUL-terminated RINEX.
 * @param cache Worker-owned destination.
 * @param input Borrowed RINEX text.
 * @param now Current Unix UTC in seconds.
 * @param gpsUtc GPS minus UTC in seconds.
 * @return Number of changed records, or -1 for an invalid RINEX header.
 */
int NgAssistanceImportRinex(TNgAssistance *cache, const char *input, double now, int gpsUtc);
/** @brief Merge one validated imported record. Bank is zero-based, PRN is one-based. */
int NgAssistanceMergeImport(TNgAssistance *cache, unsigned bank, unsigned prn,
                            const TNgAssistRecord *record);
/** @brief Import supported broadcasts from a complete bounded RTCM stream buffer.
 * @param cache Worker-owned orbit destination.
 * @param data Borrowed byte stream, which may contain a partial final frame.
 * @param length Stream length in bytes.
 * @param now Current Unix UTC in seconds.
 * @param gpsUtc GPS minus UTC in seconds.
 * @param maxAge Maximum orbit and clock age in seconds.
 * @param validFrames Receives the number of frames with valid framing and CRC.
 * @return Number of merged orbit updates.
 */
int NgAssistanceImportRtcm(TNgAssistance *cache, const unsigned char *data, size_t length,
                           double now, int gpsUtc, double maxAge, unsigned *validFrames);
/** @brief Measure a coarse UTC offset using a configured SNTP server.
 * @param host Non-empty hostname or numeric address.
 * @param port UDP server port.
 * @param timeout Transfer deadline in seconds.
 * @param interval Configured poll cadence in seconds, used for reference expiry.
 * @param stop Atomic cancellation flag, observed during UDP polling.
 * @param clock Receives a validated time reference on success.
 * @return Nonzero on success.
 */
int NgAssistanceSntp(const char *host, unsigned port, double timeout, double interval,
                     TNgAtomicInt *stop, TNgAssistTime *clock);
#endif
