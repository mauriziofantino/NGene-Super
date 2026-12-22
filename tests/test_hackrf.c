/** @file test_hackrf.c @brief Native adapter contracts using the real vendor ABI.
 * This does not replace on-device USB/RF validation. */
#include "ngene/frontend.h"
#include "fixtures.h"
#include <hackrf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x);                                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#include "common/frontend/hackrf_adapter.h"
#include "common/frontend/hackrf_continuity.h"
static int alive = 0;
static unsigned overrunLimit;
static int overrunResult;
static unsigned shortfalls;

/** Model the RAM-only receive limit and its restoration on close. */
int ADDCALL hackrf_set_rx_overrun_limit(hackrf_device *device, uint32_t value)
{
    (void)device;
    CHECK(!alive);
    if (overrunResult == HACKRF_SUCCESS) {
        overrunLimit = value;
    }
    return overrunResult;
}

/** Report an injected firmware RX timeout while the host still has USB reads queued. */
int ADDCALL hackrf_get_m0_state(hackrf_device *device, hackrf_m0_state *state)
{
    (void)device;
    CHECK(overrunLimit == 1);
    memset(state, 0, sizeof(*state));
    state->num_shortfalls = shortfalls;
    state->error = shortfalls ? 1u : 0u;
    return HACKRF_SUCCESS;
}

static int initialPairs = 6;
static int oddTransfer = 0;
static int failRate = 0;
static int initialized = 0;
static hackrf_sample_block_cb_fn receiveCallback;
static void *receiveContext;
static int fakeDevice;
static int secondDevice;            /**< Distinct handle for multi-device ownership tests. */
static unsigned fixtureDevices = 1; /**< Simulated units returned by enumeration. */
static unsigned openHandles;        /**< Handles currently owned by the adapter. */
static int antennaConfigured;
static int antennaRequests;
static int expectAntennaPower;
static int failAntenna;
static uint8_t fixtureBoard = 2;
static int failIdentity;

/** @brief Native identity fixture; probing must not start reception or change power. */
int ADDCALL hackrf_board_id_read(hackrf_device *device, uint8_t *value)
{
    (void)device;
    CHECK(!alive);
    *value = fixtureBoard;
    return failIdentity ? HACKRF_ERROR_USB_API_VERSION : HACKRF_SUCCESS;
}

/** @brief Report a native revision without changing the simulated device. */
int ADDCALL hackrf_board_rev_read(hackrf_device *device, uint8_t *value)
{
    (void)device;
    *value = 9;
    return HACKRF_SUCCESS;
}

/**
 * @brief Increment the simulated vendor initialization balance.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_init(void)
{
    CHECK(initialized == 0);
    ++initialized;
    return HACKRF_SUCCESS;
}

/**
 * @brief Decrement the simulated vendor initialization balance.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_exit(void)
{
    CHECK(initialized == 1 && openHandles == 0);
    --initialized;
    return HACKRF_SUCCESS;
}

/**
 * @brief Return the immutable test driver version label.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @return Immutable static string; do not free.
 */
const char *ADDCALL hackrf_library_version(void)
{
    return "test-driver";
}

/**
 * @brief Return the immutable simulated driver error label.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param error Vendor error code (label is fixed in this fixture).
 * @return Immutable static string; do not free.
 */
const char *ADDCALL hackrf_error_name(enum hackrf_error error)
{
    (void)error;
    return "simulated-error";
}

/**
 * @brief Allocate a list containing one deterministic test device.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @return Owned list; free with hackrf_device_list_free.
 */
hackrf_device_list_t *ADDCALL hackrf_device_list(void)
{
    static char *serials[] = {"test-device", "second-device"};
    hackrf_device_list_t *list = calloc(1, sizeof(*list));
    CHECK(list != NULL);
    CHECK(initialized == 1);
    list->devicecount = (int)fixtureDevices;
    list->serial_numbers = serials;
    return list;
}

/**
 * @brief Free the list allocated by the simulated enumeration.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param list Simulated enumeration list.
 */
void ADDCALL hackrf_device_list_free(hackrf_device_list_t *list)
{
    free(list);
}

