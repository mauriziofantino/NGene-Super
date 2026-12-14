/** @file assistance_providers.c @brief Bounded native RINEX refresh outside the receiver thread. */
#include "tracking/assistance_providers.h"
#include "platform/files.h"
#include "platform/platform.h"
#include <cJSON.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef NGENE_ASSIST_CURL
#include <curl/curl.h>
#endif
#ifdef NGENE_ASSIST_ARCHIVE
#include <archive.h>
#endif

#define NG_PROVIDER_COUNT 8
#define NG_PROVIDER_CONFIG_BYTES 65536
#define NG_PROVIDER_DATA_BYTES (32u * 1024u * 1024u)

typedef struct {
    char *data;    /**< Owned NUL-terminated provider payload. */
    size_t length; /**< Bytes currently in payload, excluding the terminator. */
    size_t limit;  /**< Maximum payload size in bytes. */
} TNgProviderData;

/** Last transaction, kept separate from the shared, age-checked orbit cache. */
typedef struct {
    double attempted, succeeded, latency; /**< Host Unix seconds, Unix seconds and elapsed ms. */
    size_t bytes;                         /**< Payload bytes before decompression. */
    long response;                        /**< HTTP response code, or zero when unavailable. */
    unsigned frames, updates;             /**< CRC-valid RTCM frames and merged record changes. */
    int responded; /**< Remote endpoint returned a response on this attempt. */
} TNgProviderReport;

struct TNgNativeProviders {
    TNgProviderReport reports[NG_PROVIDER_COUNT]; /**< Last transaction per profile entry. */
    char *configuration; /**< Last checked JSON text, or NULL for default configuration. */
    double
        due[NG_PROVIDER_COUNT]; /**< Next eligible start in monotonic seconds by profile index. */
    TNgAssistTime clocks[NG_PROVIDER_COUNT]; /**< Last validated SNTP measurement by provider. */
    char errors[NG_PROVIDER_COUNT][128];     /**< Last provider diagnostic by profile index. */
#ifdef NGENE_ASSIST_CURL
    int curlReady; /**< libcurl global initialization succeeded for this worker. */
#endif
};

#if defined(NGENE_ASSIST_CURL) || defined(NGENE_ASSIST_ARCHIVE)
/** @brief Append bytes subject to a hard cap and keep space for the terminator. */
static int Append(TNgProviderData *buffer, const void *source, size_t count)
{
    if (count > buffer->limit - buffer->length) {
        return 0;
    }
    char *newData = realloc(buffer->data, buffer->length + count + 1);
    if (!newData) {
        return 0;
    }
    buffer->data = newData;
    memcpy(buffer->data + buffer->length, source, count);
    buffer->length += count;
    buffer->data[buffer->length] = 0;
    return 1;
}

#endif

/** @brief Read one bounded local file on the background worker. */
static int ReadLocal(const char *path, TNgProviderData *buffer)
{
    uint64_t size;
    if (NgRegularFile(path, &size) != 0 || size > buffer->limit) {
        return 0;
    }
    FILE *input = fopen(path, "rb");
    if (!input) {
        return 0;
    }
    char *data = malloc((size_t)size + 1);
    const int ok = data && fread(data, 1, (size_t)size, input) == size && fgetc(input) == EOF &&
                   !ferror(input);
    fclose(input);
    if (!ok) {
        free(data);
        return 0;
    }
    data[size] = 0;
    buffer->data = data;
    buffer->length = (size_t)size;
    return 1;
}

/** @brief Get non-null profile string without accepting non-string JSON values. */
static const char *StringValue(const cJSON *object, const char *key)
{
    const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, key));
    return value ? value : "";
}

/** @brief Get a finite numeric setting in the specified closed interval. */
static double NumberValue(const cJSON *object, const char *key, double fallback, double min,
                          double max)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || item->valuedouble < min ||
        item->valuedouble > max) {
        return fallback;
    }
    return item->valuedouble;
}

#ifdef NGENE_ASSIST_CURL
/** @brief Bound the response buffer used by libcurl. */
static size_t Receive(char *bytes, size_t size, size_t count, void *context)
{
    if (size != 1) {
        return 0;
    }
    return Append(context, bytes, count) ? count : 0;
}

