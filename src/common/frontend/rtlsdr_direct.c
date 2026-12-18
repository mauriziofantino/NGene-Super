/** @file rtlsdr_direct.c @brief RTL2832U/R820T CU8 frontend using a private libusb context. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/rtl2832u_rx.h"
#include "common/frontend/rtl_r820t.h"
#include "common/frontend/rtlsdr_adapter.h"
#include "ngene/limits.h"
#include <stdlib.h>
#include <string.h>

/** @brief Owned radio, dispatcher and CU8 queue for one receiver run. */
typedef struct {
    libusb_context *usb;          /**< Private context, serviced only by the RX thread. */
    libusb_device_handle *handle; /**< Exclusively claimed interface zero. */
    TNgIngress ingress;           /**< Native CU8 queue with immutable reader leases. */
    TNgThread thread;             /**< Dispatcher, joined before power-down. */
    TNgAtomicInt stopping;        /**< Stop request from the reader. */
    TNgAtomicInt finished;        /**< Publishes the worker's terminal status. */
    TNgError rxError;             /**< Written by the worker before closing ingress. */
    int result;                   /**< Terminal RX result, read after finished or join. */
    int powered;                  /**< Power-on and tuner identification completed. */
    int configuredTuner;          /**< Tuner register programming may need cleanup. */
    int configuredBias;           /**< GPIO0 may have been written. */
    int workerStarted;            /**< Join still required. */
    int used;                     /**< The closed ingress cannot be restarted. */
    char serial[128];             /**< Copied USB descriptor, also used in stream metadata. */
} TNgRtlsdrDirect;

/** @brief Retire the radio after the dispatcher and all cancellation callbacks have finished. */
static int CloseDevice(TNgRtlsdrDirect *source)
{
    if (!source->handle) {
        return NG_OK;
    }
    int failed = 0;
    TNgRtl2832u pipe = NgRtl2832uUsb(source->handle);
    if (source->configuredBias && NgRtl2832uSetBiasTee(&pipe, 0) != 0) {
        failed = 1;
    }
    if (source->configuredTuner && NgR820tStandby(&pipe) != 0) {
        failed = 1;
    }
    if (source->powered && NgRtl2832uPowerOff(&pipe) != 0) {
        failed = 1;
    }
    int release = NgRtl2832uUsbClose(source->handle);
    source->handle = NULL;
    return failed || release != LIBUSB_SUCCESS ? NG_ERROR : NG_OK;
}

/** @brief Close the ring only after the terminal status has been published. */
static void Receive(void *context)
{
    TNgRtlsdrDirect *source = context;
    source->result = NgRtl2832uReceive(source->usb, source->handle, &source->ingress,
                                       &source->stopping, &source->rxError);
    NgAtomicSet(&source->finished, 1);
    NgRingClose(source->ingress.ring);
}

/** @brief Start the single dispatcher after all control transfers have succeeded. */
static int Start(void *context, TNgError *error)
{
    TNgRtlsdrDirect *source = context;
    if (source->used || !source->handle) {
        return NgFail(error, "RTL2832U source supports one receive run");
    }
    source->used = 1;
    if (NgThreadStart(&source->thread, Receive, source) != 0) {
        return NgFail(error, "Cannot start RTL2832U USB worker");
    }
    source->workerStarted = 1;
    return NG_OK;
}

/** @brief Borrow an immutable native block and surface an error after producer shutdown. */
static int Acquire(void *context, TNgIqView *view, unsigned timeoutMs, TNgError *error)
{
    TNgRtlsdrDirect *source = context;
    if (NgAtomicGet(&source->finished) && source->result != NG_OK) {
        return NgFail(error, "%s", source->rxError.message);
    }
    int result = NgRingAcquire(source->ingress.ring, view, timeoutMs);
    if (result != NG_OK && NgAtomicGet(&source->finished) && source->result != NG_OK) {
        return NgFail(error, "%s", source->rxError.message);
    }
    return result;
}

/** @brief Return the current lease to the producer-facing ring. */
static void Release(void *context)
{
    TNgRtlsdrDirect *source = context;
    NgRingRelease(source->ingress.ring);
}

/** @brief Request stop, wait for libusb ownership to end and release the hardware. */
static int Stop(void *context, TNgError *error)
{
    TNgRtlsdrDirect *source = context;
    NgAtomicSet(&source->stopping, 1);
    if (source->workerStarted) {
        NgThreadJoin(source->thread);
        source->workerStarted = 0;
    }
    NgRingClose(source->ingress.ring);
    int powerResult = CloseDevice(source);
    if (source->result != NG_OK) {
        return NgFail(error, "%s", source->rxError.message);
    }
    return powerResult == NG_OK ? NG_OK : NgFail(error, "RTL2832U USB shutdown failed");
}

/** @brief Snapshot host-side delivery and queue occupancy. */
static void Stats(void *context, TNgFrontendStats *stats)
{
    TNgRtlsdrDirect *source = context;
    NgIngressSnapshot(&source->ingress, !source->workerStarted, stats);
}

/** @brief Release the stopped or partially opened session. */
static void Destroy(void *context)
{
    TNgRtlsdrDirect *source = context;
    if (source->ingress.ring) {
        (void)Stop(source, NULL);
        NgIngressDestroy(&source->ingress);
    } else {
        (void)CloseDevice(source);
    }
    if (source->usb) {
        libusb_exit(source->usb);
    }
    free(source);
}

