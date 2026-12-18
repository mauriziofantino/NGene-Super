/** @file hackrf_usb.c @brief HackRF One receive transport using libusb directly. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/hackrf_adapter.h"
#include "common/frontend/hackrf_continuity.h"
#include "common/frontend/ingress.h"
#include <inttypes.h>
#include <libusb.h>
#include <stdlib.h>
#include <string.h>

/** @brief Firmware USB ABI subset for receive, from HackRF host tag v2026.01.3. */
enum {
    NG_HACKRF_USB_VENDOR = 0x1d50,
    NG_HACKRF_USB_PRODUCT = 0x6089,
    NG_HACKRF_USB_ENDPOINT_RX = 0x81,
    NG_HACKRF_USB_CONFIG = 1,
    NG_HACKRF_USB_INTERFACE = 0,
    NG_HACKRF_USB_API_OVERRUN = 0x0106,
    NG_HACKRF_USB_MODE = 1,
    NG_HACKRF_USB_RATE = 6,
    NG_HACKRF_USB_FILTER = 7,
    NG_HACKRF_USB_BOARD = 14,
    NG_HACKRF_USB_FREQUENCY = 16,
    NG_HACKRF_USB_AMP = 17,
    NG_HACKRF_USB_LNA = 19,
    NG_HACKRF_USB_VGA = 20,
    NG_HACKRF_USB_BIAS = 23,
    NG_HACKRF_USB_M0 = 41,
    NG_HACKRF_USB_OVERRUN = 43,
    NG_HACKRF_USB_REVISION = 45,
    NG_HACKRF_USB_IDLE = 0,
    NG_HACKRF_USB_RECEIVE = 1,
    NG_HACKRF_USB_TRANSFER_BYTES = 262144,
    NG_HACKRF_USB_EVENTS_US = 20000,
    NG_HACKRF_USB_CONTROL_MS = 250,
    NG_HACKRF_USB_M0_BYTES = 40,
    NG_HACKRF_USB_M0_SHORTFALL_OFFSET = 16,
    NG_HACKRF_USB_M0_ERROR_OFFSET = 36
};

typedef struct TNgHackrfUsb TNgHackrfUsb;

/** @brief One outstanding or completed bulk request owned by the event dispatcher. */
typedef struct {
    struct libusb_transfer *transfer; /**< Preallocated libusb request. */
    TNgHackrfUsb *source; /**< Owner remains live until completion after cancellation. */
    int submitted;        /**< Request still owned by libusb. */
    int complete;         /**< Result held until its turn in submission order. */
} TNgHackrfUsbSlot;

/** @brief Per-device USB and RX state. Event processing belongs to one thread at a time. */
struct TNgHackrfUsb {
    libusb_context *usb;            /**< Private context for this session. */
    libusb_device_handle *device;   /**< Claimed USB interface when receiving. */
    int claimed;                    /**< Interface must be released before closing. */
    uint16_t usbApi;                /**< Firmware USB ABI from the device descriptor. */
    char serial[128];               /**< Owned full device identity. */
    TNgIngress ingress;             /**< Native CI8 handoff, consumed by the common source. */
    TNgHackrfContinuity continuity; /**< Packet repeat detector. */
    TNgHackrfUsbSlot slots[NGENE_HACKRF_USB_QUEUE_DEPTH]; /**< Bulk pool in submission order. */
    unsigned char *payloads; /**< All bulk payload storage, allocated before start. */
    size_t nextSlot;         /**< Oldest submission that has not been consumed. */
    unsigned pending;        /**< Number of callbacks still owed by libusb. */
    TNgThread worker;        /**< Event dispatcher joined before USB resources are released. */
    TNgAtomicInt stopping;   /**< Stop requested by the owning frontend reader. */
    TNgError failure;        /**< Written by the event owner before ingress error publication. */
    double startedAt;        /**< Monotonic time before RX starts. */
    int workerStarted;       /**< Nonzero until the dispatcher has joined. */
    int hasRun;              /**< One-shot ring lifecycle. */
    int armed;               /**< Firmware overrun limit must be reset at stop. */
    int receiving;           /**< An idle command is owed after attempting to start RX. */
    int antennaPower;        /**< Explicit bias-tee request to apply at start. */
    int biasAttempted;       /**< Stop must clear bias after an attempted enable. */
};