/** @brief Interrupt an active network transfer when the receiver stops. */
static int TransferProgress(void *context, curl_off_t totalDownload, curl_off_t downloaded,
                            curl_off_t totalUpload, curl_off_t uploaded)
{
    (void)totalDownload;
    (void)downloaded;
    (void)totalUpload;
    (void)uploaded;
    return NgAtomicGet(context);
}

/** @brief Expand supported UTC/GPS date fields in an absolute RINEX URL. */
static int ExpandUrl(const cJSON *provider, const char *input, int gpsUtc, char *output,
                     size_t capacity)
{
    /* Completed daily products can appear only after the end of their UTC day.
     * Shift the URL calendar, never the freshness checks on decoded records. */
    const double dayOffset = NumberValue(provider, "day_offset", 0, -366, 0);
    if (dayOffset != floor(dayOffset)) {
        return 0;
    }
    const time_t now = time(NULL) + (time_t)(86400 * dayOffset);
    struct tm utc;
#ifdef _WIN32
    if (gmtime_s(&utc, &now) != 0) {
        return 0;
    }
#else
    if (!gmtime_r(&now, &utc)) {
        return 0;
    }
#endif
    char year[8], day[8], week[12], hour[8];
    if (!strftime(year, sizeof(year), "%Y", &utc) || !strftime(day, sizeof(day), "%j", &utc) ||
        !strftime(hour, sizeof(hour), "%H", &utc)) {
        return 0;
    }
    snprintf(week, sizeof(week), "%04u", (unsigned)(((double)now + gpsUtc - 315964800) / 604800));
    const char *const keys[] = {"{year}",          "{doy}",     "{week}",  "{hour}",
                                "{constellation}", "{product}", "{format}"};
    const char *const values[] = {year,
                                  day,
                                  week,
                                  hour,
                                  StringValue(provider, "constellation"),
                                  StringValue(provider, "product"),
                                  StringValue(provider, "format")};
    size_t written = 0;
    while (*input && written < capacity - 1) {
        if (*input != '{') {
            output[written++] = *input++;
            continue;
        }
        size_t index = 0;
        for (; index < sizeof(keys) / sizeof(keys[0]); ++index) {
            const size_t keyLength = strlen(keys[index]);
            if (strncmp(input, keys[index], keyLength) == 0) {
                const size_t length = strlen(values[index]);
                if (!length || length >= capacity - written) {
                    return 0;
                }
                memcpy(output + written, values[index], length);
                written += length;
                input += keyLength;
                break;
            }
        }
        if (index == sizeof(keys) / sizeof(keys[0])) {
            return 0;
        }
    }
    output[written] = 0;
    return *input == 0;
}

