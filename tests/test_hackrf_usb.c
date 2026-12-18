/** @file test_hackrf_usb.c @brief USB ABI fixture for direct HackRF One RX. */
#ifdef _WIN32
#include <winsock2.h>
#endif
#include "common/frontend/hackrf_adapter.h"
#include "common/platform/platform.h"
#include <libusb.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #condition);                                \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

/** @brief Minimal independent USB identities for the two fixture radios. */
struct libusb_context {
    unsigned live;
};

struct libusb_device {
    unsigned serialIndex;
};

struct libusb_device_handle {
    libusb_device *device;
};

/** @brief Transfer completion state owned by the fake dispatcher. */
typedef struct {
    struct libusb_transfer *transfer; /**< Registered request. */
    unsigned sequence;                /**< One-based submission order including resubmissions. */
    int canceled;                     /**< Cancellation completion is still pending. */
} TNgUsbFixtureSlot;

/** @brief Failure cases provided by the USB fixture. */
typedef enum {
    NG_TEST_ORDER,
    NG_TEST_FULL_TRANSFERS,
    NG_TEST_QUEUE_ERROR,
    NG_TEST_DISCONNECT,
    NG_TEST_ODD_BYTES,
    NG_TEST_M0_SHORTFALL,
    NG_TEST_RX_MODE_ERROR
} TNgUsbScenario;

static libusb_device devices[] = {{1}, {2}};
static libusb_device_handle handles[] = {{&devices[0]}, {&devices[1]}};
static libusb_device *deviceList[] = {&devices[0], &devices[1], NULL};
static libusb_context context;
static TNgUsbFixtureSlot slots[NGENE_HACKRF_USB_QUEUE_DEPTH];
static TNgUsbScenario scenario;
static unsigned sequence;
static unsigned callbacks;
static unsigned canceled;
static unsigned configurationMask;
static unsigned allocated;
static unsigned handlesOpen;
static int claimed;
static int receiving;
static int armed;
static int bias;

/** @brief Initialize a single isolated fixture context. */
int LIBUSB_CALL libusb_init(libusb_context **output)
{
    CHECK(output && !context.live);
    context.live = 1;
    *output = &context;
    return LIBUSB_SUCCESS;
}

/** @brief Verify the adapter retired all resources before destroying context. */
void LIBUSB_CALL libusb_exit(libusb_context *usb)
{
    CHECK(usb == &context && context.live && allocated == 0 && handlesOpen == 0 && !claimed);
    context.live = 0;
}

/** @brief Enumerate exactly two HackRF One interfaces with distinct serial suffixes. */
ssize_t LIBUSB_CALL libusb_get_device_list(libusb_context *usb, libusb_device ***output)
{
    CHECK(usb == &context && context.live);
    *output = deviceList;
    return 2;
}

/** @brief Finish enumeration of static fixture storage. */
void LIBUSB_CALL libusb_free_device_list(libusb_device **list, int unref)
{
    CHECK(list == deviceList && unref == 1);
}

/** @brief Return the HackRF One identifiers and a supported firmware API. */
int LIBUSB_CALL libusb_get_device_descriptor(libusb_device *device,
                                             struct libusb_device_descriptor *descriptor)
{
    memset(descriptor, 0, sizeof(*descriptor));
    descriptor->idVendor = 0x1d50;
    descriptor->idProduct = 0x6089;
    descriptor->bcdDevice = 0x0107;
    descriptor->iSerialNumber = (uint8_t)device->serialIndex;
    return LIBUSB_SUCCESS;
}

/** @brief Report a stable bus for enumeration. */
uint8_t LIBUSB_CALL libusb_get_bus_number(libusb_device *device)
{
    CHECK(device != NULL);
    return 1;
}

/** @brief Report a stable address for enumeration. */
uint8_t LIBUSB_CALL libusb_get_device_address(libusb_device *device)
{
    return (uint8_t)device->serialIndex;
}

/** @brief Borrow the static handle corresponding to this USB serial. */
int LIBUSB_CALL libusb_open(libusb_device *device, libusb_device_handle **output)
{
    ++handlesOpen;
    *output = &handles[device->serialIndex - 1];
    return LIBUSB_SUCCESS;
}

/** @brief End a borrowed handle. */
void LIBUSB_CALL libusb_close(libusb_device_handle *device)
{
    CHECK(device && handlesOpen);
    --handlesOpen;
}

/** @brief Simulate serial strings with a shared ambiguous suffix. */
int LIBUSB_CALL libusb_get_string_descriptor_ascii(libusb_device_handle *device, uint8_t index,
                                                   unsigned char *data, int length)
{
    const char *serial = index == 1 ? "one-serial" : "two-serial";
    CHECK(index == device->device->serialIndex && length > (int)strlen(serial));
    memcpy(data, serial, strlen(serial));
    return (int)strlen(serial);
}

