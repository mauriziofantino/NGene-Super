/** @file rtl2832u_rx.h @brief Direct USB receive pump for an already configured RTL2832U. */
#ifndef NGENE_RTL2832U_RX_H
#define NGENE_RTL2832U_RX_H

#include "common/frontend/ingress.h"
#include "common/frontend/rtl2832u_usb.h"

/** @brief Pump bulk CU8 into the native ingress until stop or a terminal error.
 * @param usb Private context. This call alone dispatches its events.
 * @param handle Claimed, powered and fully configured device with its FIFO held in reset.
 * @param ingress Initialized CU8 ring, closed by the owner after this call returns.
 * @param stop Atomic stop flag set by the session owner. It remains valid until return.
 * @param error Optional diagnostic.
 * @return NG_OK on requested stop or NG_ERROR on transport/ingress failure.
 * @details The owner must power off and close the handle after return.
 */
int NgRtl2832uReceive(libusb_context *usb, libusb_device_handle *handle, TNgIngress *ingress,
                      TNgAtomicInt *stop, TNgError *error);

#endif
