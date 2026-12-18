/** @file pluto.c @brief USB receive adapter for ADALM-Pluto through libiio 0.x. */
#include "common/frontend/pluto.h"
#include <errno.h>
#include <iio.h>
#include <stdlib.h>
#include <string.h>

/** One buffer and decoded 12-bit I/Q workspace owned by the native reader. */
typedef struct {
    struct iio_context *context;
    struct iio_device *receiver;
    struct iio_channel *inPhase;
    struct iio_channel *quadrature;
    struct iio_buffer *buffer;
    int16_t *samples;
    size_t windowSamples;
    uint64_t receivedSamples;
    char serial[96];
} TNgPluto;

/** Locate Pluto USB contexts by product and optionally select a hardware serial. */
static int FindPluto(const char *serial, FILE *output, struct iio_context **selected,
                     TNgError *error)
{
    struct iio_scan_context *scan = iio_create_scan_context("usb", 0);
    struct iio_context_info **entries = NULL;
    if (!scan) {
        return NgFail(error, "Cannot create Pluto USB scan (%d)", errno);
    }
    const ssize_t count = iio_scan_context_get_info_list(scan, &entries);
    unsigned matches = 0;
    for (ssize_t index = 0; index < count; ++index) {
        const char *description = iio_context_info_get_description(entries[index]);
        const char *uri = iio_context_info_get_uri(entries[index]);
        if (!description || !uri || !strstr(description, "0456:b673")) {
            continue;
        }
        if (output) {
            fprintf(output, "PlutoSDR %s [%s]\n", description, uri);
            ++matches;
            continue;
        }
        struct iio_context *context = iio_create_context_from_uri(uri);
        if (!context) {
            if (serial[0] == '\0' || strstr(description, serial)) {
                if (*selected) {
                    iio_context_destroy(*selected);
                    *selected = NULL;
                }
                NgFail(error, "Cannot open Pluto at %s (%d)", uri, errno);
                iio_context_info_list_free(entries);
                iio_scan_context_destroy(scan);
                return NG_ERROR;
            }
            continue;
        }
        const char *deviceSerial = iio_context_get_attr_value(context, "hw_serial");
        if (serial[0] == '\0' || (deviceSerial && strcmp(serial, deviceSerial) == 0)) {
            ++matches;
            if (!*selected) {
                *selected = context;
                continue;
            }
        }
        iio_context_destroy(context);
    }
    iio_context_info_list_free(entries);
    iio_scan_context_destroy(scan);
    if (count < 0) {
        return NgFail(error, "Pluto USB scan failed (%d)", (int)count);
    }
    if (output) {
        fprintf(output, "PlutoSDR devices=%u\n", matches);
    } else if (matches != 1) {
        if (*selected) {
            iio_context_destroy(*selected);
            *selected = NULL;
        }
        return NgFail(error, matches ? "Select a Pluto USB serial when multiple units are present"
                                     : "Requested Pluto USB device not found");
    }
    return NG_OK;
}

/** Start the ADC DMA stream after configuration, on the reader thread. */
static int Start(void *context, TNgError *error)
{
    TNgPluto *source = context;
    source->buffer = iio_device_create_buffer(source->receiver, source->windowSamples, false);
    return source->buffer ? NG_OK : NgFail(error, "Cannot start Pluto RX buffer (%d)", errno);
}

/** Convert the two scan elements without reducing the 12-bit ADC precision. */
static int Acquire(void *context, TNgIqView *view, unsigned timeoutMs, TNgError *error)
{
    TNgPluto *source = context;
    (void)timeoutMs;
    const ssize_t bytes = iio_buffer_refill(source->buffer);
    const ptrdiff_t stride = iio_buffer_step(source->buffer);
    if (bytes <= 0 || stride != 4 || bytes % stride != 0 ||
        (size_t)(bytes / stride) > source->windowSamples) {
        return NgFail(error, "Pluto RX refill failed or invalid I/Q layout (%lld)",
                      (long long)bytes);
    }
    const size_t pairs = (size_t)(bytes / stride);
    const char *inPhase = iio_buffer_first(source->buffer, source->inPhase);
    const char *quadrature = iio_buffer_first(source->buffer, source->quadrature);
    for (size_t sampleIndex = 0; sampleIndex < pairs; ++sampleIndex) {
        iio_channel_convert(source->inPhase, &source->samples[2 * sampleIndex],
                            inPhase + sampleIndex * (size_t)stride);
        iio_channel_convert(source->quadrature, &source->samples[2 * sampleIndex + 1],
                            quadrature + sampleIndex * (size_t)stride);
    }
    view->samples = (const TNgIq8 *)(const void *)source->samples;
    view->format = NG_FORMAT_SC16_Q11;
    view->meta.firstSample = source->receivedSamples;
    view->meta.count = pairs;
    source->receivedSamples += pairs;
    return NG_OK;
}

/** The next refill recycles the workspace after the common stream has copied it. */
static void Release(void *context)
{
    (void)context;
}

/** Shut down DMA before releasing the libiio context. */
static int Stop(void *context, TNgError *error)
{
    TNgPluto *source = context;
    (void)error;
    if (source->buffer) {
        iio_buffer_destroy(source->buffer);
        source->buffer = NULL;
    }
    return NG_OK;
}