/**
 * @brief Assert device index zero and return the fixture handle.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param list Simulated enumeration list.
 * @param index Device index, expected to be zero.
 * @param device Receives the nonowned static fixture handle.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_device_list_open(hackrf_device_list_t *list, int index, hackrf_device **device)
{
    CHECK(initialized == 1 && index >= 0 && index < list->devicecount);
    *device = (hackrf_device *)(index == 0 ? &fakeDevice : &secondDevice);
    ++openHandles;
    return HACKRF_SUCCESS;
}

/**
 * @brief Assert the test serial and return the fixture handle.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param serial Expected NUL-terminated test serial.
 * @param device Receives the nonowned static fixture handle.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_open_by_serial(const char *serial, hackrf_device **device)
{
    CHECK(strcmp(serial, "test-device") == 0);
    *device = (hackrf_device *)&fakeDevice;
    return HACKRF_SUCCESS;
}

/**
 * @brief Accept closure of the fixture handle without freeing static storage.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_close(hackrf_device *device)
{
    CHECK(initialized == 1 && openHandles != 0 && device != NULL);
    --openHandles;
    return HACKRF_SUCCESS;
}

/**
 * @brief Check 16 MS/s and optionally inject a configuration failure.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param rate Requested complex sample rate in pairs per second.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_sample_rate(hackrf_device *device, const double rate)
{
    (void)device;
    CHECK(rate == 16000000);
    return (failRate) != 0 ? HACKRF_ERROR_INVALID_PARAM : HACKRF_SUCCESS;
}

/**
 * @brief Assert GPS L1 hardware tuning at 1575420000 Hz.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param hz Requested frequency or bandwidth in Hz.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_freq(hackrf_device *device, const uint64_t hz)
{
    (void)device;
    CHECK(hz == 1575420000);
    return HACKRF_SUCCESS;
}

/**
 * @brief Assert the expected 15 MHz baseband filter.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param hz Requested frequency or bandwidth in Hz.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_baseband_filter_bandwidth(hackrf_device *device, const uint32_t hz)
{
    (void)device;
    CHECK(hz == 15000000);
    return HACKRF_SUCCESS;
}

/**
 * @brief Return the deterministic 15 MHz bandwidth fixture.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param hz Requested frequency or bandwidth in Hz.
 * @return Bandwidth fixture in Hz.
 */
uint32_t ADDCALL hackrf_compute_baseband_filter_bw_round_down_lt(const uint32_t hz)
{
    (void)hz;
    return 15000000;
}

/**
 * @brief Return the requested bandwidth for this test driver.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param hz Requested frequency or bandwidth in Hz.
 * @return Bandwidth fixture in Hz.
 */
uint32_t ADDCALL hackrf_compute_baseband_filter_bw(const uint32_t hz)
{
    return hz;
}

/**
 * @brief Assert 16 dB LNA gain.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param value Expected configured gain or enable value.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_lna_gain(hackrf_device *device, uint32_t value)
{
    (void)device;
    CHECK(value == 16);
    return HACKRF_SUCCESS;
}

/**
 * @brief Assert 20 dB VGA gain.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param value Expected configured gain or enable value.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_vga_gain(hackrf_device *device, uint32_t value)
{
    (void)device;
    CHECK(value == 20);
    return HACKRF_SUCCESS;
}

/**
 * @brief Assert the RF amplifier is disabled.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param value Expected configured gain or enable value.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_amp_enable(hackrf_device *device, const uint8_t value)
{
    (void)device;
    CHECK(value == 0);
    return HACKRF_SUCCESS;
}

/**
 * @brief Record an explicit request to enable antenna power.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param value Expected configured gain or enable value.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_set_antenna_enable(hackrf_device *device, const uint8_t value)
{
    (void)device;
    CHECK(value == 1);
    CHECK(!alive);
    ++antennaRequests;
    if (failAntenna) {
        return HACKRF_ERROR_LIBUSB;
    }
    antennaConfigured = 1;
    return HACKRF_SUCCESS;
}

/**
 * @brief Verify emit behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param pairs Test parameter controlling this contract scenario.
 */