/** @brief Encode one firmware word, independently of host endian. */
static void StoreWord(unsigned char *bytes, uint32_t value)
{
    for (unsigned index = 0; index < 4; ++index) {
        bytes[index] = (unsigned char)(value >> (8u * index));
    }
}

/** @brief Decode one little-endian firmware status word. */
static uint32_t LoadWord(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

/** @brief Send a bounded control request and require the complete response or payload. */
static int Control(TNgHackrfUsb *source, uint8_t direction, uint8_t request, uint16_t value,
                   uint16_t index, unsigned char *bytes, uint16_t length, TNgError *error)
{
    int result =
        libusb_control_transfer(source->device, direction | LIBUSB_REQUEST_TYPE_VENDOR, request,
                                value, index, bytes, length, NG_HACKRF_USB_CONTROL_MS);
    if (result != length) {
        return NgFail(error, "HackRF USB control %u failed (%d, expected %u bytes)",
                      (unsigned)request, result, (unsigned)length);
    }
    return NG_OK;
}

/** @brief Send a receive-related control request without a data stage. */
static int SetValue(TNgHackrfUsb *source, uint8_t request, uint32_t value, TNgError *error)
{
    return Control(source, LIBUSB_ENDPOINT_OUT, request, (uint16_t)value, (uint16_t)(value >> 16),
                   NULL, 0, error);
}

/** @brief Send two little-endian words in a control payload. */
static int SetWords(TNgHackrfUsb *source, uint8_t request, uint32_t first, uint32_t second,
                    TNgError *error)
{
    unsigned char payload[8];
    StoreWord(payload, first);
    StoreWord(payload + 4, second);
    return Control(source, LIBUSB_ENDPOINT_OUT, request, 0, 0, payload, sizeof(payload), error);
}

/** @brief Set one gain stage and verify the firmware acknowledgement. */
static int SetGain(TNgHackrfUsb *source, uint8_t request, unsigned gain, TNgError *error)
{
    unsigned char applied = 0;
    if (Control(source, LIBUSB_ENDPOINT_IN, request, 0, (uint16_t)gain, &applied, 1, error) !=
        NG_OK) {
        return NG_ERROR;
    }
    return applied ? NG_OK
                   : NgFail(error, "HackRF USB rejected gain %u for request %u", gain,
                            (unsigned)request);
}

/** @brief Match an optional USB serial suffix or enumerate supported USB descriptors. */
static int Select(TNgHackrfUsb *source, const char *serial, FILE *output, TNgError *error)
{
    libusb_device **devices = NULL;
    int result = libusb_init(&source->usb);
    if (result != LIBUSB_SUCCESS) {
        return NgFail(error, "Cannot initialize HackRF libusb context (%d)", result);
    }
    ssize_t count = libusb_get_device_list(source->usb, &devices);
    if (count < 0) {
        return NgFail(error, "Cannot enumerate HackRF USB devices (%d)", (int)count);
    }
    size_t wanted = strlen(serial);
    unsigned matches = 0;
    int identityError = 0;
    for (ssize_t index = 0; index < count; ++index) {
        struct libusb_device_descriptor descriptor;
        if (libusb_get_device_descriptor(devices[index], &descriptor) != LIBUSB_SUCCESS ||
            descriptor.idVendor != NG_HACKRF_USB_VENDOR ||
            descriptor.idProduct != NG_HACKRF_USB_PRODUCT) {
            continue;
        }
        libusb_device_handle *candidate = NULL;
        unsigned char identity[128] = {0};
        int serialLength = 0;
        result = libusb_open(devices[index], &candidate);
        if (result == LIBUSB_SUCCESS && descriptor.iSerialNumber != 0) {
            serialLength = libusb_get_string_descriptor_ascii(candidate, descriptor.iSerialNumber,
                                                              identity, (int)sizeof(identity) - 1);
        }
        if (result != LIBUSB_SUCCESS || serialLength < 0) {
            identityError = result != LIBUSB_SUCCESS ? result : serialLength;
        }
        if (serialLength >= 0 && (size_t)serialLength < sizeof(identity)) {
            identity[serialLength] = 0;
        } else if (serialLength >= 0) {
            serialLength = LIBUSB_ERROR_OVERFLOW;
            identityError = serialLength;
        }
        if (output != NULL) {
            fprintf(output, "HackRF libusb bus=%u address=%u serial=%s usb_api=0x%04x\n",
                    (unsigned)libusb_get_bus_number(devices[index]),
                    (unsigned)libusb_get_device_address(devices[index]),
                    serialLength > 0 ? (const char *)identity : "unavailable",
                    (unsigned)descriptor.bcdDevice);
            ++matches;
        } else if (wanted == 0 ||
                   (serialLength > 0 && (size_t)serialLength >= wanted &&
                    strcmp((const char *)identity + (size_t)serialLength - wanted, serial) == 0)) {
            ++matches;
            if (matches == 1 && candidate != NULL) {
                source->device = candidate;
                candidate = NULL;
                source->usbApi = descriptor.bcdDevice;
                snprintf(source->serial, sizeof(source->serial), "%s",
                         serialLength > 0 ? (const char *)identity : "unavailable");
            }
        }
        if (candidate != NULL) {
            libusb_close(candidate);
        }
    }
    libusb_free_device_list(devices, 1);
    if (output != NULL) {
        fprintf(output, "HackRF libusb devices=%u\n", matches);
        return NG_OK;
    }
    if (identityError != 0) {
        return NgFail(error, "Cannot verify HackRF USB selection (USB error %d)", identityError);
    }
    if (matches != 1 || source->device == NULL) {
        return NgFail(error, "Expected one matching HackRF One, found %u", matches);
    }
    return NG_OK;
}

/** @brief Claim the standard HackRF interface and require supported RX firmware. */
static int Claim(TNgHackrfUsb *source, TNgError *error)
{
    if (source->usbApi < NG_HACKRF_USB_API_OVERRUN) {
        return NgFail(error, "HackRF libusb RX requires USB API 0x0106 or newer");
    }
    int configuration = 0;
    int result = libusb_get_configuration(source->device, &configuration);
    if (result == LIBUSB_SUCCESS && configuration != NG_HACKRF_USB_CONFIG) {
        result = libusb_set_configuration(source->device, NG_HACKRF_USB_CONFIG);
    }
    if (result == LIBUSB_SUCCESS) {
        result = libusb_claim_interface(source->device, NG_HACKRF_USB_INTERFACE);
    }
    if (result != LIBUSB_SUCCESS) {
        return NgFail(error, "Cannot claim HackRF USB interface (%d)", result);
    }
    source->claimed = 1;
    return NG_OK;
}

/** @brief Read the RFIC-bearing board and the revision used by gain calibration. */
static int ReadIdentity(TNgHackrfUsb *source, TNgFrontendCaps *caps, TNgError *error)
{
    unsigned char board = 0, revision = 0;
    if (Control(source, LIBUSB_ENDPOINT_IN, NG_HACKRF_USB_BOARD, 0, 0, &board, 1, error) != NG_OK ||
        Control(source, LIBUSB_ENDPOINT_IN, NG_HACKRF_USB_REVISION, 0, 0, &revision, 1, error) !=
            NG_OK) {
        return NG_ERROR;
    }
    if (board != 2 && board != 4) {
        return NgFail(error, "HackRF libusb RX supports HackRF One only (board ID %u)",
                      (unsigned)board);
    }
    if (caps != NULL) {
        memset(caps, 0, sizeof(*caps));
        caps->gainPolicy =
            board == 2 ? NG_GAIN_POLICY_HACKRF_MAX2837 : NG_GAIN_POLICY_HACKRF_MAX2839;
        snprintf(caps->deviceModel, sizeof(caps->deviceModel), "HackRF One / %s",
                 board == 2 ? "MAX2837" : "MAX2839");
        snprintf(caps->deviceSerial, sizeof(caps->deviceSerial), "%s", source->serial);
        caps->boardRevision = revision;
        caps->format = NG_FORMAT_CI8;
        caps->sampleRateMinHz = NG_HACKRF_MIN_SAMPLE_RATE_HZ;
        caps->sampleRateMaxHz = NG_FRONTEND_MAX_SAMPLE_RATE_HZ;
        caps->frequencyMaxHz = NG_HACKRF_MAX_FREQUENCY_HZ;
    }
    return NG_OK;
}

/** @brief Resolve the discrete HackRF One filter setting using the same RX profile policy. */
static uint32_t FilterBandwidth(const TNgConfig *config)
{
    static const uint32_t bandwidths[] = {
        1750000, 2500000,  3500000,  5000000,  5500000,  6000000,  7000000,  8000000,
        9000000, 10000000, 12000000, 14000000, 15000000, 20000000, 24000000, 28000000};
    uint32_t selected = 0;
    for (size_t index = 0; index < sizeof(bandwidths) / sizeof(bandwidths[0]); ++index) {
        uint32_t bandwidth = bandwidths[index];
        if (config->bandwidthHz != 0) {
            if (bandwidth == config->bandwidthHz) {
                return bandwidth;
            }
        } else if (bandwidth < config->sampleRateHz) {
            selected = bandwidth;
        }
    }
    return selected;
}

/** @brief Apply integer samples/s, filter, LO and analog gains while idle. */
static int Configure(TNgHackrfUsb *source, const TNgConfig *config, uint32_t bandwidth,
                     TNgError *error)
{
    const uint64_t hertzPerMegahertz = UINT64_C(1000000);
    if (SetWords(source, NG_HACKRF_USB_RATE, config->sampleRateHz, 1, error) != NG_OK ||
        SetValue(source, NG_HACKRF_USB_FILTER, bandwidth, error) != NG_OK ||
        SetWords(source, NG_HACKRF_USB_FREQUENCY,
                 (uint32_t)(config->centerFrequencyHz / hertzPerMegahertz),
                 (uint32_t)(config->centerFrequencyHz % hertzPerMegahertz), error) != NG_OK ||
        SetGain(source, NG_HACKRF_USB_LNA, config->lnaGainDb, error) != NG_OK ||
        SetGain(source, NG_HACKRF_USB_VGA, config->vgaGainDb, error) != NG_OK ||
        SetValue(source, NG_HACKRF_USB_AMP, (uint32_t)config->rfAmp, error) != NG_OK) {
        return NG_ERROR;
    }
    return NG_OK;
}

/** @brief Publish the prepared diagnostics before closing the input ring. */
static void FailTransport(TNgHackrfUsb *source)
{
    if (NgAtomicGet(&source->ingress.failure) == 0) {
        NgIngressTransportError(&source->ingress);
    }
}

/** @brief Submit one free slot on the thread that owns libusb event processing. */
static int Submit(TNgHackrfUsbSlot *slot)
{
    int result = libusb_submit_transfer(slot->transfer);
    if (result == LIBUSB_SUCCESS) {
        slot->submitted = 1;
        ++slot->source->pending;
    }
    return result;
}

/** @brief Publish one completed bulk transfer before releasing its USB storage. */
static int Publish(TNgHackrfUsb *source, const struct libusb_transfer *transfer)
{
    if (transfer->status != LIBUSB_TRANSFER_COMPLETED || transfer->actual_length < 0 ||
        transfer->actual_length > transfer->length || (transfer->actual_length & 1) != 0) {
        NgFail(&source->failure, "HackRF USB RX transfer failed (status=%d, length=%d/%d)",
               transfer->status, transfer->actual_length, transfer->length);
        FailTransport(source);
        return NG_ERROR;
    }
    if (transfer->actual_length == 0) {
        return NG_OK;
    }
    TNgIqView view = {0};
    view.samples = (const TNgIq8 *)transfer->buffer;
    view.format = NG_FORMAT_CI8;
    view.meta.firstSample = source->ingress.received;
    view.meta.count = (size_t)transfer->actual_length / 2u;
    if (UINT64_MAX - view.meta.firstSample < view.meta.count) {
        NgFail(&source->failure, "HackRF USB RX sample index overflow");
        FailTransport(source);
        return NG_ERROR;
    }
    if (NgHackrfRepeatedPacket(&source->continuity, transfer->buffer,
                               (size_t)transfer->actual_length, view.meta.firstSample)) {
        NgFail(&source->failure, "HackRF USB RX repeated IQ packet at pair %" PRIu64,
               source->continuity.repeatedPair - 1);
        FailTransport(source);
        return NG_ERROR;
    }
    if (view.meta.firstSample == 0) {
        double seconds = NgMonotonicSeconds() - source->startedAt;
        NgMutexLock(&source->ingress.mutex);
        source->ingress.published.firstTransferSamples = view.meta.count;
        source->ingress.published.firstTransferSeconds = seconds;
        NgMutexUnlock(&source->ingress.mutex);
    }
    return NgIngressSubmit(&source->ingress, &view);
}

/** @brief Retain out-of-order completions and publish in original bulk submission order. */
static void LIBUSB_CALL Complete(struct libusb_transfer *transfer)
{
    TNgHackrfUsbSlot *slot = transfer->user_data;
    TNgHackrfUsb *source = slot->source;
    slot->submitted = 0;
    --source->pending;
    slot->complete = 1;
    while (!NgAtomicGet(&source->stopping) && !NgAtomicGet(&source->ingress.failure)) {
        TNgHackrfUsbSlot *next = &source->slots[source->nextSlot];
        if (!next->complete) {
            break;
        }
        next->complete = 0;
        if (Publish(source, next->transfer) != NG_OK) {
            break;
        }
        source->nextSlot = (source->nextSlot + 1u) % NGENE_HACKRF_USB_QUEUE_DEPTH;
        int result = Submit(next);
        if (result != LIBUSB_SUCCESS) {
            NgFail(&source->failure, "Cannot resubmit HackRF USB RX transfer (%d)", result);
            FailTransport(source);
            break;
        }
    }
}

/** @brief Handle pending USB events with a finite polling interval. */
static int HandleEvents(TNgHackrfUsb *source)
{
    struct timeval timeout = {0, NG_HACKRF_USB_EVENTS_US};
    return libusb_handle_events_timeout(source->usb, &timeout);
}

/** @brief Cancel outstanding requests and wait for every completion before freeing storage. */
static void Cancel(TNgHackrfUsb *source)
{
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        if (source->slots[index].submitted) {
            (void)libusb_cancel_transfer(source->slots[index].transfer);
        }
    }
    while (source->pending != 0) {
        int result = HandleEvents(source);
        if (result != LIBUSB_SUCCESS && result != LIBUSB_ERROR_INTERRUPTED) {
            NgSleepMs(1);
        }
    }
}

