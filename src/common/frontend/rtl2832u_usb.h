/** @file rtl2832u_usb.h @brief Private libusb binding for RTL2832U setup. */
#ifndef NGENE_RTL2832U_USB_H
#define NGENE_RTL2832U_USB_H

#include "common/frontend/rtl2832u_control.h"
#include <libusb.h>
#include <stdio.h>

/** @brief Bind a live, exclusively claimed USB handle to a serialized control pipe.
 * @param handle Borrowed handle that must outlive the returned pipe and all requests.
 * @return Control pipe ready for synchronous vendor requests.
 */
TNgRtl2832u NgRtl2832uUsb(libusb_device_handle *handle);

/** @brief Open and claim interface 0 on an already identified RTL2832U device.
 * @param selected Borrowed libusb device reference, selected by the caller.
 * @param handle Receives the owned handle only on success.
 * @return LIBUSB_SUCCESS or the exact negative libusb error.
 */
int NgRtl2832uUsbOpen(libusb_device *selected, libusb_device_handle **handle);

/** @brief Release the interface and close an owned handle.
 * @param handle Open device. The owner must first stop and retire all USB transfers.
 * @return Interface release status. The handle is invalid after this call.
 */
int NgRtl2832uUsbClose(libusb_device_handle *handle);

/** @brief Claim a single matching Realtek 0bda:2832 or 0bda:2838 interface.
 * @param usb Borrowed context retained until the returned handle is closed.
 * @param serial Exact serial or an empty string requiring exactly one candidate.
 * @param handle Receives the owned handle only on success.
 * @param selectedSerial Receives the selected device serial on success.
 * @return LIBUSB_SUCCESS, LIBUSB_ERROR_BUSY on ambiguity, or a negative USB error.
 */
int NgRtl2832uUsbSelect(libusb_context *usb, const char *serial, libusb_device_handle **handle,
                        char selectedSerial[128]);

/** @brief Enumerate reference USB candidates without claiming any interface.
 * @param usb Borrowed libusb context.
 * @param output Writable text stream for descriptor identities and access errors.
 * @return LIBUSB_SUCCESS or a negative USB or output error.
 */
int NgRtl2832uUsbList(libusb_context *usb, FILE *output);

/** @brief Power up and check the R82xx ID at I2C address 0x34 with bulk RX disabled.
 * @param handle Exclusive device handle. The caller powers it down before close on success.
 * @return LIBUSB_SUCCESS for ID 0x69, or a negative error after attempted power-off.
 */
int NgRtl2832uUsbIdentify(libusb_device_handle *handle);

#endif
