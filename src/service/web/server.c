/** @file server.c @brief Local HTTP control and bounded WebSocket telemetry. */
#include "ngene/web.h"
#include "ngene/capture.h"
#include "ngene/control.h"
#include "ngene/calibration.h"
#include "ngene/build.h"
#include "ngene/dsp/fft.h"
#include "ngene/limits.h"
#include "ngene/dsp/sample_ops.h"
#include <math.h>
#include "common/platform/platform.h"
#include "common/platform/files.h"
#include <civetweb.h>
#include <cJSON.h>
#include "web_assets.h"
#include "service/web/osnma_access.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief Maximum request body bytes including bounded configuration JSON. */
#define MAX_BODY 16384

/** @brief JSON integer dispatch with finite, integral and destination-range validation. */
#define UINT_FIELD(name, member)                                                                   \
    if (strcmp(key, name) == 0) {                                                                  \
        if (cJSON_IsNumber(v) == 0 || isfinite(v->valuedouble) == 0 || v->valuedouble < 0 ||       \
            v->valuedouble > NG_ANALYSIS_PAIRS || floor(v->valuedouble) != v->valuedouble) {       \
            return NgFail(error, "Expected bounded integer: %s", key);                             \
        }                                                                                          \
        out->member = (unsigned)v->valuedouble;                                                    \
        continue;                                                                                  \
    }
/** @brief JSON real dispatch rejecting nonnumeric and non-finite inputs. */
#define REAL_FIELD(name, member)                                                                   \
    if (strcmp(key, name) == 0) {                                                                  \
        if (cJSON_IsNumber(v) == 0 || isfinite(v->valuedouble) == 0) {                             \
            return NgFail(error, "Expected finite number: %s", key);                               \
        }                                                                                          \
        out->member = v->valuedouble;                                                              \
        continue;                                                                                  \
    }
/** @brief JSON boolean dispatch accepting only a JSON true or false value. */
#define BOOL_FIELD(name, member)                                                                   \
    if (strcmp(key, name) == 0) {                                                                  \
        if (cJSON_IsBool(v) == 0) {                                                                \
            return NgFail(error, "Expected boolean: %s", key);                                     \
        }                                                                                          \
        out->member = cJSON_IsTrue(v);                                                             \
        continue;                                                                                  \
    }

/** @brief Forward declaration for bounded diagnostic subscriber state. */
typedef struct TNgWebSession TNgWebSession;

/** @brief Profile-owned schedule entry and its transient controller command. */
typedef enum {
    NG_SCHEDULE_WAITING,
    NG_SCHEDULE_STARTING,
    NG_SCHEDULE_RECORDING,
    NG_SCHEDULE_FINISHING,
    NG_SCHEDULE_COMPLETED,
    NG_SCHEDULE_MISSED,
    NG_SCHEDULE_INTERRUPTED,
    NG_SCHEDULE_FAILED
} TNgScheduleState;

#define NG_SCHEDULE_CAPACITY 64
#define NG_SCHEDULE_MAX_UNIX INT64_C(253402300799)

typedef struct {
    uint64_t id;
    int64_t startUnix, endUnix;
    TNgScheduleState state;
    uint64_t commandId;
    double monotonicDeadline;
} TNgScheduledRecording;

/** @brief Local HTTP service with one selected file or native SDR source. */
typedef struct {
    /** Owned controller for the single configured file or SDR input. */
    TNgControl *control;
    /** Owned CivetWeb listener stopped before controller destruction. */
    struct mg_context *http;
    /** Serializes creation/copy of request-local large status JSON snapshots. */
    TNgMutex jsonMutex;
    /** Serializes start/stop requests with file ownership checks and device capability queries. */
    TNgMutex commandMutex;
    TNgScheduledRecording schedule[NG_SCHEDULE_CAPACITY]; /**< Guarded by commandMutex. */
    unsigned scheduleCount;
    uint64_t scheduleNextId;
    int scheduleError;
    char schedulePath[384];
    int waterfallBusy; /**< Bounds concurrent frozen STFT allocations; guarded by commandMutex. */
    /** Atomic shutdown request polled by the service owner. */
    TNgAtomicInt quit;
    /** Terminal stop requested; clients receive one final shutdown event before close. */
    TNgAtomicInt terminalStopping;
    /** Number of open bounded telemetry connections. */
    unsigned websocketClients;
    /** Live diagnostic subscriptions, protected by jsonMutex and bounded to three clients. */
    TNgWebSession *sessions;
    /** NUL-terminated 32-byte random token encoded as hexadecimal. */
    char token[65];
    /** Expected numeric loopback host and port. */
    char host[64];
    /** Expected localhost host and port. */
    char localhost[64];
    cJSON *moduleSchema;
    int osnmaAccess;   /**< SFTP transport initialized before the HTTP listener starts. */
    int osnmaChecking; /**< One check at a time, guarded by commandMutex. */
    /* commandMutex protects snapshots; the worker never holds it during SDR I/O. */
    TNgThread calibrationThread;
    int calibrationThreadStarted, calibrationState;
    TNgAtomicInt calibrationCancel;
    uint64_t calibrationId, calibrationRevision;
    double calibrationStarted, calibrationSeconds;
    TNgConfig calibrationConfig, calibrationCandidate;
    TNgGainCalibration calibrationResult;
    TNgError calibrationError;
} TNgWebServer;

/**
 * @brief Append a text field to an owned JSON object.
 *
 * @details
 * cJSON copies the string; caller retains source and owns the object. Used outside sample
 * callbacks.
 *
 * @param object Owned JSON object.
 * @param key NUL-terminated member name.
 * @param value NUL-terminated member value.
 */
static void String(cJSON *object, const char *key, const char *value)
{
    cJSON_AddStringToObject(object, key, value);
}

/**
 * @brief Append a finite numeric telemetry field.
 *
 * @details
 * cJSON represents numbers as double; uint64 counters instead use Counter to preserve exact
 * values.
 *
 * @param object Owned JSON object.
 * @param key NUL-terminated member name.
 * @param value Numeric member value.
 */
static void Number(cJSON *object, const char *key, double value)
{
    cJSON_AddNumberToObject(object, key, value);
}

static int CalibrationCancelled(void *context)
{
    TNgWebServer *server = context;
    return NgAtomicGet(&server->calibrationCancel) || NgAtomicGet(&server->quit);
}

static void CalibrationProgress(void *context, const TNgConfig *candidate,
                                const TNgGainCalibration *result)
{
    TNgWebServer *server = context;
    NgMutexLock(&server->commandMutex);
    server->calibrationCandidate = *candidate;
    server->calibrationResult = *result;
    NgMutexUnlock(&server->commandMutex);
}

static void CalibrationWorker(void *context)
{
    TNgWebServer *server = context;
    TNgGainCalibration result = {0};
    TNgError error = {{0}};
    TNgGainCalibrationCallbacks callbacks = {CalibrationCancelled, CalibrationProgress, server};
    int rc = NgGainCalibrateControlled(&server->calibrationConfig, &result, &callbacks, &error);
    NgMutexLock(&server->commandMutex);
    server->calibrationResult = result;
    server->calibrationError = error;
    server->calibrationSeconds = NgMonotonicSeconds() - server->calibrationStarted;
    if (rc == NG_OK && CalibrationCancelled(server)) {
        rc = NG_END;
    }
    server->calibrationState = rc == NG_OK ? 2 : rc == NG_END ? 4 : 3;
    NgMutexUnlock(&server->commandMutex);
}

/* Caller owns commandMutex. A published completed worker no longer needs the
 * mutex after its final unlock, so joining it here cannot deadlock. */
static int StartCalibration(TNgWebServer *server, const TNgConfig *config, uint64_t revision,
                            TNgError *error)
{
    if (server->calibrationState == 1) {
        return NgFail(error, "Gain calibration is already running");
    }
    if (config->frontend == NG_FRONTEND_FILE || config->frontend == NG_FRONTEND_SIGE ||
        !NgFrontendAvailable(config->frontend)) {
        return NgFail(error, "Select an available SDR with adjustable gains");
    }
    if (server->calibrationThreadStarted) {
        NgThreadJoin(server->calibrationThread);
        server->calibrationThreadStarted = 0;
    }
    server->calibrationConfig = server->calibrationCandidate = *config;
    memset(&server->calibrationResult, 0, sizeof(server->calibrationResult));
    memset(&server->calibrationError, 0, sizeof(server->calibrationError));
    server->calibrationRevision = revision;
    server->calibrationStarted = NgMonotonicSeconds();
    NgAtomicSet(&server->calibrationCancel, 0);
    server->calibrationState = 1;
    ++server->calibrationId;
    if (NgThreadStart(&server->calibrationThread, CalibrationWorker, server) != 0) {
        server->calibrationState = 3;
        return NgFail(error, "Cannot start gain calibration worker");
    }
    server->calibrationThreadStarted = 1;
    return NG_OK;
}

/* Build an owned small snapshot while commandMutex is held. */
static cJSON *CalibrationJson(TNgWebServer *server)
{
    static const char *const states[] = {"idle", "running", "completed", "failed", "cancelled"};
    const TNgGainCalibration *result = &server->calibrationResult;
    const TNgConfig *candidate = &server->calibrationCandidate;
    const TNgConfig *selected = &result->selected;
    const TNgGainQuality *quality = &result->quality;
    cJSON *reply = cJSON_CreateObject(), *gains = cJSON_CreateArray();
    size_t index;
    String(reply, "state", states[server->calibrationState]);
    /* Job/revision IDs are decimal strings like the controller IDs. */
    {
        char id[32], revision[32];
        snprintf(id, sizeof(id), "%" PRIu64, server->calibrationId);
        snprintf(revision, sizeof(revision), "%" PRIu64, server->calibrationRevision);
        String(reply, "job_id", id);
        String(reply, "revision", revision);
    }
    String(reply, "error", server->calibrationError.message);
    cJSON_AddBoolToObject(reply, "cancel_requested", NgAtomicGet(&server->calibrationCancel));
    cJSON_AddBoolToObject(reply, "accepted", server->calibrationState == 2 && result->accepted);
    Number(reply, "elapsed_seconds",
           server->calibrationState == 1 ? NgMonotonicSeconds() - server->calibrationStarted
                                         : server->calibrationSeconds);
    Number(reply, "tested", result->tested);
    String(reply, "device_model", result->capabilities.deviceModel);
    String(reply, "device_serial", result->capabilities.deviceSerial);
    String(reply, "gain_policy", NgFrontendGainPolicyName(result->capabilities.gainPolicy));
    Number(reply, "board_revision", result->capabilities.boardRevision);
    Number(reply, "current_lna_gain_db", candidate->lnaGainDb);
    Number(reply, "current_vga_gain_db", candidate->vgaGainDb);
    cJSON_AddBoolToObject(reply, "current_rf_amp", candidate->rfAmp);
    Number(reply, "current_rtl_gain_tenths_db", candidate->rtlGainTenthsDb);
    Number(reply, "current_rtl_if_gain_db", candidate->rtlIfGainDb);
    Number(reply, "current_blade_gain_db", candidate->bladeGainDb);
    Number(reply, "rms_fraction", quality->rmsFraction);
    Number(reply, "clipped_fraction", quality->clippedFraction);
    Number(reply, "gaussian_error", quality->gaussianError);
    Number(reply, "dc_fraction", quality->dcFraction);
    Number(reply, "iq_imbalance", quality->iqImbalance);
    Number(reply, "rejection_reasons", quality->rejectionReasons);
    Number(reply, "skipped_continuity", result->skippedContinuity);
    Number(reply, "rejected_weak", result->rejectedWeak);
    Number(reply, "rejected_overload", result->rejectedOverload);
    Number(reply, "rejected_distribution", result->rejectedDistribution);
    Number(reply, "rejected_imbalance", result->rejectedImbalance);
    Number(reply, "lna_gain_db", selected->lnaGainDb);
    Number(reply, "vga_gain_db", selected->vgaGainDb);
    cJSON_AddBoolToObject(reply, "rf_amp", selected->rfAmp);
    cJSON_AddBoolToObject(reply, "rtl_auto_gain", selected->rtlAutoGain);
    Number(reply, "rtl_gain_tenths_db", selected->rtlGainTenthsDb);
    Number(reply, "rtl_if_gain_db", selected->rtlIfGainDb);
    cJSON_AddBoolToObject(reply, "e4000_if_gain_available",
                          result->capabilities.gainPolicy == NG_GAIN_POLICY_RTL_E4000);
    Number(reply, "blade_gain_db", selected->bladeGainDb);
    Number(reply, "sample_rate_min_hz", result->capabilities.sampleRateMinHz);
    Number(reply, "sample_rate_max_hz", result->capabilities.sampleRateMaxHz);
    Number(reply, "frequency_min_hz", (double)result->capabilities.frequencyMinHz);
    Number(reply, "frequency_max_hz", (double)result->capabilities.frequencyMaxHz);
    Number(reply, "gain_min_db", result->capabilities.gainMinDb);
    Number(reply, "gain_max_db", result->capabilities.gainMaxDb);
    Number(reply, "gain_step_db", result->capabilities.gainStepDb);
    for (index = 0; index < result->capabilities.tunerGainCount; ++index) {
        cJSON_AddItemToArray(gains, cJSON_CreateNumber(result->capabilities.tunerGains[index]));
    }
    cJSON_AddItemToObject(reply, "tuner_gains_tenths_db", gains);
    return reply;
}

/**
 * @brief Serialize a uint64 counter as a decimal JSON string.
 *
 * @details
 * Avoids loss beyond the JavaScript double integer range. Stack buffer is copied into the JSON
 * object.
 *
 * @param object Owned JSON object.
 * @param key NUL-terminated member name.
 * @param value Unsigned counter value.
 */
static void Counter(cJSON *object, const char *key, uint64_t value)
{
    char text[32];
    snprintf(text, sizeof(text), "%" PRIu64, value);
    String(object, key, text);
}

/** @brief Serialize one measured queue, or null when the stage has no measured queue. */
static void IngressQueue(cJSON *object, const char *key, int available, const TNgRingStats *ring,
                         uint64_t droppedSamples)
{
    if (!available) {
        cJSON_AddNullToObject(object, key);
        return;
    }
    cJSON *queue = cJSON_AddObjectToObject(object, key);
    if (!queue) {
        return;
    }
    Counter(queue, "capacity_blocks", ring->capacityBlocks);
    Counter(queue, "used_blocks", ring->usedBlocks);
    Counter(queue, "high_water_blocks", ring->highWaterBlocks);
    Counter(queue, "accepted_samples", ring->acceptedSamples);
    Counter(queue, "consumed_samples", ring->consumedSamples);
    Counter(queue, "pending_samples", ring->pendingSamples);
    Counter(queue, "dropped_samples", droppedSamples);
    Counter(queue, "overflow_events", ring->overflowEvents);
    Number(queue, "available_ms", ring->availableMs);
}

/**
 * @brief Write bounded HTTP response headers.
 *
 * @details
 * Emits content length, no-cache and same-origin content policy. HTTP thread may block on its
 * socket; receiver is independent.
 *
 * @param connection Borrowed CivetWeb connection.
 * @param status HTTP status code.
 * @param type Content type.
 * @param length Response body length in bytes.
 *
 * @return Return value of mg_printf (bytes written or write error).
 */
static int EncodedHeaders(struct mg_connection *connection, int status, const char *type,
                          size_t length, int gzip)
{
    return mg_printf(
        connection,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "%sCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        "Content-Security-Policy: default-src 'self'; script-src 'self'; style-src "
        "'self'; worker-src 'self'; img-src 'self' data: blob: https://tile.openstreetmap.org "
        "https://tiles.openfreemap.org; connect-src 'self' https://tiles.openfreemap.org "
        "ws://127.0.0.1:* ws://localhost:*; frame-ancestors 'none'; base-uri 'none'\r\n"
        "Referrer-Policy: strict-origin-when-cross-origin\r\n"
        "Connection: close\r\n\r\n",
        status, status < 400 ? "OK" : "Error", type, length,
        gzip ? "Content-Encoding: gzip\r\n" : "");
}

/** @brief Emit headers for an uncompressed resource. */
static int Headers(struct mg_connection *connection, int status, const char *type, size_t length)
{
    return EncodedHeaders(connection, status, type, length, 0);
}

/**
 * @brief Serialize, send and destroy a JSON response.
 *
 * @details
 * Takes ownership of object and frees serialized text on all paths. Allocation failure becomes
 * HTTP 503. Never holds receiver data locks during socket writes.
 *
 * @param connection Borrowed HTTP connection.
 * @param code Requested HTTP status.
 * @param object Owned JSON response; consumed by this call, may be NULL.
 *
 * @return HTTP status sent.
 */
static int JsonReply(struct mg_connection *connection, int code, cJSON *object)
{
    char *text = (object) != NULL ? cJSON_PrintUnformatted(object) : NULL;
    const char *body = (text) != NULL ? text : "{\"error\":\"Cannot allocate response\"}";
    if (text == NULL) {
        code = 503;
    }
    Headers(connection, code, "application/json; charset=utf-8", strlen(body));
    mg_write(connection, body, strlen(body));
    cJSON_free(text);
    cJSON_Delete(object);
    return code;
}

/**
 * @brief Send a JSON error response.
 *
 * @details
 * Creates an error object and delegates ownership/serialization to JsonReply.
 *
 * @param connection Borrowed HTTP connection.
 * @param code Error HTTP status code.
 * @param message Error message copied into JSON.
 *
 * @return HTTP status sent.
 */
static int Failure(struct mg_connection *connection, int code, const char *message)
{
    cJSON *object = cJSON_CreateObject();
    String(object, "error", message);
    return JsonReply(connection, code, object);
}

/**
 * @brief Check local Host and same-origin request constraints.
 *
 * @details
 * Requires expected loopback Host; WebSocket also requires Origin. Mutation token verification
 * is performed separately.
 *
 * @param server Server state with allowed host strings.
 * @param connection Borrowed connection/request headers.
 * @param websocket Nonzero for a WebSocket handshake.
 *
 * @return Nonzero when request origin/host are accepted.
 */