/** @brief Query firmware only during a stall, on the same thread that owns the USB events. */
static void CheckShortfall(TNgHackrfUsb *source)
{
    unsigned char status[NG_HACKRF_USB_M0_BYTES];
    TNgError error = {{0}};
    int result =
        Control(source, LIBUSB_ENDPOINT_IN, NG_HACKRF_USB_M0, 0, 0, status, sizeof(status), &error);
    if (NgAtomicGet(&source->ingress.failure) || NgAtomicGet(&source->stopping)) {
        return;
    }
    if (result != NG_OK) {
        source->failure = error;
        FailTransport(source);
    } else {
        uint32_t shortfalls = LoadWord(status + NG_HACKRF_USB_M0_SHORTFALL_OFFSET);
        uint32_t m0Error = LoadWord(status + NG_HACKRF_USB_M0_ERROR_OFFSET);
        if (shortfalls || m0Error) {
            NgFail(&source->failure,
                   "HackRF USB firmware shortfalls=%" PRIu32 ", M0 error=%" PRIu32, shortfalls,
                   m0Error);
            FailTransport(source);
        }
    }
}

/** @brief Service the USB queue and retire all outstanding leases before exit. */
static void Receive(void *context)
{
    TNgHackrfUsb *source = context;
    double lastProgress = NgMonotonicSeconds();
    uint64_t previousSamples = source->ingress.received;
    while (!NgAtomicGet(&source->stopping) && !NgAtomicGet(&source->ingress.failure)) {
        int result = HandleEvents(source);
        if (NgAtomicGet(&source->stopping) || NgAtomicGet(&source->ingress.failure)) {
            break;
        }
        if (result != LIBUSB_SUCCESS && result != LIBUSB_ERROR_INTERRUPTED) {
            NgFail(&source->failure, "HackRF USB event dispatcher failed (%d)", result);
            FailTransport(source);
            break;
        }
        double now = NgMonotonicSeconds();
        if (source->ingress.received != previousSamples) {
            lastProgress = now;
            previousSamples = source->ingress.received;
        } else if (now - lastProgress >= 0.1) {
            CheckShortfall(source);
            lastProgress = now;
        }
    }
    Cancel(source);
    NgRingClose(source->ingress.ring);
}

