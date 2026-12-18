/** @file test_rtl2832u_usb.c @brief Exercise ownership and USB error propagation without a radio. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/rtl2832u_rx.h"
#include <stdlib.h>
#include <string.h>

static unsigned opened;           /**< Open attempts. */
static unsigned claimed;          /**< Interface claim attempts. */
static unsigned released;         /**< Interface release attempts. */
static unsigned closed;           /**< Handle disposal count. */
static int openResult;            /**< Injected open status. */
static int claimResult;           /**< Injected interface claim status. */
static int releaseResult;         /**< Injected release status. */
static unsigned char deviceToken; /**< Identity only, never dereferenced through libusb. */
static unsigned char handleToken; /**< Identity only, never dereferenced through libusb. */

static int tunerIdentity = -1;  /**< Fake ID for the composed bring-up test. */
static unsigned powerOffWrites; /**< Power-off commands issued during rollback. */
static unsigned candidates;     /**< Number of matching devices in the fixture listing. */
static int listError;           /**< Optional enumeration error. */
#ifdef NGENE_TEST_RTLSDR_DIRECT
static unsigned fifoStarts;        /**< Requests that release the FIFO to start streaming. */
static uint8_t tunerRegisters[32]; /**< Physical register addresses written by the adapter. */
static uint8_t demodIf[3];         /**< Demodulator NCO word in wire order. */
static uint8_t tunerStatus = 0x44; /**< Wire encoding of fine VCO and IF calibration code. */
static uint8_t gpio[5];            /**< GPIO register offsets relative to 0x3000. */

#if defined(_WIN32) && LIBUSB_API_VERSION >= 0x0100010C
/** @brief The fake device uses the portable bulk path. */
int LIBUSB_CALL libusb_endpoint_supports_raw_io(libusb_device_handle *handle, uint8_t endpoint)
{
    (void)handle;
    (void)endpoint;
    return 0;
}
#endif
#endif

/** @brief Keep USB error formatting deterministic without linking the fixture to real I/O. */
const char *LIBUSB_CALL libusb_error_name(int code)
{
    (void)code;
    return "mock libusb status";
}

/** @brief Return the requested number of devices with the same USB serial. */
ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *usb, libusb_device ***devices)
{
    static libusb_device *list[2];
    (void)usb;
    list[0] = (libusb_device *)(void *)&deviceToken;
    list[1] = list[0];
    *devices = list;
    return listError ? listError : (ssize_t)candidates;
}

/** @brief The fake list has static storage. */
void LIBUSB_CALL libusb_free_device_list(libusb_device **devices, int unref)
{
    (void)devices;
    (void)unref;
}