static int AllowedRequest(TNgWebServer *server, const struct mg_connection *connection,
                          int websocket)
{
    const char *host = mg_get_header(connection, "Host");
    const char *origin = mg_get_header(connection, "Origin");
    char expected[96];
    if (host == NULL || (strcmp(host, server->host) != 0 && strcmp(host, server->localhost) != 0)) {
        return 0;
    }
    snprintf(expected, sizeof(expected), "http://%s", host);
    if ((websocket != 0 && origin == NULL) || (origin != NULL && strcmp(origin, expected) != 0)) {
        return 0;
    }
    return 1;
}

/** Clear request buffers even when optimization could otherwise remove the store. */
static void ClearSensitive(void *data, size_t length)
{
    volatile unsigned char *byte = data;
    while (length--) {
        *byte++ = 0;
    }
}

/** Consume only a bounded, same-origin, one-shot credentials request. */
static int OsnmaRequest(TNgWebServer *server, struct mg_connection *connection, size_t length,
                        int download)
{
    char data[2049];
    if (!mg_get_header(connection, "Origin")) {
        return Failure(connection, 403, "A local browser origin is required.");
    }
    if (!server->osnmaAccess) {
        return Failure(connection, 503, "GSC SFTP is unavailable in this build.");
    }
    if (length >= sizeof(data)) {
        return Failure(connection, 413, "OSNMA request is too large.");
    }
    size_t received = 0;
    while (received < length) {
        const int count = mg_read(connection, data + received, length - received);
        if (count <= 0) {
            ClearSensitive(data, sizeof(data));
            return Failure(connection, 400, "Incomplete OSNMA request.");
        }
        received += (size_t)count;
    }
    data[received] = '\0';
    cJSON *body = NULL;
    if (strlen(data) == received && !strstr(data, "\\u0000")) {
        NgMutexLock(&server->jsonMutex);
        body = cJSON_ParseWithLengthOpts(data, received + 1, NULL, 1);
        NgMutexUnlock(&server->jsonMutex);
    }
    ClearSensitive(data, sizeof(data));
    const char *username = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "username"));
    const char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "password"));
    const char *fingerprint =
        cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "fingerprint"));
    const char *error = "Expected username, password and verified host fingerprint.";
    char *archive = NULL;
    size_t archiveSize = 0;
    int status = 400;
    if (username && *username && strlen(username) <= 256 && password && *password &&
        strlen(password) <= 512 && fingerprint && *fingerprint && cJSON_GetArraySize(body) == 3) {
        NgMutexLock(&server->commandMutex);
        const int busy = server->osnmaChecking;
        if (!busy) {
            server->osnmaChecking = 1;
        }
        NgMutexUnlock(&server->commandMutex);
        if (busy) {
            error = "An OSNMA request is already in progress.";
            status = 409;
        } else {
            error = download ? NgOsnmaAccessDownload(username, password, fingerprint, &archive,
                                                     &archiveSize)
                             : NgOsnmaAccessCheck(username, password, fingerprint);
            status = error ? 502 : 200;
            NgMutexLock(&server->commandMutex);
            server->osnmaChecking = 0;
            NgMutexUnlock(&server->commandMutex);
        }
    }
    cJSON *item;
    cJSON_ArrayForEach(item, body)
    {
        if (item->valuestring) {
            ClearSensitive(item->valuestring, strlen(item->valuestring));
        }
    }
    cJSON_Delete(body);
    if (archive) {
        if (Headers(connection, 200, "application/x-tar", archiveSize) > 0) {
            mg_write(connection, archive, archiveSize);
        }
        free(archive);
        return 200;
    }
    return error ? Failure(connection, status, error)
                 : JsonReply(connection, status, cJSON_CreateObject());
}

/** @brief Return the profile name for the selected FFT arithmetic. */
static const char *AnalysisFftMode(TNgSearchFftMode mode)
{
    return mode == NG_SEARCH_FFT_INTEGER_PRECISE  ? "integer_precise"
           : mode == NG_SEARCH_FFT_INTEGER_SCALED ? "integer_scaled"
                                                  : "float";
}

/** @brief Serialize the active analysis settings. */
static cJSON *AnalysisConfigJson(const TNgAnalysisConfig *c)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "spectrum_enabled", c->spectrumEnabled);
    cJSON_AddBoolToObject(o, "histogram_enabled", c->histogramEnabled);
    Number(o, "fft_size", (double)c->fftSize);
    Number(o, "zoom_factor", c->zoomFactor);
    Number(o, "zoom_offset_hz", c->zoomOffsetHz);
    String(o, "wavelet_family", NgWaveletName(c->waveletFamily));
    Number(o, "wavelet_order", c->waveletOrder);
    Number(o, "wavelet_pairs", c->waveletPairs);
    Number(o, "wavelet_scales", c->waveletScales);
    Number(o, "wavelet_times", c->waveletTimes);
    Number(o, "wavelet_low_percent", c->waveletLow);
    Number(o, "wavelet_high_percent", c->waveletHigh);
    Number(o, "wavelet_rate_hz", c->waveletRate);
    Number(o, "wavelet_morlet_shape", c->waveletShape);
    Number(o, "wavelet_morse_gamma", c->waveletGamma);
    String(o, "wavelet_fft_mode", AnalysisFftMode(c->waveletFftMode));
    String(o, "fft_mode", AnalysisFftMode(c->fftMode));
    String(o, "window", NgWindowName(c->window));
    Number(o, "overlap_percent", c->overlapPercent);
    Number(o, "averages", c->averages);
    Number(o, "update_hz", c->updateHz);
    Number(o, "histogram_pairs", (double)c->histogramPairs);
    Number(o, "histogram_bins", c->histogramBins);
    Number(o, "histogram_update_hz", c->histogramUpdateHz);
    Number(o, "temporal_frames", c->temporalFrames);
    Number(o, "smoothing_alpha", c->smoothingAlpha);
    String(o, "temporal", NgTemporalName(c->temporal));
    String(o, "spectrum_source", (c->spectrumPre) != 0 ? "pre" : "post");
    String(o, "histogram_source", (c->histogramPre) != 0 ? "pre" : "post");
    String(o, "units", (c->density) != 0 ? "dbfs_hz" : "dbfs_bin");
    return o;
}

/**
 * @brief Serialize one I/Q component statistical summary.
 *
 * @details
 * Includes population standard deviation, RMS, extrema, rail and zero counts.
 *
 * @param s Read-only component statistics.
 *
 * @return New caller-owned cJSON object; release with cJSON_Delete or JsonReply.
 */
static cJSON *ComponentJson(const TNgComponentStats *s)
{
    cJSON *o = cJSON_CreateObject();
    Number(o, "mean", s->mean);
    Number(o, "std", s->std);
    Number(o, "rms", s->rms);
    Number(o, "min", s->min);
    Number(o, "max", s->max);
    Number(o, "clipping_count", s->clipping);
    Number(o, "zero_count", s->zeros);
    return o;
}

/**
 * @brief Serialize an owned PSD/histogram snapshot with integrity metadata.
 *
 * @details
 * Rechecks PSD integrity and serializes arrays only for requested, enabled diagnostic lanes.
 * Scalar metadata stays available even when arrays are omitted; never sends raw IQ.
 *
 * @param s Read-only by-value diagnostic snapshot.
 * @param mask Requested diagnostic lanes: 1 PSD, 2 histogram, 4 wavelet input.
 *
 * @return New caller-owned cJSON object; release with cJSON_Delete or JsonReply.
 */
static cJSON *AnalysisJson(const TNgAnalysisSnapshot *s, unsigned mask)
{
    cJSON *o = cJSON_CreateObject();
    cJSON *power = cJSON_CreateArray();
    cJSON *hi = cJSON_CreateArray();
    cJSON *hq = cJSON_CreateArray();
    size_t k;
    size_t spectrumBins =
        ((mask & 1u) != 0 && s->config.spectrumEnabled != 0) ? s->spectrumBins : 0;
    unsigned histogramBins =
        ((mask & 2u) != 0 && s->config.histogramEnabled != 0) ? s->histogramBins : 0;
    TNgPsdIntegrity check = s->integrity;
    if (spectrumBins != 0) {
        NgPsdCheck(s->spectrumDbfs, spectrumBins, &check);
    }
    Counter(o, "sequence", s->sequence);
    Counter(o, "sequence_id", s->psdSequence);
    Counter(o, "histogram_sequence", s->histogramSequence);
    Counter(o, "histogram_first_sample", s->histogramFirst);
    Counter(o, "histogram_epoch", s->histogramEpoch);
    Number(o, "produced_seconds", s->producedSeconds);
    Number(o, "histogram_age_seconds",
           (s->histogramSequence) != 0 ? NgMonotonicSeconds() - s->histogramSeconds : 0);
    Number(o, "min", s->integrity.min);
    Number(o, "max", s->integrity.max);
    Number(o, "mean", s->integrity.mean);
    Number(o, "nan_count", s->integrity.nanCount);
    Number(o, "inf_count", s->integrity.infCount);
    Number(o, "checksum", s->integrity.checksum);
    Number(o, "telemetry_checksum", check.checksum);
    cJSON_AddBoolToObject(o, "integrity_ok",
                          !spectrumBins || (check.checksum == s->integrity.checksum &&
                                            !check.nanCount && !check.infCount));
    Number(o, "enbw_hz", s->enbwHz);
    cJSON_AddItemToObject(o, "stats_i", ComponentJson(&s->statsI));
    cJSON_AddItemToObject(o, "stats_q", ComponentJson(&s->statsQ));
    Number(o, "dc_magnitude", s->dcMagnitude);
    Number(o, "removed_dc_i", s->removedDcI);
    Number(o, "removed_dc_q", s->removedDcQ);
    Number(o, "dc_estimate_pairs", s->dcEstimatePairs);
    String(o, "dc_removal", "simd_initial_mean");
    Number(o, "histogram_min", s->histogramMin);
    Number(o, "histogram_max", s->histogramMax);
    String(o, "sample_format", NgSampleFormatName(s->sampleFormat));
    String(o, "sample_backend", NgSampleOpsBackend());
    Counter(o, "revision", s->revision);
    Counter(o, "epoch", s->epoch);
    Counter(o, "first_sample", s->firstSample);
    Counter(o, "skipped_bursts", s->skippedBursts);
    Counter(o, "contention_blocks", s->contentionBlocks);
    Number(o, "observed_pairs", (double)s->observedPairs);
    Number(o, "spectrum_removed_dc_i", s->spectrumRemovedDcI);
    Number(o, "spectrum_removed_dc_q", s->spectrumRemovedDcQ);
    Number(o, "spectrum_dc_estimate_pairs", s->spectrumDcEstimatePairs);
    Number(o, "fft_size", (double)s->fftSize);
    Number(o, "sample_rate_hz", s->sampleRateHz);
    Number(o, "bin_hz", s->binHz);
    Number(o, "peak_hz", s->peakHz);
    Number(o, "peak_dbfs", s->peakDbfs);
    Number(o, "compute_ms", s->computeMs);
    Number(o, "age_seconds", (s->sequence) != 0 ? NgMonotonicSeconds() - s->capturedSeconds : 0);
    Number(o, "histogram_count", s->histogramCount);
    Number(o, "clipped_i", s->clippedI);
    Number(o, "clipped_q", s->clippedQ);
    String(o, "point", (s->config.spectrumPre) != 0 ? "pre_conditioning" : "post_conditioning");
    String(o, "backend",
           s->config.fftMode == NG_SEARCH_FFT_INTEGER_SCALED ? "Q14 nearest-even" : NgFftBackend());
    for (k = 0; k < spectrumBins; ++k) {
        cJSON_AddItemToArray(power, cJSON_CreateNumber(s->spectrumDbfs[k]));
    }
    for (k = 0; k < histogramBins; ++k) {
        cJSON_AddItemToArray(hi, cJSON_CreateNumber(s->histogramI[k]));
        cJSON_AddItemToArray(hq, cJSON_CreateNumber(s->histogramQ[k]));
    }
    cJSON_AddItemToObject(o, "dbfs", power);
    cJSON_AddItemToObject(o, "histogram_i", hi);
    cJSON_AddItemToObject(o, "histogram_q", hq);
    if ((mask & 4u) && s->waveletSequence) {
        cJSON *wavelet = cJSON_AddObjectToObject(o, "wavelet");
        Counter(wavelet, "sequence", s->waveletSequence);
        String(wavelet, "family", NgWaveletName(s->config.waveletFamily));
        Number(wavelet, "order", s->config.waveletOrder);
        Counter(wavelet, "epoch", s->waveletEpoch);
        Counter(wavelet, "first_sample", s->waveletFirst);
        Number(wavelet, "sample_rate_hz", s->sampleRateHz);
        Number(wavelet, "first_offset", s->waveletMargin);
        Number(wavelet, "last_offset", s->config.waveletPairs - 1 - s->waveletMargin);
        Number(wavelet, "low_percent", s->config.waveletLow);
        Number(wavelet, "high_percent", s->config.waveletHigh);
        Number(wavelet, "gamma", s->config.waveletGamma);
        cJSON *columns = cJSON_AddArrayToObject(wavelet, "dbfs");
        for (size_t timeIndex = 0; timeIndex < s->config.waveletTimes; ++timeIndex) {
            cJSON *column = cJSON_CreateArray();
            cJSON_AddItemToArray(columns, column);
            for (size_t scaleIndex = 0; scaleIndex < s->config.waveletScales; ++scaleIndex) {
                cJSON_AddItemToArray(column,
                                     cJSON_CreateNumber(s->waveletDbfs[timeIndex][scaleIndex]));
            }
        }
    }
    cJSON_AddItemToObject(o, "config", AnalysisConfigJson(&s->config));
    return o;
}

/**
 * @brief Send current diagnostic settings and profile revision.
 *
 * @details
 * Copies controller config before serialization. Response ownership is consumed by JsonReply.
 *
 * @param control Selected live receiver or file replay controller.
 * @param connection Borrowed HTTP connection.
 *
 * @return HTTP response status.
 */
static int AnalysisConfigReply(TNgControl *control, struct mg_connection *connection)
{
    TNgAnalysisConfig config;
    uint64_t revision;
    cJSON *o = cJSON_CreateObject();
    NgControlAnalysisSettings(control, &config, &revision);
    Counter(o, "revision", revision);
    cJSON_AddItemToObject(o, "analysis", AnalysisConfigJson(&config));
    return JsonReply(connection, 200, o);
}

/**
 * @brief Parse a typed bounded diagnostic JSON request.
 *
 * @details
 * Starts from supported defaults and requires the expected field types; new settings are
 * validated before controller publication.
 *
 * @param body Read-only parsed JSON request.
 * @param out Receives draft settings on success.
 * @param error Optional validation error destination.
 *
 * @return NG_OK on success; NG_ERROR for type/range/enum failures.
 */
static int ReadAnalysisConfig(cJSON *body, TNgAnalysisConfig *out, TNgError *error)
{
    cJSON *v;
    NgAnalysisDefaults(out);
    for (v = body->child; v != NULL; v = v->next) {
        const char *key = v->string;
        if (key == NULL) {
            return NgFail(error, "Missing analysis key");
        }
        if (strcmp(key, "revision") == 0) {
            continue;
        }
        UINT_FIELD("fft_size", fftSize)
        UINT_FIELD("zoom_factor", zoomFactor)
        REAL_FIELD("zoom_offset_hz", zoomOffsetHz)
        UINT_FIELD("wavelet_order", waveletOrder)
        UINT_FIELD("wavelet_pairs", waveletPairs)
        UINT_FIELD("wavelet_scales", waveletScales)
        UINT_FIELD("wavelet_times", waveletTimes)
        REAL_FIELD("wavelet_low_percent", waveletLow)
        REAL_FIELD("wavelet_high_percent", waveletHigh)
        REAL_FIELD("wavelet_rate_hz", waveletRate)
        REAL_FIELD("wavelet_morlet_shape", waveletShape)
        REAL_FIELD("wavelet_morse_gamma", waveletGamma)
        UINT_FIELD("overlap_percent", overlapPercent)
        UINT_FIELD("averages", averages)
        UINT_FIELD("histogram_pairs", histogramPairs)
        UINT_FIELD("histogram_bins", histogramBins)
        UINT_FIELD("temporal_frames", temporalFrames)
        REAL_FIELD("update_hz", updateHz)
        REAL_FIELD("histogram_update_hz", histogramUpdateHz)
        REAL_FIELD("smoothing_alpha", smoothingAlpha)
        BOOL_FIELD("spectrum_enabled", spectrumEnabled)
        BOOL_FIELD("histogram_enabled", histogramEnabled)
        if (cJSON_IsString(v) == 0) {
            return NgFail(error, "Expected string: %s", key);
        }
        if (strcmp(key, "fft_mode") == 0 || strcmp(key, "wavelet_fft_mode") == 0) {
            TNgSearchFftMode *mode =
                strcmp(key, "wavelet_fft_mode") == 0 ? &out->waveletFftMode : &out->fftMode;
            if (strcmp(v->valuestring, "float") == 0) {
                *mode = NG_SEARCH_FFT_FLOAT;
            } else if (strcmp(v->valuestring, "integer_precise") == 0) {
                *mode = NG_SEARCH_FFT_INTEGER_PRECISE;
            } else if (strcmp(v->valuestring, "integer_scaled") == 0) {
                *mode = NG_SEARCH_FFT_INTEGER_SCALED;
            } else {
                return NgFail(error, "Invalid analysis FFT arithmetic");
            }
            continue;
        }
        if (strcmp(key, "wavelet_family") == 0) {
            out->waveletFamily = NgWaveletParse(v->valuestring);
        } else if (strcmp(key, "window") == 0) {
            int w;
            for (w = NG_WINDOW_RECT; w <= NG_WINDOW_BLACKMAN_HARRIS; ++w) {
                if (strcmp(v->valuestring, NgWindowName((TNgWindow)w)) == 0) {
                    break;
                }
            }
            out->window = (TNgWindow)w;
        } else if (strcmp(key, "temporal") == 0) {
            int mode;
            for (mode = NG_TEMPORAL_NONE; mode <= NG_TEMPORAL_EMA; ++mode) {
                if (strcmp(v->valuestring, NgTemporalName((TNgTemporal)mode)) == 0) {
                    break;
                }
            }
            out->temporal = (TNgTemporal)mode;
        } else if (strcmp(key, "spectrum_source") == 0 || strcmp(key, "histogram_source") == 0) {
            int pre = strcmp(v->valuestring, "pre") == 0;
            if (pre == 0 && strcmp(v->valuestring, "post") != 0) {
                return NgFail(error, "Source must be pre or post");
            }
            if (strcmp(key, "spectrum_source") == 0) {
                out->spectrumPre = pre;
            } else {
                out->histogramPre = pre;
            }
        } else if (strcmp(key, "units") == 0) {
            out->density = strcmp(v->valuestring, "dbfs_hz") == 0;
            if (out->density == 0 && strcmp(v->valuestring, "dbfs_bin") != 0) {
                return NgFail(error, "Unknown PSD units");
            }
        } else {
            return NgFail(error, "Unknown analysis parameter: %s", key);
        }
    }
    return NgAnalysisValidate(out, error);
}