/** @brief Report a terminal dispatcher or ingress error after observing its atomic flag. */
static int ReceiveFailure(TNgHackrfUsb *source, int reason, TNgError *error)
{
    if (reason == 2) {
        return NgFail(error, "HackRF USB RX software ingress overflow");
    }
    if (source->failure.message[0] != '\0') {
        return NgFail(error, "%s", source->failure.message);
    }
    return NgFail(error, "HackRF USB RX ingress rejected a transfer");
}

/** @brief Stop RX, join the USB dispatcher and restore volatile firmware settings. */
static int Stop(void *context, TNgError *error)
{
    TNgHackrfUsb *source = context;
    int result = NG_OK;
    NgAtomicSet(&source->stopping, 1);
    if (source->workerStarted) {
        NgThreadJoin(source->worker);
        source->workerStarted = 0;
    } else if (source->pending != 0) {
        Cancel(source);
    }
    if (source->receiving) {
        result = SetValue(source, NG_HACKRF_USB_MODE, NG_HACKRF_USB_IDLE, error);
        source->receiving = 0;
    }
    if (source->biasAttempted) {
        TNgError biasError = {{0}};
        if (SetValue(source, NG_HACKRF_USB_BIAS, 0, &biasError) != NG_OK && result == NG_OK) {
            if (error) {
                *error = biasError;
            }
            result = NG_ERROR;
        }
        source->biasAttempted = 0;
    }
    if (source->armed) {
        TNgError resetError = {{0}};
        if (SetValue(source, NG_HACKRF_USB_OVERRUN, 0, &resetError) != NG_OK && result == NG_OK) {
            if (error) {
                *error = resetError;
            }
            result = NG_ERROR;
        }
        source->armed = 0;
    }
    if (source->ingress.ring) {
        NgRingClose(source->ingress.ring);
    }
    return result;
}

