/** @file osnma_access.c @brief Verify the GSC login and OSNMA product directory access. */
#include "service/web/osnma_access.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef NGENE_OSNMA_CURL
#include <curl/curl.h>
#define OSNMA_ARCHIVE_LIMIT (2u * 1024u * 1024u)
#define TAR_BLOCK 512u

typedef struct {
    char *data;
    size_t used, capacity;
} TNgOsnmaBuffer;

static size_t Collect(char *data, size_t size, size_t count, void *context)
{
    TNgOsnmaBuffer *buffer = context;
    if (size && count > (buffer->capacity - buffer->used) / size) {
        return 0;
    }
    const size_t bytes = size * count;
    memcpy(buffer->data + buffer->used, data, bytes);
    buffer->used += bytes;
    return bytes;
}

static size_t Discard(char *data, size_t size, size_t count, void *context)
{
    (void)data;
    (void)context;
    return size * count;
}

int NgOsnmaAccessInit(void)
{
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return 0;
    }
    const curl_version_info_data *info = curl_version_info(CURLVERSION_NOW);
    if (info && info->libssh_version && strstr(info->libssh_version, "libssh2")) {
        for (const char *const *protocol = info->protocols; protocol && *protocol; ++protocol) {
            if (strcmp(*protocol, "sftp") == 0) {
                return 1;
            }
        }
    }
    curl_global_cleanup();
    return 0;
}

void NgOsnmaAccessShutdown(void)
{
    curl_global_cleanup();
}

static int ProductName(const char *name)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
    const size_t length = strlen(name);
    const char *extension = strrchr(name, '.');
    return length && length <= 70 && name[0] != '.' && strspn(name, alphabet) == length &&
           extension &&
           (strcmp(extension, ".xml") == 0 || strcmp(extension, ".crt") == 0 ||
            strcmp(extension, ".cer") == 0 || strcmp(extension, ".crl") == 0 ||
            strcmp(extension, ".pem") == 0 || strcmp(extension, ".sig") == 0 ||
            strcmp(extension, ".p7s") == 0);
}

static void TarHeader(char *header, const char *directory, const char *name, size_t length)
{
    memset(header, 0, TAR_BLOCK);
    snprintf(header, 100, "%s/%s", directory, name);
    memcpy(header + 100, "0000644", 7);
    memcpy(header + 108, "0000000", 7);
    memcpy(header + 116, "0000000", 7);
    snprintf(header + 124, 12, "%011o", (unsigned)length);
    memcpy(header + 136, "00000000000", 11);
    memset(header + 148, ' ', 8);
    header[156] = '0';
    memcpy(header + 257, "ustar", 5);
    memcpy(header + 263, "00", 2);
    unsigned checksum = 0;
    for (unsigned index = 0; index < TAR_BLOCK; ++index) {
        checksum += (unsigned char)header[index];
    }
    snprintf(header + 148, 7, "%06o", checksum);
}

static CURLcode ProductFiles(CURL *handle, const char *url, const char *directory,
                             TNgOsnmaBuffer *archive, time_t deadline)
{
    char names[8192];
    TNgOsnmaBuffer listing = {names, 0, sizeof(names) - 1};
    if (curl_easy_setopt(handle, CURLOPT_WRITEDATA, &listing) != CURLE_OK) {
        return CURLE_FAILED_INIT;
    }
    CURLcode result = curl_easy_perform(handle);
    if (result != CURLE_OK) {
        return result;
    }
    if (memchr(names, '\0', listing.used)) {
        return CURLE_WEIRD_SERVER_REPLY;
    }
    names[listing.used] = '\0';
    unsigned xmlFiles = 0;
    for (char *name = names; *name;) {
        char *next = strchr(name, '\n');
        if (next) {
            *next++ = '\0';
        } else {
            next = names + listing.used;
        }
        const size_t nameLength = strlen(name);
        if (nameLength && name[nameLength - 1] == '\r') {
            name[nameLength - 1] = '\0';
        }
        if (ProductName(name)) {
            const double seconds = difftime(deadline, time(NULL));
            if (seconds <= 0 || archive->capacity - archive->used < 4 * TAR_BLOCK) {
                return seconds <= 0 ? CURLE_OPERATION_TIMEDOUT : CURLE_WRITE_ERROR;
            }
            char path[256];
            snprintf(path, sizeof(path), "%s%s", url, name);
            const size_t header = archive->used;
            archive->used += TAR_BLOCK;
            if (curl_easy_setopt(handle, CURLOPT_URL, path) != CURLE_OK ||
                curl_easy_setopt(handle, CURLOPT_TIMEOUT, (long)seconds) != CURLE_OK ||
                curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 0L) != CURLE_OK ||
                curl_easy_setopt(handle, CURLOPT_WRITEDATA, archive) != CURLE_OK) {
                return CURLE_FAILED_INIT;
            }
            result = curl_easy_perform(handle);
            if (result != CURLE_OK) {
                return result;
            }
            const size_t length = archive->used - header - TAR_BLOCK;
            if (!length) {
                return CURLE_PARTIAL_FILE;
            }
            TarHeader(archive->data + header, directory, name, length);
            archive->used = (archive->used + TAR_BLOCK - 1) / TAR_BLOCK * TAR_BLOCK;
            xmlFiles += strcmp(strrchr(name, '.'), ".xml") == 0;
        }
        name = next;
    }
    return xmlFiles ? CURLE_OK : CURLE_REMOTE_FILE_NOT_FOUND;
}