/**
 * @brief Copy lifecycle/diagnostic status and serialize it without holding engine locks.
 *
 * @details
 * Deep copy precedes JSON construction; counters are decimal strings.
 *
 * @param control Selected live receiver or file replay controller.
 * @param mask Requested diagnostic arrays; metadata is always included.
 *
 * @return New caller-owned cJSON object; release with cJSON_Delete or JsonReply.
 */
static cJSON *StatusJson(TNgControl *control, unsigned mask)
{
    static const char *states[] = {"stopped", "starting", "running", "stopping", "error"};
    static const char *recordStates[] = {"off", "starting", "recording", "stopping"};
    TNgControlStatus *status = malloc(sizeof(*status));
    cJSON *object = cJSON_CreateObject();
    if (status == NULL || object == NULL) {
        free(status);
        cJSON_Delete(object);
        return NULL;
    }
    NgControlSnapshot(control, status);
    {
        unsigned channelIndex;
        cJSON *channels = cJSON_AddArrayToObject(object, "tracking");
        for (channelIndex = 0; channelIndex < NG_TRACKING_EGNOS_CHANNEL; ++channelIndex) {
            unsigned tap;
            const TNgTrackingSnapshot *t = &status->tracking[channelIndex];
            cJSON *row, *taps;
            if (!t->channelId) {
                continue;
            }
            row = cJSON_CreateObject();
            cJSON_AddItemToArray(channels, row);
            Number(row, "channel_id", t->channelId);
            if (t->constellation == 4) {
                Counter(row, "geo_searches", t->geoSearches);
                Number(row, "geo_search_prn", t->geoSearchPrn);
                cJSON_AddBoolToObject(row, "geo_deferred", t->geoDeferred);
            }
            if (t->state == 1u && (t->constellation != 4 || t->geoSearchPrn)) {
                cJSON_AddBoolToObject(row, "search_assisted", t->searchAssisted);
            }
            Number(row, "state", t->state);
            Number(row, "reservation", t->reservation);
            cJSON_AddBoolToObject(row, "bit_synchronized", t->navigation.bitSynchronized);
            cJSON_AddBoolToObject(row, "tow_valid", t->navigation.towValid);
            Number(row, "tow_seconds", t->navigation.towSeconds);
            Number(row, "transmit_time_seconds", t->navigation.transmitTimeSeconds);
            cJSON_AddBoolToObject(row, "ephemeris_valid",
                                  t->navigation.broadcast.ephemeridesReceived);
            cJSON_AddBoolToObject(row, "ionosphere_data_valid",
                                  t->navigation.broadcast.ionoReceived);
            if (t->constellation == NG_CONSTELLATION_GALILEO) {
                Counter(row, "osnma_fragments", t->navigation.osnma.fragments);
            }
            Number(row, "broadcast_week", t->navigation.broadcast.wn);
            Number(row, "subframe_id", t->navigation.subframeId);
            Counter(row, "navigation_symbols", t->navigation.symbols);
            Counter(row, "valid_subframes", t->navigation.validSubframes);
            Counter(row, "navigation_parity_errors", t->navigation.parityErrors);
            Counter(row, "navigation_boundary_sample", t->navigation.boundarySample);
            cJSON_AddBoolToObject(row, "cn0_valid", t->cn0Valid);
            if (t->cn0Valid) {
                Number(row, "cn0_db_hz", t->cn0DbHz);
            } else {
                cJSON_AddNullToObject(row, "cn0_db_hz");
            }
            cJSON_AddBoolToObject(row, "main_peak_verified", t->mainPeakVerified);
            Number(row, "code_delay_chips", t->codeDelayChips);
            Number(row, "prn", t->prn);
            Number(row, "constellation", t->constellation);
            Number(row, "gps_signal", t->gpsSignal);
            cJSON_AddBoolToObject(row, "active", t->active);
            cJSON_AddBoolToObject(row, "pll", t->pll);
            Counter(row, "epoch", t->epoch);
            Counter(row, "first_sample", t->firstSample);
            Counter(row, "end_sample", t->endSample);
            Counter(row, "tracking_start_sample", t->trackingStartSample);
            if (t->active && t->acquisitionSeed.prn != 0) {
                const TNgAcquisitionResult *seed = &t->acquisitionSeed;
                cJSON *item = cJSON_AddObjectToObject(row, "acquisition_seed");
                Number(item, "prn", seed->prn);
                cJSON_AddBoolToObject(item, "assisted", seed->skippedRows || seed->limitedCode);
                Number(item, "doppler_rows_saved", seed->skippedRows);
                cJSON_AddBoolToObject(item, "code_limited", seed->limitedCode);
                cJSON_AddBoolToObject(item, "confirmed", seed->confirmed);
                Number(item, "doppler_hz", seed->dopplerHz);
                Number(item, "code_phase_chips", seed->codePhaseChips);
                Number(item, "peak_ratio", seed->peakRatio);
                Number(item, "successes", seed->successes);
                Counter(item, "epoch", seed->epoch);
                Counter(item, "first_sample", seed->firstSample);
            }
            Counter(row, "integrations", t->integrations);
            Number(row, "doppler_hz", t->dopplerHz);
            Number(row, "code_rate_hz", t->codeRateHz);
            Number(row, "loop_coherent_ms", t->loopCoherentMs);
            Number(row, "dll_error", t->dllError);
            Number(row, "carrier_error", t->carrierError);
            Number(row, "sample_rate_hz", status->actualSampleRateHz);
            taps = cJSON_AddArrayToObject(row, "taps");
            for (tap = 0; tap < t->tapCount; ++tap) {
                cJSON *point = cJSON_CreateObject();
                Number(point, "offset_chips", t->offset[tap]);
                Number(point, "i", t->i[tap]);
                Number(point, "q", t->q[tap]);
                cJSON_AddItemToArray(taps, point);
            }
        }
    }
    {
        const TNgPvtSnapshot *s = &status->pvt;
        cJSON *p = cJSON_AddObjectToObject(object, "pvt");
        String(p, "method", NgPvtMethodName(s->method));
        if (s->method == NG_PVT_FACTOR_GRAPH) {
            Number(p, "graph_epochs", s->graphEpochs);
            Number(p, "graph_capacity", NG_PVT_GRAPH_EPOCHS);
        }
        const int running =
            status->state == NG_RUNNING && (!status->modular || status->receiverActive);
        const double wallAge = s->publishedSeconds ? NgMonotonicSeconds() - s->publishedSeconds : 0;
        const double age = fmax(wallAge, s->signalAge);
        const int stale = s->publishedSeconds && age > 2.0;
        const unsigned unknowns = 3u + (s->gps != 0) + (s->galileo != 0) + (s->beidou != 0);
        const char *reason =
            !running               ? "stopped"
            : !s->publishedSeconds ? "waiting"
            : stale        ? (s->submittedSample != s->sample ? "solver pending" : "no new epoch")
            : s->available ? (s->motionInconsistent   ? "degraded"
                              : s->provisionalCodes   ? "provisional"
                              : NgPvtCodeQualified(s) ? "qualified"
                                                      : "unqualified")
            : !s->lockedChannels       ? "waiting for PLL"
            : !s->timedChannels        ? "waiting for RF time"
            : s->satellites < unknowns ? "insufficient observations"
                                       : "solver rejected epoch";
        String(p, "state", reason);
        cJSON_AddBoolToObject(p, "available", s->available);
        cJSON_AddBoolToObject(p, "current", running && !stale && s->available);
        cJSON_AddBoolToObject(p, "stale", stale);
        Number(p, "age_seconds", age);
        Number(p, "signal_age_seconds", s->signalAge);
        Number(p, "locked", s->lockedChannels);
        Number(p, "timed", s->timedChannels);
        Counter(p, "submitted_sample", s->submittedSample);
        if (s->qualifiedSample) {
            cJSON *last = cJSON_AddObjectToObject(p, "last_qualified");
            Counter(last, "sample", s->qualifiedSample);
            Number(last, "age_seconds", s->qualifiedAge + fmax(0, wallAge - s->signalAge));
            Number(last, "latitude_deg", s->qualifiedPosition[0] * 57.29577951308232);
            Number(last, "longitude_deg", s->qualifiedPosition[1] * 57.29577951308232);
            Number(last, "height_m", s->qualifiedPosition[2]);
        }
        cJSON *aid = cJSON_AddObjectToObject(object, "assistance");
        const char *configuredMode = status->configuredStartMode == NG_START_ASSISTED ? "assisted"
                                     : status->configuredStartMode == NG_START_WARM   ? "warm"
                                                                                      : "cold";
        const char *activeMode = status->activeStartMode == NG_START_ASSISTED ? "assisted"
                                 : status->activeStartMode == NG_START_WARM   ? "warm"
                                                                              : "cold";
        const int active = running && status->receiverActive;
        String(aid, "configured_mode", configuredMode);
        String(aid, "mode", !active ? "inactive" : status->activeReplay ? "replay" : activeMode);
        cJSON_AddBoolToObject(aid, "telemetry_ready", active && s->publishedSeconds > 0);
        cJSON_AddBoolToObject(aid, "bounded_position", s->boundedPosition);
        Number(aid, "doppler_bound_hz", s->assistanceDopplerHz);
        if (s->haveSearchOffset) {
            Number(aid, "search_offset_hz", s->searchOffsetHz);
        }
        Number(aid, "utc_measured_unix_s", s->utcMeasured);
        Number(aid, "utc_uncertainty_s", s->utcUncertainty);
        const TNgAcquisitionSnapshot *banks[] = {&status->acquisition, &status->galileoAcquisition,
                                                 &status->beidouAcquisition};
        const char *names[] = {"GPS", "Galileo", "BeiDou"};
        for (unsigned bank = 0; bank < 3; ++bank) {
            const TNgAcquisitionSnapshot *search = banks[bank];
            cJSON *system = cJSON_AddObjectToObject(aid, names[bank]);
            Number(system, "valid_orbits", s->validCache[bank]);
            Number(system, "search_only_orbits", s->searchOnlyCache[bank]);
            Counter(system, "rows_saved", search->rowsSaved);
            const uint64_t masks[] = {search->predicted, search->narrowed, search->codeLimited,
                                      search->assistedLocks};
            const char *keys[] = {"predicted", "doppler", "code", "confirmed"};
            for (unsigned field = 0; field < 4; ++field) {
                cJSON *list = cJSON_AddArrayToObject(system, keys[field]);
                for (unsigned bit = 0; bit < NG_SATELLITE_MAX_PRN; ++bit) {
                    if (masks[field] & (UINT64_C(1) << bit)) {
                        cJSON_AddItemToArray(list, cJSON_CreateNumber(bit + 1));
                    }
                }
            }
        }
        cJSON_AddBoolToObject(p, "velocity_available", s->velocityAvailable);
        cJSON_AddNumberToObject(p, "startup_assistance", s->startupAssistance);
        cJSON_AddBoolToObject(p, "motion_inconsistent", s->motionInconsistent);
        cJSON_AddBoolToObject(p, "code_qualified", NgPvtCodeQualified(s));
        cJSON_AddBoolToObject(p, "coarse_time", s->coarseTime);
        cJSON_AddNumberToObject(p, "provisional_codes", s->provisionalCodes);
        cJSON_AddNumberToObject(p, "confirmed_codes", s->confirmedCodes);
        cJSON_AddNumberToObject(p, "rejected_codes", s->rejectedCodes);
        Number(p, "satellites", s->satellites);
        Number(p, "gps", s->gps);
        Number(p, "galileo", s->galileo);
        Number(p, "beidou", s->beidou);
        Counter(p, "epoch", s->epoch);
        Counter(p, "sample", s->sample);
        Number(p, "tow_seconds", s->towSeconds);
        cJSON_AddBoolToObject(p, "dop_available", s->dopAvailable);
        if (s->dopAvailable) {
            Number(p, "gdop", s->gdop);
            Number(p, "hdop", s->hdop);
            Number(p, "vdop", s->vdop);
        }
        cJSON *sky = cJSON_AddArrayToObject(p, "sky");
        for (unsigned k = 0; k < s->skyCount; ++k) {
            cJSON *satellite = cJSON_CreateObject();
            Number(satellite, "prn", s->sky[k].prn);
            Number(satellite, "code_residual_m", s->sky[k].codeResidual);
            Number(satellite, "ionosphere_m", s->sky[k].ionosphere);
            Number(satellite, "troposphere_m", s->sky[k].troposphere);
            Number(satellite, "constellation", s->sky[k].constellation);
            Number(satellite, "gps_signal", s->sky[k].gpsSignal);
            Number(satellite, "azimuth_deg", s->sky[k].azimuth * 57.29577951308232);
            Number(satellite, "elevation_deg", s->sky[k].elevation * 57.29577951308232);
            cJSON_AddBoolToObject(satellite, "assisted_orbit", s->sky[k].assistedOrbit);
            cJSON_AddBoolToObject(satellite, "used", s->available);
            cJSON_AddItemToArray(sky, satellite);
        }
        if (s->available) {
            Number(p, "latitude_deg", s->latitude * 57.29577951308232);
            Number(p, "longitude_deg", s->longitude * 57.29577951308232);
            Number(p, "height_m", s->height);
            Number(p, "residual_rms_m", s->residualRms);
            Number(p, "code_degrees_of_freedom", s->codeDegreesOfFreedom);
            Number(p, "clock_gps_m", s->clockGps);
            Number(p, "clock_galileo_m", s->clockGalileo);
            if (s->beidou) {
                Number(p, "clock_beidou_m", s->clockBeidou);
            }
            Number(p, "velocity_x_mps", s->velocity[0]);
            Number(p, "velocity_y_mps", s->velocity[1]);
            Number(p, "velocity_z_mps", s->velocity[2]);
            Number(p, "clock_drift_mps", s->clockDrift);
        }
        cJSON *egnos = cJSON_AddObjectToObject(p, "egnos");
        Number(egnos, "geo_prn", s->egnosPrn);
        Number(egnos, "valid_frames", s->egnosFrames);
        Number(egnos, "corrected_gps", s->available ? s->egnosCorrected : 0);
        Number(egnos, "ionosphere_gps", s->egnosIonosphereCorrected);
        cJSON *ionosphere = cJSON_AddObjectToObject(p, "ionosphere_corrected");
        Number(ionosphere, "gps", s->ionosphereCorrected[0]);
        Number(ionosphere, "galileo", s->ionosphereCorrected[1]);
        Number(ionosphere, "beidou", s->ionosphereCorrected[2]);
        String(p, "model", "Broadcast ephemerides, Hopfield and eligible ionosphere corrections");
    }
    const unsigned analysisMask = status->modular ? mask & status->monitorActiveMask : mask;
    cJSON_AddItemToObject(object, "analysis", AnalysisJson(&status->analysis, analysisMask));
    {
        unsigned prn;
        cJSON *acquisition = cJSON_AddObjectToObject(object, "acquisition");
        cJSON *results = cJSON_AddArrayToObject(acquisition, "results");
        cJSON_AddBoolToObject(acquisition, "enabled", status->acquisition.enabled);
        cJSON_AddBoolToObject(acquisition, "searching", status->acquisition.searching);
        Number(acquisition, "current_prn", status->acquisition.currentPrn);
        Number(acquisition, "active_searches", status->acquisition.activeSearches);
        Number(acquisition, "parallel_limit", status->acquisition.parallelLimit);
        Number(acquisition, "parallel_capacity", status->acquisition.parallelCapacity);
        Number(acquisition, "pool_active", status->acquisition.poolActive);
        Number(acquisition, "pool_executing", status->acquisition.poolExecuting);
        Number(acquisition, "execution_limit", status->acquisition.executionLimit);
        {
            cJSON *prns = cJSON_AddArrayToObject(acquisition, "current_prns");
            for (unsigned lane = 0; lane < NG_ACQUISITION_MAX_PARALLEL; ++lane) {
                if (status->acquisition.currentPrns[lane]) {
                    cJSON_AddItemToArray(prns,
                                         cJSON_CreateNumber(status->acquisition.currentPrns[lane]));
                }
            }
        }
        Counter(acquisition, "searches", status->acquisition.searches);
        Counter(acquisition, "skipped_samples", status->acquisition.skippedSamples);
        Counter(acquisition, "gaps", status->acquisition.gaps);
        String(acquisition, "message", status->acquisition.message);
        for (prn = 0; prn < 32; ++prn) {
            const TNgAcquisitionResult *found = &status->acquisition.results[prn];
            cJSON *item;
            if (found->prn == 0) {
                continue;
            }
            item = cJSON_CreateObject();
            Number(item, "prn", found->prn);
            Number(item, "gps_signal", found->gpsSignal);
            cJSON_AddBoolToObject(item, "confirmed", found->confirmed);
            Number(item, "doppler_hz", found->dopplerHz);
            Number(item, "code_phase_chips", found->codePhaseChips);
            Number(item, "peak_ratio", found->peakRatio);
            Number(item, "successes", found->successes);
            Counter(item, "epoch", found->epoch);
            Counter(item, "first_sample", found->firstSample);
            cJSON_AddItemToArray(results, item);
        }
    }
    {
        unsigned prn;
        cJSON *acquisition = cJSON_AddObjectToObject(object, "galileo_acquisition");
        cJSON *results = cJSON_AddArrayToObject(acquisition, "results");
        cJSON_AddBoolToObject(acquisition, "enabled", status->galileoAcquisition.enabled);
        cJSON_AddBoolToObject(acquisition, "searching", status->galileoAcquisition.searching);
        Number(acquisition, "current_prn", status->galileoAcquisition.currentPrn);
        Number(acquisition, "active_searches", status->galileoAcquisition.activeSearches);
        Number(acquisition, "parallel_limit", status->galileoAcquisition.parallelLimit);
        Number(acquisition, "parallel_capacity", status->galileoAcquisition.parallelCapacity);
        Number(acquisition, "pool_active", status->galileoAcquisition.poolActive);
        Number(acquisition, "pool_executing", status->galileoAcquisition.poolExecuting);
        Number(acquisition, "execution_limit", status->galileoAcquisition.executionLimit);
        {
            cJSON *prns = cJSON_AddArrayToObject(acquisition, "current_prns");
            for (unsigned lane = 0; lane < NG_ACQUISITION_MAX_PARALLEL; ++lane) {
                if (status->galileoAcquisition.currentPrns[lane]) {
                    cJSON_AddItemToArray(
                        prns, cJSON_CreateNumber(status->galileoAcquisition.currentPrns[lane]));
                }
            }
        }
        Counter(acquisition, "searches", status->galileoAcquisition.searches);
        Counter(acquisition, "skipped_samples", status->galileoAcquisition.skippedSamples);
        Counter(acquisition, "gaps", status->galileoAcquisition.gaps);
        String(acquisition, "message", status->galileoAcquisition.message);
        for (prn = 0; prn < 32; ++prn) {
            const TNgAcquisitionResult *found = &status->galileoAcquisition.results[prn];
            cJSON *item;
            if (found->prn == 0) {
                continue;
            }
            item = cJSON_CreateObject();
            Number(item, "prn", found->prn);
            cJSON_AddBoolToObject(item, "confirmed", found->confirmed);
            Number(item, "doppler_hz", found->dopplerHz);
            Number(item, "code_phase_chips", found->codePhaseChips);
            Number(item, "peak_ratio", found->peakRatio);
            Number(item, "successes", found->successes);
            Counter(item, "epoch", found->epoch);
            Counter(item, "first_sample", found->firstSample);
            cJSON_AddItemToArray(results, item);
        }
    }
    {
        const TNgAcquisitionSnapshot *snapshot = &status->beidouAcquisition;
        cJSON *acquisition = cJSON_AddObjectToObject(object, "beidou_acquisition");
        cJSON *results = cJSON_AddArrayToObject(acquisition, "results");
        cJSON *prns = cJSON_AddArrayToObject(acquisition, "current_prns");
        cJSON_AddBoolToObject(acquisition, "enabled", snapshot->enabled);
        cJSON_AddBoolToObject(acquisition, "searching", snapshot->searching);
        Number(acquisition, "active_searches", snapshot->activeSearches);
        Number(acquisition, "current_prn", snapshot->currentPrn);
        Counter(acquisition, "searches", snapshot->searches);
        Counter(acquisition, "skipped_samples", snapshot->skippedSamples);
        Counter(acquisition, "gaps", snapshot->gaps);
        String(acquisition, "message", snapshot->message);
        for (unsigned lane = 0; lane < NG_ACQUISITION_MAX_PARALLEL; ++lane) {
            if (snapshot->currentPrns[lane]) {
                cJSON_AddItemToArray(prns, cJSON_CreateNumber(snapshot->currentPrns[lane]));
            }
        }
        for (unsigned prn = 0; prn < NG_SATELLITE_MAX_PRN; ++prn) {
            const TNgAcquisitionResult *found = &status->beidouResults[prn];
            if (!found->prn) {
                continue;
            }
            cJSON *item = cJSON_CreateObject();
            Number(item, "prn", found->prn);
            cJSON_AddBoolToObject(item, "confirmed", found->confirmed);
            Number(item, "doppler_hz", found->dopplerHz);
            Number(item, "code_phase_chips", found->codePhaseChips);
            Number(item, "peak_ratio", found->peakRatio);
            Number(item, "successes", found->successes);
            Counter(item, "epoch", found->epoch);
            Counter(item, "first_sample", found->firstSample);
            cJSON_AddItemToArray(results, item);
        }
    }
    Number(object, "hardware_frequency_hz", (double)status->hardwareFrequencyHz);
    Number(object, "signal_frequency_hz", (double)status->signalFrequencyHz);
    Number(object, "digital_if_hz", (double)status->digitalIfHz);
    Number(object, "actual_sample_rate_hz", status->actualSampleRateHz);
    String(object, "sample_format", NgSampleFormatName(status->sampleFormat));
    String(object, "native_format", NgSampleFormatName(status->nativeFormat));
    Number(object, "adc_bits", status->adcBits);
    String(object, "sample_rate_basis", "device_reported_nominal");
    String(object, "state", states[status->state]);
    cJSON_AddBoolToObject(object, "input_ended", status->receiver.inputEnded);
    String(object, "recording_state", recordStates[status->recordingState]);
    cJSON_AddBoolToObject(object, "modular", status->modular);
    cJSON_AddBoolToObject(object, "receiver_requested", status->receiverRequested);
    cJSON_AddBoolToObject(object, "receiver_active", status->receiverActive);
    cJSON_AddBoolToObject(object, "monitor_requested", status->monitorRequested);
    Number(object, "monitor_mask", status->monitorMask);
    Number(object, "monitor_active_mask", status->monitorActiveMask);
    cJSON_AddBoolToObject(object, "receiver_error", status->receiverError);
    String(object, "message", status->message);
    String(object, "recording_name", status->recordingName);
    String(object, "output_directory", status->outputDirectory);
    Counter(object, "revision", status->revision);
    Counter(object, "active_revision", status->activeRevision);
    Counter(object, "run_id", status->runId);
    Counter(object, "receiver_generation", status->receiverGeneration);
    Counter(object, "command_id", status->commandId);
    Counter(object, "completed_command_id", status->completedCommandId);
    cJSON_AddBoolToObject(object, "command_ok", status->commandOk);
    Number(object, "wall_seconds", status->receiver.wallSeconds);
    Number(object, "actual_bandwidth_hz", status->actualBandwidthHz);
    Counter(object, "received_samples", status->receiver.frontend.receivedSamples);
    if (status->receiver.frontend.firstTransferSamples) {
        Counter(object, "first_transfer_samples", status->receiver.frontend.firstTransferSamples);
        Number(object, "first_transfer_seconds", status->receiver.frontend.firstTransferSeconds);
    }
    Counter(object, "processed_samples", status->receiver.processedSamples);
    Counter(object, "windows", status->receiver.windows);
    Counter(object, "gap_events", status->receiver.gapEvents);
    Counter(object, "known_dropped_samples", status->receiver.frontend.droppedSamples);
    Counter(object, "input_queued_samples", status->receiver.frontend.queuedSamples);
    Counter(object, "input_discarded_on_stop", status->receiver.frontend.discardedOnStop);
    Counter(object, "ring_high_water", status->receiver.ringHighWater);
    cJSON_AddBoolToObject(object, "ingress_available", status->receiver.frontend.ingressAvailable);
    Counter(object, "ingress_capacity_blocks", status->receiver.frontend.ingress.capacityBlocks);
    Counter(object, "ingress_block_samples", status->receiver.frontend.ingress.blockSamples);
    Counter(object, "ingress_used_blocks", status->receiver.frontend.ingress.usedBlocks);
    Counter(object, "ingress_high_water_blocks", status->receiver.frontend.ingress.highWaterBlocks);
    Counter(object, "ingress_accepted_samples", status->receiver.frontend.ingress.acceptedSamples);
    Counter(object, "ingress_consumed_samples", status->receiver.frontend.ingress.consumedSamples);
    Counter(object, "ingress_overflow_events", status->receiver.frontend.ingress.overflowEvents);
    Number(object, "ingress_occupancy_percent", status->receiver.frontend.ingress.occupancyPercent);
    Number(object, "ingress_available_ms", status->receiver.frontend.ingress.availableMs);
    const TNgFrontendStats *frontend = &status->receiver.frontend;
    IngressQueue(object, "native_ingress", frontend->nativeIngressAvailable,
                 &frontend->nativeIngress, frontend->nativeDroppedSamples);
    IngressQueue(object, "common_ingress", frontend->commonIngressAvailable,
                 &frontend->commonIngress, frontend->commonDroppedSamples);
    Counter(object, "transport_errors", frontend->transportErrors);
    String(object, "hardware_loss_state",
           status->receiver.frontend.hardwareLossState == NG_DIAGNOSTIC_VALID   ? "valid"
           : status->receiver.frontend.hardwareLossState == NG_DIAGNOSTIC_ERROR ? "error"
           : status->receiver.frontend.hardwareLossState == NG_DIAGNOSTIC_UNAVAILABLE
               ? "unavailable"
               : "unsupported");
    cJSON_AddNullToObject(object, "hardware_lost_samples");
    String(object, "device_continuity_state",
           status->receiver.frontend.deviceContinuityState == NG_DIAGNOSTIC_VALID ? "valid"
                                                                                  : "unsupported");
    if (status->receiver.frontend.deviceContinuityState == NG_DIAGNOSTIC_VALID) {
        Counter(object, "device_gap_events", status->receiver.frontend.deviceGapEvents);
        Counter(object, "device_missing_samples", status->receiver.frontend.deviceMissingSamples);
    } else {
        cJSON_AddNullToObject(object, "device_gap_events");
        cJSON_AddNullToObject(object, "device_missing_samples");
    }
    Counter(object, "written_samples", status->totalWrittenSamples);
    Counter(object, "session_written_samples", status->recording.samples);
    Counter(object, "recording_queued_samples", status->recording.queuedSamples);
    Counter(object, "recording_segments", status->recording.segments);
    free(status);
    return object;
}