/** @brief Report the already selected standard configuration. */
int LIBUSB_CALL libusb_get_configuration(libusb_device_handle *device, int *configuration)
{
    CHECK(device != NULL);
    *configuration = 1;
    return LIBUSB_SUCCESS;
}

/** @brief Assert the requested configuration if the adapter needs to change it. */
int LIBUSB_CALL libusb_set_configuration(libusb_device_handle *device, int configuration)
{
    CHECK(device != NULL && configuration == 1);
    return LIBUSB_SUCCESS;
}

/** @brief Claim RX only on the requested device. */
int LIBUSB_CALL libusb_claim_interface(libusb_device_handle *device, int interfaceNumber)
{
    CHECK(device == &handles[0] && interfaceNumber == 0 && !claimed);
    claimed = 1;
    return LIBUSB_SUCCESS;
}

/** @brief Ensure stop quiesced RX, bias and all requests before releasing the interface. */
int LIBUSB_CALL libusb_release_interface(libusb_device_handle *device, int interfaceNumber)
{
    CHECK(device == &handles[0] && interfaceNumber == 0 && claimed);
    CHECK(!receiving && !armed && !bias && allocated == 0);
    claimed = 0;
    return LIBUSB_SUCCESS;
}

#if defined(_WIN32) && LIBUSB_API_VERSION >= 0x0100010C
/** @brief Keep the portable transfer path active in the primary fixture. */
int LIBUSB_CALL libusb_endpoint_supports_raw_io(libusb_device_handle *device, uint8_t endpoint)
{
    CHECK(device != NULL && endpoint == 0x81);
    return 0;
}
#endif

/** @brief Decode the fixture's control payload as little-endian bytes. */
static uint32_t Word(const unsigned char *payload)
{
    return (uint32_t)payload[0] | (uint32_t)payload[1] << 8 | (uint32_t)payload[2] << 16 |
           (uint32_t)payload[3] << 24;
}

/** @brief Validate the receive-only wire protocol independently of the adapter constants. */
int LIBUSB_CALL libusb_control_transfer(libusb_device_handle *device, uint8_t type, uint8_t request,
                                        uint16_t value, uint16_t index, unsigned char *data,
                                        uint16_t length, unsigned timeout)
{
    CHECK(device == &handles[0] && claimed && timeout == 250);
    switch (request) {
    case 1:
        CHECK(type == 0x40 && length == 0 && index == 0 && value <= 1);
        if (value) {
            CHECK(armed && bias && configurationMask == 63 &&
                  sequence == NGENE_HACKRF_USB_QUEUE_DEPTH);
            receiving = 1;
            if (scenario == NG_TEST_RX_MODE_ERROR) {
                return LIBUSB_ERROR_TIMEOUT;
            }
        } else {
            CHECK(!receiving || canceled != 0 || scenario == NG_TEST_DISCONNECT);
            receiving = 0;
        }
        break;
    case 6:
        CHECK(type == 0x40 && length == 8 && Word(data) == 8183800u && Word(data + 4) == 1u);
        configurationMask |= 1;
        break;
    case 7:
        CHECK(type == 0x40 && length == 0 && (((uint32_t)index << 16) | value) == 8000000u);
        configurationMask |= 2;
        break;
    case 14:
        CHECK(type == 0xc0 && length == 1);
        *data = 2;
        break;
    case 16:
        CHECK(type == 0x40 && length == 8 && Word(data) == 1575u && Word(data + 4) == 381500u);
        configurationMask |= 4;
        break;
    case 17:
        CHECK(type == 0x40 && length == 0 && value == 0);
        configurationMask |= 8;
        break;
    case 19:
        CHECK(type == 0xc0 && length == 1 && value == 0 && index == 16);
        *data = 1;
        configurationMask |= 16;
        break;
    case 20:
        CHECK(type == 0xc0 && length == 1 && value == 0 && index == 20);
        *data = 1;
        configurationMask |= 32;
        break;
    case 23:
        CHECK(type == 0x40 && length == 0 && value <= 1);
        bias = value;
        break;
    case 41:
        CHECK(type == 0xc0 && length == 40 && armed);
        memset(data, 0, length);
        data[16] = scenario == NG_TEST_M0_SHORTFALL ? 1 : 0;
        break;
    case 43:
        CHECK(type == 0x40 && length == 0 && value <= 1 && index == 0);
        armed = value;
        break;
    case 45:
        CHECK(type == 0xc0 && length == 1);
        *data = 9;
        break;
    default:
        CHECK(0);
    }
    return length;
}