static const char *Access(const char *username, const char *password, const char *fingerprint,
                          TNgOsnmaBuffer *archive)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char *const urls[] = {
        "sftp://osnma.gsc-europa.eu:2222/OSNMA_PublicKey/Applicable/",
        "sftp://osnma.gsc-europa.eu:2222/OSNMA_MerkleTree/Applicable/",
    };
    static const char *const directories[] = {"OSNMA_PublicKey", "OSNMA_MerkleTree"};
    const char *hash = fingerprint;
    if (strncmp(hash, "SHA256:", 7) == 0) {
        hash += 7;
    }
    if (strlen(hash) != 43 || strspn(hash, alphabet) != 43) {
        return "Enter the verified GSC SSH fingerprint in SHA256 format.";
    }
    char padded[45];
    memcpy(padded, hash, 43);
    padded[43] = '=';
    padded[44] = '\0';
    CURL *handle = curl_easy_init();
    if (!handle) {
        return "Cannot initialize GSC SFTP.";
    }
    CURLcode result = CURLE_FAILED_INIT;
    if (curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "sftp") == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_SSH_HOST_PUBLIC_KEY_SHA256, padded) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_SSH_AUTH_TYPES, (long)CURLSSH_AUTH_PASSWORD) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_USERNAME, username) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_PASSWORD, password) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_PROXY, "") == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 8L) == CURLE_OK &&
        curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, archive ? Collect : Discard) == CURLE_OK) {
        const time_t deadline = time(NULL) + 30;
        for (unsigned index = 0; index < sizeof(urls) / sizeof(urls[0]); ++index) {
            const double seconds = difftime(deadline, time(NULL));
            if (seconds <= 0) {
                result = CURLE_OPERATION_TIMEDOUT;
                break;
            }
            result = curl_easy_setopt(handle, CURLOPT_URL, urls[index]);
            if (result == CURLE_OK &&
                (curl_easy_setopt(handle, CURLOPT_DIRLISTONLY, 1L) != CURLE_OK ||
                 curl_easy_setopt(handle, CURLOPT_TIMEOUT, (long)seconds) != CURLE_OK)) {
                result = CURLE_FAILED_INIT;
            }
            if (result == CURLE_OK) {
                result = archive ? ProductFiles(handle, urls[index], directories[index], archive,
                                                deadline)
                                 : curl_easy_perform(handle);
            }
            if (result != CURLE_OK) {
                break;
            }
        }
    }
    curl_easy_cleanup(handle);
    switch (result) {
    case CURLE_OK:
        return NULL;
    case CURLE_PEER_FAILED_VERIFICATION:
        return "GSC SSH host key does not match the verified fingerprint.";
    case CURLE_LOGIN_DENIED:
        return "GSC rejected the login. Check the account and OSNMA access.";
    case CURLE_REMOTE_ACCESS_DENIED:
    case CURLE_REMOTE_FILE_NOT_FOUND:
        return "GSC did not grant access to the OSNMA product directory.";
    default:
        return "Could not complete the verified GSC SFTP connection.";
    }
}

const char *NgOsnmaAccessCheck(const char *username, const char *password, const char *fingerprint)
{
    return Access(username, password, fingerprint, NULL);
}

const char *NgOsnmaAccessDownload(const char *username, const char *password,
                                 const char *fingerprint, char **archive, size_t *length)
{
    TNgOsnmaBuffer buffer = {calloc(OSNMA_ARCHIVE_LIMIT, 1), 0,
                             OSNMA_ARCHIVE_LIMIT - 3 * TAR_BLOCK};
    if (!buffer.data) {
        return "Cannot allocate an OSNMA archive.";
    }
    const char *error = Access(username, password, fingerprint, &buffer);
    if (error) {
        free(buffer.data);
        return error;
    }
    *archive = buffer.data;
    *length = buffer.used + 2 * TAR_BLOCK;
    return NULL;
}
#else
int NgOsnmaAccessInit(void)
{
    return 0;
}

void NgOsnmaAccessShutdown(void)
{
}

const char *NgOsnmaAccessCheck(const char *username, const char *password, const char *fingerprint)
{
    (void)username;
    (void)password;
    (void)fingerprint;
    return "GSC SFTP is unavailable in this build.";
}

const char *NgOsnmaAccessDownload(const char *username, const char *password,
                                 const char *fingerprint, char **archive, size_t *length)
{
    (void)archive;
    (void)length;
    return NgOsnmaAccessCheck(username, password, fingerprint);
}
#endif
