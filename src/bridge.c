#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bridge.h"
#include "log.h"

enum {
    FFP_CMD_HELLO    = 0x10,
    FFP_CMD_TOGGLE   = 0x01,
    FFP_CMD_CONSTANT = 0x02,
    FFP_CMD_RUMBLE   = 0x03,
    FFP_CMD_DAMPER   = 0x04,
    FFP_CMD_PING     = 0x05,
};

static CRITICAL_SECTION ffp_bridge_cs;
static bool ffp_bridge_cs_ready;
static bool ffp_bridge_enabled;
static bool ffp_bridge_wsa;
static SOCKET ffp_bridge_sock = INVALID_SOCKET;
static DWORD ffp_bridge_last_connect;
static bool ffp_bridge_was_down = true;
static char ffp_bridge_host[64] = "127.0.0.1";
static uint16_t ffp_bridge_port = 45123;
static uint8_t ffp_bridge_seq;

static uint8_t ffp_bridge_constant_strength = 100;
static uint8_t ffp_bridge_damper_strength = 100;
static uint8_t ffp_bridge_rumble_strength = 100;

static uint8_t ffp_bridge_scale(uint8_t value, uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }

    return (uint8_t) (((unsigned int) value * percent) / 100);
}

static bool ffp_bridge_connect_locked(void)
{
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *it;
    char port[8];
    DWORD timeout = 10;
    BOOL nodelay = TRUE;
    int rc;

    if (ffp_bridge_sock != INVALID_SOCKET) {
        return true;
    }

    snprintf(port, sizeof(port), "%u", (unsigned int) ffp_bridge_port);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    rc = getaddrinfo(ffp_bridge_host, port, &hints, &result);

    if (rc != 0) {
        ffp_log("FFB bridge: getaddrinfo(%s:%s) failed: %d",
                      ffp_bridge_host, port, rc);
        return false;
    }

    for (it = result ; it != NULL ; it = it->ai_next) {
        SOCKET s = socket(it->ai_family, it->ai_socktype, it->ai_protocol);

        if (s == INVALID_SOCKET) {
            continue;
        }

        /* Connecting to a local helper either succeeds immediately or is
           refused.  Keep the send timeout short so the game thread never
           stalls if the helper dies mid-session. */
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *) &timeout,
                   sizeof(timeout));
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *) &nodelay,
                   sizeof(nodelay));

        if (connect(s, it->ai_addr, (int) it->ai_addrlen) == 0) {
            uint8_t hello[4] = {
                FFP_CMD_HELLO, 1, 0, ffp_bridge_seq++,
            };

            /* The helper does not reply; connection success is the handshake. */
            send(s, (const char *) hello, sizeof(hello), 0);

            ffp_bridge_sock = s;
            ffp_bridge_last_connect = GetTickCount();

            if (ffp_bridge_was_down) {
                ffp_log("FFB bridge: connected to %s:%u",
                              ffp_bridge_host,
                              (unsigned int) ffp_bridge_port);
                ffp_bridge_was_down = false;
            }

            break;
        }

        closesocket(s);
    }

    freeaddrinfo(result);

    if (ffp_bridge_sock == INVALID_SOCKET) {
        if (!ffp_bridge_was_down) {
            ffp_log("FFB bridge: disconnected");
            ffp_bridge_was_down = true;
        }

        return false;
    }

    return true;
}

static void ffp_bridge_send_locked(uint8_t cmd, uint8_t a, uint8_t b)
{
    uint8_t msg[4];
    int sent;

    if (!ffp_bridge_enabled) {
        return;
    }

    if (ffp_bridge_sock == INVALID_SOCKET) {
        DWORD now = GetTickCount();

        if (now - ffp_bridge_last_connect < 1000) {
            return;
        }

        ffp_bridge_last_connect = now;

        if (!ffp_bridge_connect_locked()) {
            return;
        }
    }

    msg[0] = cmd;
    msg[1] = a;
    msg[2] = b;
    msg[3] = ffp_bridge_seq++;

    sent = send(ffp_bridge_sock, (const char *) msg, sizeof(msg), 0);

    if (sent != (int) sizeof(msg)) {
        int err = WSAGetLastError();

        ffp_log("FFB bridge: send failed (%d), closing connection", err);

        closesocket(ffp_bridge_sock);
        ffp_bridge_sock = INVALID_SOCKET;
        ffp_bridge_last_connect = GetTickCount();
        ffp_bridge_was_down = true;
    }
}