static void Emit(int pairs)
{
    uint8_t buffer[128];
    hackrf_transfer transfer;
    int k;
    CHECK(pairs * 2 < (int)sizeof(buffer));
    memset(&transfer, 0, sizeof(transfer));
    for (k = 0; k < pairs; ++k) {
        buffer[k * 2] = (uint8_t)k;
        buffer[k * 2 + 1] = (uint8_t)(-k);
    }
    transfer.buffer = buffer;
    transfer.buffer_length = (int)sizeof(buffer);
    transfer.valid_length = pairs * 2 + oddTransfer;
    transfer.rx_ctx = receiveContext;
    if (receiveCallback(&transfer) != 0) {
        alive = 0;
    }
    memset(buffer, 0xff, sizeof(buffer)); /* Prove callback data was copied. */
}

/**
 * @brief Store the borrowed RX callback and emit the initial fixture transfer.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @param callback Borrowed RX callback retained until stop.
 * @param context Borrowed callback context retained until stop.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_start_rx(hackrf_device *device, hackrf_sample_block_cb_fn callback,
                            void *context)
{
    (void)device;
    CHECK(antennaConfigured == expectAntennaPower);
    antennaConfigured = 0;
    receiveCallback = callback;
    receiveContext = context;
    alive = 1;
    Emit(initialPairs);
    return HACKRF_SUCCESS;
}

/**
 * @brief Report whether the simulated RX stream is active.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @return HACKRF_TRUE while active, otherwise HACKRF_ERROR_STREAMING_STOPPED.
 */
int ADDCALL hackrf_is_streaming(hackrf_device *device)
{
    (void)device;
    return (alive) != 0 ? HACKRF_TRUE : HACKRF_ERROR_STREAMING_STOPPED;
}

/**
 * @brief Mark the simulated RX stream stopped.
 * @details Test-only implementation of the external C ABI; never linked into the
 * receiver executable. Assertions terminate on a configuration mismatch.
 * @param device Static fixture device handle; no heap ownership is transferred.
 * @return HACKRF_SUCCESS except the explicitly injected failure.
 */
int ADDCALL hackrf_stop_rx(hackrf_device *device)
{
    (void)device;
    alive = 0;
    return HACKRF_SUCCESS;
}

/**
 * @brief Verify destroy source behaviour.
 *
 * @details
 * Test-only helper exercising the named contract with deterministic inputs. Caller owns
 * fixture/context storage; assertion failures abort the test.
 *
 * @param f Caller-owned test fixture or output storage used by this helper.
 * @param e Optional diagnostic output used for test failures.
 */
static void DestroySource(TNgFrontend *f, TNgError *e)
{
    CHECK(f->ops->stop(f->context, e) == NG_OK);
    f->ops->destroy(f->context);
    CHECK(initialized == 0);
}

