/** @file rtl_r820t.h @brief Rafael R820T configuration for direct RTL2832U RX. */
#ifndef NGENE_RTL_R820T_H
#define NGENE_RTL_R820T_H

#include "common/frontend/rtl2832u_control.h"
#include "ngene/frontend.h"

/** @brief Populate the R820T gain list and nominal hardware bounds after tuner identification.
 * @param caps Writable capabilities with the caller's device serial already set.
 */
void NgR820tCapabilities(TNgFrontendCaps *caps);

/** @brief Validate the R820T subset of a receiver profile without accessing hardware.
 * @param config Borrowed RTL-SDR profile.
 * @param error Optional diagnostic.
 * @return NG_OK if the requested tuning, gain and clock are representable, or NG_ERROR.
 */
int NgR820tValidate(const TNgConfig *config, TNgError *error);

/** @brief Calibrate and configure the reference 28.8 MHz R820T design before bulk RX.
 * @param device Powered RTL2832U with confirmed R820T at address 0x34.
 * @param config Validated receiver profile.
 * @param actualRateHz Receives the applied nominal rate in pairs/s, rounded down as in the SDK.
 * @param error Optional diagnostic. Any failure requires power-down and fresh initialization.
 * @return NG_OK when the tuner locks and the complete configuration is applied, or NG_ERROR.
 */
int NgR820tConfigure(const TNgRtl2832u *device, const TNgConfig *config, uint32_t *actualRateHz,
                     TNgError *error);

/** @brief Put an addressed R820T into standby before demodulator power-down.
 * @param device Powered RTL2832U with confirmed R820T and no active bulk requests.
 * @return Zero on success, or -1 on a failed tuner transaction.
 */
int NgR820tStandby(const TNgRtl2832u *device);

#endif