/** @brief Fetch a single RINEX URL with bounded deadline and verified TLS defaults. */
static const char *Download(const cJSON *provider, const char *url, TNgAtomicInt *stop,
                            TNgProviderData *buffer, int ntrip, TNgProviderReport *report)
{
    const char *auth = StringValue(provider, "auth");
    const char *credentialVariable = StringValue(provider, "credential_env");
    const char *credential = *credentialVariable ? getenv(credentialVariable) : NULL;
    const int basic = strcmp(auth, "basic") == 0;
    const int bearer = strcmp(auth, "bearer") == 0;
    const int secure = strncmp(url, "https://", 8) == 0;
    if (*auth && strcmp(auth, "none") != 0 && !basic && !bearer) {
        return "Unsupported provider authentication";
    }
    if ((basic || bearer) && (!credential || !*credential ||
                              (!secure && !cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                              provider, "allow_cleartext_auth"))))) {
        return "Provider credentials unavailable or cleartext authentication disabled";
    }
    CURL *transfer = curl_easy_init();
    if (!transfer) {
        return "Cannot initialize HTTP transfer";
    }
    const long timeout = (long)NumberValue(provider, "timeout_seconds", 12, 1, 120);
    const long maximum =
        ntrip ? timeout + (long)NumberValue(provider, "stream_seconds", 12, 1, 120) : timeout;
    struct curl_slist *headers = NULL;
    const int legacy = ntrip && NumberValue(provider, "version", 2, 1, 2) == 1;
    if (ntrip && !legacy) {
        headers = curl_slist_append(NULL, "Ntrip-Version: Ntrip/2.0");
    }
    const char *caFile = StringValue(provider, "ca_file");
    int configured =
        curl_easy_setopt(transfer, CURLOPT_URL, url) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_PROTOCOLS_STR, "http,https") == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_REDIR_PROTOCOLS_STR, secure ? "https" : "http,https") ==
            CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_FOLLOWLOCATION, ntrip ? 0L : 1L) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_MAXREDIRS, 5L) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_FAILONERROR, 1L) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_TIMEOUT, maximum) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_CONNECTTIMEOUT, timeout) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_WRITEFUNCTION, Receive) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_WRITEDATA, buffer) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_NOPROGRESS, 0L) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_XFERINFOFUNCTION, TransferProgress) == CURLE_OK &&
        curl_easy_setopt(transfer, CURLOPT_XFERINFODATA, stop) == CURLE_OK &&
        (!*caFile || curl_easy_setopt(transfer, CURLOPT_CAINFO, caFile) == CURLE_OK);
    if (configured && ntrip) {
        /* Legacy casters send one ICY status line immediately followed by binary RTCM.
         * Accept raw bytes only for v1 and validate the prefix before parsing frames. */
        configured =
            (!legacy || curl_easy_setopt(transfer, CURLOPT_HTTP09_ALLOWED, 1L) == CURLE_OK) &&
            curl_easy_setopt(transfer, CURLOPT_USERAGENT, "NTRIP NGene") == CURLE_OK &&
            curl_easy_setopt(transfer, CURLOPT_HTTP_VERSION,
                             legacy ? (long)CURL_HTTP_VERSION_1_0 : (long)CURL_HTTP_VERSION_1_1) ==
                CURLE_OK &&
            (legacy ||
             (headers && curl_easy_setopt(transfer, CURLOPT_HTTPHEADER, headers) == CURLE_OK));
    }
    if (configured && basic) {
        configured =
            curl_easy_setopt(transfer, CURLOPT_HTTPAUTH, (long)CURLAUTH_BASIC) == CURLE_OK &&
            curl_easy_setopt(transfer, CURLOPT_USERNAME, StringValue(provider, "username")) ==
                CURLE_OK &&
            curl_easy_setopt(transfer, CURLOPT_PASSWORD, credential) == CURLE_OK;
    } else if (configured && bearer) {
        configured =
            curl_easy_setopt(transfer, CURLOPT_HTTPAUTH, (long)CURLAUTH_BEARER) == CURLE_OK &&
            curl_easy_setopt(transfer, CURLOPT_XOAUTH2_BEARER, credential) == CURLE_OK;
    }
    const CURLcode result = configured ? curl_easy_perform(transfer) : CURLE_FAILED_INIT;
    curl_easy_getinfo(transfer, CURLINFO_RESPONSE_CODE, &report->response);
    report->responded = report->response != 0 || result == CURLE_OK || buffer->length != 0;
    curl_easy_cleanup(transfer);
    curl_slist_free_all(headers);
    if (legacy && !report->response && buffer->length) {
        static const char prefix[] = "ICY 200 OK\r\n";
        const size_t length = sizeof(prefix) - 1;
        if (buffer->length < length || memcmp(buffer->data, prefix, length)) {
            return "Invalid NTRIP v1 status";
        }
        report->response = 200;
        buffer->length -= length;
        memmove(buffer->data, buffer->data + length, buffer->length);
    }
    return result == CURLE_OK || (ntrip && result == CURLE_OPERATION_TIMEDOUT && buffer->length)
               ? NULL
               : curl_easy_strerror(result);
}
#endif

/** @brief Expand bounded gzip and Unix compress data with native reader filters. */
static const char *Expand(TNgProviderData *buffer)
{
    const unsigned char *signature = (const unsigned char *)buffer->data;
    if (buffer->length < 2 || signature[0] != 0x1f ||
        (signature[1] != 0x8b && signature[1] != 0x9d)) {
        return NULL;
    }
#ifdef NGENE_ASSIST_ARCHIVE
    struct archive *reader = archive_read_new();
    if (!reader) {
        return "Cannot initialize decompressor";
    }
    TNgProviderData decoded = {NULL, 0, NG_PROVIDER_DATA_BYTES};
    struct archive_entry *entry;
    const int filter = signature[1] == 0x8b ? archive_read_support_filter_gzip(reader)
                                            : archive_read_support_filter_compress(reader);
    int ok = filter == ARCHIVE_OK && archive_read_support_format_raw(reader) == ARCHIVE_OK &&
             archive_read_open_memory(reader, buffer->data, buffer->length) == ARCHIVE_OK &&
             archive_read_next_header(reader, &entry) == ARCHIVE_OK;
    while (ok) {
        char chunk[16384];
        const la_ssize_t count = archive_read_data(reader, chunk, sizeof(chunk));
        if (count <= 0) {
            ok = count == 0 && decoded.length != 0;
            break;
        }
        ok = Append(&decoded, chunk, (size_t)count);
    }
    archive_read_free(reader);
    if (!ok) {
        free(decoded.data);
        return "Invalid or oversized compressed RINEX input";
    }
    free(buffer->data);
    *buffer = decoded;
    return NULL;
#else
    return "Compressed RINEX requires native libarchive support";
#endif
}

