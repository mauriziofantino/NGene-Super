/** @file rtl2832u_usb.c @brief Bind the RTL2832U control pipe to the shared libusb runtime. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/rtl2832u_usb.h"
#include <string.h>

/** @brief Issue vendor request 0 with a bounded timeout in milliseconds. */
static int Transfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                    unsigned char *data, uint16_t length)
{
    return libusb_control_transfer(context, direction, 0, value, index, data, length, 250);
}

/** @brief Borrow an open device for synchronous demodulator setup. */
TNgRtl2832u NgRtl2832uUsb(libusb_device_handle *handle)
{
    TNgRtl2832u device = {Transfer, handle};
    return device;
}

/** @brief Claim the preselected device without detaching an active kernel driver. */
int NgRtl2832uUsbOpen(libusb_device *selected, libusb_device_handle **handle)
{
    libusb_device_handle *candidate = NULL;
    int result = libusb_open(selected, &candidate);
    if (result != LIBUSB_SUCCESS) {
        return result;
    }
    result = libusb_claim_interface(candidate, 0);
    if (result != LIBUSB_SUCCESS) {
        libusb_close(candidate);
        return result;
    }
    *handle = candidate;
    return LIBUSB_SUCCESS;
}

/** @brief Release the exclusive interface and close even if the device disconnected. */
int NgRtl2832uUsbClose(libusb_device_handle *handle)
{
    int result = libusb_release_interface(handle, 0);
    libusb_close(handle);
    return result;
}

/** @brief Read the serial without truncation. An absent descriptor yields an empty string. */
static int ReadSerial(libusb_device_handle *candidate, uint8_t index, char identity[128])
{
    identity[0] = '\0';
    if (index == 0) {
        return LIBUSB_SUCCESS;
    }
    unsigned char descriptor[256];
    int length =
        libusb_get_string_descriptor_ascii(candidate, index, descriptor, sizeof(descriptor));
    if (length < 0) {
        return length;
    }
    if (length >= 128 || memchr(descriptor, '\0', (size_t)length)) {
        return LIBUSB_ERROR_OVERFLOW;
    }
    memcpy(identity, descriptor, (size_t)length);
    identity[length] = '\0';
    return LIBUSB_SUCCESS;
}

/** @brief Identify the reference USB devices accepted by the direct adapter. */
static int IsReferenceDevice(const struct libusb_device_descriptor *descriptor)
{
    return descriptor->idVendor == 0x0bda &&
           (descriptor->idProduct == 0x2832 || descriptor->idProduct == 0x2838);
}

/** @brief List candidate descriptors without claiming hardware or changing tuner state. */
int NgRtl2832uUsbList(libusb_context *usb, FILE *output)
{
    libusb_device **devices = NULL;
    ssize_t count = libusb_get_device_list(usb, &devices);
    if (count < 0) {
        return (int)count;
    }
    size_t matches = 0;
    int result = LIBUSB_SUCCESS;
    for (ssize_t index = 0; index < count; ++index) {
        struct libusb_device_descriptor descriptor;
        result = libusb_get_device_descriptor(devices[index], &descriptor);
        if (result != LIBUSB_SUCCESS) {
            break;
        }
        if (!IsReferenceDevice(&descriptor)) {
            continue;
        }
        libusb_device_handle *candidate = NULL;
        char identity[128];
        int access = libusb_open(devices[index], &candidate);
        if (access == LIBUSB_SUCCESS) {
            access = ReadSerial(candidate, descriptor.iSerialNumber, identity);
            libusb_close(candidate);
        }
        const char *serial = access == LIBUSB_SUCCESS ? identity : libusb_error_name(access);
        fprintf(output, "%zu %04x:%04x serial=%s\n", matches++, (unsigned)descriptor.idVendor,
                (unsigned)descriptor.idProduct, serial);
    }
    libusb_free_device_list(devices, 1);
    fprintf(output, "RTL-SDR USB candidates=%zu\n", matches);
    return ferror(output) ? LIBUSB_ERROR_IO : result;
}

/** @brief Select one Realtek RTL2832U reference identity without opening unrelated devices. */
int NgRtl2832uUsbSelect(libusb_context *usb, const char *serial, libusb_device_handle **handle,
                        char selectedSerial[128])
{
    libusb_device **devices = NULL;
    ssize_t count = libusb_get_device_list(usb, &devices);
    if (count < 0) {
        return (int)count;
    }

    libusb_device_handle *selected = NULL;
    char identity[128];
    char matchIdentity[128];
    int result = LIBUSB_SUCCESS;
    for (ssize_t index = 0; index < count; ++index) {
        struct libusb_device_descriptor descriptor;
        result = libusb_get_device_descriptor(devices[index], &descriptor);
        if (result != LIBUSB_SUCCESS) {
            break;
        }
        if (!IsReferenceDevice(&descriptor)) {
            continue;
        }
        libusb_device_handle *candidate = NULL;
        result = libusb_open(devices[index], &candidate);
        if (result != LIBUSB_SUCCESS) {
            break;
        }
        result = ReadSerial(candidate, descriptor.iSerialNumber, identity);
        if (result != LIBUSB_SUCCESS || (*serial && strcmp(identity, serial) != 0)) {
            libusb_close(candidate);
            if (result != LIBUSB_SUCCESS) {
                break;
            }
            continue;
        }
        if (selected) {
            libusb_close(candidate);
            result = LIBUSB_ERROR_BUSY;
            break;
        }
        selected = candidate;
        strcpy(matchIdentity, identity);
    }
    libusb_free_device_list(devices, 1);
    if (result == LIBUSB_SUCCESS) {
        result = selected ? libusb_claim_interface(selected, 0) : LIBUSB_ERROR_NOT_FOUND;
    }
    if (result != LIBUSB_SUCCESS) {
        if (selected) {
            libusb_close(selected);
        }
        return result;
    }
    *handle = selected;
    strcpy(selectedSerial, matchIdentity);
    return LIBUSB_SUCCESS;
}

/** @brief Identify the first supported tuner family while keeping bulk RX disabled. */
int NgRtl2832uUsbIdentify(libusb_device_handle *handle)
{
    TNgRtl2832u device = NgRtl2832uUsb(handle);
    uint8_t identity;
    int result = LIBUSB_ERROR_IO;
    if (NgRtl2832uPowerOn(&device) == 0 && NgRtl2832uInitBaseband(&device) == 0 &&
        NgRtl2832uReadTunerId(&device, 0x34, 0x00, &identity) == 0) {
        result = identity == 0x69 ? LIBUSB_SUCCESS : LIBUSB_ERROR_NOT_SUPPORTED;
    }
    if (result != LIBUSB_SUCCESS) {
        (void)NgRtl2832uPowerOff(&device);
    }
    return result;
}