/** @brief Select one device, claim it and identify its tuner before RF configuration. */
static int OpenDevice(TNgRtlsdrDirect *source, const char *serial, TNgError *error)
{
    int result = libusb_init(&source->usb);
    if (result != LIBUSB_SUCCESS) {
        return NgFail(error, "Cannot initialize RTL2832U libusb: %s", libusb_error_name(result));
    }
    result = NgRtl2832uUsbSelect(source->usb, serial, &source->handle, source->serial);
    if (result != LIBUSB_SUCCESS) {
        return NgFail(error, "Cannot select one RTL2832U USB device (exact serial): %s",
                      libusb_error_name(result));
    }
    result = NgRtl2832uUsbIdentify(source->handle);
    if (result != LIBUSB_SUCCESS) {
        return NgFail(error, "RTL2832U direct RX requires an R820T tuner at I2C 0x34: %s",
                      libusb_error_name(result));
    }
    source->powered = 1;
    return NG_OK;
}

/** @brief Enable concurrent WinUSB reads with the same geometry checks as the patched SDK. */
static int PrepareEndpoint(TNgRtlsdrDirect *source, TNgError *error)
{
#if defined(_WIN32) && LIBUSB_API_VERSION >= 0x0100010C
    const unsigned char endpoint = 0x81;
    if (libusb_endpoint_supports_raw_io(source->handle, endpoint) == 1) {
        const int maximum = libusb_get_max_raw_io_transfer_size(source->handle, endpoint);
        const int packet = libusb_get_max_packet_size(libusb_get_device(source->handle), endpoint);
        const uint32_t bytes = source->ingress.config.rtlTransferBytes
                                   ? source->ingress.config.rtlTransferBytes
                                   : NG_RTL_TRANSFER_DEFAULT_BYTES;
        if (maximum <= 0 || packet <= 0 || bytes > (uint32_t)maximum ||
            bytes % (uint32_t)packet != 0 ||
            libusb_endpoint_set_raw_io(source->handle, endpoint, 1) != 0) {
            return NgFail(error, "Cannot enable WinUSB RAW_IO for RTL2832U transfer geometry");
        }
    }
#else
    (void)source;
    (void)error;
#endif
    return NG_OK;
}

/** @brief Open the reference R820T and publish a CU8 stream descriptor. */
int NgRtlsdrOpen(const TNgConfig *config, TNgFrontend *frontend, TNgError *error)
{
    static const TNgFrontendOps ops = {Start, Acquire, Release, Stop, Stats, Destroy};
    if (NgR820tValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    TNgRtlsdrDirect *source = calloc(1, sizeof(*source));
    if (!source) {
        return NgFail(error, "Cannot allocate RTL2832U source");
    }
    if (NgIngressInit(&source->ingress, config, NG_FORMAT_CU8, error) != NG_OK ||
        OpenDevice(source, config->serial, error) != NG_OK ||
        PrepareEndpoint(source, error) != NG_OK) {
        Destroy(source);
        return NG_ERROR;
    }
    TNgRtl2832u pipe = NgRtl2832uUsb(source->handle);
    uint32_t rateHz;
    source->configuredTuner = 1;
    if (NgR820tConfigure(&pipe, config, &rateHz, error) != NG_OK) {
        Destroy(source);
        return NG_ERROR;
    }
    source->configuredBias = 1;
    if (NgRtl2832uSetBiasTee(&pipe, config->rtlBiasTee) != 0) {
        Destroy(source);
        return NgFail(error, "RTL2832U bias tee GPIO setup failed");
    }

    source->ingress.config.sampleRateHz = rateHz;
    frontend->context = source;
    frontend->ops = &ops;
    frontend->info.sampleRateHz = rateHz;
    frontend->info.centerFrequencyHz = config->centerFrequencyHz;
    frontend->info.signalFrequencyHz =
        config->signalFrequencyHz ? config->signalFrequencyHz : config->centerFrequencyHz;
    frontend->info.digitalIfHz =
        (int64_t)frontend->info.signalFrequencyHz - (int64_t)frontend->info.centerFrequencyHz;
    frontend->info.bandwidthHz = config->bandwidthHz;
    frontend->info.format = NG_FORMAT_CU8;
    frontend->info.sourceName = "rtlsdr";
    frontend->info.clockDomain = "device-no-hardware-timestamp";
    frontend->info.deviceIdentifier = source->serial;
    return NG_OK;
}

/** @brief Enumerate reference USB candidates without powering the tuner. */
int NgRtlsdrList(FILE *output, TNgError *error)
{
    if (!output) {
        return NgFail(error, "Missing RTL2832U enumeration output");
    }
    libusb_context *usb = NULL;
    int result = libusb_init(&usb);
    if (result == LIBUSB_SUCCESS) {
        result = NgRtl2832uUsbList(usb, output);
        libusb_exit(usb);
    }
    return result == LIBUSB_SUCCESS
               ? NG_OK
               : NgFail(error, "Cannot enumerate RTL2832U: %s", libusb_error_name(result));
}

/** @brief Identify the tuner on a stopped device and copy its native capability list. */
int NgRtlsdrCapabilities(const TNgConfig *config, TNgFrontendCaps *caps, TNgError *error)
{
    TNgRtlsdrDirect source = {0};
    memset(caps, 0, sizeof(*caps));
    int result = OpenDevice(&source, config->serial, error);
    int closed = CloseDevice(&source);
    if (source.usb) {
        libusb_exit(source.usb);
    }
    if (result != NG_OK) {
        return result;
    }
    if (closed != NG_OK) {
        return NgFail(error, "RTL2832U shutdown failed after querying capabilities");
    }
    strcpy(caps->deviceSerial, source.serial);
    NgR820tCapabilities(caps);
    return NG_OK;
}