void ffp_bridge_set_strengths(
        uint8_t constant_strength,
        uint8_t damper_strength,
        uint8_t rumble_strength)
{
    ffp_bridge_constant_strength = constant_strength > 100
                                      ? 100 : constant_strength;
    ffp_bridge_damper_strength = damper_strength > 100
                                    ? 100 : damper_strength;
    ffp_bridge_rumble_strength = rumble_strength > 100
                                    ? 100 : rumble_strength;
}

bool ffp_bridge_start(const wchar_t *host, uint16_t port)
{
    WSADATA wsa;
    int rc;

    if (!ffp_bridge_cs_ready) {
        InitializeCriticalSection(&ffp_bridge_cs);
        ffp_bridge_cs_ready = true;
    }

    if (host != NULL && host[0] != L'\0') {
        size_t n = wcstombs(ffp_bridge_host, host,
                            sizeof(ffp_bridge_host) - 1);

        if (n != (size_t) -1) {
            ffp_bridge_host[n] = '\0';
        }
    }

    if (port != 0) {
        ffp_bridge_port = port;
    }

    if (!ffp_bridge_wsa) {
        rc = WSAStartup(MAKEWORD(2, 2), &wsa);

        if (rc != 0) {
            ffp_log("FFB bridge: WSAStartup failed: %d", rc);
            return false;
        }

        ffp_bridge_wsa = true;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    ffp_bridge_enabled = true;
    ffp_bridge_last_connect = GetTickCount();
    rc = ffp_bridge_connect_locked() ? 1 : 0;
    LeaveCriticalSection(&ffp_bridge_cs);

    return rc != 0;
}

void ffp_bridge_stop(void)
{
    if (!ffp_bridge_cs_ready) {
        return;
    }

    EnterCriticalSection(&ffp_bridge_cs);

    if (ffp_bridge_sock != INVALID_SOCKET) {
        ffp_bridge_send_locked(FFP_CMD_TOGGLE, 0, 0);
        closesocket(ffp_bridge_sock);
        ffp_bridge_sock = INVALID_SOCKET;
    }

    ffp_bridge_enabled = false;

    LeaveCriticalSection(&ffp_bridge_cs);

    if (ffp_bridge_wsa) {
        WSACleanup();
        ffp_bridge_wsa = false;
    }
}

bool ffp_bridge_is_connected(void)
{
    bool connected;

    if (!ffp_bridge_cs_ready) {
        return false;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    connected = ffp_bridge_sock != INVALID_SOCKET;
    LeaveCriticalSection(&ffp_bridge_cs);

    return connected;
}

void ffp_bridge_toggle(bool active)
{
    if (!ffp_bridge_cs_ready) {
        return;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    ffp_bridge_send_locked(FFP_CMD_TOGGLE, active ? 1 : 0, 0);
    LeaveCriticalSection(&ffp_bridge_cs);
}

void ffp_bridge_constant_force(uint8_t direction, uint8_t force)
{
    if (!ffp_bridge_cs_ready) {
        return;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    ffp_bridge_send_locked(
            FFP_CMD_CONSTANT,
            direction,
            ffp_bridge_scale(force, ffp_bridge_constant_strength));
    LeaveCriticalSection(&ffp_bridge_cs);
}

void ffp_bridge_rumble(uint8_t force, uint8_t period)
{
    if (!ffp_bridge_cs_ready) {
        return;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    ffp_bridge_send_locked(
            FFP_CMD_RUMBLE,
            ffp_bridge_scale(force, ffp_bridge_rumble_strength),
            period);
    LeaveCriticalSection(&ffp_bridge_cs);
}

void ffp_bridge_damper(uint8_t force)
{
    if (!ffp_bridge_cs_ready) {
        return;
    }

    EnterCriticalSection(&ffp_bridge_cs);
    ffp_bridge_send_locked(
            FFP_CMD_DAMPER,
            ffp_bridge_scale(force, ffp_bridge_damper_strength),
            0);
    LeaveCriticalSection(&ffp_bridge_cs);
}