/** @brief Compare every callback alignment with an offline whole-packet reference. */
static void CheckDetectorPartitions(void)
{
    enum { STREAM_BYTES = 3 * NG_HACKRF_HISTORY_BYTES + 2 * NG_HACKRF_PACKET_BYTES };

    static unsigned char payload[STREAM_BYTES];
    const size_t targets[] = {0, NG_HACKRF_HISTORY_BYTES,
                              2 * NG_HACKRF_HISTORY_BYTES + NG_HACKRF_PACKET_BYTES};
    for (size_t scenario = 0; scenario < sizeof(targets) / sizeof(targets[0]); ++scenario) {
        for (size_t offset = 0; offset < STREAM_BYTES; offset += NG_HACKRF_PACKET_BYTES) {
            unsigned packetIndex = (unsigned)(offset / NG_HACKRF_PACKET_BYTES);
            memset(payload + offset, (int)packetIndex, NG_HACKRF_PACKET_BYTES);
        }
        size_t duplicate = targets[scenario];
        if (duplicate != 0) {
            memcpy(payload + duplicate, payload + duplicate - NG_HACKRF_HISTORY_BYTES,
                   NG_HACKRF_PACKET_BYTES);
        }
        uint64_t expected = 0;
        for (size_t offset = NG_HACKRF_HISTORY_BYTES; offset < STREAM_BYTES;
             offset += NG_HACKRF_PACKET_BYTES) {
            if (memcmp(payload + offset, payload + offset - NG_HACKRF_HISTORY_BYTES,
                       NG_HACKRF_PACKET_BYTES) == 0) {
                expected = offset / 2u + 1u;
                break;
            }
        }
        CHECK(expected == (duplicate ? duplicate / 2u + 1u : 0u));
        for (size_t alignment = 0; alignment < NG_HACKRF_PACKET_BYTES; alignment += 2) {
            TNgHackrfContinuity continuity = {0};
            const size_t partitions[] = {alignment, NG_HACKRF_HISTORY_BYTES + 514u,
                                         NG_HACKRF_HISTORY_BYTES - 512u, STREAM_BYTES};
            size_t offset = 0;
            for (size_t part = 0; part < sizeof(partitions) / sizeof(partitions[0]); ++part) {
                size_t length = partitions[part] < STREAM_BYTES - offset ? partitions[part]
                                                                         : STREAM_BYTES - offset;
                if (length == 0) {
                    continue;
                }
                int detected =
                    NgHackrfRepeatedPacket(&continuity, payload + offset, length, offset / 2u);
                offset += length;
                if (detected) {
                    CHECK(expected != 0 && offset >= duplicate + NG_HACKRF_PACKET_BYTES);
                    break;
                }
                CHECK(expected == 0 || offset < duplicate + NG_HACKRF_PACKET_BYTES);
            }
            CHECK(continuity.repeatedPair == expected);
        }
    }
}

/** Reject repeated packets before publication, including split vendor callbacks. */
static void CheckContinuity(void)
{
    TNgConfig config;
    TNgFrontend frontend;
    TNgError error = {{0}};
    TNgIqView view;
    TNgFrontendStats stats;
    uint8_t bytes[32768 + 512];
    hackrf_transfer transfer = {0};
    NgConfigDefaults(&config);
    config.frontend = NG_FRONTEND_HACKRF;
    config.windowSamples = 16384;
    config.ingressBlocks = 4;
    initialPairs = 0;
    for (size_t byteIndex = 0; byteIndex < 32768; ++byteIndex) {
        bytes[byteIndex] = (uint8_t)(byteIndex * 17 + byteIndex / 256);
    }
    memcpy(bytes + 32768, bytes, 512);
    for (unsigned split = 0; split < 2; ++split) {
        CHECK(NgHackrfOpen(&config, &frontend, &error) == NG_OK);
        CHECK(frontend.ops->start(frontend.context, &error) == NG_OK && overrunLimit == 1);
        transfer.rx_ctx = receiveContext;
        transfer.buffer = bytes;
        transfer.buffer_length = (int)sizeof(bytes);
        transfer.valid_length = (int)sizeof(bytes);
        if (split) {
            transfer.valid_length = 32768 + 42;
            CHECK(receiveCallback(&transfer) == 0);
            transfer.buffer += transfer.valid_length;
            transfer.valid_length = 512 - 42;
        }
        CHECK(receiveCallback(&transfer) != 0);
        CHECK(frontend.ops->acquire(frontend.context, &view, 0, &error) == NG_ERROR);
        CHECK(strstr(error.message, "repeated IQ packet at pair 16384") != NULL);
        frontend.ops->stats(frontend.context, &stats);
        CHECK(stats.transportErrors == 1 && stats.receivedSamples == (split ? 16405u : 0u));
        DestroySource(&frontend, &error);
        CHECK(overrunLimit == 0);
    }
    /* Even the last differing byte must prevent a false duplicate report. */
    bytes[sizeof(bytes) - 1] ^= 1;
    CHECK(NgHackrfOpen(&config, &frontend, &error) == NG_OK);
    CHECK(frontend.ops->start(frontend.context, &error) == NG_OK);
    transfer.rx_ctx = receiveContext;
    transfer.buffer = bytes;
    transfer.valid_length = (int)sizeof(bytes);
    CHECK(receiveCallback(&transfer) == 0);
    for (unsigned blockIndex = 0; blockIndex < 2; ++blockIndex) {
        CHECK(frontend.ops->acquire(frontend.context, &view, 0, &error) == NG_OK);
        frontend.ops->release(frontend.context);
    }
    shortfalls = 1;
    CHECK(frontend.ops->acquire(frontend.context, &view, 0, &error) == NG_ERROR);
    CHECK(strstr(error.message, "firmware shortfalls=1") != NULL);
    DestroySource(&frontend, &error);
    shortfalls = 0;
    overrunResult = HACKRF_ERROR_LIBUSB;
    CHECK(NgHackrfOpen(&config, &frontend, &error) == NG_OK);
    CHECK(frontend.ops->start(frontend.context, &error) == NG_ERROR && !alive);
    CHECK(strstr(error.message, "overrun protection") != NULL);
    DestroySource(&frontend, &error);
    overrunResult = HACKRF_SUCCESS;
    initialPairs = 6;
}