/** @brief Allocate one bulk fixture request. */
struct libusb_transfer *LIBUSB_CALL libusb_alloc_transfer(int isoPackets)
{
    CHECK(isoPackets == 0);
    struct libusb_transfer *transfer = calloc(1, sizeof(*transfer));
    CHECK(transfer != NULL);
    ++allocated;
    return transfer;
}

/** @brief Reject premature freeing of submitted requests. */
void LIBUSB_CALL libusb_free_transfer(struct libusb_transfer *transfer)
{
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        if (slots[index].transfer == transfer) {
            CHECK(slots[index].sequence == 0);
            slots[index].transfer = NULL;
        }
    }
    CHECK(allocated != 0);
    --allocated;
    free(transfer);
}

/** @brief Assign a submission number, or inject a failure during startup. */
int LIBUSB_CALL libusb_submit_transfer(struct libusb_transfer *transfer)
{
    CHECK(transfer->endpoint == 0x81 && transfer->length == 262144);
    if (scenario == NG_TEST_QUEUE_ERROR && sequence == 2) {
        return LIBUSB_ERROR_IO;
    }
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        if (!slots[index].transfer || slots[index].transfer == transfer) {
            CHECK(slots[index].sequence == 0);
            slots[index].transfer = transfer;
            slots[index].sequence = ++sequence;
            return LIBUSB_SUCCESS;
        }
    }
    CHECK(0);
    return LIBUSB_ERROR_OTHER;
}

/** @brief Delay cancellation completion until the event loop dispatches it. */
int LIBUSB_CALL libusb_cancel_transfer(struct libusb_transfer *transfer)
{
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        if (slots[index].transfer == transfer && slots[index].sequence != 0) {
            slots[index].canceled = 1;
            return LIBUSB_SUCCESS;
        }
    }
    CHECK(0);
    return LIBUSB_ERROR_NOT_FOUND;
}

/** @brief Determine a deterministic CI8 byte with no repeats at the firmware-buffer lag. */
static unsigned char TestByte(unsigned transferNumber, size_t offset)
{
    return (unsigned char)((19u * transferNumber + offset / 512u + offset % 512u) & 127u);
}

/** @brief Complete one request, possibly out of order, on the polling thread. */
int LIBUSB_CALL libusb_handle_events_timeout(libusb_context *usb, struct timeval *timeout)
{
    CHECK(usb == &context && timeout->tv_sec == 0 && timeout->tv_usec == 20000);
    int reverse = scenario == NG_TEST_ORDER || scenario == NG_TEST_FULL_TRANSFERS;
    unsigned expected = callbacks == 0 && reverse ? 2 : 1;
    for (size_t index = 0; index < NGENE_HACKRF_USB_QUEUE_DEPTH; ++index) {
        TNgUsbFixtureSlot *slot = &slots[index];
        if (slot->canceled || (receiving && scenario != NG_TEST_M0_SHORTFALL && callbacks < 2 &&
                               slot->sequence == expected)) {
            struct libusb_transfer *transfer = slot->transfer;
            unsigned submitted = slot->sequence;
            slot->sequence = 0;
            if (slot->canceled) {
                slot->canceled = 0;
                transfer->status = LIBUSB_TRANSFER_CANCELLED;
                transfer->actual_length = 0;
                ++canceled;
            } else {
                ++callbacks;
                transfer->status = scenario == NG_TEST_DISCONNECT ? LIBUSB_TRANSFER_NO_DEVICE
                                                                  : LIBUSB_TRANSFER_COMPLETED;
                transfer->actual_length = scenario == NG_TEST_ODD_BYTES ? 3 : 4;
                if (scenario == NG_TEST_FULL_TRANSFERS) {
                    transfer->actual_length = transfer->length;
                    for (size_t byteIndex = 0; byteIndex < (size_t)transfer->length; ++byteIndex) {
                        transfer->buffer[byteIndex] = TestByte(submitted, byteIndex);
                    }
                } else {
                    memset(transfer->buffer, (unsigned char)submitted, 4);
                }
            }
            transfer->callback(transfer);
            return LIBUSB_SUCCESS;
        }
    }
    NgSleepMs(1);
    return LIBUSB_SUCCESS;
}