/** Serialize one explicitly requested completed map; never add arrays to status broadcasts. */
static cJSON *SearchSpaceJson(TNgControl *control, unsigned prn, int galileo, int beidou)
{
    TNgAcquisitionSearchSpace *space = malloc(sizeof(*space));
    cJSON *object = cJSON_CreateObject();
    cJSON *frequencies;
    cJSON *power;
    unsigned row;
    if (!space) {
        cJSON_Delete(object);
        return NULL;
    }
    if (beidou) {
        NgControlBeidouSearchSpace(control, prn, space);
    } else if (galileo) {
        NgControlGalileoSearchSpace(control, prn, space);
    } else {
        NgControlAcquisitionSearchSpace(control, prn, space);
    }
    cJSON_AddBoolToObject(object, "valid", space->valid);
    if (!space->valid) {
        free(space);
        return object;
    }
    Number(object, "prn", space->result.prn);
    cJSON_AddBoolToObject(object, "confirmed", space->result.confirmed);
    Counter(object, "epoch", space->result.epoch);
    Counter(object, "first_sample", space->result.firstSample);
    Number(object, "peak_ratio", space->result.peakRatio);
    Number(object, "peak_doppler_hz", space->peakDopplerHz);
    Number(object, "peak_code_phase_chips", space->peakCodePhaseChips);
    Number(object, "threshold", space->threshold);
    Number(object, "fft_size", space->fftSize);
    Number(object, "code_bins", NG_ACQUISITION_CODE_BINS);
    Number(object, "code_period_chips", space->codePeriodChips);
    String(object, "signal", beidou ? "beidou_b1c" : galileo ? "galileo_e1b" : "gps_l1ca");
    String(object, "units", "power / coarse threshold");
    String(object, "reduction", "maximum per code-phase cell");
    frequencies = cJSON_AddArrayToObject(object, "doppler_hz");
    power = cJSON_AddArrayToObject(object, "power");
    for (row = 0; row < space->dopplerBins; ++row) {
        unsigned column;
        cJSON *values = cJSON_CreateArray();
        cJSON_AddItemToArray(frequencies, cJSON_CreateNumber(beidou      ? -5000 + row * 50.0
                                                             : galileo   ? -5000 + row * 87.0
                                                             : row == 15 ? 5000
                                                                         : -5000 + row * 667.0));
        for (column = 0; column < NG_ACQUISITION_CODE_BINS; ++column) {
            cJSON_AddItemToArray(values, cJSON_CreateNumber(space->power[row][column]));
        }
        cJSON_AddItemToArray(power, values);
    }
    free(space);
    return object;
}

static int ConfigText(const TNgConfig *config, char *text, size_t capacity)
{
    FILE *file = tmpfile();
    TNgError error = {{0}};
    size_t length;
    if (file == NULL) {
        return NG_ERROR;
    }
    if (NgConfigWrite(file, config, &error) != NG_OK || fflush(file) != 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NG_ERROR;
    }
    length = fread(text, 1, capacity - 1, file);
    text[length] = '\0';
    if (ferror(file) != 0 || feof(file) == 0) {
        fclose(file);
        return NG_ERROR;
    }
    fclose(file);
    return NG_OK;
}

/**
 * @brief Send the current complete INI profile and revision.
 *
 * @details
 * Snapshot precedes serialization. The HTTP thread owns temporary JSON/text buffers.
 *
 * @param control Selected live receiver or file replay controller.
 * @param connection Borrowed HTTP connection.
 *
 * @return HTTP status sent.
 */
static int ConfigReply(TNgControl *control, struct mg_connection *connection)
{
    TNgConfig config;
    uint64_t revision;
    char ini[8192];
    cJSON *object;
    NgControlConfig(control, &config, &revision);
    if (ConfigText(&config, ini, sizeof(ini)) != NG_OK) {
        return Failure(connection, 500, "Cannot serialize configuration");
    }
    object = cJSON_CreateObject();
    String(object, "ini", ini);
    Counter(object, "revision", revision);
    String(object, "mutability", "stopped");
    return JsonReply(connection, 200, object);
}

/**
 * @brief Parse an exact decimal revision string from JSON.
 *
 * @details
 * Requires the revision member be a JSON string of digits and fit uint64; no floating-point
 * counter conversion.
 *
 * @param object Read-only request object.
 * @param revision Receives revision on success.
 *
 * @return Nonzero if parsed, zero otherwise.
 */
static int ParseCounter(cJSON *object, const char *name, uint64_t *revision)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    char *end;
    unsigned long long value;
    const char *p;
    if (!cJSON_IsString(item) || item->valuestring[0] == '\0') {
        return 0;
    }
    for (p = item->valuestring; *p; ++p) {
        if (*p < '0' || *p > '9') {
            return 0;
        }
    }
    errno = 0;
    value = strtoull(item->valuestring, &end, 10);
    if (errno != 0 || *end != 0 || value > UINT64_MAX) {
        return 0;
    }
    *revision = (uint64_t)value;
    return 1;
}

/**
 * @brief Check an immediate downloadable capture filename.
 *
 * @details
 * Permits safe filename characters and known raw/index/metadata suffixes; rejects traversal
 * and leading dots.
 *
 * @param name NUL-terminated immediate filename.
 *
 * @return Nonzero when accepted.
 */
static int FileNameValid(const char *name)
{
    size_t k;
    size_t n = strlen(name);
    if (n == 0 || n > 240 || strstr(name, "..") != NULL) {
        return 0;
    }
    for (k = 0; k < n; ++k) {
        unsigned char ch = (unsigned char)name[k];
        if ((((((isalnum((unsigned char)ch) != 0)) || (ch == '_')) || (ch == '-')) ||
             (ch == '.')) == 0) {
            return 0;
        }
    }
    return (n > 4 && (strcmp(name + n - 4, ".cs8") == 0 || strcmp(name + n - 4, ".cu8") == 0)) ||
           (n > 8 && strcmp(name + n - 8, ".sc16q11") == 0) ||
           (n > 5 && strcmp(name + n - 5, ".ci16") == 0) ||
           (n > 9 && strcmp(name + n - 9, ".meta.ini") == 0) ||
           (n > 10 && strcmp(name + n - 10, ".index.csv") == 0);
}

/**
 * @brief Decide whether a listed capture belongs to an active writer.
 *
 * @details
 * Uses the unique session prefix; while recording starts, treats all files conservatively as
 * active. Only an advisory snapshot; deletion rechecks in controller.
 *
 * @param status Copied controller status.
 * @param name NUL-terminated capture filename.
 *
 * @return Nonzero if active, zero if closed.
 */
static int FileActive(const TNgControlLifecycle *status, const char *name)
{
    size_t n = strlen(status->recordingName);
    if (status->recordingState == NG_REC_STARTING) {
        return 1;
    }
    return status->recordingState != NG_REC_OFF && n > 0 &&
           strncmp(name, status->recordingName, n) == 0 && (name[n] == '_' || name[n] == '.');
}

/** @brief Request-local bounded capture-file listing and copied lifecycle status. */
typedef struct {
    /** Request-owned JSON file array; no live file handle is retained. */
    cJSON *files;
    /** Owned copied lifecycle snapshot protected by the controller mutex. */
    TNgControlLifecycle status;
    /** Number of file entries added to the bounded response. */
    size_t count;
    /** Nonzero when the directory listing exceeded response capacity. */
    int truncated;
} TNgFileList;