/** @brief Refresh a configured RINEX input and merge its validated records. */
static const char *RefreshRinex(const TNgNativeProviders *state, const cJSON *provider,
                                const char *directory, int gpsUtc, TNgAtomicInt *stop,
                                TNgAssistance *cache, int *changed, TNgProviderReport *report)
{
    TNgProviderData input = {NULL, 0, NG_PROVIDER_DATA_BYTES};
    const char *file = StringValue(provider, "file");
    const char *url = StringValue(provider, "url");
    const char *error = NULL;
    if (*file && !*url) {
        char path[768];
        const int absolute = file[0] == '/' || file[0] == '\\' || (file[0] && file[1] == ':');
        const int length = absolute ? snprintf(path, sizeof(path), "%s", file)
                                    : snprintf(path, sizeof(path), "%s/%s", directory, file);
        if (length < 0 || (size_t)length >= sizeof(path) || !ReadLocal(path, &input)) {
            error = "Cannot read local RINEX file";
        }
    } else if (*url && !*file) {
#ifdef NGENE_ASSIST_CURL
        char expanded[2048];
        if (!ExpandUrl(provider, url, gpsUtc, expanded, sizeof(expanded))) {
            error = "Invalid RINEX URL template";
        } else {
            error = state->curlReady ? Download(provider, expanded, stop, &input, 0, report)
                                     : "HTTP backend initialization failed";
        }
#else
        (void)state;
        error = "Online RINEX requires native libcurl support";
#endif
    } else {
        error = "Configure one RINEX file or URL";
    }
    report->bytes = input.length;
    if (!error && !NgAtomicGet(stop)) {
        error = Expand(&input);
        if (!error) {
            const int imported =
                input.data ? NgAssistanceImportRinex(cache, input.data,
                                                     NgAssistanceNow(cache, NgAssistanceHostTime()),
                                                     gpsUtc)
                           : -1;
            if (imported < 0) {
                error = "Expected a RINEX 3 or 4 navigation file";
            } else {
                report->updates = (unsigned)imported;
                *changed |= imported != 0;
            }
        }
    }
    free(input.data);
    return error;
}

/** @brief Receive and decode a bounded NTRIP stream with an explicit mountpoint. */
static const char *RefreshNtrip(const TNgNativeProviders *state, const cJSON *provider, int gpsUtc,
                                TNgAtomicInt *stop, TNgAssistance *cache, int *changed,
                                TNgProviderReport *report)
{
#ifdef NGENE_ASSIST_CURL
    if (!state->curlReady) {
        return "HTTP backend initialization failed";
    }
    const char *host = StringValue(provider, "host");
    const char *mount = StringValue(provider, "mountpoint");
    if (!*host || !*mount) {
        return "Native NTRIP requires a host and an explicit mountpoint";
    }
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(provider, "send_position"))) {
        return "Native NTRIP does not send GGA position";
    }
    for (const char *character = host; *character; ++character) {
        if (!isalnum((unsigned char)*character) && !strchr(".-:[]", *character)) {
            return "Invalid NTRIP host";
        }
    }
    for (const char *character = mount; *character; ++character) {
        if (!isalnum((unsigned char)*character) && !strchr("._-", *character)) {
            return "Invalid NTRIP mountpoint";
        }
    }
    const unsigned port = (unsigned)NumberValue(provider, "port", 2101, 1, 65535);
    const char *scheme =
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(provider, "tls")) ? "https" : "http";
    char url[768];
    const int length = snprintf(url, sizeof(url), "%s://%s:%u/%s", scheme, host, port, mount);
    if (length < 0 || (size_t)length >= sizeof(url)) {
        return "NTRIP URL exceeds the supported size";
    }
    TNgProviderData input = {NULL, 0, 4u * 1024u * 1024u};
    const char *error = Download(provider, url, stop, &input, 1, report);
    report->bytes = input.length;
    if (!error && !NgAtomicGet(stop)) {
        unsigned frames;
        const double maxAge = NumberValue(provider, "max_age_seconds", 7200, 1, 7200);
        report->updates = (unsigned)NgAssistanceImportRtcm(
            cache, (const unsigned char *)input.data, input.length,
            NgAssistanceNow(cache, NgAssistanceHostTime()), gpsUtc, maxAge, &frames);
        report->frames = frames;
        *changed |= report->updates != 0;
        if (!frames) {
            error = "No valid RTCM frames received";
        }
    }
    free(input.data);
    return error;
