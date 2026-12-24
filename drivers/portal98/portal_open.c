/*
 * portal_open.c - Windows 98 SE -> Linux Seamless URL & Modern File Bridge (#22 / #39)
 *
 * Tiny zero-CRT Win32 helper (C:\TOOLS\PORTALOP.EXE) registered in Win98 Registry
 * for http://, https://, and modern extensions (.pdf, .mp4, .mkv, .webm, .webp,
 * .svg, .flac, .ogg). Connects to portal-hostd (10.0.2.2:9898), sends PMSG_OPEN_URI
 * with the raw URL or Win98 file path, and exits immediately so portal-open routes
 * it into an existing or new native Stage-3 GPU Linux portal window!
 *
 * Build (MinGW i686, zero CRT):
 *   i686-w64-mingw32-gcc -Os -fno-builtin -Wall -Wextra -mwindows -nostdlib \
 *     -e _WinMainCRTStartup@0 -o portal_open.exe portal_open.c -lkernel32 -lws2_32
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include "portal_proto.h"

static size_t s_len(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static int send_all(SOCKET s, const void *buf, uint32_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t sent = 0;
    while (sent < len) {
        int r = send(s, (const char *)(p + sent), (int)(len - sent), 0);
        if (r <= 0) return -1;
        sent += (uint32_t)r;
    }
    return 0;
}

/* Extract first argument from GetCommandLineA() (handling optional quotes) */
static void extract_arg(const char *cmd, char *out, size_t cap) {
    size_t o = 0;
    if (!cmd || !cap) return;
    /* Skip executable name */
    if (*cmd == '"') {
        cmd++;
        while (*cmd && *cmd != '"') cmd++;
        if (*cmd == '"') cmd++;
    } else {
        while (*cmd && *cmd != ' ' && *cmd != '\t') cmd++;
    }
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    /* Unwrap outer quotes if argument is quoted */
    if (*cmd == '"') {
        cmd++;
        while (*cmd && *cmd != '"' && o + 1 < cap) out[o++] = *cmd++;
    } else {
        while (*cmd && o + 1 < cap) out[o++] = *cmd++;
        while (o > 0 && (out[o - 1] == ' ' || out[o - 1] == '\t')) o--;
    }
    out[o] = '\0';
}

void __stdcall WinMainCRTStartup(void) {
    char target[1024];
    WSADATA wsa;
    SOCKET s;
    struct sockaddr_in sa;
    portal_hdr_t hdr;
    uint32_t tlen;

    extract_arg(GetCommandLineA(), target, sizeof(target));
    if (!target[0]) ExitProcess(0);

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) ExitProcess(1);

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { WSACleanup(); ExitProcess(1); }

    {
        uint8_t *z = (uint8_t *)&sa;
        for (size_t i = 0; i < sizeof(sa); i++) z[i] = 0;
    }
    sa.sin_family      = AF_INET;
    sa.sin_port        = htons(PORTAL_DEFAULT_PORT);
    sa.sin_addr.s_addr = inet_addr("10.0.2.2");

    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        tlen = (uint32_t)s_len(target) + 1u;
        hdr.magic = PORTAL_MAGIC;
        hdr.type  = PMSG_OPEN_URI;
        hdr.flags = 0;
        hdr.len   = tlen;
        if (send_all(s, &hdr, sizeof(hdr)) == 0) {
            send_all(s, target, tlen);
            /* Brief wait for host ack/EOF so SLiRP flushes cleanly */
            char ack[4];
            recv(s, ack, sizeof(ack), 0);
        }
    }
    closesocket(s);
    WSACleanup();
    ExitProcess(0);
}