/**
 * @brief Append a capture-directory entry to the bounded JSON file list.
 *
 * @details
 * Visitor ignores unsupported names and caps listing at 200 files, marking truncation. Copies
 * filename and marks closed/active according to status snapshot.
 *
 * @param context Owned file-list accumulator.
 * @param name Borrowed immediate filename.
 * @param bytes File length in bytes.
 */
static void AddFile(void *context, const char *name, uint64_t bytes)
{
    TNgFileList *list = context;
    cJSON *entry;
    if (FileNameValid(name) == 0) {
        return;
    }
    if (list->count >= 200) {
        list->truncated = 1;
        return;
    }
    ++list->count;
    entry = cJSON_CreateObject();
    String(entry, "name", name);
    Counter(entry, "bytes", bytes);
    cJSON_AddBoolToObject(entry, "closed", !FileActive(&list->status, name));
    cJSON_AddItemToArray(list->files, entry);
}

/** @brief Check an absolute file against the active capture or selected replay input.
 * @details Uses copied status/profile snapshots; no sample-thread work is introduced.
 * @param server Live server containing the single controller.
 * @param full Resolved absolute candidate path.
 * @param includeReaders Nonzero also protects inputs of running replay sessions.
 * @return Nonzero if a receiver currently owns the file for writing or selected reading.
 */
static int FileInUse(TNgWebServer *server, const char *full, int includeReaders)
{
    TNgControl *controllers[1] = {server->control};
    size_t index;
    for (index = 0; index < 1; ++index) {
        TNgControlLifecycle status;
        char directory[512];
        char candidate[512];
        const char *name = full;
        const char *cursor;
        NgControlReadLifecycle(controllers[index], &status);
        for (cursor = full; *cursor != '\0'; ++cursor) {
            if (*cursor == '/' || *cursor == '\\') {
                name = cursor + 1;
            }
        }
        if (name != full && (size_t)(name - full) < sizeof(directory)) {
            size_t length = (size_t)(name - full - 1);
            if (length == 0 || (length == 2 && full[1] == ':')) {
                ++length;
            }
            (void)snprintf(directory, sizeof(directory), "%.*s", (int)length, full);
            if (NgPathEqual(directory, status.outputDirectory) != 0 &&
                FileActive(&status, name) != 0) {
                return 1;
            }
        }
        if (includeReaders != 0 && status.state != NG_STOPPED && status.state != NG_FAILED) {
            if (status.replayPath[0] != '\0' &&
                NgFileAbsolute(status.replayPath, candidate, sizeof(candidate)) == 0 &&
                NgPathEqual(full, candidate) != 0) {
                return 1;
            }
        }
    }
    return 0;
}

/** @brief Serialize lifecycle requests with the cross-session deletion guard.
 * @details Only HTTP request threads acquire this mutex; sample producers never wait on it.
 * @param server Live server owning the guard.
 * @param control Selected receiver controller.
 * @param command Requested lifecycle action.
 * @param revision Expected profile revision.
 * @param id Receives accepted command identifier.
 * @param error Optional command diagnostic.
 * @return NG_OK if accepted; controller error otherwise.
 */
static int GuardedCommand(TNgWebServer *server, TNgControl *control, TNgCommand command,
                          uint64_t revision, uint64_t *id, TNgError *error)
{
    int result;
    NgMutexLock(&server->commandMutex);
    result =
        server->calibrationState == 1 &&
                (command == NG_CMD_START || command == NG_CMD_RECEIVER_ON ||
                 command == NG_CMD_RECORD_START || command >= NG_CMD_MONITOR_MASK_0)
            ? NgFail(error, "Gain calibration owns the SDR; cancel it before starting the receiver")
            : NgControlRequest(control, command, revision, id, error);
    NgMutexUnlock(&server->commandMutex);
    return result;
}

/** @brief Atomically save the queue, with command ownership confined to this process. */
static int SaveSchedule(TNgWebServer *server)
{
    char temporary[sizeof(server->schedulePath) + 4];
    snprintf(temporary, sizeof(temporary), "%s.tmp", server->schedulePath);
    FILE *file = fopen(temporary, "w");
    if (!file) {
        return 0;
    }
    fprintf(file, "NGRECSCHEDULE1\n");
    for (unsigned index = 0; index < server->scheduleCount; ++index) {
        const TNgScheduledRecording *slot = &server->schedule[index];
        fprintf(file, "%" PRIu64 " %" PRId64 " %" PRId64 " %u\n", slot->id, slot->startUnix,
                slot->endUnix, (unsigned)slot->state);
    }
    const int failed = ferror(file);
    if (fclose(file) != 0 || failed || NgFileReplace(temporary, server->schedulePath) != 0) {
        remove(temporary);
        return 0;
    }
    return 1;
}

/** @brief Restore pending windows. A previously started capture cannot be resumed. */
static void LoadSchedule(TNgWebServer *server, const char *profileDirectory)
{
    snprintf(server->schedulePath, sizeof(server->schedulePath), "%s/recording-schedule.txt",
             profileDirectory);
    FILE *file = fopen(server->schedulePath, "r");
    if (!file) {
        server->scheduleError = errno != ENOENT;
        return;
    }
    char line[128];
    int valid = fgets(line, sizeof(line), file) && strcmp(line, "NGRECSCHEDULE1\n") == 0;
    while (valid && fgets(line, sizeof(line), file)) {
        TNgScheduledRecording slot = {0};
        unsigned state = 0;
        char extra;
        valid = server->scheduleCount < NG_SCHEDULE_CAPACITY &&
                sscanf(line, "%" SCNu64 " %" SCNd64 " %" SCNd64 " %u %c", &slot.id, &slot.startUnix,
                       &slot.endUnix, &state, &extra) == 4 &&
                slot.id > server->scheduleNextId && slot.id != UINT64_MAX && slot.startUnix > 0 &&
                slot.startUnix < slot.endUnix && slot.endUnix <= NG_SCHEDULE_MAX_UNIX &&
                state <= NG_SCHEDULE_FAILED;
        if (valid) {
            slot.state = state >= NG_SCHEDULE_STARTING && state <= NG_SCHEDULE_FINISHING
                             ? NG_SCHEDULE_INTERRUPTED
                             : (TNgScheduleState)state;
            server->schedule[server->scheduleCount++] = slot;
            server->scheduleNextId = slot.id;
        }
    }
    server->scheduleError = !valid || ferror(file);
    fclose(file);
}

/** @brief Describe the receiver's persisted recording queue under the command mutex. */
static int ScheduleReply(TNgWebServer *server, struct mg_connection *connection)
{
    static const char *const states[] = {"waiting",   "starting", "recording",   "finishing",
                                         "completed", "missed",   "interrupted", "failed"};
    cJSON *reply = cJSON_CreateObject();
    cJSON *entries = cJSON_AddArrayToObject(reply, "entries");
    NgMutexLock(&server->commandMutex);
    cJSON_AddBoolToObject(reply, "storage_error", server->scheduleError);
    for (unsigned index = 0; index < server->scheduleCount; ++index) {
        const TNgScheduledRecording *slot = &server->schedule[index];
        cJSON *entry = cJSON_CreateObject();
        if (entry && cJSON_AddItemToArray(entries, entry)) {
            Counter(entry, "id", slot->id);
            Number(entry, "start_unix", (double)slot->startUnix);
            Number(entry, "end_unix", (double)slot->endUnix);
            String(entry, "state", states[slot->state]);
        } else {
            cJSON_Delete(entry);
        }
    }
    NgMutexUnlock(&server->commandMutex);
    return JsonReply(connection, 200, reply);
}

/** @brief Validate one whole-second Unix time suitable for the supported calendar. */
static int ScheduleTime(const cJSON *value)
{
    return cJSON_IsNumber(value) && value->valuedouble > 0 &&
           value->valuedouble <= (double)NG_SCHEDULE_MAX_UNIX &&
           floor(value->valuedouble) == value->valuedouble;
}

/** @brief Append or remove one queue entry and commit the edit before acknowledging it. */
static int EditSchedule(TNgWebServer *server, struct mg_connection *connection, cJSON *body,
                        int removeEntry)
{
    const cJSON *start = cJSON_GetObjectItemCaseSensitive(body, "start_unix");
    const cJSON *end = cJSON_GetObjectItemCaseSensitive(body, "end_unix");
    uint64_t id = 0;
    if (removeEntry ? !ParseCounter(body, "id", &id)
                    : (!ScheduleTime(start) || !ScheduleTime(end) ||
                       end->valuedouble <= start->valuedouble ||
                       start->valuedouble <= (double)time(NULL))) {
        return Failure(connection, 400, "Expected a future start and later end, or an entry ID");
    }
    const char *error = NULL;
    NgMutexLock(&server->commandMutex);
    if (server->scheduleError) {
        error = "Recording schedule storage is unavailable";
    } else if (removeEntry) {
        unsigned index = 0;
        while (index < server->scheduleCount && server->schedule[index].id != id) {
            ++index;
        }
        if (index == server->scheduleCount) {
            error = "Schedule entry no longer exists";
        } else {
            const TNgScheduledRecording saved = server->schedule[index];
            if (saved.state >= NG_SCHEDULE_STARTING && saved.state <= NG_SCHEDULE_FINISHING) {
                error = "Stop the recording before removing its active entry";
            } else {
                const size_t tail = (--server->scheduleCount - index) * sizeof(saved);
                memmove(&server->schedule[index], &server->schedule[index + 1], tail);
                if (!SaveSchedule(server)) {
                    memmove(&server->schedule[index + 1], &server->schedule[index], tail);
                    server->schedule[index] = saved;
                    ++server->scheduleCount;
                    error = "Could not save the recording schedule";
                }
            }
        }
    } else if (server->scheduleCount == NG_SCHEDULE_CAPACITY ||
               server->scheduleNextId >= UINT64_MAX - 1) {
        error = "Recording schedule is full. Remove old entries.";
    } else {
        const int64_t startUnix = (int64_t)start->valuedouble;
        const int64_t endUnix = (int64_t)end->valuedouble;
        for (unsigned index = 0; index < server->scheduleCount; ++index) {
            const TNgScheduledRecording *slot = &server->schedule[index];
            if (slot->state <= NG_SCHEDULE_FINISHING && slot->startUnix < endUnix &&
                startUnix < slot->endUnix) {
                error = "Recording schedule windows overlap";
                break;
            }
        }
        if (!error) {
            const TNgScheduledRecording slot = {server->scheduleNextId + 1, startUnix, endUnix,
                                                NG_SCHEDULE_WAITING,        0,         0};
            server->schedule[server->scheduleCount++] = slot;
            if (SaveSchedule(server)) {
                server->scheduleNextId = slot.id;
            } else {
                --server->scheduleCount;
                error = "Could not save the recording schedule";
            }
        }
    }
    NgMutexUnlock(&server->commandMutex);
    return error ? Failure(connection, 409, error) : ScheduleReply(server, connection);
}

/** @brief Tick outside the sample path. Only stop a capture opened by this entry. */
static void TickSchedule(TNgWebServer *server)
{
    NgMutexLock(&server->commandMutex);
    unsigned first = 0;
    while (first < server->scheduleCount && server->schedule[first].state > NG_SCHEDULE_FINISHING) {
        ++first;
    }
    if (first == server->scheduleCount) {
        NgMutexUnlock(&server->commandMutex);
        return;
    }
    TNgControlLifecycle lifecycle;
    NgControlReadLifecycle(server->control, &lifecycle);
    const int64_t now = (int64_t)time(NULL);
    const double monotonicNow = NgMonotonicSeconds();
    int changed = 0;
    uint64_t stopCommandId;
    for (unsigned index = first; index < server->scheduleCount; ++index) {
        TNgScheduledRecording *slot = &server->schedule[index];
        const TNgScheduleState previous = slot->state;
        const int ownsCapture = lifecycle.recordingStartCommandId == slot->commandId;
        if (previous == NG_SCHEDULE_WAITING && now >= slot->endUnix) {
            slot->state = NG_SCHEDULE_MISSED;
        } else if (previous == NG_SCHEDULE_WAITING && now >= slot->startUnix &&
                   !server->scheduleError && server->calibrationState != 1 &&
                   lifecycle.commandId == lifecycle.completedCommandId &&
                   lifecycle.recordingState == NG_REC_OFF &&
                   (lifecycle.state == NG_STOPPED || lifecycle.state == NG_RUNNING ||
                    lifecycle.state == NG_FAILED)) {
            slot->state = NG_SCHEDULE_STARTING;
            /* Persist the claim before opening the source, to avoid duplicate starts on restart. */
            if (SaveSchedule(server)) {
                if (NgControlRequest(server->control, NG_CMD_RECORD_START, lifecycle.revision,
                                     &slot->commandId, NULL) == NG_OK) {
                    slot->monotonicDeadline = monotonicNow + (double)(slot->endUnix - now);
                    break;
                }
                slot->state = NG_SCHEDULE_FAILED;
            } else {
                slot->state = NG_SCHEDULE_WAITING;
                server->scheduleError = 1;
            }
        } else if (previous == NG_SCHEDULE_STARTING &&
                   lifecycle.completedCommandId >= slot->commandId &&
                   (!ownsCapture || lifecycle.recordingState != NG_REC_STARTING)) {
            slot->state = ownsCapture && lifecycle.recordingState == NG_REC_ACTIVE
                              ? NG_SCHEDULE_RECORDING
                              : NG_SCHEDULE_FAILED;
        } else if (previous == NG_SCHEDULE_RECORDING) {
            if (!ownsCapture || lifecycle.recordingState == NG_REC_OFF) {
                slot->state = NG_SCHEDULE_INTERRUPTED;
            } else if (lifecycle.recordingState == NG_REC_ACTIVE &&
                       (now >= slot->endUnix || monotonicNow >= slot->monotonicDeadline) &&
                       NgControlRequest(server->control, NG_CMD_RECORD_STOP, lifecycle.revision,
                                        &stopCommandId, NULL) == NG_OK) {
                slot->state = NG_SCHEDULE_FINISHING;
            }
        } else if (previous == NG_SCHEDULE_FINISHING &&
                   (!ownsCapture || lifecycle.recordingState == NG_REC_OFF)) {
            slot->state = NG_SCHEDULE_COMPLETED;
        }
        changed |= previous != slot->state;
    }
    if (changed && !server->scheduleError && !SaveSchedule(server)) {
        server->scheduleError = 1;
    }
    NgMutexUnlock(&server->commandMutex);
}

/** @brief Bounded request-owned file-picker accumulator; no borrowed names are retained. */
typedef struct {
    /** Borrowed server, retained for the whole synchronous request. */
    TNgWebServer *server;
    /** Owned JSON array of immediate entries. */
    cJSON *entries;
    /** Resolved current directory; empty for the OS root list. */
    char directory[512];
    /** Optional filename filter applied before the response limit. */
    char nameFilter[240];
    /** Entries emitted into this bounded response. */
    size_t count;
    /** Nonzero when additional entries were omitted. */
    int truncated;
} TNgPickerList;

/** @brief Match filename text with case-insensitive ASCII comparison.
 * @param name Borrowed filename.
 * @param filter Borrowed optional search text; empty matches every filename.
 * @return Nonzero when the filter occurs in name.
 */
static int NameContains(const char *name, const char *filter)
{
    size_t length = strlen(filter);
    for (;;) {
        size_t index = 0;
        while (index < length && name[index] != '\0' &&
               tolower((unsigned char)name[index]) == tolower((unsigned char)filter[index])) {
            ++index;
        }
        if (index == length) {
            return 1;
        }
        if (*name == '\0') {
            return 0;
        }
        ++name;
    }
}

/** @brief Append one directory or supported CI8 file to the picker.
 * @param context Request-owned listing.
 * @param name Borrowed immediate entry name or absolute root.
 * @param bytes File length in bytes.
 * @param directory Nonzero for a directory/root.
 */
static void AddPickerEntry(void *context, const char *name, uint64_t bytes, int directory)
{
    TNgPickerList *list = context;
    cJSON *entry;
    char full[512];
    char absolute[512];
    size_t length = strlen(name);
    int usable = 1;
    if (directory == 0 &&
        (length < 4 ||
         (strcmp(name + length - 4, ".cs8") != 0 && strcmp(name + length - 4, ".cu8") != 0 &&
          (length < 8 || strcmp(name + length - 8, ".sc16q11") != 0) &&
          (length < 5 || strcmp(name + length - 5, ".ci16") != 0)) ||
         NameContains(name, list->nameFilter) == 0)) {
        return;
    }
    if (list->count == 500) {
        list->truncated = 1;
        return;
    }
    if (directory == 0) {
        usable = bytes > 0 &&
                 bytes % (((length >= 8 && strcmp(name + length - 8, ".sc16q11") == 0) ||
                           (length >= 5 && strcmp(name + length - 5, ".ci16") == 0))
                              ? 4u
                              : 2u) ==
                     0 &&
                 snprintf(full, sizeof(full), "%s/%s", list->directory, name) < (int)sizeof(full) &&
                 NgFileAbsolute(full, absolute, sizeof(absolute)) == 0 &&
                 FileInUse(list->server, absolute, 0) == 0;
    }
    entry = cJSON_CreateObject();
    String(entry, "name", name);
    Counter(entry, "bytes", bytes);
    cJSON_AddBoolToObject(entry, "directory", directory);
    cJSON_AddBoolToObject(entry, "selectable", usable);
    cJSON_AddItemToArray(list->entries, entry);
    ++list->count;
}

/** @brief Return a read-only directory listing on the receiver computer.
 * @param server Borrowed local server.
 * @param connection Borrowed HTTP connection.
 * @param body Parsed request with an optional directory path.
 * @return HTTP response status.
 */