#else
    (void)state;
    (void)provider;
    (void)gpsUtc;
    (void)stop;
    (void)cache;
    (void)report;
    (void)changed;
    return "NTRIP requires native libcurl support";
#endif
}

/** @brief Write the browser status file atomically, using the existing envelope version. */
static void WriteStatus(const char *directory, cJSON *status)
{
    char path[448], temporary[464];
    snprintf(path, sizeof(path), "%s/assistance-status.json", directory);
    snprintf(temporary, sizeof(temporary), "%s.native.tmp", path);
    char *json = cJSON_PrintUnformatted(status);
    if (!json) {
        return;
    }
    FILE *output = fopen(temporary, "w");
    if (output) {
        const int written = fputs(json, output) >= 0;
        if (fclose(output) != 0 || !written || NgFileReplace(temporary, path) != 0) {
            fprintf(stderr, "A-GNSS cannot publish provider status\n");
            remove(temporary);
        }
    } else {
        fprintf(stderr, "A-GNSS cannot open temporary provider status\n");
    }
    cJSON_free(json);
}

/** @brief Create worker-owned state, with no network transfer until the first poll. */
TNgNativeProviders *NgNativeProvidersCreate(void)
{
    TNgNativeProviders *state = calloc(1, sizeof(*state));
#ifdef NGENE_ASSIST_CURL
    if (state) {
        state->curlReady = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    }
#endif
    return state;
}

/** @brief Release worker-owned memory after the final transfer has been cancelled or completed. */
void NgNativeProvidersDestroy(TNgNativeProviders *state)
{
    if (state) {
#ifdef NGENE_ASSIST_CURL
        if (state->curlReady) {
            curl_global_cleanup();
        }
#endif
        free(state->configuration);
        free(state);
    }
}