/**
 * @brief Run the C contract test executable.
 *
 * @details
 * Assertions abort with a nonzero process status on contract failures. This executable is
 * development tooling, not receiver runtime.
 *
 * @return Zero if every contract assertion passes.
 */
int main(void)
{
    TNgConfig c;
    TNgFrontend f;
    TNgError e = {{0}};
    TNgIqView v;
    TNgFrontendStats stats;
    CheckDetectorPartitions();
    CheckContinuity();
    NgConfigDefaults(&c);
    c.frontend = NG_FRONTEND_HACKRF;
    c.windowSamples = 4;
    c.ingressBlocks = 2;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.info.bandwidthHz == 15000000);
    CHECK(f.ops->start(f.context, &e) == NG_OK);
    CHECK(antennaRequests == 0);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_OK);
    CHECK(v.meta.count == 4 && v.samples[3].i == 3 && v.samples[3].q == -3);
    {
        TNgConfig secondConfig = c;
        TNgFrontend secondSource = {0};
        FILE *devices = fopen("ngene_hackrf_devices.txt", "w");
        CHECK(devices != NULL);
        fixtureDevices = 2;
        CHECK(NgHackrfList(devices, &e) == NG_OK && initialized == 1 && openHandles == 1);
        CHECK(fclose(devices) == 0 && remove("ngene_hackrf_devices.txt") == 0);
        CHECK(NgHackrfOpen(&secondConfig, &secondSource, &e) == NG_ERROR);
        strcpy(secondConfig.serial, "device");
        CHECK(NgHackrfOpen(&secondConfig, &secondSource, &e) == NG_ERROR);
        CHECK(strstr(e.message, "found 2") != NULL);
        strcpy(secondConfig.serial, "second-device");
        failRate = 1;
        CHECK(NgHackrfOpen(&secondConfig, &secondSource, &e) == NG_ERROR);
        failRate = 0;
        CHECK(alive && initialized == 1 && openHandles == 1);
        CHECK(NgHackrfOpen(&secondConfig, &secondSource, &e) == NG_OK);
        CHECK(openHandles == 2 && !strcmp(secondSource.info.deviceIdentifier, "second-device"));
        NgFrontendDestroy(&secondSource);
        CHECK(alive && initialized == 1 && openHandles == 1 && v.samples[3].i == 3);
        fixtureDevices = 1;
    }
    {
        TNgConfig replayConfig = c; /* Independent file-source configuration. */
        TNgFrontend replay;         /* File descriptor owns a separate window and cursor. */
        TNgIqView replayView;       /* Borrowed only until this source releases it. */
        replayConfig.frontend = NG_FRONTEND_FILE;
        replayConfig.replayRealtime = 0;
        strcpy(replayConfig.replayPath, "ngene_hackrf_parallel_replay.cs8");
        CHECK(NgTestWriteTone(replayConfig.replayPath, 32, c.sampleRateHz) == NG_OK);
        CHECK(NgFrontendOpenNative(&replayConfig, &replay, &e) == NG_OK);
        CHECK(replay.ops->start(replay.context, &e) == NG_OK);
        CHECK(replay.ops->acquire(replay.context, &replayView, 0, &e) == NG_OK);
        CHECK(replayView.samples != v.samples && replayView.samples[0].i == 32);
        CHECK(v.samples[3].i == 3); /* File reads cannot alter the active native ingress lease. */
        replay.ops->release(replay.context);
        CHECK(replay.ops->stop(replay.context, &e) == NG_OK);
        NgFrontendDestroy(&replay);
        CHECK(alive != 0 && initialized != 0);
        CHECK(remove(replayConfig.replayPath) == 0);
    }
    f.ops->release(f.context);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_OK);
    CHECK(v.meta.firstSample == 4 && v.meta.count == 2);
    f.ops->release(f.context);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_TIMEOUT);
    DestroySource(&f, &e);
    initialPairs = 10;
    c.overflowPolicy = NG_OVERFLOW_DROP_NEWEST;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.ops->start(f.context, &e) == NG_OK);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_OK);
    f.ops->release(f.context);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_OK);
    f.ops->release(f.context);
    Emit(3);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_OK);
    CHECK(v.meta.firstSample == 10);
    f.ops->release(f.context);
    CHECK(f.ops->stop(f.context, &e) == NG_OK);
    f.ops->stats(f.context, &stats);
    CHECK(stats.receivedSamples == 13 && stats.droppedSamples == 2);
    CHECK(stats.firstTransferSamples == 10 && stats.firstTransferSeconds >= 0);
    f.ops->destroy(f.context);
    CHECK(initialized == 0);
    c.overflowPolicy = NG_OVERFLOW_STOP;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.ops->start(f.context, &e) == NG_OK);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_ERROR);
    CHECK(strstr(e.message, "ingress overflow") != NULL &&
          strstr(e.message, "queue high-water 2/2 blocks") != NULL);
    DestroySource(&f, &e);
    initialPairs = 2;
    oddTransfer = 1;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.ops->start(f.context, &e) == NG_OK);
    CHECK(f.ops->acquire(f.context, &v, 0, &e) == NG_ERROR);
    DestroySource(&f, &e);
    oddTransfer = 0;
    failRate = 1;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_ERROR);
    CHECK(initialized == 0);
    failRate = 0;
    c.antennaPower = 1;
    expectAntennaPower = 1;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.ops->start(f.context, &e) == NG_OK);
    CHECK(antennaRequests == 1);
    DestroySource(&f, &e);
    failAntenna = 1;
    CHECK(NgHackrfOpen(&c, &f, &e) == NG_OK);
    CHECK(f.ops->start(f.context, &e) == NG_ERROR);
    CHECK(strstr(e.message, "antenna power configuration failed") != NULL);
    CHECK(antennaRequests == 2 && !alive);
    DestroySource(&f, &e);
    failAntenna = 0;
    {
        TNgFrontendCaps caps;
        int powerRequests = antennaRequests;
        for (fixtureBoard = 1; fixtureBoard <= 5; ++fixtureBoard) {
            CHECK(NgHackrfCapabilities(&c, &caps, &e) == NG_OK);
            CHECK(caps.gainPolicy == (fixtureBoard < 4    ? NG_GAIN_POLICY_HACKRF_MAX2837
                                      : fixtureBoard == 4 ? NG_GAIN_POLICY_HACKRF_MAX2839
                                                          : NG_GAIN_POLICY_HACKRF_MAX2831));
            CHECK(!strcmp(caps.deviceSerial, "test-device") && caps.boardRevision == 9);
            CHECK(!initialized && !alive && antennaRequests == powerRequests);
        }
        fixtureBoard = 255;
        CHECK(NgHackrfCapabilities(&c, &caps, &e) == NG_OK &&
              caps.gainPolicy == NG_GAIN_POLICY_UNAVAILABLE);
        failIdentity = 1;
        CHECK(NgHackrfCapabilities(&c, &caps, &e) == NG_ERROR && !initialized && !alive);
    }
    puts("PASS: native HackRF API config, callback lifetime, overflow/drop indices, malformed "
         "transfer and cleanup (simulated driver)");
    return 0;
}