/** @brief Drive the actual frontend lifecycle and verify native bytes, metadata and cleanup. */
int main(void)
{
    TNgConfig config;
    TNgFrontend frontend = {0};
    TNgFrontendCaps caps;
    TNgFrontendStats stats;
    TNgError error = {{0}};
    TNgIqView view = {0};
    NgConfigDefaults(&config);
    config.frontend = NG_FRONTEND_HACKRF;
    config.windowSamples = 2;
    config.sampleRateHz = 8183800u;
    config.centerFrequencyHz = UINT64_C(1575381500);
    config.signalFrequencyHz = UINT64_C(1575420000);
    config.antennaPower = 1;

    const char *listPath = "ngene_hackrf_usb_test_devices.txt";
    FILE *list = fopen(listPath, "w");
    CHECK(list != NULL && NgHackrfList(list, &error) == NG_OK && fclose(list) == 0);
    CHECK(remove(listPath) == 0);
    strcpy(config.serial, "serial");
    CHECK(NgHackrfOpen(&config, &frontend, &error) == NG_ERROR);
    CHECK(strstr(error.message, "found 2") != NULL);
    strcpy(config.serial, "one-serial");
    CHECK(NgHackrfCapabilities(&config, &caps, &error) == NG_OK && caps.boardRevision == 9 &&
          caps.gainPolicy == NG_GAIN_POLICY_HACKRF_MAX2837);

    for (scenario = NG_TEST_ORDER; scenario <= NG_TEST_RX_MODE_ERROR; ++scenario) {
        sequence = callbacks = canceled = configurationMask = 0;
        config.windowSamples = scenario == NG_TEST_FULL_TRANSFERS ? 16000 : 2;
        CHECK(NgHackrfOpen(&config, &frontend, &error) == NG_OK);
        CHECK(frontend.info.sampleRateHz == 8183800u && frontend.info.digitalIfHz == 38500 &&
              frontend.info.bandwidthHz == 8000000u && frontend.info.format == NG_FORMAT_CI8);
        int start = frontend.ops->start(frontend.context, &error);
        if (scenario == NG_TEST_QUEUE_ERROR || scenario == NG_TEST_RX_MODE_ERROR) {
            CHECK(start == NG_ERROR);
        } else if (scenario == NG_TEST_ORDER) {
            CHECK(start == NG_OK);
            for (unsigned index = 0; index < 2; ++index) {
                CHECK(frontend.ops->acquire(frontend.context, &view, 1000, &error) == NG_OK);
                CHECK(view.meta.firstSample == index * 2u && view.meta.count == 2 &&
                      view.samples[0].i == (int)index + 1);
                frontend.ops->release(frontend.context);
            }
        } else if (scenario == NG_TEST_FULL_TRANSFERS) {
            CHECK(start == NG_OK);
            size_t consumed = 0;
            while (consumed < 262144) {
                CHECK(frontend.ops->acquire(frontend.context, &view, 1000, &error) == NG_OK);
                CHECK(view.meta.firstSample == consumed && view.meta.count <= config.windowSamples);
                const unsigned char *bytes = (const unsigned char *)view.samples;
                for (size_t byteIndex = 0; byteIndex < view.meta.count * 2; ++byteIndex) {
                    size_t absoluteByte = consumed * 2 + byteIndex;
                    CHECK(bytes[byteIndex] ==
                          TestByte((unsigned)(absoluteByte / 262144u) + 1, absoluteByte % 262144u));
                }
                consumed += view.meta.count;
                frontend.ops->release(frontend.context);
            }
            CHECK(consumed == 262144);
        } else {
            CHECK(start == NG_OK);
            CHECK(frontend.ops->acquire(frontend.context, &view, 1000, &error) == NG_ERROR);
            CHECK(strstr(error.message,
                         scenario == NG_TEST_M0_SHORTFALL ? "shortfalls=1" : "transfer failed"));
        }
        CHECK(frontend.ops->stop(frontend.context, &error) == NG_OK);
        frontend.ops->stats(frontend.context, &stats);
        if (scenario == NG_TEST_ORDER) {
            CHECK(stats.receivedSamples == 4 && stats.firstTransferSamples == 2 &&
                  stats.transportErrors == 0 && canceled == NGENE_HACKRF_USB_QUEUE_DEPTH);
        } else if (scenario == NG_TEST_FULL_TRANSFERS) {
            CHECK(stats.receivedSamples == 262144 && stats.firstTransferSamples == 131072 &&
                  stats.transportErrors == 0 && stats.droppedSamples == 0 &&
                  canceled == NGENE_HACKRF_USB_QUEUE_DEPTH);
        } else if (scenario == NG_TEST_QUEUE_ERROR) {
            CHECK(canceled == 2);
        } else if (scenario == NG_TEST_RX_MODE_ERROR || scenario == NG_TEST_M0_SHORTFALL) {
            CHECK(canceled == NGENE_HACKRF_USB_QUEUE_DEPTH);
        }
        NgFrontendDestroy(&frontend);
        CHECK(context.live == 0);
    }
    puts("PASS: direct HackRF USB configuration, ordering, rollback, disconnect and M0 overrun.");
    return 0;
}