/** @brief Check profile settings and refresh due native providers. */
int NgNativeProvidersPoll(TNgNativeProviders *state, const char *directory, TNgStartMode mode,
                          TNgAtomicInt *stop, TNgAssistance *cache, int timeOnly)
{
    static const char defaults[] =
        "{\"version\":1,\"providers\":[{\"name\":\"IGS/BKG rapid broadcast\",\"enabled\":true,"
        "\"protocol\":\"rinex\",\"url\":\"https://igs.bkg.bund.de/root_ftp/NTRIP/BRDC/"
        "brdc_last.rnx.Z\"}]}";
    char path[448];
    snprintf(path, sizeof(path), "%s/assistance-providers.json", directory);
    TNgProviderData input = {NULL, 0, NG_PROVIDER_CONFIG_BYTES};
    FILE *configurationFile = fopen(path, "rb");
    const int exists = configurationFile != NULL || errno != ENOENT;
    if (configurationFile) {
        fclose(configurationFile);
    }
    const int readable = !exists || ReadLocal(path, &input);
    const char *text = exists ? input.data : defaults;
    if (!readable || !text || memchr(text, 0, exists ? input.length : sizeof(defaults) - 1)) {
        free(input.data);
        input.data = NULL;
        text = "";
    }
    if (!state->configuration || strcmp(state->configuration, text) != 0) {
        char *copy = malloc(strlen(text) + 1);
        if (!copy) {
            free(input.data);
            return 0;
        }
        strcpy(copy, text);
        free(state->configuration);
        state->configuration = copy;
        memset(state->reports, 0, sizeof(state->reports));
        memset(state->due, 0, sizeof(state->due));
        memset(state->errors, 0, sizeof(state->errors));
        memset(state->clocks, 0, sizeof(state->clocks));
    }
    cJSON *config = cJSON_ParseWithOpts(text, NULL, 1);
    free(input.data);
    const cJSON *providers = cJSON_GetObjectItemCaseSensitive(config, "providers");
    cJSON *status = cJSON_CreateObject();
    if (!status) {
        cJSON_Delete(config);
        return 0;
    }
    cJSON_AddNumberToObject(status, "version", 1);
    cJSON_AddNumberToObject(status, "updated_unix_s", (double)time(NULL));
    cJSON *statuses = cJSON_AddArrayToObject(status, "providers");
    int changed = 0;
    const int count = cJSON_GetArraySize(providers);
    if (!cJSON_IsArray(providers) || count > NG_PROVIDER_COUNT ||
        NumberValue(config, "version", 0, 1, 1) != 1) {
        cJSON_AddStringToObject(status, "configuration_error", "Invalid native provider profile");
    } else {
        const int gpsUtc = (int)NumberValue(config, "gps_utc_seconds", 18, 14, 60);
        const double now = NgMonotonicSeconds();
        int order[NG_PROVIDER_COUNT];
        for (int index = 0; index < count; ++index) {
            const cJSON *candidate = cJSON_GetArrayItem(providers, index);
            const double priority = strcmp(StringValue(candidate, "protocol"), "sntp") == 0
                                        ? 1001
                                        : NumberValue(candidate, "priority", 0, -1000, 1000);
            int position = index;
            while (position > 0) {
                const cJSON *previous = cJSON_GetArrayItem(providers, order[position - 1]);
                if (strcmp(StringValue(previous, "protocol"), "sntp") == 0 ||
                    priority <= NumberValue(previous, "priority", 0, -1000, 1000)) {
                    break;
                }
                order[position] = order[position - 1];
                --position;
            }
            order[position] = index;
        }
        for (int position = 0; position < count && !NgAtomicGet(stop); ++position) {
            const int index = order[position];
            const cJSON *provider = cJSON_GetArrayItem(providers, index);
            const char *protocol = StringValue(provider, "protocol");
            const int rinex = strcmp(protocol, "rinex") == 0;
            const int enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(provider, "enabled"));
            const int selected = enabled && (mode != NG_START_WARM || rinex);
            const int sntp = strcmp(protocol, "sntp") == 0;
            const int local = rinex && *StringValue(provider, "file");
            TNgProviderReport *report = &state->reports[index];
            if (selected && (!timeOnly || sntp) && now >= state->due[index]) {
                const double previousSuccess = report->succeeded;
                const double started = NgMonotonicSeconds();
                memset(report, 0, sizeof(*report));
                report->attempted = NgAssistanceHostTime();
                cJSON *activity = cJSON_AddObjectToObject(status, "in_progress");
                cJSON_AddStringToObject(activity, "name", StringValue(provider, "name"));
                cJSON_AddStringToObject(activity, "operation",
                                        sntp    ? "UTC query"
                                        : local ? "local read"
                                                : "download");
                cJSON_AddNumberToObject(activity, "started_unix_s", report->attempted);
                WriteStatus(directory, status);
                cJSON_DeleteItemFromObjectCaseSensitive(status, "in_progress");
                fprintf(stderr, "A-GNSS %.3f provider %d (%s) starting %s\n", report->attempted,
                        index + 1, protocol,
                        local  ? "local read"
                        : sntp ? "UTC query"
                               : "download");
                const double interval = NumberValue(provider, "interval_seconds", 900, 1, 86400);
                const char *error;
                if (rinex) {
                    error = RefreshRinex(state, provider, directory, gpsUtc, stop, cache, &changed,
                                         report);
                } else if (strcmp(protocol, "ntrip") == 0) {
                    error = RefreshNtrip(state, provider, gpsUtc, stop, cache, &changed, report);
                } else if (sntp) {
                    const unsigned port = (unsigned)NumberValue(provider, "port", 123, 1, 65535);
                    const double timeout = NumberValue(provider, "timeout_seconds", 2, 1, 120);
                    error = NgAssistanceSntp(StringValue(provider, "host"), port, timeout, interval,
                                             stop, &state->clocks[index])
                                ? NULL
                                : "SNTP measurement failed or was rejected";
                } else {
                    error = "Unsupported provider protocol";
                }
                report->latency = (NgMonotonicSeconds() - started) * 1000;
                report->succeeded = error ? previousSuccess : NgAssistanceHostTime();
                if (sntp) {
                    report->responded = !error;
                }
                fprintf(stderr,
                        "A-GNSS %.3f provider %d response=%ld bytes=%zu frames=%u "
                        "updates=%u elapsed_ms=%.1f %s\n",
                        NgAssistanceHostTime(), index + 1, report->response, report->bytes,
                        report->frames, report->updates, report->latency, error ? error : "ok");
                snprintf(state->errors[index], sizeof(state->errors[index]), "%s",
                         error ? error : "");
                state->due[index] = NgMonotonicSeconds() + (error ? fmin(interval, 60) : interval);
            }
            const TNgAssistTime *clock = &state->clocks[index];
            const double hostUnix = NgAssistanceHostTime();
            const double clockAge = hostUnix - clock->measuredUnix;
            const double currentAge = hostUnix - cache->clock.measuredUnix;
            if (sntp && clockAge >= 0 && clockAge < clock->validSeconds &&
                (currentAge < 0 || currentAge >= cache->clock.validSeconds ||
                 clock->measuredUnix > cache->clock.measuredUnix ||
                 clock->uncertaintySeconds < cache->clock.uncertaintySeconds)) {
                cache->clock = *clock;
            }
            cJSON *item = cJSON_CreateObject();
            if (item && cJSON_AddItemToArray(statuses, item)) {
                cJSON_AddStringToObject(item, "name", StringValue(provider, "name"));
                cJSON_AddStringToObject(item, "protocol", protocol);
                const char *phase =
                    !enabled                  ? "disabled"
                    : !selected               ? "inactive"
                    : !report->attempted      ? "pending"
                    : state->errors[index][0] ? "error"
                    : sntp ? (clockAge >= 0 && clockAge < clock->validSeconds ? "UTC valid"
                                                                              : "expired")
                    : report->updates ? "updated"
                                      : "no new records";
                cJSON_AddStringToObject(item, "state", phase);
                cJSON_AddBoolToObject(item, "enabled", enabled);
                cJSON_AddBoolToObject(item, "local", local);
                cJSON_AddBoolToObject(item, "last_response", report->responded);
                cJSON_AddNumberToObject(item, "last_attempt_unix_s", report->attempted);
                cJSON_AddNumberToObject(item, "last_success_unix_s", report->succeeded);
                cJSON_AddNumberToObject(item, "latency_ms", report->latency);
                cJSON_AddNumberToObject(item, "http_status", (double)report->response);
                cJSON_AddNumberToObject(item, "bytes", (double)report->bytes);
                cJSON_AddNumberToObject(item, "rtcm_frames", report->frames);
                cJSON_AddNumberToObject(item, "updates", report->updates);
                if (selected) {
                    cJSON_AddNumberToObject(item, "next_attempt_unix_s",
                                            hostUnix +
                                                fmax(0, state->due[index] - NgMonotonicSeconds()));
                }
                cJSON_AddStringToObject(item, "error", state->errors[index]);
                if (sntp && clockAge >= 0 && clockAge < clock->validSeconds) {
                    cJSON *reference = cJSON_AddObjectToObject(item, "time_reference");
                    cJSON_AddNumberToObject(reference, "measured_unix_s", clock->measuredUnix);
                    cJSON_AddNumberToObject(reference, "offset_s", clock->offsetSeconds);
                    cJSON_AddNumberToObject(reference, "uncertainty_s", clock->uncertaintySeconds);
                }
            } else {
                cJSON_Delete(item);
            }
        }
    }
    if (!NgAtomicGet(stop) && !timeOnly) {
        static const char *const systems[] = {"GPS", "Galileo", "BeiDou"};
        cJSON *counts = cJSON_AddObjectToObject(status, "valid_orbits");
        const double current = NgAssistanceNow(cache, NgAssistanceHostTime());
        for (unsigned bank = 0; bank < 3; ++bank) {
            unsigned valid = 0;
            for (unsigned prnIndex = 0; prnIndex < NG_SATELLITE_MAX_PRN; ++prnIndex) {
                if (NgAssistanceBroadcast(cache, bank + 1, prnIndex + 1, NG_GPS_L1_CA, current)) {
                    ++valid;
                }
            }
            cJSON_AddNumberToObject(counts, systems[bank], valid);
        }
        cJSON_AddNumberToObject(status, "published_unix_s", NgAssistanceHostTime());
        WriteStatus(directory, status);
    }
    cJSON_Delete(status);
    cJSON_Delete(config);
    return changed;
}