/** @brief Queue USB requests before enabling the receiver, then transfer ownership to the worker. */
static int Start(void *context, TNgError *error)
{
    TNgHackrfUsb *source = context;
    if (source->hasRun || NgAtomicGet(&source->stopping)) {
        return NgFail(error, "HackRF USB RX session supports one run");
    }
    source->hasRun = 1;
    if (source->antennaPower) {
        source->biasAttempted = 1;
        if (SetValue(source, NG_HACKRF_USB_BIAS, 1, error) != NG_OK) {
            goto failed;
        }
    }
    source->armed = 1;
    if (SetValue(source, NG_HACKRF_USB_OVERRUN, 1, error) != NG_OK) {
        goto failed;
    }
    source->startedAt = NgMonotonicSeconds();
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        int result = Submit(&source->slots[index]);
        if (result != LIBUSB_SUCCESS) {
            NgFail(error, "Cannot queue HackRF USB RX slot %zu (%d)", index, result);
            goto failed;
        }
    }
    source->receiving = 1;
    if (SetValue(source, NG_HACKRF_USB_MODE, NG_HACKRF_USB_RECEIVE, error) != NG_OK) {
        goto failed;
    }
    /* A synchronous control call may have serviced bulk completions already. */
    int failure = NgAtomicGet(&source->ingress.failure);
    if (failure != 0) {
        ReceiveFailure(source, failure, error);
        goto failed;
    }
    if (NgThreadStart(&source->worker, Receive, source) != 0) {
        NgFail(error, "Cannot launch HackRF USB RX dispatcher");
        goto failed;
    }
    source->workerStarted = 1;
    return NG_OK;
