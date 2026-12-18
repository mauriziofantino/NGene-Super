/** @file rtl2832u_probe.c @brief Exercise direct device selection and tuner identification. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/rtl2832u_usb.h"
#include <stdio.h>

/** @brief Identify one RTL2832U while keeping bulk RX disabled. */
int main(int argc, char **argv)
{
    if (argc > 2) {
        fputs("Usage: ngene_rtl2832u_probe [exact USB serial]\n", stderr);
        return 2;
    }
    libusb_context *usb = NULL;
    int result = libusb_init(&usb);
    if (result != LIBUSB_SUCCESS) {
        fprintf(stderr, "Initialize libusb: %s\n", libusb_error_name(result));
        return 1;
    }
    libusb_device_handle *handle = NULL;
    char serial[128];
    result = NgRtl2832uUsbSelect(usb, argc == 2 ? argv[1] : "", &handle, serial);
    if (result != LIBUSB_SUCCESS) {
        fprintf(stderr, "Select RTL2832U: %s\n", libusb_error_name(result));
        libusb_exit(usb);
        return 1;
    }
    result = NgRtl2832uUsbIdentify(handle);
    if (result == LIBUSB_SUCCESS) {
        TNgRtl2832u device = NgRtl2832uUsb(handle);
        puts("RTL2832U: R82xx response at I2C address 0x34, ID 0x69.");
        uint8_t shadow[27];
        if (NgRtl2832uInitR820Registers(&device, shadow) != 0 ||
            NgRtl2832uSetLowIf(&device, 28800000, 3570000) != 0) {
            fputs("R820T register setup did not complete.\n", stderr);
            result = LIBUSB_ERROR_IO;
        } else {
            puts("R820T initial register image and reference low IF applied.");
        }
        if (NgRtl2832uPowerOff(&device) != 0) {
            fputs("RTL2832U power-off did not complete.\n", stderr);
            result = LIBUSB_ERROR_IO;
        }
    } else {
        fprintf(stderr, "Identify RTL2832U tuner: %s\n", libusb_error_name(result));
    }
    int closeResult = NgRtl2832uUsbClose(handle);
    if (closeResult != LIBUSB_SUCCESS) {
        fprintf(stderr, "Release RTL2832U: %s\n", libusb_error_name(closeResult));
    }
    libusb_exit(usb);
    return result == LIBUSB_SUCCESS && closeResult == LIBUSB_SUCCESS ? 0 : 1;
}