static int PickerBrowse(TNgWebServer *server, struct mg_connection *connection, cJSON *body)
{
    TNgPickerList list = {0};
    TNgControlLifecycle status;
    cJSON *requested = cJSON_GetObjectItemCaseSensitive(body, "path");
    cJSON *filter = cJSON_GetObjectItemCaseSensitive(body, "filter");
    cJSON *reply;
    char parent[512] = "";
    const char *path;
    list.server = server;
    NgControlReadLifecycle(server->control, &status);
    if (requested != NULL && cJSON_IsString(requested) == 0) {
        return Failure(connection, 400, "Expected a receiver-side directory path");
    }
    if (filter != NULL) {
        if (cJSON_IsString(filter) == 0 || strlen(filter->valuestring) >= sizeof(list.nameFilter)) {
            return Failure(connection, 400, "Invalid filename filter");
        }
        (void)snprintf(list.nameFilter, sizeof(list.nameFilter), "%s", filter->valuestring);
    }
    path = requested != NULL ? requested->valuestring : status.outputDirectory;
    if (strlen(path) >= sizeof(list.directory) || strchr(path, '\n') != NULL ||
        strchr(path, '\r') != NULL) {
        return Failure(connection, 400, "Invalid or too long directory path");
    }
    list.entries = cJSON_CreateArray();
    if (*path == '\0') {
        NgDirectoryRoots(AddPickerEntry, &list);
    } else {
        char *separator;
        if (NgDirectoryResolve(path, list.directory, sizeof(list.directory)) != 0 ||
            NgDirectoryBrowse(list.directory, AddPickerEntry, &list) != 0) {
            cJSON_Delete(list.entries);
            return Failure(connection, 400, "Cannot browse this receiver-side directory");
        }
        (void)snprintf(parent, sizeof(parent), "%s", list.directory);
        for (separator = parent; *separator != '\0'; ++separator) {
            if (*separator == '\\') {
                *separator = '/';
            }
        }
        separator = strrchr(parent, '/');
        if (separator == NULL) {
            parent[0] = '\0';
        } else if (separator == parent + 2 && parent[1] == ':') {
            if (separator[1] == '\0') {
                parent[0] = '\0';
            } else {
                separator[1] = '\0';
            }
        } else if (separator == parent) {
            parent[1] = '\0';
            if (strcmp(list.directory, "/") == 0) {
                parent[0] = '\0';
            }
        } else {
            *separator = '\0';
        }
    }
    reply = cJSON_CreateObject();
    String(reply, "directory", list.directory);
    String(reply, "parent", parent);
    cJSON_AddItemToObject(reply, "entries", list.entries);
    cJSON_AddBoolToObject(reply, "truncated", list.truncated);
    return JsonReply(connection, 200, reply);
}

/** @brief Inspect a selection and return a replay draft without modifying a controller.
 * @param server Borrowed server containing the producer sessions.
 * @param control Selected stopped replay/primary controller.
 * @param connection Borrowed HTTP connection.
 * @param body Parsed request containing a receiver-side file path.
 * @return HTTP response status.
 */
static int PickerInspect(TNgWebServer *server, TNgControl *control,
                         struct mg_connection *connection, cJSON *body)
{
    cJSON *selected = cJSON_GetObjectItemCaseSensitive(body, "path");
    cJSON *reply;
    TNgConfig config = {0};
    TNgCaptureMetadata metadata = {0};
    TNgControlLifecycle status;
    TNgError error = {{0}};
    uint64_t revision;
    char full[512];
    char ini[12000];
    if (cJSON_IsString(selected) == 0 ||
        NgFileAbsolute(selected->valuestring, full, sizeof(full)) != 0) {
        return Failure(connection, 400, "Select an existing regular file on the receiver computer");
    }
    NgControlReadLifecycle(control, &status);
    if ((status.state != NG_STOPPED && status.state != NG_FAILED) ||
        FileInUse(server, full, 0) != 0) {
        return Failure(connection, 409,
                       "Stop the selected receiver or the file's writer before selection");
    }
    NgControlConfig(control, &config, &revision);
    if (NgReplayConfigure(full, &config, &metadata, &error) != NG_OK) {
        return Failure(connection, 400, error.message);
    }
    if (ConfigText(&config, ini, sizeof(ini)) != NG_OK) {
        return Failure(connection, 500, "Cannot prepare replay profile");
    }
    reply = cJSON_CreateObject();
    String(reply, "ini", ini);
    String(reply, "path", full);
    String(reply, "format", NgSampleFormatName(metadata.format));
    Counter(reply, "revision", revision);
    Counter(reply, "samples", metadata.samples);
    cJSON_AddBoolToObject(reply, "metadata_available", metadata.available);
    String(reply, "metadata_path", metadata.metadataPath);
    cJSON_AddBoolToObject(reply, "complete", metadata.complete);
    cJSON_AddBoolToObject(reply, "has_gaps", metadata.hasGaps);
    String(reply, "recording_point",
           metadata.preConditioning != 0 ? "pre_conditioning" : "post_conditioning");
    String(reply, "recorded_conditioning", metadata.conditioningName);
    String(reply, "sample_rate_basis", "configured_nominal");
    return JsonReply(connection, 200, reply);
}

static int ParseRevision(cJSON *object, uint64_t *revision)
{
    return ParseCounter(object, "revision", revision);
}

/** Read a bounded whole number from a snapshot request. */
static int WaterfallNumber(cJSON *body, const char *name, unsigned max, unsigned *out)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(body, name);
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || item->valuedouble < 0 ||
        item->valuedouble > max || floor(item->valuedouble) != item->valuedouble) {
        return 0;
    }
    *out = (unsigned)item->valuedouble;
    return 1;
}

/** Freeze the latest consecutive pairs, then compute outside all controller locks. */
static int WaterfallReply(TNgWebServer *server, struct mg_connection *connection, cJSON *body)
{
    uint64_t runId;
    unsigned durationUs, fftSize, overlap;
    TNgError error = {{0}};
    TNgWaterfallCapture capture = {0};
    TNgWaterfallImage image = {0};
    if (!ParseCounter(body, "run_id", &runId)) {
        return Failure(connection, 400, "Expected a streaming run ID");
    }
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    if (enabled != NULL) {
        if (!cJSON_IsBool(enabled)) {
            return Failure(connection, 400, "Expected a boolean snapshot history setting");
        }
        if (NgControlWaterfallArm(server->control, runId, cJSON_IsTrue(enabled), &error) != NG_OK) {
            return Failure(connection, 409, error.message);
        }
        return JsonReply(connection, 200, cJSON_CreateObject());
    }
    if (!WaterfallNumber(body, "duration_us", NG_WATERFALL_MAX_US, &durationUs) ||
        durationUs < NG_WATERFALL_MIN_US ||
        !WaterfallNumber(body, "fft_size", NG_FFT_MAX_SIZE, &fftSize) ||
        !WaterfallNumber(body, "overlap_percent", 90, &overlap)) {
        return Failure(connection, 400,
                       "Expected duration_us (10..500), FFT size and overlap as integers");
    }
    NgMutexLock(&server->commandMutex);
    if (server->waterfallBusy) {
        NgMutexUnlock(&server->commandMutex);
        return Failure(connection, 409, "A waterfall snapshot is already being calculated");
    }
    server->waterfallBusy = 1;
    NgMutexUnlock(&server->commandMutex);

    int code;
    const int result = NgControlWaterfallCapture(server->control, runId, durationUs, fftSize,
                                                 overlap, &capture, &image, &error);
    if (result != NG_OK) {
        code = Failure(connection, result == NG_FULL ? 409 : 500, error.message);
    } else {
        const size_t count = (size_t)image.frames * image.bins;
        char *hex = malloc(2 * count + 1);
        cJSON *reply = cJSON_CreateObject();
        if (hex == NULL || reply == NULL) {
            free(hex);
            cJSON_Delete(reply);
            code = Failure(connection, 500, "Cannot encode waterfall snapshot");
        } else {
            static const char digits[] = "0123456789abcdef";
            for (size_t index = 0; index < count; ++index) {
                hex[index * 2] = digits[image.levels[index] >> 4];
                hex[index * 2 + 1] = digits[image.levels[index] & 15u];
            }
            hex[count * 2] = '\0';
            Counter(reply, "run_id", runId);
            Counter(reply, "first_sample", capture.firstSample);
            Counter(reply, "epoch", capture.epoch);
            Number(reply, "pairs", (double)capture.pairs);
            Number(reply, "sample_rate_hz", capture.rateHz);
            Number(reply, "fft_size", capture.fftSize);
            Number(reply, "hop", capture.hop);
            Number(reply, "frames", image.frames);
            Number(reply, "bins", image.bins);
            const cJSON *levels = cJSON_AddStringToObject(reply, "levels_hex", hex);
            free(hex);
            if (levels) {
                code = JsonReply(connection, 200, reply);
            } else {
                cJSON_Delete(reply);
                code = Failure(connection, 500, "Cannot encode waterfall snapshot");
            }
        }
    }
    free(capture.samples);
    free(image.levels);
    NgMutexLock(&server->commandMutex);
    server->waterfallBusy = 0;
    NgMutexUnlock(&server->commandMutex);
    return code;
}

/** Read the profile JSON on an HTTP worker; the sample path never opens these files. */
static int AssistanceReply(TNgWebServer *server, struct mg_connection *connection, int providers)
{
    const size_t capacity = providers ? 65537u : 262145u;
    char *content = malloc(capacity);
    if (!content) {
        return Failure(connection, 500, "Unable to allocate assistance response");
    }
    const int result = NgControlReadAssistance(server->control, providers, content, capacity);
    cJSON *document = NULL;
    if (result == NG_OK) {
        NgMutexLock(&server->jsonMutex);
        document = cJSON_ParseWithLengthOpts(content, strlen(content) + 1, NULL, 1);
        NgMutexUnlock(&server->jsonMutex);
    }
    free(content);
    if (result == NG_END && providers) {
        NgMutexLock(&server->jsonMutex);
        document = cJSON_ParseWithLength((const char *)ngDefaultAssistanceProvidersJson,
                                         ngDefaultAssistanceProvidersJsonLength);
        NgMutexUnlock(&server->jsonMutex);
    } else if (result == NG_END) {
        document = cJSON_CreateObject();
        if (document) {
            cJSON_AddArrayToObject(document, "providers");
        }
    }
    if (!cJSON_IsObject(document)) {
        cJSON_Delete(document);
        return Failure(connection, 500, "Unable to read assistance document");
    }
    return JsonReply(connection, 200, document);
}

/** Reject unsupported document shape and inline credentials before persisting a web edit. */
static int SaveAssistance(TNgWebServer *server, struct mg_connection *connection, cJSON *document)
{
    cJSON *version = cJSON_GetObjectItemCaseSensitive(document, "version");
    cJSON *providers = cJSON_GetObjectItemCaseSensitive(document, "providers");
    if (!cJSON_IsNumber(version) || version->valuedouble != 1 || !cJSON_IsArray(providers) ||
        cJSON_GetArraySize(providers) > 8) {
        return Failure(connection, 400, "Expected version 1 and at most eight providers");
    }
    cJSON *provider;
    cJSON_ArrayForEach(provider, providers)
    {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(provider, "name");
        const cJSON *protocol = cJSON_GetObjectItemCaseSensitive(provider, "protocol");
        if (!cJSON_IsString(name) || !name->valuestring[0] || strlen(name->valuestring) > 64 ||
            !cJSON_IsString(protocol) ||
            (strcmp(protocol->valuestring, "rinex") != 0 &&
             strcmp(protocol->valuestring, "ntrip") != 0 &&
             strcmp(protocol->valuestring, "sntp") != 0) ||
            cJSON_GetObjectItem(provider, "password") || cJSON_GetObjectItem(provider, "token")) {
            return Failure(connection, 400,
                           "Expected provider name, protocol and environment-based credentials");
        }
        for (cJSON *other = providers->child; other != provider; other = other->next) {
            const cJSON *otherName = cJSON_GetObjectItemCaseSensitive(other, "name");
            if (strcmp(otherName->valuestring, name->valuestring) == 0) {
                return Failure(connection, 400, "Provider names must be unique");
            }
        }
    }
    char *content = cJSON_PrintUnformatted(document);
    if (!content) {
        return Failure(connection, 500, "Unable to serialize provider configuration");
    }
    TNgError error = {{0}};
    NgMutexLock(&server->commandMutex);
    const int result = NgControlWriteAssistance(server->control, content, &error);
    NgMutexUnlock(&server->commandMutex);
    cJSON_free(content);
    return result == NG_OK ? JsonReply(connection, 200, cJSON_CreateObject())
                           : Failure(connection, 500, error.message);
}

/**
 * @brief Route local REST/static-file requests to the receiver controller.
 *
 * @details
 * Checks origin/token, body bounds and duplicate fields. File mutations are revision guarded
 * and do not enter RF callbacks. Sends responses and disposes request JSON before return.
 *
 * @param connection Borrowed HTTP connection.
 * @param context Live web server callback context.
 *
 * @return HTTP status handled, following CivetWeb callback convention.
 */