failed:
    Stop(source, NULL);
    return NG_ERROR;
}

/** @brief Borrow an immutable native signed CI8 block or report the producer error. */
static int Acquire(void *context, TNgIqView *view, unsigned timeoutMs, TNgError *error)
{
    TNgHackrfUsb *source = context;
    int failure = NgAtomicGet(&source->ingress.failure);
    if (failure != 0) {
        return ReceiveFailure(source, failure, error);
    }
    int result = NgRingAcquire(source->ingress.ring, view, timeoutMs);
    if (result != NG_OK) {
        failure = NgAtomicGet(&source->ingress.failure);
        if (failure != 0) {
            return ReceiveFailure(source, failure, error);
        }
    }
    return result;
}

/** @brief Return the current native ring lease. */
static void Release(void *context)
{
    TNgHackrfUsb *source = context;
    NgRingRelease(source->ingress.ring);
}

/** @brief Snapshot host delivery, drops, and queue state. */
static void Stats(void *context, TNgFrontendStats *stats)
{
    TNgHackrfUsb *source = context;
    NgIngressSnapshot(&source->ingress, !source->workerStarted, stats);
}

/** @brief Release the stopped or partially initialized session. */
static void Destroy(void *context)
{
    TNgHackrfUsb *source = context;
    Stop(source, NULL);
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        if (source->slots[index].transfer) {
            libusb_free_transfer(source->slots[index].transfer);
        }
    }
    free(source->payloads);
    NgIngressDestroy(&source->ingress);
    if (source->claimed) {
        (void)libusb_release_interface(source->device, NG_HACKRF_USB_INTERFACE);
    }
    if (source->device) {
        libusb_close(source->device);
    }
    if (source->usb) {
        libusb_exit(source->usb);
    }
}

