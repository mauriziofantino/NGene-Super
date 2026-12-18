/** @file assistance_sntp.c @brief C11 provider clock measurement with native UDP transport. */
#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif
#include "receiver/tracking/assistance_providers.h"
#include <math.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET TNgAssistSocket;
#define NG_ASSIST_INVALID_SOCKET INVALID_SOCKET
#define NgCloseAssistSocket closesocket
#else
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int TNgAssistSocket;
#define NG_ASSIST_INVALID_SOCKET (-1)
#define NgCloseAssistSocket close
#endif

/** @brief Decode one unsigned big-endian word. */
static uint32_t Word(const unsigned char *data)
{
    return (uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 | (uint32_t)data[2] << 8 | data[3];
}

/** @brief Store one unsigned big-endian word. */
static void StoreWord(unsigned char *data, uint32_t value)
{
    for (unsigned index = 0; index < 4; ++index) {
        data[index] = (unsigned char)(value >> (24u - 8u * index));
    }
}

/** @brief Unfold an NTP timestamp to the era nearest the local UTC pivot. */
static double Timestamp(const unsigned char *bytes, double pivot)
{
    const double seconds = Word(bytes);
    const double era = round((pivot + 2208988800.0 - seconds) / 4294967296.0);
    return seconds + era * 4294967296.0 + Word(bytes + 4) / 4294967296.0 - 2208988800.0;
}

/** @brief Send a client request and validate one server response before calculating offset. */
static int Measure(TNgAssistSocket socketId, double deadline, double interval, TNgAtomicInt *stop,
                   TNgAssistTime *clock)
{
    unsigned char request[48] = {0}, response[512];
    const double sentMonotonic = NgMonotonicSeconds();
    const double sent = NgAssistanceHostTime();
    if (sent <= 0) {
        return 0;
    }
    const double ntp = sent + 2208988800.0;
    request[0] = 0x23;
    StoreWord(request + 40, (uint32_t)fmod(floor(ntp), 4294967296.0));
    StoreWord(request + 44, (uint32_t)((ntp - floor(ntp)) * 4294967296.0));
    if (send(socketId, (const char *)request, sizeof(request), 0) != sizeof(request)) {
        return 0;
    }
    while (!NgAtomicGet(stop) && NgMonotonicSeconds() < deadline) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socketId, &readable);
        struct timeval waitTime = {0, 50000};
#ifdef _WIN32
        const int ready = select(0, &readable, NULL, NULL, &waitTime);
#else
        const int ready = select(socketId + 1, &readable, NULL, NULL, &waitTime);
#endif
        if (ready == 0) {
            continue;
        }
        if (ready < 0 || recv(socketId, (char *)response, sizeof(response), 0) < 48) {
            return 0;
        }
        const double received = NgAssistanceHostTime();
        const double elapsed = NgMonotonicSeconds() - sentMonotonic;
        /* A wall-clock step during the exchange invalidates the offset measurement. */
        const double timestampDisagreement = fabs((received - sent) - elapsed);
        if (received <= 0 || timestampDisagreement > 0.001) {
            return 0;
        }
        const unsigned version = (response[0] >> 3) & 7u;
        if ((response[0] >> 6) == 3 || (response[0] & 7u) != 4 || (version != 3 && version != 4) ||
            response[1] == 0 || response[1] > 15 || memcmp(response + 24, request + 40, 8) != 0 ||
            (!Word(response + 32) && !Word(response + 36)) ||
            (!Word(response + 40) && !Word(response + 44))) {
            return 0;
        }
        const double arrived = Timestamp(response + 32, sent);
        const double returned = Timestamp(response + 40, received);
        const double delay = (received - sent) - (returned - arrived);
        const double offset = ((arrived - sent) + (returned - received)) / 2;
        const uint32_t root = Word(response + 4);
        const double rootDelay =
            (root >= UINT32_C(0x80000000) ? root - 4294967296.0 : root) / 65536.0;
        const double rootDispersion = (double)Word(response + 8) / 65536.0;
        const double uncertainty = fmax(1e-6, fmax(0, delay) / 2 + fmax(0, rootDelay) / 2 +
                                                  rootDispersion + timestampDisagreement);
        if (returned < arrived || delay < -0.01 || fabs(offset) > 300 || uncertainty > 1) {
            return 0;
        }
        *clock = (TNgAssistTime){received, offset, uncertainty, fmin(300, 2 * interval)};
        return 1;
    }
    return 0;
}

/** @brief Measure an independent coarse UTC reference from a configured SNTP host. */
int NgAssistanceSntp(const char *host, unsigned port, double timeout, double interval,
                     TNgAtomicInt *stop, TNgAssistTime *clock)
{
    if (!host[0] || NgAtomicGet(stop)) {
        return 0;
    }
#ifdef _WIN32
    WSADATA socketData;
    if (WSAStartup(MAKEWORD(2, 2), &socketData) != 0) {
        return 0;
    }
#endif
    char service[8];
    snprintf(service, sizeof(service), "%u", port);
    struct addrinfo hints = {0};
    struct addrinfo *addresses = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    const double deadline = NgMonotonicSeconds() + timeout;
    int success = 0;
    if (getaddrinfo(host, service, &hints, &addresses) == 0) {
        for (const struct addrinfo *address = addresses;
             address && !success && !NgAtomicGet(stop) && NgMonotonicSeconds() < deadline;
             address = address->ai_next) {
            const TNgAssistSocket socketId =
                socket(address->ai_family, address->ai_socktype, address->ai_protocol);
            if (socketId == NG_ASSIST_INVALID_SOCKET) {
                continue;
            }
#ifdef _WIN32
            const int connected = connect(socketId, address->ai_addr, (int)address->ai_addrlen);
#else
            const int connected = socketId < FD_SETSIZE
                                      ? connect(socketId, address->ai_addr, address->ai_addrlen)
                                      : -1;
#endif
            if (connected == 0) {
                success = Measure(socketId, deadline, interval, stop, clock);
            }
            NgCloseAssistSocket(socketId);
        }
        freeaddrinfo(addresses);
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return success;
}