static int Handle(struct mg_connection *connection, void *context)
{
    TNgWebServer *server = context;
    const struct mg_request_info *request = mg_get_request_info(connection);
    const char *path = request->local_uri;
    TNgControl *control = server->control;
    if (strncmp(path, "/api/v1/replay/", 15) == 0) {
        return Failure(
            connection, 410,
            "Independent replay sessions were removed; configure the receiver source as file");
    }
    cJSON *body = NULL;
    cJSON *reply;
    int code = 200;
    if (AllowedRequest(server, connection, 0) == 0) {
        return Failure(connection, 403, "Only same-origin local requests are accepted");
    }
    if (strcmp(request->request_method, "GET") == 0) {
        if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
            Headers(connection, 200, "text/html; charset=utf-8", ngIndexHtmlLength);
            mg_write(connection, ngIndexHtml, ngIndexHtmlLength);
            return 200;
        }
        if (strcmp(path, "/app.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngAppJsLength);
            mg_write(connection, ngAppJs, ngAppJsLength);
            return 200;
        }
        if (strcmp(path, "/workspace.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngWorkspaceJsLength);
            mg_write(connection, ngWorkspaceJs, ngWorkspaceJsLength);
            return 200;
        }
        if (strcmp(path, "/generator-route.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngGeneratorRouteJsLength);
            mg_write(connection, ngGeneratorRouteJs, ngGeneratorRouteJsLength);
            return 200;
        }
        if (strcmp(path, "/pvt-map.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngPvtMapJsLength);
            mg_write(connection, ngPvtMapJs, ngPvtMapJsLength);
            return 200;
        }
        if (strcmp(path, "/pvt-vector-map.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngPvtVectorMapJsLength);
            mg_write(connection, ngPvtVectorMapJs, ngPvtVectorMapJsLength);
            return 200;
        }
        const unsigned char *mapAsset = NULL;
        size_t mapAssetLength = 0;
        const char *mapAssetType = "text/javascript; charset=utf-8";
        if (strcmp(path, "/maplibre-gl.mjs") == 0) {
            mapAsset = ngMapLibreJs;
            mapAssetLength = ngMapLibreJsLength;
        } else if (strcmp(path, "/maplibre-gl-worker.mjs") == 0) {
            mapAsset = ngMapLibreWorker;
            mapAssetLength = ngMapLibreWorkerLength;
        } else if (strcmp(path, "/maplibre-gl.css") == 0) {
            mapAsset = ngMapLibreCss;
            mapAssetLength = ngMapLibreCssLength;
            mapAssetType = "text/css; charset=utf-8";
        }
        if (mapAsset) {
            EncodedHeaders(connection, 200, mapAssetType, mapAssetLength, 1);
            mg_write(connection, mapAsset, mapAssetLength);
            return 200;
        }
        if (strcmp(path, "/receiver-config.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngReceiverConfigJsLength);
            mg_write(connection, ngReceiverConfigJs, ngReceiverConfigJsLength);
            return 200;
        }
        if (strcmp(path, "/module-parameters.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngModuleParametersJsLength);
            mg_write(connection, ngModuleParametersJs, ngModuleParametersJsLength);
            return 200;
        }
        if (strcmp(path, "/waterfall-relief.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngWaterfallReliefJsLength);
            mg_write(connection, ngWaterfallReliefJs, ngWaterfallReliefJsLength);
            return 200;
        }
        if (strcmp(path, "/acquisition-table.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngAcquisitionTableJsLength);
            mg_write(connection, ngAcquisitionTableJs, ngAcquisitionTableJsLength);
            return 200;
        }
        if (strcmp(path, "/acquisition-search-space.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8",
                    ngAcquisitionSearchSpaceJsLength);
            mg_write(connection, ngAcquisitionSearchSpaceJs, ngAcquisitionSearchSpaceJsLength);
            return 200;
        }
        if (strcmp(path, "/frequency-units.js") == 0) {
            Headers(connection, 200, "text/javascript; charset=utf-8", ngFrequencyUnitsJsLength);
            mg_write(connection, ngFrequencyUnitsJs, ngFrequencyUnitsJsLength);
            return 200;
        }
        if (strcmp(path, "/api/v1/module-schema") == 0) {
            return JsonReply(connection, 200, cJSON_Duplicate(server->moduleSchema, 1));
        }
        if (strcmp(path, "/style.css") == 0) {
            Headers(connection, 200, "text/css; charset=utf-8", ngStyleCssLength);
            mg_write(connection, ngStyleCss, ngStyleCssLength);
            return 200;
        }
        if (strcmp(path, "/ngene-logo.svg") == 0) {
            Headers(connection, 200, "image/svg+xml", ngLogoSvgLength);
            mg_write(connection, ngLogoSvg, ngLogoSvgLength);
            return 200;
        }
        if (strcmp(path, "/api/v1/bootstrap") == 0) {
            reply = cJSON_CreateObject();
            String(reply, "token", server->token);
            String(reply, "version", NGENE_VERSION);
            String(reply, "os", NGENE_OS);
            String(reply, "architecture", NGENE_ARCH);
            cJSON_AddBoolToObject(reply, "hackrf", NgHackrfAvailable());
#ifdef NGENE_BUILD_HACKRF_RX_BACKEND
            String(reply, "hackrf_rx_backend", NGENE_BUILD_HACKRF_RX_BACKEND);
#endif
#ifdef NGENE_HACKRF_USB_QUEUE_DEPTH
            Number(reply, "hackrf_usb_queue_depth", NGENE_HACKRF_USB_QUEUE_DEPTH);
#endif
            cJSON_AddBoolToObject(reply, "rtlsdr", NgFrontendAvailable(NG_FRONTEND_RTLSDR));
            cJSON_AddBoolToObject(reply, "bladerf", NgFrontendAvailable(NG_FRONTEND_BLADERF));
            cJSON_AddBoolToObject(reply, "pluto", NgFrontendAvailable(NG_FRONTEND_PLUTO));
            cJSON_AddBoolToObject(reply, "sige", NgFrontendAvailable(NG_FRONTEND_SIGE));
            cJSON_AddBoolToObject(reply, "single_source", 1);
            cJSON_AddBoolToObject(reply, "periodogram", 1);
            cJSON_AddBoolToObject(reply, "tracking", 1);
            cJSON_AddBoolToObject(reply, "gps_acquisition", 1);
            cJSON_AddBoolToObject(reply, "galileo_acquisition", 1);
            cJSON_AddBoolToObject(reply, "beidou_b1c_operational", 1);
            cJSON_AddBoolToObject(reply, "osnma_sftp", server->osnmaAccess);
            String(reply, "fft_backend", NgFftBackend());
            return JsonReply(connection, 200, reply);
        }
        if (strcmp(path, "/api/v1/status") == 0) {
            return JsonReply(connection, 200, StatusJson(control, 3u));
        }
        if (strcmp(path, "/api/v1/acquisition/search-space") == 0) {
            const char *query = mg_get_request_info(connection)->query_string;
            char value[8];
            char signal[32] = "gps";
            int galileo, beidou;
            char *end;
            unsigned long prn;
            if (query == NULL ||
                mg_get_var(query, strlen(query), "prn", value, sizeof(value)) <= 0) {
                return Failure(connection, 400, "Expected GPS PRN 1..32");
            }
            prn = strtoul(value, &end, 10);
            if (mg_get_var(query, strlen(query), "signal", signal, sizeof(signal)) < 0) {
                snprintf(signal, sizeof(signal), "gps");
            }
            if (strcmp(signal, "gps") != 0 && strcmp(signal, "galileo") != 0 &&
                strcmp(signal, "beidou") != 0) {
                return Failure(connection, 400, "Expected signal gps, galileo or beidou");
            }
            galileo = strcmp(signal, "galileo") == 0;
            beidou = strcmp(signal, "beidou") == 0;
            if (*end != 0 || prn < 1 || prn > (beidou ? NG_SATELLITE_MAX_PRN : 32u)) {
                return Failure(connection, 400,
                               beidou ? "Expected BeiDou PRN 1..63" : "Expected PRN 1..32");
            }
            return JsonReply(connection, 200,
                             SearchSpaceJson(control, (unsigned)prn, galileo, beidou));
        }
        if (strcmp(path, "/api/v1/frontend/calibrate") == 0) {
            NgMutexLock(&server->commandMutex);
            reply = CalibrationJson(server);
            NgMutexUnlock(&server->commandMutex);
            return JsonReply(connection, 200, reply);
        }
        if (strcmp(path, "/api/v1/analysis/config") == 0) {
            return AnalysisConfigReply(control, connection);
        }
        if (strcmp(path, "/api/v1/navigation/providers") == 0 ||
            strcmp(path, "/api/v1/navigation/assistance") == 0) {
            return AssistanceReply(server, connection,
                                   strcmp(path, "/api/v1/navigation/providers") == 0);
        }
        if (strcmp(path, "/api/v1/recording/schedule") == 0) {
            return ScheduleReply(server, connection);
        }
        if (strcmp(path, "/api/v1/config") == 0) {
            return ConfigReply(control, connection);
        }
        if (strcmp(path, "/api/v1/files") == 0) {
            TNgFileList list;
            memset(&list, 0, sizeof(list));
            list.files = cJSON_CreateArray();
            NgControlReadLifecycle(control, &list.status);
            if (NgDirectoryFiles(list.status.outputDirectory, AddFile, &list) != 0) {
                cJSON_Delete(list.files);
                return Failure(connection, 500, "Cannot read capture directory");
            }
            reply = cJSON_CreateObject();
            cJSON_AddItemToObject(reply, "files", list.files);
            Counter(reply, "revision", list.status.revision);
            String(reply, "directory", list.status.outputDirectory);
            cJSON_AddBoolToObject(reply, "truncated", list.truncated);
            return JsonReply(connection, 200, reply);
        }
        if (strncmp(path, "/api/v1/files/", 14) == 0) {
            TNgControlLifecycle status;
            char full[1024];
            char extra[512];
            uint64_t bytes;
            const char *name = path + 14;
            if (FileNameValid(name) == 0) {
                return Failure(connection, 400, "Invalid recording filename");
            }
            NgControlReadLifecycle(control, &status);
            if (FileActive(&status, name) != 0) {
                return Failure(connection, 409, "Stop recording before downloading its files");
            }
            snprintf(full, sizeof(full), "%s/%s", status.outputDirectory, name);
            if (NgRegularFile(full, &bytes) != 0) {
                return Failure(connection, 404, "Recording file not found");
            }
            snprintf(extra, sizeof(extra),
                     "Content-Disposition: attachment; filename=\"%s\"\r\nCache-Control: "
                     "no-store\r\nX-Content-Type-Options: nosniff\r\n",
                     name);
            mg_send_mime_file2(connection, full, "application/octet-stream", extra);
            return 200;
        }
        return Failure(connection, 404, "Not found");
    }
    if (strcmp(request->request_method, "POST") != 0) {
        return Failure(connection, 405, "Use GET or POST");
    }
    {
        const char *token = mg_get_header(connection, "X-NGene-Token");
        const char *type = mg_get_header(connection, "Content-Type");
        char data[MAX_BODY + 1];
        size_t received = 0;
        const char *parseEnd = NULL;
        if (token == NULL || strcmp(token, server->token) != 0) {
            return Failure(connection, 403, "Missing or invalid session token");
        }
        if (NgAtomicGet(&server->quit) != 0 || NgAtomicGet(&server->terminalStopping) != 0) {
            return Failure(connection, 409, "Service is shutting down");
        }
        if (type == NULL || strncmp(type, "application/json", 16) != 0) {
            return Failure(connection, 415, "Expected application/json");
        }
        if (request->content_length <= 0 || request->content_length > MAX_BODY) {
            return Failure(connection, 413, "JSON body must be 1..16384 bytes with Content-Length");
        }
        if (strcmp(path, "/api/v1/osnma/check") == 0 ||
            strcmp(path, "/api/v1/osnma/download") == 0) {
            return OsnmaRequest(server, connection, (size_t)request->content_length,
                                strcmp(path, "/api/v1/osnma/download") == 0);
        }
        while (received < (size_t)request->content_length) {
            int n =
                mg_read(connection, data + received, (size_t)request->content_length - received);
            if (n <= 0) {
                return Failure(connection, 400, "Incomplete request body");
            }
            received += (size_t)n;
        }
        data[received] = '\0';
        if (strlen(data) != received || strstr(data, "\\u0000") != NULL) {
            return Failure(connection, 400, "NUL byte in request body");
        }
        NgMutexLock(&server->jsonMutex);
        body = cJSON_ParseWithLengthOpts(data, received + 1, &parseEnd, 1);
        NgMutexUnlock(&server->jsonMutex);
        if (cJSON_IsObject(body) == 0) {
            cJSON_Delete(body);
            return Failure(connection, 400, "Malformed JSON object");
        }
        /* Duplicate JSON fields could otherwise select different values in clients and server. */
        {
            cJSON *a;
            cJSON *b;
            for (a = body->child; a != NULL; a = a->next) {
                for (b = a->next; b != NULL; b = b->next) {
                    if (strcmp(a->string, b->string) == 0) {
                        cJSON_Delete(body);
                        return Failure(connection, 400, "Duplicate JSON field");
                    }
                }
            }
        }
    }
    if (strcmp(path, "/api/v1/recording/schedule") == 0 ||
        strcmp(path, "/api/v1/recording/schedule/remove") == 0) {
        code = EditSchedule(server, connection, body,
                            strcmp(path, "/api/v1/recording/schedule/remove") == 0);
    } else if (strcmp(path, "/api/v1/channels/observe") == 0) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(body, "channel_id");
        if (!cJSON_IsNumber(id) || id->valuedouble < 0 ||
            id->valuedouble > NG_TRACKING_EGNOS_CHANNEL ||
            id->valuedouble != (double)id->valueint) {
            code = Failure(connection, 400, "Expected channel_id 0..64");
        } else {
            NgControlObserveChannel(control, (unsigned)id->valueint);
            code = JsonReply(connection, 200, cJSON_CreateObject());
        }
    } else if (strcmp(path, "/api/v1/frontend/calibrate/cancel") == 0) {
        cJSON *job = cJSON_GetObjectItemCaseSensitive(body, "job_id");
        char id[32];
        NgMutexLock(&server->commandMutex);
        snprintf(id, sizeof(id), "%" PRIu64, server->calibrationId);
        if (!cJSON_IsString(job) || strcmp(job->valuestring, id) != 0) {
            code = Failure(connection, 409, "Calibration job changed; refresh its status");
        } else {
            if (server->calibrationState == 1) {
                NgAtomicSet(&server->calibrationCancel, 1);
            }
            code = JsonReply(connection, 202, CalibrationJson(server));
        }
        NgMutexUnlock(&server->commandMutex);
    } else if (strcmp(path, "/api/v1/frontend/calibrate") == 0) {
        TNgControlLifecycle status;
        TNgConfig config = {0};
        TNgError error = {{0}};
        cJSON *ini = cJSON_GetObjectItemCaseSensitive(body, "ini");
        uint64_t revision;
        FILE *input = NULL;
        NgMutexLock(&server->commandMutex);
        NgControlReadLifecycle(control, &status);
        if (!cJSON_IsString(ini) || !ParseRevision(body, &revision)) {
            code = Failure(connection, 400, "Expected source profile and revision");
        } else if (server->calibrationState == 1) {
            code = Failure(connection, 409, "Gain calibration is already running");
        } else if (status.state != NG_STOPPED && status.state != NG_FAILED) {
            code = Failure(connection, 409, "Stop the receiver before calibrating gains");
        } else if (status.revision != revision || status.commandId != status.completedCommandId) {
            code = Failure(connection, 409,
                           "Receiver profile or command changed; reload before calibration");
        } else if ((input = tmpfile()) == NULL) {
            code = Failure(connection, 500, "Cannot prepare calibration profile");
        } else {
            int result = NG_ERROR;
            if (fwrite(ini->valuestring, 1, strlen(ini->valuestring), input) ==
                    strlen(ini->valuestring) &&
                fseek(input, 0, SEEK_SET) == 0) {
                result = NgConfigRead(input, &config, &error);
            }
            fclose(input);
            if (result == NG_OK) {
                result = NgControlValidate(&config, &error);
            }
            if (result == NG_OK) {
                result = StartCalibration(server, &config, revision, &error);
            }
            if (result != NG_OK) {
                code = Failure(connection, 400,
                               error.message[0] ? error.message : "SDR calibration failed");
            } else {
                code = JsonReply(connection, 202, CalibrationJson(server));
            }
        }
        NgMutexUnlock(&server->commandMutex);
    } else if (strcmp(path, "/api/v1/frontend/capabilities") == 0) {
        TNgControlLifecycle status;
        TNgConfig config = {0};
        TNgFrontendCaps caps = {0};
        TNgError error = {{0}};
        cJSON *ini = cJSON_GetObjectItemCaseSensitive(body, "ini");
        FILE *input = NULL;
        NgMutexLock(&server->commandMutex);
        NgControlReadLifecycle(control, &status);
        if (server->calibrationState == 1) {
            code = Failure(connection, 409,
                           "Wait for gain calibration or cancel it before querying device limits");
        } else if (status.state != NG_STOPPED && status.state != NG_FAILED) {
            code = Failure(connection, 409, "Stop the receiver before querying device limits");
        } else if (!cJSON_IsString(ini) || (input = tmpfile()) == NULL) {
            code = Failure(connection, 400, "Expected a source profile in ini");
        } else {
            int result = NG_ERROR;
            if (fwrite(ini->valuestring, 1, strlen(ini->valuestring), input) ==
                    strlen(ini->valuestring) &&
                fseek(input, 0, SEEK_SET) == 0) {
                result = NgConfigRead(input, &config, &error);
            }
            fclose(input);
            if (result == NG_OK) {
                result = NgFrontendCapabilities(&config, &caps, &error);
            }
            if (result != NG_OK) {
                code = Failure(connection, 400, error.message);
            } else {
                size_t index;
                cJSON *gains = cJSON_CreateArray();
                reply = cJSON_CreateObject();
                String(reply, "format", NgSampleFormatName(caps.format));
                String(reply, "device_model", caps.deviceModel);
                String(reply, "device_serial", caps.deviceSerial);
                String(reply, "gain_policy", NgFrontendGainPolicyName(caps.gainPolicy));
                cJSON_AddBoolToObject(reply, "e4000_if_gain_available",
                                      caps.gainPolicy == NG_GAIN_POLICY_RTL_E4000);
                cJSON_AddBoolToObject(reply, "gain_calibration_available",
                                      caps.gainPolicy != NG_GAIN_POLICY_UNAVAILABLE);
                Number(reply, "sample_rate_min_hz", caps.sampleRateMinHz);
                Number(reply, "sample_rate_max_hz", caps.sampleRateMaxHz);
                Number(reply, "frequency_min_hz", (double)caps.frequencyMinHz);
                Number(reply, "frequency_max_hz", (double)caps.frequencyMaxHz);
                Number(reply, "gain_min_db", caps.gainMinDb);
                Number(reply, "gain_max_db", caps.gainMaxDb);
                Number(reply, "gain_step_db", caps.gainStepDb);
                for (index = 0; index < caps.tunerGainCount; ++index) {
                    cJSON_AddItemToArray(gains, cJSON_CreateNumber(caps.tunerGains[index]));
                }
                cJSON_AddItemToObject(reply, "tuner_gains_tenths_db", gains);
                code = JsonReply(connection, 200, reply);
            }
        }
        NgMutexUnlock(&server->commandMutex);
    } else if (strcmp(path, "/api/v1/replay-files/browse") == 0) {
        code = PickerBrowse(server, connection, body);
    } else if (strcmp(path, "/api/v1/replay-files/inspect") == 0) {
        code = PickerInspect(server, control, connection, body);
    } else if (strcmp(path, "/api/v1/files/delete") == 0) {
        cJSON *name = cJSON_GetObjectItemCaseSensitive(body, "name");
        uint64_t revision;
        TNgError error = {{0}};
        if (cJSON_IsString(name) == 0 || ParseRevision(body, &revision) == 0) {
            code = Failure(connection, 400, "Expected name and revision strings");
        } else {
            TNgControlLifecycle status;
            char candidate[1024];
            char absolute[512];
            int result;
            NgMutexLock(&server->commandMutex);
            NgControlReadLifecycle(control, &status);
            (void)snprintf(candidate, sizeof(candidate), "%s/%s", status.outputDirectory,
                           name->valuestring);
            if (FileNameValid(name->valuestring) != 0 &&
                NgFileAbsolute(candidate, absolute, sizeof(absolute)) == 0 &&
                FileInUse(server, absolute, 1) != 0) {
                NgMutexUnlock(&server->commandMutex);
                code = Failure(connection, 409, "File is in use by a capture or replay session");
                cJSON_Delete(body);
                return code;
            }
            result = NgControlDeleteFile(control, name->valuestring, revision, &error);
            NgMutexUnlock(&server->commandMutex);
            if (result != NG_OK) {
                code = Failure(connection,
                               result == NG_FULL  ? 409
                               : result == NG_END ? 404
                                                  : 400,
                               error.message);
            } else {
                reply = cJSON_CreateObject();
                cJSON_AddBoolToObject(reply, "deleted", 1);
                String(reply, "name", name->valuestring);
                code = JsonReply(connection, 200, reply);
            }
        }
    } else if (strcmp(path, "/api/v1/analysis/waterfall-snapshot") == 0) {
        code = WaterfallReply(server, connection, body);
    } else if (strcmp(path, "/api/v1/analysis/config") == 0) {
        TNgAnalysisConfig config;
        uint64_t revision;
        TNgError error = {{0}};
        if (ParseRevision(body, &revision) == 0 ||
            ReadAnalysisConfig(body, &config, &error) != NG_OK) {
            code = Failure(connection, 400,
                           (error.message[0]) != 0 ? error.message : "Expected revision");
        } else if (NgControlAnalysisConfigure(control, &config, revision, &error) != NG_OK) {
            code = Failure(connection, 409, error.message);
        } else {
            code = AnalysisConfigReply(control, connection);
        }
    } else if (strcmp(path, "/api/v1/config") == 0 ||
               strcmp(path, "/api/v1/config/validate") == 0) {
        TNgConfig config = {0};
        TNgError error = {{0}};
        uint64_t revision;
        FILE *file;
        cJSON *ini = cJSON_GetObjectItemCaseSensitive(body, "ini");
        if (cJSON_IsString(ini) == 0 || ParseRevision(body, &revision) == 0) {
            code = Failure(connection, 400, "Expected ini and revision strings");
        } else if ((file = tmpfile()) == NULL) {
            code = Failure(connection, 500, "Cannot allocate configuration stream");
        } else {
            int result = NG_ERROR;
            if (fputs(ini->valuestring, file) == EOF || fflush(file) != 0 ||
                fseek(file, 0, SEEK_SET) != 0) {
                /* Keep failure explicit: an I/O error must never apply an unparsed config. */
                (void)NgFail(&error, "Cannot prepare configuration stream");
            } else {
                result = NgConfigRead(file, &config, &error);
            }
            fclose(file);

            if (result == NG_OK) {
                result = NgControlValidate(&config, &error);
            }
            if (result != NG_OK) {
                code = Failure(connection, 400, error.message);
            } else if (strcmp(path, "/api/v1/config/validate") == 0) {
                reply = cJSON_CreateObject();
                cJSON_AddBoolToObject(reply, "valid", 1);
                code = JsonReply(connection, 200, reply);
            } else {
                NgMutexLock(&server->commandMutex);
                if (server->calibrationState == 1 ||
                    NgControlConfigure(control, &config, revision, &error) != NG_OK) {
                    code = Failure(connection, 409,
                                   server->calibrationState == 1
                                       ? "Cancel gain calibration before applying a profile"
                                       : error.message);
                } else {
                    code = ConfigReply(control, connection);
                }
                NgMutexUnlock(&server->commandMutex);
            }
        }
    } else if (strcmp(path, "/api/v1/navigation/providers") == 0) {
        code = SaveAssistance(server, connection, body);
    } else if (strcmp(path, "/api/v1/navigation/clear") == 0) {
        uint64_t revision;
        TNgError error = {{0}};
        if (!ParseRevision(body, &revision)) {
            code = Failure(connection, 400, "Expected revision string");
        } else {
            NgMutexLock(&server->commandMutex);
            if (NgControlClearNavigation(control, revision, &error) != NG_OK) {
                code = Failure(connection, 409, error.message);
            } else {
                reply = cJSON_CreateObject();
                cJSON_AddBoolToObject(reply, "cleared", 1);
                code = JsonReply(connection, 200, reply);
            }
            NgMutexUnlock(&server->commandMutex);
        }
    } else if (strcmp(path, "/api/v1/shutdown") == 0) {
        reply = cJSON_CreateObject();
        cJSON_AddBoolToObject(reply, "accepted", 1);
        code = JsonReply(connection, 202, reply);
        NgAtomicSet(&server->quit, 1);
    } else {
        TNgCommand command = 0;
        uint64_t revision;
        uint64_t id;
        TNgError error = {{0}};
        if (strcmp(path, "/api/v1/receiver/start") == 0) {
            command = NG_CMD_START;
        }
        if (strcmp(path, "/api/v1/receiver/stop") == 0) {
            command = NG_CMD_STOP;
        }
        if (strcmp(path, "/api/v1/recording/start") == 0) {
            command = NG_CMD_RECORD_START;
        }
        if (strcmp(path, "/api/v1/recording/stop") == 0) {
            command = NG_CMD_RECORD_STOP;
        }
        if (strcmp(path, "/api/v1/modules/receiver/on") == 0) {
            command = NG_CMD_RECEIVER_ON;
        } else if (strcmp(path, "/api/v1/modules/receiver/off") == 0) {
            command = NG_CMD_RECEIVER_OFF;
        } else if (strcmp(path, "/api/v1/modules/monitoring/off") == 0) {
            command = NG_CMD_MONITOR_OFF;
        } else {
            const char prefix[] = "/api/v1/modules/monitoring/";
            const size_t length = sizeof(prefix) - 1;
            if (strncmp(path, prefix, length) == 0 && path[length] >= '0' && path[length] <= '7' &&
                path[length + 1] == '\0') {
                command = (TNgCommand)(NG_CMD_MONITOR_MASK_0 + path[length] - '0');
            } else {
                const char streamPrefix[] = "/api/v1/stream/start/";
                const size_t streamLength = sizeof(streamPrefix) - 1;
                if (strncmp(path, streamPrefix, streamLength) == 0 && path[streamLength] >= '0' &&
                    path[streamLength] <= '7' && path[streamLength + 1] == '\0') {
                    command = (TNgCommand)(NG_CMD_STREAM_MASK_0 + path[streamLength] - '0');
                }
            }
        }
        if (command == 0) {
            code = Failure(connection, 404, "Unknown command");
        } else if (ParseRevision(body, &revision) == 0) {
            code = Failure(connection, 400, "Expected revision string");
        } else if (GuardedCommand(server, control, command, revision, &id, &error) != NG_OK) {
            code = Failure(connection, 409, error.message);
        } else {
            reply = cJSON_CreateObject();
            cJSON_AddBoolToObject(reply, "accepted", 1);
            Counter(reply, "command_id", id);
            code = JsonReply(connection, 202, reply);
        }
    }
    cJSON_Delete(body);
    return code;
}

/** @brief Per-connection rate state; no PSD or IQ buffers are retained. */
struct TNgWebSession {
    /** Established socket; protected by the server JSON mutex until the close callback. */
    struct mg_connection *connection;
    /** Monotonic time of the most recent response on this connection. */
    double lastReply;
    /** Independent PSD, histogram and wavelet request bits for this client. */
    unsigned mask;
    /** Next live session; protected by the server JSON mutex. */
    TNgWebSession *next;
};

/** @brief Aggregate live consumer leases while holding the server JSON mutex. */
static void UpdateDiagnosticInterest(TNgWebServer *server, double now)
{
    TNgWebSession *session;
    double until[3] = {0};
    unsigned kind;
    for (session = server->sessions; session != NULL; session = session->next) {
        double expires = session->lastReply + 2.0;
        if (expires > now) {
            for (kind = 0; kind < 3; ++kind) {
                if ((session->mask & (1u << kind)) != 0 && expires > until[kind]) {
                    until[kind] = expires;
                }
            }
        }
    }
    for (kind = 0; kind < 3; ++kind) {
        NgControlDiagnosticInterestUntil(server->control, 1u << kind, until[kind]);
    }
}

/**
 * @brief Authorize a WebSocket and allocate its bounded session state.
 *
 * @details
 * Checks same origin and session token; enforces client limit under JSON mutex. The close
 * callback owns releasing a successful session.
 *
 * @param connection Borrowed connection with handshake headers.
 * @param context Live web server callback context.
 *
 * @return Zero to accept, nonzero to reject the handshake.
 */
static int WsConnect(const struct mg_connection *connection, void *context)
{
    TNgWebServer *server = context;
    char token[80];
    const char *query = mg_get_request_info(connection)->query_string;
    TNgWebSession *session;
    if (AllowedRequest(server, connection, 1) == 0 || query == NULL ||
        mg_get_var(query, strlen(query), "token", token, sizeof(token)) < 0 ||
        strcmp(token, server->token) != 0) {
        return 1;
    }
    session = calloc(1, sizeof(*session));
    if (session == NULL) {
        return 1;
    }
    NgMutexLock(&server->jsonMutex);
    if (server->websocketClients >= 3 || NgAtomicGet(&server->terminalStopping) != 0) {
        NgMutexUnlock(&server->jsonMutex);
        free(session);
        return 1;
    }
    ++server->websocketClients;
    session->next = server->sessions;
    server->sessions = session;
    NgMutexUnlock(&server->jsonMutex);
    mg_set_user_connection_data((struct mg_connection *)connection, session);
    return 0;
}

static void NotifyTerminalStop(struct mg_connection *connection)
{
    static const char message[] = "{\"event\":\"service_stopping\",\"source\":\"terminal\"}";
    (void)mg_websocket_write(connection, MG_WEBSOCKET_OPCODE_TEXT, message, sizeof(message) - 1);
}

/** @brief Make the established socket available for terminal shutdown notification. */
static void WsReady(struct mg_connection *connection, void *context)
{
    TNgWebServer *server = context;
    TNgWebSession *session = mg_get_user_connection_data(connection);
    NgMutexLock(&server->jsonMutex);
    session->connection = connection;
    if (NgAtomicGet(&server->terminalStopping) != 0) {
        NotifyTerminalStop(connection);
    }
    NgMutexUnlock(&server->jsonMutex);
}

/**
 * @brief Release WebSocket session state and client count.
 *
 * @details
 * Runs on CivetWeb close; never accesses a frontend sample buffer. Server remains valid until
 * web threads stop.
 *
 * @param connection Closing connection with owned session state.
 * @param context Live web server callback context.
 */
static void WsClose(const struct mg_connection *connection, void *context)
{
    TNgWebServer *server = context;
    TNgWebSession *session = mg_get_user_connection_data(connection);
    if (session != NULL) {
        TNgWebSession **entry;
        NgMutexLock(&server->jsonMutex);
        --server->websocketClients;
        for (entry = &server->sessions; *entry != NULL; entry = &(*entry)->next) {
            if (*entry == session) {
                *entry = session->next;
                break;
            }
        }
        UpdateDiagnosticInterest(server, NgMonotonicSeconds());
        NgMutexUnlock(&server->jsonMutex);
        free(session);
    }
}

/**
 * @brief Handle a bounded diagnostic-interest/status WebSocket request.
 *
 * @details
 * Accepts status or status:mask messages with paced polling, renews optional producer
 * interest, copies status before serialization and replies on this client thread. No raw
 * sample transmission.
 *
 * @param connection Borrowed WebSocket connection.
 * @param bits Frame opcode/flags supplied by CivetWeb.
 * @param data Borrowed payload bytes.
 * @param length Payload length in bytes.
 * @param context Live web server callback context.
 *
 * @return Nonzero to retain the connection; zero to close for invalid/abusive messages.
 */
static int WsData(struct mg_connection *connection, int bits, char *data, size_t length,
                  void *context)
{
    TNgWebServer *server = context;
    cJSON *object;
    char *text;
    unsigned mask;
    if (((bits) & (15)) == 8) {
        return 0;
    }
    if (((bits) & (15)) != 1) {
        return 1;
    }
    if (NgAtomicGet(&server->terminalStopping) != 0) {
        return 1;
    }
    if (((bits) & (128)) == 0 || (length != 6 && length != 8) || memcmp(data, "status", 6) != 0 ||
        (length == 8 && (data[6] != ':' || data[7] < '0' || data[7] > '7'))) {
        return 0;
    }
    mask = length == 8 ? (unsigned)(data[7] - '0') : 3u;
    {
        TNgWebSession *session = mg_get_user_connection_data(connection);
        double now = NgMonotonicSeconds();
        if (session == NULL) {
            return 0;
        }
        NgMutexLock(&server->jsonMutex);
        if (now - session->lastReply < 0.02) {
            NgMutexUnlock(&server->jsonMutex);
            return 0; /* Close abusive pacing, never leave an unanswered request. */
        }
        session->lastReply = now;
        session->mask = mask;
        UpdateDiagnosticInterest(server, now);
        NgMutexUnlock(&server->jsonMutex);
    }
    TNgControl *control = server->control;
    object = StatusJson(control, mask);
    text = (object) != NULL ? cJSON_PrintUnformatted(object) : NULL;
    if (text != NULL) {
        mg_websocket_write(connection, MG_WEBSOCKET_OPCODE_TEXT, text, strlen(text));
    }
    cJSON_free(text);
    cJSON_Delete(object);
    return !NgAtomicGet(&server->quit);
}

static void WaitForTerminalWebClients(TNgWebServer *server)
{
    double deadline = NgMonotonicSeconds() + 3000.0 * 0.001;
    NgMutexLock(&server->jsonMutex);
    NgAtomicSet(&server->terminalStopping, 1);
    for (TNgWebSession *session = server->sessions; session != NULL; session = session->next) {
        if (session->connection != NULL) {
            NotifyTerminalStop(session->connection);
        }
    }
    NgMutexUnlock(&server->jsonMutex);
    for (;;) {
        unsigned clients;
        NgMutexLock(&server->jsonMutex);
        clients = server->websocketClients;
        NgMutexUnlock(&server->jsonMutex);
        if (clients == 0 || NgMonotonicSeconds() >= deadline) {
            return;
        }
        NgSleepMs(20);
    }
}

/**
 * @brief Serve the embedded console and controller on loopback until shutdown.
 *
 * @details
 * Binds to local interfaces only. REST mutations require the session token and same-origin
 * checks; WebSocket status copies precede serialization. Owns the controller and server for
 * this blocking call, then stops/joins them. Remote use requires the documented forwarding
 * arrangement.
 *
 * Parameter config: Initial receiver configuration.
 * Parameter port: Local TCP port 1024..65535.
 * Parameter outputDirectory: Receiver profile/output outputDirectory; parents must exist.
 * Parameter stop: Optional stop predicate, also polled by the service.
 * Parameter stopContext: Context passed to stop.
 * Parameter error: Optional service/startup error destination.
 *
 * Result: NG_OK on clean shutdown; NG_ERROR on configuration, bind, thread or startup
 * failures.
 */
/* Read a descriptor once before listener startup. No disk reads on signal callbacks.
 * An explicit override fails closed; an invalid file never silently changes the form. */
static cJSON *LoadModuleSchema(TNgError *error)
{
    const char *path = getenv("NGENE_MODULE_SCHEMA");
    cJSON *schema;
    if (path && *path) {
        FILE *file = fopen(path, "rb");
        char *text;
        size_t count;
        if (!file) {
            NgFail(error, "Cannot open NGENE_MODULE_SCHEMA");
            return NULL;
        }
        text = malloc(262145);
        if (!text) {
            fclose(file);
            NgFail(error, "Cannot allocate module descriptor");
            return NULL;
        }
        count = fread(text, 1, 262144, file);
        if (ferror(file) || count == 262144) {
            fclose(file);
            free(text);
            NgFail(error, "Module descriptor read failed or exceeds 256 KiB");
            return NULL;
        }
        fclose(file);
        text[count] = '\0';
        schema = cJSON_ParseWithOpts(text, NULL, 1);
        free(text);
    } else {
        schema = cJSON_ParseWithLength((const char *)ngModuleParametersJson,
                                       ngModuleParametersJsonLength);
    }
    if (!schema || !cJSON_IsObject(schema) ||
        cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(schema, "version")) != 1 ||
        !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(schema, "modules")) ||
        !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(schema, "references"))) {
        cJSON_Delete(schema);
        NgFail(error, "Invalid version-1 module descriptor");
        return NULL;
    }
    return schema;
}

int NgWebRun(const TNgConfig *config, unsigned port, const char *outputDirectory,
             TNgStopRequested stop, void *stopContext, TNgError *error)
{
    TNgWebServer server;
    unsigned char random[32];
    size_t k;
    char listening[64];
    int terminalStop = 0;
    const char *options[] = {"listening_ports",
                             listening,
                             "num_threads",
                             "6",
                             "request_timeout_ms",
                             "2000",
                             "websocket_timeout_ms",
                             "5000",
                             "enable_directory_listing",
                             "no",
                             "enable_keep_alive",
                             "no",
                             "max_request_size",
                             "8192",
                             NULL};
    memset(&server, 0, sizeof(server));
    if (port < 1024 || port > 65535) {
        return NgFail(error, "Web port must be 1024..65535");
    }
    if (NgRandomBytes(random, sizeof(random)) != 0 || NgMutexInit(&server.jsonMutex) != 0) {
        return NgFail(error, "Cannot initialize web session");
    }
    if (NgMutexInit(&server.commandMutex) != 0) {
        NgMutexDestroy(&server.jsonMutex);
        return NgFail(error, "Cannot initialize file ownership guard");
    }
    server.moduleSchema = LoadModuleSchema(error);
    if (!server.moduleSchema) {
        NgMutexDestroy(&server.commandMutex);
        NgMutexDestroy(&server.jsonMutex);
        return NG_ERROR;
    }
    for (k = 0; k < sizeof(random); ++k) {
        snprintf(server.token + 2 * k, 3, "%02x", random[k]);
    }
    if (NgControlCreate(config, outputDirectory, &server.control, error) != NG_OK) {
        cJSON_Delete(server.moduleSchema);
        NgMutexDestroy(&server.commandMutex);
        NgMutexDestroy(&server.jsonMutex);
        return NG_ERROR;
    }
    snprintf(server.host, sizeof(server.host), "127.0.0.1:%u", port);
    snprintf(server.localhost, sizeof(server.localhost), "localhost:%u", port);
    snprintf(listening, sizeof(listening), "127.0.0.1:%u", port);
    mg_init_library(0);
    server.osnmaAccess = NgOsnmaAccessInit();
    LoadSchedule(&server, outputDirectory);
    server.http = mg_start(NULL, &server, options);
    if (server.http == NULL) {
        if (server.osnmaAccess) {
            NgOsnmaAccessShutdown();
        }
        cJSON_Delete(server.moduleSchema);
        NgControlDestroy(server.control);
        NgMutexDestroy(&server.commandMutex);
        NgMutexDestroy(&server.jsonMutex);
        mg_exit_library();
        return NgFail(error, "Cannot start local HTTP listener; port may be in use");
    }
    mg_set_websocket_handler(server.http, "/api/v1/events", WsConnect, WsReady, WsData, WsClose,
                             &server);
    mg_set_request_handler(server.http, "/", Handle, &server);
    printf("NGene %s web console: http://%s\nLocal access only. Start/Stop receiver from the "
           "browser; Ctrl+C closes the service.\n",
           NGENE_VERSION, server.host);
    fflush(stdout);
    while (NgAtomicGet(&server.quit) == 0) {
        if (stop != NULL && stop(stopContext) != 0) {
            terminalStop = 1;
            break;
        }
        TickSchedule(&server);
        NgSleepMs(50);
    }
    if (terminalStop) {
        WaitForTerminalWebClients(&server);
    }
    NgAtomicSet(&server.quit, 1);
    NgAtomicSet(&server.calibrationCancel, 1);
    mg_stop(server.http);
    if (server.osnmaAccess) {
        NgOsnmaAccessShutdown();
    }
    if (server.calibrationThreadStarted) {
        NgThreadJoin(server.calibrationThread);
    }
    cJSON_Delete(server.moduleSchema);
    NgControlDestroy(server.control);
    mg_exit_library();
    NgMutexDestroy(&server.commandMutex);
    NgMutexDestroy(&server.jsonMutex);
    return NG_OK;
}