/** @brief Destroy a heap-owned frontend using the same cleanup used for stack probes. */
static void DestroySource(void *context)
{
    Destroy(context);
    free(context);
}

/** @brief Allocate one bulk transfer and its own payload per configured slot. */
static int AllocateTransfers(TNgHackrfUsb *source, TNgError *error)
{
#if defined(_WIN32) && LIBUSB_API_VERSION >= 0x0100010C
    if (libusb_endpoint_supports_raw_io(source->device, NG_HACKRF_USB_ENDPOINT_RX) == 1) {
        int maximum =
            libusb_get_max_raw_io_transfer_size(source->device, NG_HACKRF_USB_ENDPOINT_RX);
        if (maximum < NG_HACKRF_USB_TRANSFER_BYTES ||
            libusb_endpoint_set_raw_io(source->device, NG_HACKRF_USB_ENDPOINT_RX, 1) != 0) {
            return NgFail(error, "Cannot enable WinUSB RAW_IO for HackRF RX");
        }
    }
#endif
    source->payloads = malloc((size_t)NGENE_HACKRF_USB_QUEUE_DEPTH * NG_HACKRF_USB_TRANSFER_BYTES);
    if (!source->payloads) {
        return NgFail(error, "Cannot allocate HackRF USB RX payloads");
    }
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        TNgHackrfUsbSlot *slot = &source->slots[index];
        slot->source = source;
        slot->transfer = libusb_alloc_transfer(0);
        if (!slot->transfer) {
            return NgFail(error, "Cannot allocate HackRF USB RX slot %zu", index);
        }
        libusb_fill_bulk_transfer(slot->transfer, source->device, NG_HACKRF_USB_ENDPOINT_RX,
                                  source->payloads + index * NG_HACKRF_USB_TRANSFER_BYTES,
                                  NG_HACKRF_USB_TRANSFER_BYTES, Complete, slot, 0);
    }
    return NG_OK;
}