/** @brief Expose a reference RTL2832U USB identity. */
int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *device,
                                             struct libusb_device_descriptor *descriptor)
{
    if (device != (libusb_device *)(void *)&deviceToken) {
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    *descriptor = (struct libusb_device_descriptor){0};
    descriptor->idVendor = 0x0bda;
    descriptor->idProduct = 0x2838;
    descriptor->iSerialNumber = 1;
    return LIBUSB_SUCCESS;
}

/** @brief Return a one-byte serial without relying on a terminator. */
int LIBUSB_CALL libusb_get_string_descriptor_ascii(libusb_device_handle *handle, uint8_t index,
                                                   unsigned char *data, int length)
{
    if (handle != (libusb_device_handle *)(void *)&handleToken || index != 1 || length < 1) {
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    data[0] = 'A';
    return 1;
}

/** @brief Return a fake handle only for the selected device. */
int LIBUSB_CALL libusb_open(libusb_device *device, libusb_device_handle **handle)
{
    ++opened;
    if (device != (libusb_device *)(void *)&deviceToken) {
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    if (openResult == 0) {
        *handle = (libusb_device_handle *)(void *)&handleToken;
    }
    return openResult;
}

/** @brief Confirm the wrapper returns the exact claim error. */
int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *handle, int interfaceNumber)
{
    ++claimed;
    return handle == (libusb_device_handle *)(void *)&handleToken && interfaceNumber == 0
               ? claimResult
               : LIBUSB_ERROR_INVALID_PARAM;
}

/** @brief Confirm the wrapper releases only interface zero. */
int LIBUSB_CALL libusb_release_interface(libusb_device_handle *handle, int interfaceNumber)
{
    ++released;
    return handle == (libusb_device_handle *)(void *)&handleToken && interfaceNumber == 0
               ? releaseResult
               : LIBUSB_ERROR_INVALID_PARAM;
}

/** @brief Count disposal of the fake handle. */
void LIBUSB_CALL libusb_close(libusb_device_handle *handle)
{
    if (handle == (libusb_device_handle *)(void *)&handleToken) {
        ++closed;
    }
}

/** @brief Check the borrowed pipe forwards control fields and its timeout. */
int LIBUSB_CALL libusb_control_transfer(libusb_device_handle *handle, uint8_t direction,
                                        uint8_t request, uint16_t value, uint16_t index,
                                        unsigned char *data, uint16_t length, unsigned int timeout)
{
    if (tunerIdentity >= 0 && handle == (libusb_device_handle *)(void *)&handleToken &&
        request == 0 && timeout == 250) {
        if (direction == 0xc0 && index == 0x600 && value == 0x34 && length == 1) {
            *data = (unsigned char)tunerIdentity;
        }
#ifdef NGENE_TEST_RTLSDR_DIRECT
        if (direction == 0xc0 && index == 0x600 && value == 0x34 && length == 5) {
            memset(data, 0, length);
            data[2] = 0x02;        /* PLL lock in reverse wire bit order. */
            data[4] = tunerStatus; /* Fine VCO value 2 and filter code 2. */
        } else if (direction == 0x40 && index == 0x610 && value == 0x34 && length > 1 &&
                   data[0] + length - 1 <= (int)sizeof(tunerRegisters)) {
            memcpy(tunerRegisters + data[0], data + 1, (size_t)length - 1);
        } else if (direction == 0x40 && index == 0x11 && value >= 0x1920 && value <= 0x1b20 &&
                   length == 1) {
            demodIf[(value >> 8) - 0x19] = data[0];
        } else if (value >= 0x3001 && value <= 0x3004 && length == 1) {
            if (direction == 0xc0 && index == 0x200) {
                data[0] = gpio[value - 0x3000];
            } else if (direction == 0x40 && index == 0x210) {
                gpio[value - 0x3000] = data[0];
            }
        } else if (direction == 0x40 && index == 0x110 && value == 0x2148 && length == 2 &&
                   data[0] == 0 && data[1] == 0) {
            ++fifoStarts;
        }
#endif
        if (direction == 0x40 && index == 0x210 && value == 0x3000 && length == 1 &&
            *data == 0x20) {
            ++powerOffWrites;
        }
        return length;
    }
    if (handle != (libusb_device_handle *)(void *)&handleToken || direction != 0xc0 ||
        request != 0 || value != 0x34 || index != 0x600 || length != 1 || timeout != 250) {
        return LIBUSB_ERROR_INVALID_PARAM;
    }
    *data = 0x69;
    return length;
}

/** @brief Verify exact serial matching, ambiguity handling and selection before claim. */
static int TestSelection(void)
{
    libusb_device_handle *handle = NULL;
    char serial[128];
    unsigned previousClaims = claimed;
    unsigned previousCloses = closed;
    candidates = 2;
    if (NgRtl2832uUsbSelect(NULL, "A", &handle, serial) != LIBUSB_ERROR_BUSY || handle ||
        claimed != previousClaims || closed != previousCloses + 2) {
        return 1;
    }
    candidates = 1;
    if (NgRtl2832uUsbSelect(NULL, "AB", &handle, serial) != LIBUSB_ERROR_NOT_FOUND || handle ||
        claimed != previousClaims || closed != previousCloses + 3) {
        return 1;
    }
    listError = LIBUSB_ERROR_IO;
    if (NgRtl2832uUsbSelect(NULL, "", &handle, serial) != LIBUSB_ERROR_IO || handle) {
        return 1;
    }
    listError = 0;
    if (NgRtl2832uUsbSelect(NULL, "A", &handle, serial) != LIBUSB_SUCCESS || !handle ||
        claimed != previousClaims + 1 || strcmp(serial, "A") != 0) {
        return 1;
    }
    return NgRtl2832uUsbClose(handle) == LIBUSB_ERROR_NO_DEVICE && closed == previousCloses + 4 ? 0
                                                                                                : 1;
}

static struct libusb_transfer *bulkSlots[2]; /**< Two initial requests in submission order. */
static size_t bulkSubmissions;               /**< Includes slot recycling. */
static unsigned bulkEvents;                  /**< Event-pump dispatch count. */
static unsigned bulkFreed;                   /**< Requests released after cancellation. */
static unsigned bulkCancelled;               /**< Requests awaiting cancellation callbacks. */
static int bulkFailure;                      /**< 1 for disconnect, 2 for an odd completion. */
static TNgAtomicInt bulkStop;                /**< Stop after both payloads have been copied. */

/** @brief Allocate one mock transfer without isochronous packets. */
struct libusb_transfer *LIBUSB_CALL libusb_alloc_transfer(int isoPackets)
{
    return isoPackets == 0 ? calloc(1, sizeof(struct libusb_transfer)) : NULL;
}

/** @brief Count final release of each request. */
void LIBUSB_CALL libusb_free_transfer(struct libusb_transfer *transfer)
{
    if (transfer) {
        ++bulkFreed;
        free(transfer);
    }
}

/** @brief Keep the initial order available for controlled out-of-order completions. */
int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer *transfer)
{
    if (bulkSubmissions < 2) {
        bulkSlots[bulkSubmissions] = transfer;
    }
    ++bulkSubmissions;
    return LIBUSB_SUCCESS;
}

/** @brief Queue cancellation callbacks for the next event dispatch. */
int LIBUSB_CALL libusb_cancel_transfer(struct libusb_transfer *transfer)
{
    transfer->status = LIBUSB_TRANSFER_CANCELLED;
    ++bulkCancelled;
    return LIBUSB_SUCCESS;
}

/** @brief Complete the later request first, then deliver cancellation callbacks. */
int LIBUSB_CALL libusb_handle_events_timeout(libusb_context *usb, struct timeval *timeout)
{
    (void)usb;
    (void)timeout;
    if (bulkEvents < 2 && bulkCancelled == 0) {
        struct libusb_transfer *transfer = bulkSlots[1 - bulkEvents];
        memset(transfer->buffer, bulkEvents == 0 ? 0x22 : 0x11, 4);
        transfer->status = bulkFailure == 1 ? LIBUSB_TRANSFER_NO_DEVICE : LIBUSB_TRANSFER_COMPLETED;
        transfer->actual_length = bulkFailure == 2 && bulkEvents == 1 ? 3 : 4;
        transfer->callback(transfer);
        if (++bulkEvents == 2) {
            NgAtomicSet(&bulkStop, 1);
        }
    } else if (bulkCancelled != 0) {
        for (size_t index = 0; index < 2; ++index) {
            if (bulkSlots[index]->status == LIBUSB_TRANSFER_CANCELLED) {
                bulkSlots[index]->callback(bulkSlots[index]);
            }
        }
    } else {
        NgSleepMs(1);
    }
    return LIBUSB_SUCCESS;
}

/** @brief Verify CU8 ordering, ownership and successful bounded stop with short payloads. */
static int TestBulk(libusb_device_handle *handle, int disconnect)
{
    TNgConfig config;
    TNgIngress ingress = {0};
    TNgError error = {{0}};
    bulkFailure = disconnect;
    bulkSubmissions = 0;
    bulkEvents = 0;
    bulkFreed = 0;
    bulkCancelled = 0;
    NgAtomicSet(&bulkStop, 0);
    NgConfigDefaults(&config);
    config.rtlTransferCount = 2;
    config.rtlTransferBytes = 512;
    config.windowSamples = 2;
    config.ingressBlocks = 4;
    if (NgIngressInit(&ingress, &config, NG_FORMAT_CU8, &error) != NG_OK) {
        return 1;
    }
    int result = NgRtl2832uReceive(NULL, handle, &ingress, &bulkStop, &error);
    if (disconnect) {
        TNgFrontendStats stats = {0};
        NgIngressSnapshot(&ingress, 1, &stats);
        int failed = result != NG_ERROR || bulkSubmissions != 2 ||
                     bulkCancelled != (disconnect == 1 ? 1u : 0u) || bulkFreed != 2 ||
                     stats.transportErrors != 1 || stats.receivedSamples != 0;
        NgIngressDestroy(&ingress);
        return failed;
    }
    int failed = result != NG_OK || bulkSubmissions != 4 || bulkCancelled != 2 || bulkFreed != 2;
    for (size_t index = 0; index < 2; ++index) {
        TNgIqView view = {0};
        if (NgRingAcquire(ingress.ring, &view, 0) != NG_OK) {
            failed = 1;
            break;
        }
        const unsigned char *payload = (const unsigned char *)(const void *)view.samples;
        failed |= view.format != NG_FORMAT_CU8 || view.meta.count != 2 ||
                  view.meta.firstSample != 2 * index || payload[0] != (index ? 0x22 : 0x11);
        NgRingRelease(ingress.ring);
    }
    NgIngressDestroy(&ingress);
    return failed;
}

#ifdef NGENE_TEST_RTLSDR_DIRECT
/** @brief Start the production frontend using mocked USB and verify native and common contracts. */
static int TestDirect(int disconnect)
{
    TNgConfig config;
    TNgError error = {{0}};
    TNgFrontend frontend = {0};
    TNgFrontendCaps caps = {0};
    NgConfigDefaults(&config);
    config.frontend = NG_FRONTEND_RTLSDR;
    config.sampleRateHz = 2400000;
    config.centerFrequencyHz = UINT64_C(1575420000);
    config.signalFrequencyHz = config.centerFrequencyHz;
    config.rtlTransferCount = 2;
    config.rtlTransferBytes = 512;
    config.rtlAutoGain = 0;
    config.rtlGainTenthsDb = 197;
    config.rtlBiasTee = 1;
    strcpy(config.serial, "A");
    releaseResult = LIBUSB_SUCCESS;
    candidates = 1;
    tunerIdentity = 0x69;
    bulkSubmissions = 0;
    bulkEvents = 0;
    bulkCancelled = 0;
    bulkFreed = 0;
    bulkFailure = disconnect;
    fifoStarts = 0;
    gpio[1] = 0xaa;
    gpio[3] = 0xf0;
    gpio[4] = 0x55;
    config.rtlGainTenthsDb = 198;
    int failed = NgFrontendOpen(&config, &frontend, &error) != NG_ERROR ||
                 strstr(error.message, "discrete") == NULL || fifoStarts != 0;
    NgFrontendDestroy(&frontend);
    config.rtlGainTenthsDb = 197;
    const unsigned releasesBeforeFailure = released;
    const unsigned powerOffBeforeFailure = powerOffWrites;
    tunerStatus = 0x04;
    failed |= NgFrontendOpen(&config, &frontend, &error) != NG_ERROR ||
              strstr(error.message, "filter calibration") == NULL || fifoStarts != 0 ||
              released != releasesBeforeFailure + 1 || powerOffWrites != powerOffBeforeFailure + 1;
    NgFrontendDestroy(&frontend);
    tunerStatus = 0x44;
    if (NgFrontendCapabilities(&config, &caps, &error) != NG_OK ||
        caps.gainPolicy != NG_GAIN_POLICY_RTL_R82XX || caps.tunerGainCount != 29 ||
        strcmp(caps.deviceSerial, "A") != 0 ||
        NgFrontendOpen(&config, &frontend, &error) != NG_OK) {
        fprintf(stderr, "Direct RTL-SDR open/capabilities: %s\n", error.message);
        return 1;
    }
    /* 2.4 MS/s selects nominal 2.43 MHz analog bandwidth and 1.815 MHz tuner IF.
     * Manual 19.7 dB uses LNA step 6 and mixer step 5. */
    failed |= fifoStarts != 0 || tunerRegisters[0x0b] != 0x8f || tunerRegisters[0x05] != 0x16 ||
              (tunerRegisters[0x07] & 0x1f) != 5 || demodIf[0] != 0x3b || demodIf[1] != 0xf7 ||
              demodIf[2] != 0x78 || gpio[1] != 0xab || gpio[3] != 0xf1 || gpio[4] != 0x54 ||
              frontend.info.sampleRateHz != 2400000 || frontend.info.digitalIfHz != 0 ||
              frontend.info.nativeFormat != NG_FORMAT_CU8 || frontend.info.format != NG_FORMAT_CI8;
    if (frontend.ops->start(frontend.context, &error) != NG_OK) {
        fprintf(stderr, "Direct RTL-SDR start: %s\n", error.message);
        NgFrontendDestroy(&frontend);
        return 1;
    }
    for (size_t index = 0; index < (disconnect ? 1u : 2u); ++index) {
        TNgIqView view = {0};
        int result = frontend.ops->acquire(frontend.context, &view, 1000, &error);
        if (disconnect) {
            failed |= result != NG_ERROR || strstr(error.message, "bulk RX failed") == NULL;
        } else {
            failed |= result != NG_OK;
        }
        if (result == NG_OK) {
            failed |= view.format != NG_FORMAT_CI8 || view.meta.count != 2 ||
                      view.meta.firstSample != 2 * index ||
                      view.samples[0].i != (index ? -94 : -111) ||
                      view.samples[0].q != (index ? -94 : -111);
            frontend.ops->release(frontend.context);
        }
    }
    failed |= frontend.ops->stop(frontend.context, &error) != (disconnect ? NG_ERROR : NG_OK);
    failed |= fifoStarts != 1 || bulkFreed != 2 || gpio[1] != 0xaa;
    NgFrontendDestroy(&frontend);
    if (failed) {
        fprintf(stderr, "Direct RTL-SDR stream or register contract failed: %s\n", error.message);
    }
    return failed;
}
#endif

/** @brief Verify open, claim rollback, borrowed pipe and disconnected release. */
int main(void)
{
    libusb_device *device = (libusb_device *)(void *)&deviceToken;
    libusb_device_handle *handle = NULL;
    openResult = LIBUSB_ERROR_ACCESS;
    if (NgRtl2832uUsbOpen(device, &handle) != LIBUSB_ERROR_ACCESS || handle || claimed || closed) {
        return 1;
    }
    openResult = 0;
    claimResult = LIBUSB_ERROR_BUSY;
    if (NgRtl2832uUsbOpen(device, &handle) != LIBUSB_ERROR_BUSY || handle || claimed != 1 ||
        closed != 1 || released != 0) {
        return 1;
    }
    claimResult = 0;
    if (NgRtl2832uUsbOpen(device, &handle) != 0 || !handle || opened != 3 || claimed != 2) {
        return 1;
    }
    TNgRtl2832u pipe = NgRtl2832uUsb(handle);
    unsigned char identity = 0;
    if (pipe.transfer(pipe.context, 0xc0, 0x34, 0x600, &identity, 1) != 1 || identity != 0x69) {
        return 1;
    }
    tunerIdentity = 0x69;
    if (NgRtl2832uUsbIdentify(handle) != LIBUSB_SUCCESS || powerOffWrites != 0) {
        return 1;
    }
    tunerIdentity = 0x00;
    if (NgRtl2832uUsbIdentify(handle) != LIBUSB_ERROR_NOT_SUPPORTED || powerOffWrites != 1) {
        return 1;
    }
    if (TestBulk(handle, 0) != 0 || TestBulk(handle, 1) != 0 || TestBulk(handle, 2) != 0) {
        return 1;
    }
    releaseResult = LIBUSB_ERROR_NO_DEVICE;
    if (NgRtl2832uUsbClose(handle) != LIBUSB_ERROR_NO_DEVICE || closed != 2 || released != 1 ||
        TestSelection() != 0) {
        return 1;
    }
#ifdef NGENE_TEST_RTLSDR_DIRECT
    return TestDirect(0) || TestDirect(1);
#else
    return 0;
#endif
}