/** Destroy a stopped or partially initialized source. */
static void Destroy(void *context)
{
    TNgPluto *source = context;
    Stop(source, NULL);
    if (source->context) {
        iio_context_destroy(source->context);
    }
    free(source->samples);
    free(source);
}

/** Report pairs delivered by libiio. The transport provides no ADC timestamps. */
static void Stats(void *context, TNgFrontendStats *stats)
{
    const TNgPluto *source = context;
    stats->receivedSamples = source->receivedSamples;
}

/** Restrict the adapter to the expected signed 12-bit AD936x receive layout. */
static int ValidChannel(const struct iio_channel *channel)
{
    if (!channel || !iio_channel_is_scan_element(channel)) {
        return 0;
    }
    const struct iio_data_format *format = iio_channel_get_data_format(channel);
    return format && format->length == 16 && format->bits == 12 && format->is_signed &&
           format->repeat == 1;
}

int NgPlutoOpen(const TNgConfig *config, TNgFrontend *frontend, TNgError *error)
{
    static const TNgFrontendOps operations = {Start, Acquire, Release, Stop, Stats, Destroy};
    TNgPluto *source = calloc(1, sizeof(*source));
    if (!source) {
        return NgFail(error, "Cannot allocate Pluto source");
    }
    if (FindPluto(config->serial, NULL, &source->context, error) != NG_OK) {
        Destroy(source);
        return NG_ERROR;
    }
    struct iio_device *phy = iio_context_find_device(source->context, "ad9361-phy");
    source->receiver = iio_context_find_device(source->context, "cf-ad9361-lpc");
    if (!phy || !source->receiver) {
        Destroy(source);
        return NgFail(error, "Pluto is reachable but AD936x PHY or RX DMA is missing");
    }
    struct iio_channel *rx = iio_device_find_channel(phy, "voltage0", false);
    struct iio_channel *lo = iio_device_find_channel(phy, "altvoltage0", true);
    source->inPhase = iio_device_find_channel(source->receiver, "voltage0", false);
    source->quadrature = iio_device_find_channel(source->receiver, "voltage1", false);
    if (!rx || !lo || !ValidChannel(source->inPhase) || !ValidChannel(source->quadrature)) {
        Destroy(source);
        return NgFail(error, "Pluto RX channels or signed 12-bit scan layout unavailable");
    }
    long long rate, center, bandwidth;
    if (iio_context_set_timeout(source->context, 1000) < 0 ||
        iio_channel_attr_write_longlong(rx, "sampling_frequency", config->sampleRateHz) < 0 ||
        iio_channel_attr_write_longlong(rx, "rf_bandwidth", config->sampleRateHz) < 0 ||
        iio_channel_attr_write_longlong(lo, "frequency", (long long)config->centerFrequencyHz) <
            0 ||
        iio_channel_attr_write(rx, "gain_control_mode", "slow_attack") < 0 ||
        iio_channel_attr_read_longlong(rx, "sampling_frequency", &rate) < 0 ||
        iio_channel_attr_read_longlong(rx, "rf_bandwidth", &bandwidth) < 0 ||
        iio_channel_attr_read_longlong(lo, "frequency", &center) < 0 || rate <= 0 ||
        rate > UINT32_MAX || bandwidth <= 0 || bandwidth > UINT32_MAX || center <= 0) {
        Destroy(source);
        return NgFail(error, "Pluto rejected RX rate, bandwidth, LO or gain configuration");
    }
    source->windowSamples = config->windowSamples;
    source->samples = malloc(2 * source->windowSamples * sizeof(*source->samples));
    if (!source->samples) {
        Destroy(source);
        return NgFail(error, "Cannot allocate Pluto I/Q workspace");
    }
    iio_channel_enable(source->inPhase);
    iio_channel_enable(source->quadrature);
    if (iio_device_get_sample_size(source->receiver) != 4) {
        Destroy(source);
        return NgFail(error, "Pluto I/Q scan is not a four-byte pair");
    }
    const char *serial = iio_context_get_attr_value(source->context, "hw_serial");
    snprintf(source->serial, sizeof(source->serial), "%s", serial ? serial : "");
    frontend->context = source;
    frontend->ops = &operations;
    frontend->info.sampleRateHz = (uint32_t)rate;
    frontend->info.bandwidthHz = (uint32_t)bandwidth;
    frontend->info.centerFrequencyHz = (uint64_t)center;
    frontend->info.signalFrequencyHz =
        config->signalFrequencyHz ? config->signalFrequencyHz : config->centerFrequencyHz;
    frontend->info.digitalIfHz = (int64_t)frontend->info.signalFrequencyHz - center;
    frontend->info.format = NG_FORMAT_SC16_Q11;
    frontend->info.adcBits = 12;
    frontend->info.sourceName = "pluto";
    frontend->info.clockDomain = "device-no-hardware-timestamp";
    frontend->info.deviceIdentifier = source->serial;
    return NG_OK;
}

int NgPlutoList(FILE *output, TNgError *error)
{
    return FindPluto("", output, NULL, error);
}