/** @brief Open and configure the selected HackRF One without starting streaming. */
int NgHackrfOpen(const TNgConfig *config, TNgFrontend *frontend, TNgError *error)
{
    static const TNgFrontendOps ops = {Start, Acquire, Release, Stop, Stats, DestroySource};
    uint32_t bandwidth = FilterBandwidth(config);
    if (!bandwidth) {
        return NgFail(error, "Unsupported HackRF USB bandwidth: %u Hz", config->bandwidthHz);
    }
    TNgHackrfUsb *source = calloc(1, sizeof(*source));
    if (!source) {
        return NgFail(error, "Cannot allocate HackRF USB source");
    }
    source->antennaPower = config->antennaPower;
    if (Select(source, config->serial, NULL, error) != NG_OK || Claim(source, error) != NG_OK ||
        ReadIdentity(source, NULL, error) != NG_OK ||
        NgIngressInit(&source->ingress, config, NG_FORMAT_CI8, error) != NG_OK ||
        AllocateTransfers(source, error) != NG_OK ||
        Configure(source, config, bandwidth, error) != NG_OK) {
        DestroySource(source);
        return NG_ERROR;
    }
    frontend->context = source;
    frontend->ops = &ops;
    frontend->info.sampleRateHz = config->sampleRateHz;
    frontend->info.bandwidthHz = bandwidth;
    frontend->info.centerFrequencyHz = config->centerFrequencyHz;
    frontend->info.signalFrequencyHz =
        config->signalFrequencyHz ? config->signalFrequencyHz : config->centerFrequencyHz;
    frontend->info.digitalIfHz =
        (int64_t)frontend->info.signalFrequencyHz - (int64_t)frontend->info.centerFrequencyHz;
    frontend->info.format = NG_FORMAT_CI8;
    frontend->info.sourceName = "hackrf";
    frontend->info.clockDomain = "device-no-hardware-timestamp";
    frontend->info.deviceIdentifier = source->serial;
    return NG_OK;
}

/** @brief Enumerate HackRF One USB descriptors without starting a stream. */
int NgHackrfList(FILE *output, TNgError *error)
{
    TNgHackrfUsb source = {0};
    int result = Select(&source, "", output, error);
    Destroy(&source);
    return result;
}

/** @brief Read identity and gain policy without configuring RF. */
int NgHackrfCapabilities(const TNgConfig *config, TNgFrontendCaps *caps, TNgError *error)
{
    TNgHackrfUsb source = {0};
    int result = Select(&source, config->serial, NULL, error);
    if (result == NG_OK) {
        result = Claim(&source, error);
    }
    if (result == NG_OK) {
        result = ReadIdentity(&source, caps, error);
    }
    Destroy(&source);
    return result;
}
