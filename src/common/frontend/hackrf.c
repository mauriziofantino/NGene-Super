/** @file hackrf.c @brief Native libhackrf adapter. No RF transmission or firmware writes. */
#include "common/frontend/hackrf_adapter.h"
#include "common/frontend/hackrf_continuity.h"
#include "common/frontend/ingress.h"
#include "common/platform/platform.h"
#include <hackrf.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/** @brief Apply one native vendor setting; clean up the owned source on failure. */
#define SET_HACKRF(call)                                                                           \
    do {                                                                                           \
        code = (call);                                                                             \
        if (code != HACKRF_SUCCESS) {                                                              \
            NgFail(error, "%s: %s", #call, hackrf_error_name((enum hackrf_error)code));            \
            goto failed;                                                                           \
        }                                                                                          \
    } while (0)

/** @brief Native USB/device state and preallocated copied callback ingress. */
typedef struct {
    /** Native device handle or copied device identity; owned for this instance lifetime. */
    hackrf_device *device;
    /** Shared existing ingress ring and common integrity counters. */
    TNgIngress ingress;
    /** Copied validated startup settings. */
    TNgConfig config;
    /** Repeat detector updated only by the callback until the atomic failure publication. */
    TNgHackrfContinuity continuity;
    /** The device has been armed to stop on the first receive overrun. */
    int overrunArmed;
    /** Nonzero after transport start and before a successful stop. */
    int started;
    /** One-run guard: a stopped ring must never be restarted. */
    int hasRun;
    /** Monotonic host timestamp captured before starting asynchronous RX. */
    double requestSeconds;
    /** Nonzero while this instance holds a reference to the SDK context. */
    int libraryHeld;
    /** Copied device serial retained after enumeration resources are released. */
    char serial[128];
} TNgHackrfSource;

/** Serializes calls that update the SDK's global USB context and open device count. */
static TNgStaticMutex libraryMutex = NG_STATIC_MUTEX_INITIALIZER;
/** Number of device sessions and enumerations holding the SDK context. */
static size_t libraryUsers;

/** @brief Retain the SDK context under libraryMutex. */
static int RetainLibrary(TNgError *error)
{
    if (libraryUsers == SIZE_MAX) {
        return NgFail(error, "HackRF library reference count exhausted");
    }
    if (libraryUsers == 0) {
        int result = hackrf_init();
        if (result != HACKRF_SUCCESS) {
            return NgFail(error, "hackrf_init: %s", hackrf_error_name((enum hackrf_error)result));
        }
    }
    ++libraryUsers;
    return NG_OK;
}

/** @brief Release a retained SDK context under libraryMutex after freeing vendor resources. */
static void ReleaseLibrary(void)
{
    if (--libraryUsers == 0) {
        (void)hackrf_exit();
    }
}

/** @brief Close the device and release its SDK reference if present. */
static void CloseDevice(TNgHackrfSource *source)
{
    NgStaticMutexLock(&libraryMutex);
    if (source->device != NULL) {
        (void)hackrf_close(source->device);
        source->device = NULL;
    }
    if (source->libraryHeld) {
        ReleaseLibrary();
        source->libraryHeld = 0;
    }
    NgStaticMutexUnlock(&libraryMutex);
}

/**
 * @brief Copy vendor-owned IQ bytes into bounded ingress chunks.
 *
 * @details
 * Vendor callback thread only. Validates even byte count/index bounds, preserves signed CI8
 * bits, updates loss indices and honors stop/drop-newest policy. No allocation, disk/network
 * I/O or vendor API calls.
 *
 * @param transfer Borrowed libhackrf transfer; rx_ctx points to source state.
 *
 * @return Zero for a consumed transfer; -1 to stop reception after invalid data/overflow.
 */
static int OnSamples(hackrf_transfer *transfer)
{
    TNgHackrfSource *source = transfer->rx_ctx;
    TNgIqView view = {0};
    if (transfer->valid_length < 0 || (transfer->valid_length & 1) != 0 ||
        transfer->valid_length > transfer->buffer_length ||
        (transfer->valid_length != 0 && transfer->buffer == NULL)) {
        NgIngressTransportError(&source->ingress);
        return -1;
    }
    if (transfer->valid_length == 0) {
        return 0;
    }
    view.samples = (const TNgIq8 *)(const void *)transfer->buffer;
    view.format = NG_FORMAT_CI8;
    view.meta.firstSample = source->ingress.received;
    view.meta.count = (size_t)transfer->valid_length / 2u;
    if (view.meta.firstSample > UINT64_MAX - view.meta.count ||
        NgHackrfRepeatedPacket(&source->continuity, transfer->buffer,
                               (size_t)transfer->valid_length, view.meta.firstSample)) {
        NgIngressTransportError(&source->ingress);
        return -1;
    }
    if (!view.meta.firstSample) {
        /* A callback observes a filled USB buffer. Its arrival cannot serve
         * as UTC of the first ADC sample. Publish the measured interval once. */
        const double elapsed = NgMonotonicSeconds() - source->requestSeconds;
        NgMutexLock(&source->ingress.mutex);
        source->ingress.published.firstTransferSamples = view.meta.count;
        source->ingress.published.firstTransferSeconds = elapsed;
        NgMutexUnlock(&source->ingress.mutex);
    }
    return NgIngressSubmit(&source->ingress, &view) == NG_OK ? 0 : -1;
}

/**
 * @brief Start the HackRF sample source.
 *
 * @details
 * Receiver-thread lifecycle operation. Starts the vendor asynchronous RX callback after
 * ingress allocation; one run per source instance.
 *
 * @param context Owned source context.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR on lifecycle/vendor failure.
 */
static int Start(void *context, TNgError *error)
{
    TNgHackrfSource *s = context;
    int code;
    if (s->hasRun != 0) {
        return NgFail(error, "HackRF instance supports one run");
    }
    s->hasRun = 1;
    /* Firmware disables antenna power in idle mode. Match the upstream RX
     * utility: issue this USB command only when power was explicitly enabled,
     * before callbacks can fill ingress while the receiver is starting. */
    if (s->config.antennaPower != 0) {
        code = hackrf_set_antenna_enable(s->device, 1);
        if (code != HACKRF_SUCCESS) {
            return NgFail(error, "HackRF antenna power configuration failed: %s",
                          hackrf_error_name((enum hackrf_error)code));
        }
    }
    /* The M0 stops at its first shortfall. No USB polling on the data path. */
    code = hackrf_set_rx_overrun_limit(s->device, 1);
    if (code != HACKRF_SUCCESS && code != HACKRF_ERROR_USB_API_VERSION) {
        return NgFail(error, "Cannot arm HackRF RX overrun protection: %s",
                      hackrf_error_name((enum hackrf_error)code));
    }
    s->overrunArmed = code == HACKRF_SUCCESS;
    s->requestSeconds = NgMonotonicSeconds();
    code = hackrf_start_rx(s->device, OnSamples, s);
    if (code != HACKRF_SUCCESS) {
        NgIngressTransportError(&s->ingress);
        return NgFail(error, "hackrf_start_rx: %s", hackrf_error_name((enum hackrf_error)code));
    }
    s->started = 1;
    return NG_OK;
}

static int CallbackFailure(TNgHackrfSource *s, int failure, TNgError *error)
{
    if (failure == 2) {
        TNgFrontendStats stats;
        NgIngressSnapshot(&s->ingress, 0, &stats);
        return NgFail(error,
                      "HackRF callback stopped: ingress overflow after %.3f s of input "
                      "(queue high-water %zu/%zu blocks)",
                      (double)stats.receivedSamples / (double)s->config.sampleRateHz,
                      stats.ingress.highWaterBlocks, stats.ingress.capacityBlocks);
    }
    if (s->continuity.repeatedPair) {
        return NgFail(error,
                      "HackRF RX stopped: repeated IQ packet at pair %" PRIu64
                      " (lag 16384 pairs). RF continuity lost, transfer rejected",
                      s->continuity.repeatedPair - 1);
    }
    return NgFail(error, "HackRF callback stopped: invalid transfer/index");
}

/**
 * @brief Borrow the next HackRF complex sample block.
 *
 * @details
 * One reader/lease at a time. Reads the ingress queue and surfaces callback failures; samples
 * stay valid until release.
 *
 * @param context Owned source context.
 * @param view Receives borrowed view.
 * @param timeoutMs Maximum wait in milliseconds.
 * @param error Optional error destination.
 *
 * @return NG_OK for a borrowed block; NG_TIMEOUT for pacing/empty input; NG_END at EOF;
 * NG_ERROR on lifecycle/transport failure.
 */
static int Acquire(void *context, TNgIqView *view, unsigned timeoutMs, TNgError *error)
{
    TNgHackrfSource *s = context;
    int result;
    int failure;
    failure = NgAtomicGet(&s->ingress.failure);
    if (failure != 0) {
        return CallbackFailure(s, failure, error);
    }
    result = NgRingAcquire(s->ingress.ring, view, timeoutMs);
    /* A failing producer can close the ring while this reader is asleep.
     * Never interpret that wakeup as clean EOF. A successful lease stays valid
     * and is processed normally; the next acquire surfaces the terminal error. */
    failure = NgAtomicGet(&s->ingress.failure);
    if (result != NG_OK && failure != 0) {
        return CallbackFailure(s, failure, error);
    }
    if (result == NG_TIMEOUT && s->overrunArmed) {
        hackrf_m0_state state = {0};
        if (hackrf_get_m0_state(s->device, &state) == HACKRF_SUCCESS &&
            (state.num_shortfalls || state.error)) {
            NgIngressTransportError(&s->ingress);
            return NgFail(error,
                          "HackRF RX stopped: firmware shortfalls=%u, M0 error=%u. "
                          "RF continuity lost",
                          (unsigned)state.num_shortfalls, (unsigned)state.error);
        }
    }
    if (result == NG_TIMEOUT && hackrf_is_streaming(s->device) != HACKRF_TRUE) {
        NgIngressTransportError(&s->ingress);
        return NgFail(error,
                      "HackRF stream stopped/disconnected; duration of missing RF data is unknown");
    }
    return result;
}

/**
 * @brief Relinquish the HackRF source sample lease.
 *
 * @details
 * Caller must stop using the view before return. No allocation or filesystem/network work.
 *
 * @param context Owned source context with an outstanding lease.
 */
static void Release(void *context)
{
    NgRingRelease(((TNgHackrfSource *)context)->ingress.ring);
}

/**
 * @brief Stop the HackRF source transport.
 *
 * @details
 * Called outside the vendor sample callback. Stops asynchronous RX before final
 * counters/destroy.
 *
 * @param context Owned source context.
 * @param error Optional error destination.
 *
 * @return NG_OK on success; NG_ERROR on vendor stop failure.
 */
static int Stop(void *context, TNgError *error)
{
    TNgHackrfSource *s = context;
    int result = HACKRF_SUCCESS;
    if (s->started != 0) {
        result = hackrf_stop_rx(s->device);
        s->started = 0;
    }
    NgRingClose(s->ingress.ring);
    if (result != HACKRF_SUCCESS && result != HACKRF_ERROR_STREAMING_STOPPED) {
        return NgFail(error, "hackrf_stop_rx: %s", hackrf_error_name((enum hackrf_error)result));
    }
    return NG_OK;
}

/**
 * @brief Copy HackRF frontend sample/loss counters.
 *
 * @details
 * Called by receiver thread; returns known software losses, not every RF/USB event. Counters
 * are copied under a publication mutex.
 *
 * @param context Owned source context.
 * @param out Receives copied counters in complex pairs.
 */
static void Stats(void *context, TNgFrontendStats *out)
{
    TNgHackrfSource *s = context;
    NgIngressSnapshot(&s->ingress, s->started == 0, out);
}

/**
 * @brief Release the HackRF source context after transport stops.
 *
 * @details
 * No outstanding reader view or callback may use the storage. Closes vendor device/library and
 * destroys ingress/counter resources.
 *
 * @param context Owned source context to consume.
 */
static void Destroy(void *context)
{
    TNgHackrfSource *s = context;
    if (s == NULL) {
        return;
    }
    if (s->started != 0) {
        (void)hackrf_stop_rx(s->device);
    }
    if (s->device != NULL) {
        if (s->overrunArmed) {
            (void)hackrf_set_rx_overrun_limit(s->device, 0);
        }
    }
    CloseDevice(s);
    NgIngressDestroy(&s->ingress);
    free(s);
}

/** @brief Open one device selected by full serial or a unique legacy suffix. */
static int OpenDevice(const TNgConfig *config, TNgHackrfSource *source, TNgError *error)
{
    size_t requestedLength = strlen(config->serial);
    int matchedIndex = -1;
    unsigned matchCount = 0;
    int result = NG_ERROR;

    NgStaticMutexLock(&libraryMutex);
    if (RetainLibrary(error) != NG_OK) {
        NgStaticMutexUnlock(&libraryMutex);
        return NG_ERROR;
    }
    source->libraryHeld = 1;
    hackrf_device_list_t *list = hackrf_device_list();
    if (list == NULL) {
        NgFail(error, "Cannot enumerate HackRF devices");
    } else {
        for (int deviceIndex = 0; deviceIndex < list->devicecount; ++deviceIndex) {
            const char *serial = list->serial_numbers[deviceIndex];
            size_t serialLength = serial != NULL ? strlen(serial) : 0;
            if (requestedLength == 0 ||
                (serialLength >= requestedLength &&
                 strcmp(serial + serialLength - requestedLength, config->serial) == 0)) {
                ++matchCount;
                matchedIndex = deviceIndex;
            }
        }
        if (matchCount != 1) {
            NgFail(error, "Expected one matching HackRF, found %u. Select a unique frontend.serial",
                   matchCount);
        } else {
            const char *serial = list->serial_numbers[matchedIndex];
            int code = hackrf_device_list_open(list, matchedIndex, &source->device);
            if (code == HACKRF_SUCCESS) {
                snprintf(source->serial, sizeof(source->serial), "%s",
                         serial ? serial : "unavailable");
                result = NG_OK;
            } else {
                NgFail(error, "Cannot open HackRF: %s", hackrf_error_name((enum hackrf_error)code));
            }
        }
        hackrf_device_list_free(list);
    }
    NgStaticMutexUnlock(&libraryMutex);
    return result;
}

/** Immutable native operations table; no per-run mutable state. */
static const TNgFrontendOps operations = {Start, Acquire, Release, Stop, Stats, Destroy};

/**
 * @brief Create and configure the native HackRF source adapter.
 *
 * @details
 * Acquires vendor-library/device resources, applies hardware sample rate/tuning/gains and
 * allocates ingress storage. Reception begins only through the frontend start operation.
 * Caller destroys after stop.
 *
 * Parameter config: Validated HackRF configuration.
 * Parameter frontend: Receives owned frontend descriptor on success.
 * Parameter error: Optional device/configuration error destination.
 *
 * Result: NG_OK on success; NG_ERROR for library, USB, configuration or allocation errors.
 */
int NgHackrfOpen(const TNgConfig *config, TNgFrontend *frontend, TNgError *error)
{
    TNgHackrfSource *s = calloc(1, sizeof(*s));
    uint32_t bandwidth;
    int code;
    if (s == NULL) {
        return NgFail(error, "Cannot allocate HackRF adapter");
    }
    s->config = *config;
    if (NgIngressInit(&s->ingress, config, NG_FORMAT_CI8, error) != NG_OK) {
        free(s);
        return NG_ERROR;
    }
    if (OpenDevice(config, s, error) != NG_OK) {
        goto failed;
    }
    bandwidth = config->bandwidthHz == 0
                    ? hackrf_compute_baseband_filter_bw_round_down_lt(config->sampleRateHz)
                    : config->bandwidthHz;
    if (bandwidth == 0 || hackrf_compute_baseband_filter_bw(bandwidth) != bandwidth) {
        NgFail(error, "Unsupported HackRF bandwidth: %u Hz", bandwidth);
        goto failed;
    }
    SET_HACKRF(hackrf_set_sample_rate(s->device, (double)config->sampleRateHz));
    SET_HACKRF(hackrf_set_baseband_filter_bandwidth(s->device, bandwidth));
    SET_HACKRF(hackrf_set_freq(s->device, config->centerFrequencyHz));
    SET_HACKRF(hackrf_set_lna_gain(s->device, config->lnaGainDb));
    SET_HACKRF(hackrf_set_vga_gain(s->device, config->vgaGainDb));
    SET_HACKRF(hackrf_set_amp_enable(s->device, (uint8_t)config->rfAmp));
    frontend->ops = &operations;
    frontend->context = s;
    frontend->info.sampleRateHz = config->sampleRateHz;
    frontend->info.centerFrequencyHz = config->centerFrequencyHz;
    frontend->info.signalFrequencyHz =
        (config->signalFrequencyHz) != 0 ? config->signalFrequencyHz : config->centerFrequencyHz;
    frontend->info.digitalIfHz =
        (int64_t)frontend->info.signalFrequencyHz - (int64_t)config->centerFrequencyHz;
    frontend->info.bandwidthHz = bandwidth;
    frontend->info.format = NG_FORMAT_CI8;
    frontend->info.sourceName = "hackrf";
    frontend->info.clockDomain = "device-no-hardware-timestamp";
    frontend->info.deviceIdentifier = s->serial;
    return NG_OK;
failed:
    Destroy(s);
    return NG_ERROR;
}

/**
 * @brief Enumerate devices with the compiled libhackrf API.
 *
 * @details
 * Internal implementation of NgFrontendListHackrf; owns temporary vendor enumeration resources
 * only.
 *
 * Parameter output: Writable output stream retained by caller.
 * Parameter error: Optional vendor error destination.
 *
 * Result: NG_OK on success; NG_ERROR for initialization/enumeration failures.
 */
int NgHackrfList(FILE *output, TNgError *error)
{
    hackrf_device_list_t *list;
    NgStaticMutexLock(&libraryMutex);
    if (RetainLibrary(error) != NG_OK) {
        NgStaticMutexUnlock(&libraryMutex);
        return NG_ERROR;
    }
    list = hackrf_device_list();
    NgStaticMutexUnlock(&libraryMutex);
    if (list == NULL) {
        NgStaticMutexLock(&libraryMutex);
        ReleaseLibrary();
        NgStaticMutexUnlock(&libraryMutex);
        return NgFail(error, "Cannot enumerate HackRF devices");
    }
    fprintf(output, "libhackrf %s; devices=%d\n", hackrf_library_version(), list->devicecount);
    for (int deviceIndex = 0; deviceIndex < list->devicecount; ++deviceIndex) {
        fprintf(output, "%d serial=%s\n", deviceIndex,
                list->serial_numbers[deviceIndex] == NULL ? "unavailable"
                                                          : list->serial_numbers[deviceIndex]);
    }
    NgStaticMutexLock(&libraryMutex);
    hackrf_device_list_free(list);
    ReleaseLibrary();
    NgStaticMutexUnlock(&libraryMutex);
    return NG_OK;
}

/** @brief Read board identity without changing gains, tuning, antenna power or RX state. */
int NgHackrfCapabilities(const TNgConfig *config, TNgFrontendCaps *caps, TNgError *error)
{
    TNgHackrfSource source = {0};
    uint8_t board = 255, revision = 0;
    int rc = NG_ERROR;
    memset(caps, 0, sizeof(*caps));
    if (OpenDevice(config, &source, error) != NG_OK) {
        goto done;
    }
    if (hackrf_board_id_read(source.device, &board) != HACKRF_SUCCESS) {
        NgFail(error, "Cannot identify HackRF board for gain calibration");
        goto done;
    }
    /* Numeric native IDs also work with older installed headers lacking Pro names. */
    switch (board) {
    case 1:
    case 2:
    case 3:
        caps->gainPolicy = NG_GAIN_POLICY_HACKRF_MAX2837;
        snprintf(caps->deviceModel, sizeof(caps->deviceModel), "HackRF board %u / MAX2837", board);
        break;
    case 4:
        caps->gainPolicy = NG_GAIN_POLICY_HACKRF_MAX2839;
        strcpy(caps->deviceModel, "HackRF One r9 / MAX2839");
        break;
    case 5:
        caps->gainPolicy = NG_GAIN_POLICY_HACKRF_MAX2831;
        strcpy(caps->deviceModel, "HackRF Pro / MAX2831");
        break;
    default:
        snprintf(caps->deviceModel, sizeof(caps->deviceModel), "Unknown HackRF board %u", board);
        break;
    }
    if (hackrf_board_rev_read(source.device, &revision) == HACKRF_SUCCESS) {
        caps->boardRevision = revision;
    }
    snprintf(caps->deviceSerial, sizeof(caps->deviceSerial), "%s", source.serial);
    caps->format = NG_FORMAT_CI8;
    caps->sampleRateMinHz = NG_HACKRF_MIN_SAMPLE_RATE_HZ;
    caps->sampleRateMaxHz = NG_FRONTEND_MAX_SAMPLE_RATE_HZ;
    caps->frequencyMaxHz = UINT64_C(6000000000);
    rc = NG_OK;
done:
    CloseDevice(&source);
    return rc;
}
