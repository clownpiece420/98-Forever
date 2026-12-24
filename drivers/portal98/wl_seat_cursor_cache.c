/*
 * wl_seat_cursor_cache.c - Host XKB Keymap/Modifier Loader & 32-Entry XRender Cursor LRU Cache
 *
 * Implements:
 *   - Host Xorg XKB keymap extraction via `xkbcomp -xkb <display> -` (with zero-dependency
 *     self-contained US-QWERTY evdev fallback) into a NUL-terminated, F_SEAL_*-sealed memfd.
 *   - Host XKB modifier state query (XkbGetState) and XkbStateNotify event selection.
 *   - 32-entry LRU cache of XRender ARGB32 X11 Cursors keyed by 64-bit FNV-1a pixel hash
 *     plus exact (w, h, hx, hy, is_xrgb) metadata, delivering O(1) zero-X11-call hits.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "wl_seat_cursor_cache.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>

extern char **environ;

#include <X11/XKBlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xrender.h>

#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
#ifndef MFD_ALLOW_SEALING
#define MFD_ALLOW_SEALING 0x0002U
#endif
#ifndef F_ADD_SEALS
#define F_ADD_SEALS 1033
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif

#define WL_XKB_TIMEOUT_MS      2000
#define WL_XKB_REAP_GRACE_MS   250
#define WL_XKB_MIN_BYTES       64u
#define WL_XKB_INIT_CAP        32768u
#define WL_XKB_MAX_BYTES       (512u * 1024u)

#define WL_CURSOR_CACHE_SLOTS  32
#define WL_CURSOR_MAX_DIM      256

#define FNV1A_64_OFFSET_BASIS  14695981039346656037ULL
#define FNV1A_64_PRIME         1099511628211ULL

/* Self-contained, zero-include US-QWERTY Linux evdev XKB keymap fallback.
 * Guarantees wl_keyboard_send_keymap() succeeds even if xkbcomp is absent or Xorg fails. */
static const char k_fallback_us_evdev_keymap[] =
    "xkb_keymap {\n"
    "xkb_keycodes \"evdev\" {\n"
    "  minimum = 8;\n"
    "  maximum = 255;\n"
    "  <ESC> = 9; <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13;\n"
    "  <AE05> = 14; <AE06> = 15; <AE07> = 16; <AE08> = 17; <AE09> = 18;\n"
    "  <AE10> = 19; <AE11> = 20; <AE12> = 21; <BKSP> = 22; <TAB> = 23;\n"
    "  <AD01> = 24; <AD02> = 25; <AD03> = 26; <AD04> = 27; <AD05> = 28;\n"
    "  <AD06> = 29; <AD07> = 30; <AD08> = 31; <AD09> = 32; <AD10> = 33;\n"
    "  <AD11> = 34; <AD12> = 35; <RTRN> = 36; <LCTL> = 37;\n"
    "  <AC01> = 38; <AC02> = 39; <AC03> = 40; <AC04> = 41; <AC05> = 42;\n"
    "  <AC06> = 43; <AC07> = 44; <AC08> = 45; <AC09> = 46; <AC10> = 47;\n"
    "  <AC11> = 48; <TLDE> = 49; <LFSH> = 50; <BKSL> = 51;\n"
    "  <AB01> = 52; <AB02> = 53; <AB03> = 54; <AB04> = 55; <AB05> = 56;\n"
    "  <AB06> = 57; <AB07> = 58; <AB08> = 59; <AB09> = 60; <AB10> = 61;\n"
    "  <RTSH> = 62; <KPMU> = 63; <LALT> = 64; <SPCE> = 65; <CAPS> = 66;\n"
    "  <FK01> = 67; <FK02> = 68; <FK03> = 69; <FK04> = 70; <FK05> = 71;\n"
    "  <FK06> = 72; <FK07> = 73; <FK08> = 74; <FK09> = 75; <FK10> = 76;\n"
    "  <NMLK> = 77; <SCLK> = 78; <KP7> = 79; <KP8> = 80; <KP9> = 81;\n"
    "  <KPSU> = 82; <KP4> = 83; <KP5> = 84; <KP6> = 85; <KPAD> = 86;\n"
    "  <KP1> = 87; <KP2> = 88; <KP3> = 89; <KP0> = 90; <KPDL> = 91;\n"
    "  <LSGT> = 94; <FK11> = 95; <FK12> = 96; <KPEN> = 104; <RCTL> = 105;\n"
    "  <KPDV> = 106; <PRSC> = 107; <RALT> = 108; <HOME> = 110; <UP> = 111;\n"
    "  <PGUP> = 112; <LEFT> = 113; <RGHT> = 114; <END> = 115; <DOWN> = 116;\n"
    "  <PGDN> = 117; <INS> = 118; <DELE> = 119; <PAUS> = 127;\n"
    "  <LWIN> = 133; <RWIN> = 134; <COMP> = 135;\n"
    "  indicator 1 = \"Caps Lock\";\n"
    "  indicator 2 = \"Num Lock\";\n"
    "};\n"
    "xkb_types \"complete\" {\n"
    "  virtual_modifiers NumLock,Alt,Super;\n"
    "  type \"ONE_LEVEL\" {\n"
    "    modifiers= none;\n"
    "    level_name[Level1]= \"Any\";\n"
    "  };\n"
    "  type \"TWO_LEVEL\" {\n"
    "    modifiers= Shift;\n"
    "    map[Shift]= Level2;\n"
    "    level_name[Level1]= \"Base\";\n"
    "    level_name[Level2]= \"Shift\";\n"
    "  };\n"
    "  type \"ALPHABETIC\" {\n"
    "    modifiers= Shift+Lock;\n"
    "    map[Shift]= Level2;\n"
    "    map[Lock]= Level2;\n"
    "    level_name[Level1]= \"Base\";\n"
    "    level_name[Level2]= \"Caps\";\n"
    "  };\n"
    "  type \"KEYPAD\" {\n"
    "    modifiers= Shift+NumLock;\n"
    "    map[Shift]= Level2;\n"
    "    map[NumLock]= Level2;\n"
    "    level_name[Level1]= \"Base\";\n"
    "    level_name[Level2]= \"Number\";\n"
    "  };\n"
    "};\n"
    "xkb_compatibility \"complete\" {\n"
    "  virtual_modifiers NumLock,Alt,Super,Meta,ScrollLock,LevelThree;\n"
    "  interpret.useModMapMods= AnyLevel;\n"
    "  interpret.repeat= True;\n"
    "  interpret Caps_Lock+AnyOfOrNone(all) { repeat= False; action= LockMods(modifiers=Lock); };\n"
    "  interpret Num_Lock+AnyOfOrNone(all) { virtualModifier= NumLock; repeat= False; action= LockMods(modifiers=NumLock); };\n"
    "  interpret Scroll_Lock+AnyOfOrNone(all) { virtualModifier= ScrollLock; repeat= False; action= LockMods(modifiers=modMapMods); };\n"
    "  interpret Shift_L+AnyOf(Shift+Lock) { repeat= False; action= SetMods(modifiers=Shift,clearLocks); };\n"
    "  interpret Shift_R+AnyOf(Shift+Lock) { repeat= False; action= SetMods(modifiers=Shift,clearLocks); };\n"
    "  interpret Control_L+AnyOfOrNone(all) { repeat= False; action= SetMods(modifiers=Control,clearLocks); };\n"
    "  interpret Control_R+AnyOfOrNone(all) { repeat= False; action= SetMods(modifiers=Control,clearLocks); };\n"
    "  interpret Alt_L+AnyOf(all) { virtualModifier= Alt; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Alt_R+AnyOf(all) { virtualModifier= Alt; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Super_L+AnyOf(all) { virtualModifier= Super; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Super_R+AnyOf(all) { virtualModifier= Super; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Meta_L+AnyOf(all) { virtualModifier= Meta; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Meta_R+AnyOf(all) { virtualModifier= Meta; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret ISO_Level3_Shift+AnyOfOrNone(all) { virtualModifier= LevelThree; repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  interpret Any+AnyOf(all) { repeat= False; action= SetMods(modifiers=modMapMods,clearLocks); };\n"
    "  indicator \"Caps Lock\" { whichModState= locked; modifiers= Lock; };\n"
    "  indicator \"Num Lock\" { whichModState= locked; modifiers= NumLock; };\n"
    "};\n"
    "xkb_symbols \"pc+us+inet(evdev)\" {\n"
    "  name[group1]=\"English (US)\";\n"
    "  key <ESC>  { [ Escape ] };\n"
    "  key <AE01> { [ 1, exclam ] };       key <AE02> { [ 2, at ] };\n"
    "  key <AE03> { [ 3, numbersign ] };   key <AE04> { [ 4, dollar ] };\n"
    "  key <AE05> { [ 5, percent ] };      key <AE06> { [ 6, asciicircum ] };\n"
    "  key <AE07> { [ 7, ampersand ] };    key <AE08> { [ 8, asterisk ] };\n"
    "  key <AE09> { [ 9, parenleft ] };    key <AE10> { [ 0, parenright ] };\n"
    "  key <AE11> { [ minus, underscore ] }; key <AE12> { [ equal, plus ] };\n"
    "  key <BKSP> { [ BackSpace ] };       key <TAB>  { [ Tab, ISO_Left_Tab ] };\n"
    "  key <AD01> { [ q, Q ] }; key <AD02> { [ w, W ] }; key <AD03> { [ e, E ] };\n"
    "  key <AD04> { [ r, R ] }; key <AD05> { [ t, T ] }; key <AD06> { [ y, Y ] };\n"
    "  key <AD07> { [ u, U ] }; key <AD08> { [ i, I ] }; key <AD09> { [ o, O ] };\n"
    "  key <AD10> { [ p, P ] }; key <AD11> { [ bracketleft, braceleft ] };\n"
    "  key <AD12> { [ bracketright, braceright ] }; key <RTRN> { [ Return ] };\n"
    "  key <LCTL> { [ Control_L ] };\n"
    "  key <AC01> { [ a, A ] }; key <AC02> { [ s, S ] }; key <AC03> { [ d, D ] };\n"
    "  key <AC04> { [ f, F ] }; key <AC05> { [ g, G ] }; key <AC06> { [ h, H ] };\n"
    "  key <AC07> { [ j, J ] }; key <AC08> { [ k, K ] }; key <AC09> { [ l, L ] };\n"
    "  key <AC10> { [ semicolon, colon ] }; key <AC11> { [ apostrophe, quotedbl ] };\n"
    "  key <TLDE> { [ grave, asciitilde ] }; key <LFSH> { [ Shift_L ] };\n"
    "  key <BKSL> { [ backslash, bar ] };\n"
    "  key <AB01> { [ z, Z ] }; key <AB02> { [ x, X ] }; key <AB03> { [ c, C ] };\n"
    "  key <AB04> { [ v, V ] }; key <AB05> { [ b, B ] }; key <AB06> { [ n, N ] };\n"
    "  key <AB07> { [ m, M ] }; key <AB08> { [ comma, less ] };\n"
    "  key <AB09> { [ period, greater ] }; key <AB10> { [ slash, question ] };\n"
    "  key <RTSH> { [ Shift_R ] }; key <KPMU> { [ KP_Multiply ] };\n"
    "  key <LALT> { [ Alt_L ] }; key <SPCE> { [ space ] }; key <CAPS> { [ Caps_Lock ] };\n"
    "  key <FK01> { [ F1 ] };  key <FK02> { [ F2 ] };  key <FK03> { [ F3 ] };\n"
    "  key <FK04> { [ F4 ] };  key <FK05> { [ F5 ] };  key <FK06> { [ F6 ] };\n"
    "  key <FK07> { [ F7 ] };  key <FK08> { [ F8 ] };  key <FK09> { [ F9 ] };\n"
    "  key <FK10> { [ F10 ] }; key <FK11> { [ F11 ] }; key <FK12> { [ F12 ] };\n"
    "  key <NMLK> { [ Num_Lock ] }; key <SCLK> { [ Scroll_Lock ] };\n"
    "  key <KP7>  { type=\"KEYPAD\", [ KP_Home, KP_7 ] };\n"
    "  key <KP8>  { type=\"KEYPAD\", [ KP_Up, KP_8 ] };\n"
    "  key <KP9>  { type=\"KEYPAD\", [ KP_Prior, KP_9 ] };\n"
    "  key <KPSU> { [ KP_Subtract ] };\n"
    "  key <KP4>  { type=\"KEYPAD\", [ KP_Left, KP_4 ] };\n"
    "  key <KP5>  { type=\"KEYPAD\", [ KP_Begin, KP_5 ] };\n"
    "  key <KP6>  { type=\"KEYPAD\", [ KP_Right, KP_6 ] };\n"
    "  key <KPAD> { [ KP_Add ] };\n"
    "  key <KP1>  { type=\"KEYPAD\", [ KP_End, KP_1 ] };\n"
    "  key <KP2>  { type=\"KEYPAD\", [ KP_Down, KP_2 ] };\n"
    "  key <KP3>  { type=\"KEYPAD\", [ KP_Next, KP_3 ] };\n"
    "  key <KP0>  { type=\"KEYPAD\", [ KP_Insert, KP_0 ] };\n"
    "  key <KPDL> { type=\"KEYPAD\", [ KP_Delete, KP_Decimal ] };\n"
    "  key <LSGT> { [ less, greater ] };\n"
    "  key <KPEN> { [ KP_Enter ] }; key <RCTL> { [ Control_R ] };\n"
    "  key <KPDV> { [ KP_Divide ] }; key <PRSC> { [ Print ] };\n"
    "  key <RALT> { [ Alt_R ] }; key <HOME> { [ Home ] }; key <UP> { [ Up ] };\n"
    "  key <PGUP> { [ Prior ] }; key <LEFT> { [ Left ] }; key <RGHT> { [ Right ] };\n"
    "  key <END>  { [ End ] };   key <DOWN> { [ Down ] }; key <PGDN> { [ Next ] };\n"
    "  key <INS>  { [ Insert ] }; key <DELE> { [ Delete ] }; key <PAUS> { [ Pause ] };\n"
    "  key <LWIN> { [ Super_L ] }; key <RWIN> { [ Super_R ] }; key <COMP> { [ Menu ] };\n"
    "  modifier_map Shift   { <LFSH>, <RTSH> };\n"
    "  modifier_map Lock    { <CAPS> };\n"
    "  modifier_map Control { <LCTL>, <RCTL> };\n"
    "  modifier_map Mod1    { <LALT>, <RALT> };\n"
    "  modifier_map Mod2    { <NMLK> };\n"
    "  modifier_map Mod4    { <LWIN>, <RWIN> };\n"
    "};\n"
    "};\n";

typedef struct wl_cursor_cache_entry {
    bool     valid;
    uint64_t hash;
    int      w;
    int      h;
    int      hx;
    int      hy;
    bool     is_xrgb;
    uint64_t last_used;
    Cursor   cursor;
} wl_cursor_cache_entry_t;

struct wl_cursor_cache {
    Display                 *dpy;
    uint64_t                 tick;
    wl_cursor_cache_entry_t  entries[WL_CURSOR_CACHE_SLOTS];
};

static int64_t monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static bool display_str_is_safe(const char *s) {
    if (!s || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    if (strchr(s, ':') == NULL) {
        return false;
    }
    if (strlen(s) >= 512u) {
        return false;
    }
    return true;
}

static char *extract_host_xkb_keymap(const char *disp_str, size_t *out_len) {
    *out_len = 0;
    if (!display_str_is_safe(disp_str)) {
        return NULL;
    }

    char disp_buf[512];
    size_t dlen = strlen(disp_str);
    memcpy(disp_buf, disp_str, dlen + 1u);

    int pipefd[2] = { -1, -1 };
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        return NULL;
    }

    /* Guarantee pipe fds never alias stdio (0/1/2) before posix_spawn file actions. */
    for (int i = 0; i < 2; i++) {
        if (pipefd[i] <= STDERR_FILENO) {
            int moved = fcntl(pipefd[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (moved < 0) {
                close(pipefd[0]);
                close(pipefd[1]);
                return NULL;
            }
            close(pipefd[i]);
            pipefd[i] = moved;
        }
    }

    int rd_flags = fcntl(pipefd[0], F_GETFL);
    if (rd_flags < 0 || fcntl(pipefd[0], F_SETFL, rd_flags | O_NONBLOCK) != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    int sa_rc = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO,
                                                 "/dev/null", O_RDONLY, 0);
    if (sa_rc == 0) {
        sa_rc = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO,
                                                 "/dev/null", O_WRONLY, 0);
    }
    if (sa_rc == 0) {
        sa_rc = posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO);
    }
    if (sa_rc == 0) {
        sa_rc = posix_spawn_file_actions_addclose(&actions, pipefd[0]);
    }
    if (sa_rc == 0) {
        sa_rc = posix_spawn_file_actions_addclose(&actions, pipefd[1]);
    }
    if (sa_rc != 0) {
        posix_spawn_file_actions_destroy(&actions);
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    char arg0[] = "xkbcomp";
    char arg1[] = "-xkb";
    char arg3[] = "-";
    char *argv[] = { arg0, arg1, disp_buf, arg3, NULL };

    pid_t pid = -1;
    int spawn_rc = posix_spawnp(&pid, "xkbcomp", &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawn_rc != 0 || pid <= 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    close(pipefd[1]);

    size_t cap = WL_XKB_INIT_CAP;
    size_t len = 0;
    char *buf = (char *)malloc(cap + 1u);
    bool eof = false;
    bool io_err = (buf == NULL);
    bool overflow = false;

    int64_t deadline_ms = monotonic_ms() + WL_XKB_TIMEOUT_MS;
    while (!eof && !io_err && !overflow) {
        int64_t rem_ms = deadline_ms - monotonic_ms();
        if (rem_ms <= 0) {
            io_err = true;
            break;
        }

        struct pollfd pfd;
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        pfd.revents = 0;

        int prc = poll(&pfd, 1, (int)rem_ms);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_err = true;
            break;
        }
        if (prc == 0) {
            io_err = true;
            break;
        }

        for (;;) {
            if (len == WL_XKB_MAX_BYTES) {
                char extra = 0;
                ssize_t r = read(pipefd[0], &extra, 1);
                if (r == 0) {
                    eof = true;
                } else if (r > 0) {
                    overflow = true;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    io_err = true;
                }
                break;
            }

            if (len == cap) {
                size_t new_cap = cap * 2u;
                if (new_cap > WL_XKB_MAX_BYTES) {
                    new_cap = WL_XKB_MAX_BYTES;
                }
                char *nb = (char *)realloc(buf, new_cap + 1u);
                if (!nb) {
                    io_err = true;
                    break;
                }
                buf = nb;
                cap = new_cap;
            }

            ssize_t r = read(pipefd[0], buf + len, cap - len);
            if (r > 0) {
                len += (size_t)r;
            } else if (r == 0) {
                eof = true;
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                io_err = true;
                break;
            }
        }
    }

    close(pipefd[0]);

    int status = 0;
    pid_t wrc = -1;
    if (!eof || io_err || overflow) {
        (void)kill(pid, SIGKILL);
        do {
            wrc = waitpid(pid, &status, 0);
        } while (wrc < 0 && errno == EINTR);
    } else {
        int64_t wait_deadline = monotonic_ms() + WL_XKB_REAP_GRACE_MS;
        for (;;) {
            wrc = waitpid(pid, &status, WNOHANG);
            if (wrc != 0) {
                if (wrc < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (monotonic_ms() >= wait_deadline) {
                (void)kill(pid, SIGKILL);
                do {
                    wrc = waitpid(pid, &status, 0);
                } while (wrc < 0 && errno == EINTR);
                break;
            }
            struct timespec ts = { 0, 5000000L };
            (void)nanosleep(&ts, NULL);
        }
    }

    bool child_ok = (wrc == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);

    if (!eof || io_err || overflow || !child_ok || !buf || len < WL_XKB_MIN_BYTES) {
        free(buf);
        return NULL;
    }

    if (memchr(buf, '\0', len) != NULL) {
        free(buf);
        return NULL;
    }

    buf[len] = '\0';
    if (strstr(buf, "xkb_keymap") == NULL) {
        free(buf);
        return NULL;
    }

    *out_len = len;
    return buf;
}

bool wl_xkb_build_keymap_memfd(Display *dpy, int *out_fd, uint32_t *out_size) {
    if (out_fd) {
        *out_fd = -1;
    }
    if (out_size) {
        *out_size = 0;
    }
    if (!out_fd || !out_size) {
        errno = EINVAL;
        return false;
    }

    const char *disp_str = NULL;
    if (dpy) {
        disp_str = DisplayString(dpy);
    }
    if (!disp_str || disp_str[0] == '\0') {
        disp_str = getenv("DISPLAY");
    }
    if (!disp_str || disp_str[0] == '\0') {
        disp_str = ":0";
    }

    size_t payload_len = 0;
    char *xkb_buf = extract_host_xkb_keymap(disp_str, &payload_len);
    const char *payload = xkb_buf;
    if (!payload) {
        payload = k_fallback_us_evdev_keymap;
        payload_len = sizeof(k_fallback_us_evdev_keymap) - 1u;
    }

    /* Wayland WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 requires NUL termination included in size. */
    size_t total_size = payload_len + 1u;

    int fd = memfd_create("win98-xkb-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    bool can_seal = true;
    if (fd < 0 && (errno == EINVAL || errno == EPERM)) {
        fd = memfd_create("win98-xkb-keymap", MFD_CLOEXEC);
        can_seal = false;
    }
    if (fd < 0) {
        free(xkb_buf);
        return false;
    }

    size_t off = 0;
    while (off < total_size) {
        ssize_t w = write(fd, payload + off, total_size - off);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved_errno = errno;
            close(fd);
            free(xkb_buf);
            errno = saved_errno;
            return false;
        }
        if (w == 0) {
            close(fd);
            free(xkb_buf);
            errno = EIO;
            return false;
        }
        off += (size_t)w;
    }

    free(xkb_buf);

    if (lseek(fd, 0, SEEK_SET) != 0) {
        int saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return false;
    }

    if (can_seal) {
        (void)fcntl(fd, F_ADD_SEALS,
                    F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    }

    *out_fd = fd;
    *out_size = (uint32_t)total_size;
    return true;
}

bool wl_xkb_query_mods(Display *dpy, uint32_t *depressed, uint32_t *latched,
                       uint32_t *locked, uint32_t *group) {
    if (!dpy) {
        return false;
    }

    XkbStateRec st;
    memset(&st, 0, sizeof(st));
    if (XkbGetState(dpy, XkbUseCoreKbd, &st) != Success) {
        return false;
    }

    if (depressed) {
        *depressed = (uint32_t)st.base_mods;
    }
    if (latched) {
        *latched = (uint32_t)st.latched_mods;
    }
    if (locked) {
        *locked = (uint32_t)st.locked_mods;
    }
    if (group) {
        *group = (uint32_t)st.group;
    }
    return true;
}

int wl_xkb_select_state_events(Display *dpy) {
    if (!dpy) {
        return -1;
    }

    int op = 0;
    int ev_base = -1;
    int err_base = 0;
    int maj = XkbMajorVersion;
    int min = XkbMinorVersion;

    if (!XkbQueryExtension(dpy, &op, &ev_base, &err_base, &maj, &min)) {
        return -1;
    }
    if (!XkbSelectEvents(dpy, XkbUseCoreKbd,
                         XkbStateNotifyMask, XkbStateNotifyMask)) {
        return -1;
    }
    return (ev_base >= 0) ? ev_base : -1;
}

static inline uint64_t fnv1a_feed_u32_le(uint64_t hval, uint32_t v) {
    hval ^= (uint64_t)(v & 0xFFu);
    hval *= FNV1A_64_PRIME;
    hval ^= (uint64_t)((v >> 8) & 0xFFu);
    hval *= FNV1A_64_PRIME;
    hval ^= (uint64_t)((v >> 16) & 0xFFu);
    hval *= FNV1A_64_PRIME;
    hval ^= (uint64_t)((v >> 24) & 0xFFu);
    hval *= FNV1A_64_PRIME;
    return hval;
}

static uint64_t fnv1a_hash_pixels(const uint32_t *pixels, int w, int h,
                                  int stride_bytes, bool is_xrgb) {
    uint64_t hval = FNV1A_64_OFFSET_BASIS;
    const uint8_t *base = (const uint8_t *)pixels;
    const uint32_t alpha_or = is_xrgb ? 0xFF000000u : 0u;

    for (int y = 0; y < h; y++) {
        const uint8_t *row = base + (size_t)y * (size_t)stride_bytes;
        for (int x = 0; x < w; x++) {
            uint32_t px = 0;
            memcpy(&px, row + (size_t)x * 4u, sizeof(px));
            px |= alpha_or;
            hval = fnv1a_feed_u32_le(hval, px);
        }
    }
    return hval;
}

static Cursor create_xrender_cursor_from_pixels(Display *dpy, Window root,
                                                const uint8_t *src_base,
                                                int w, int h, int stride_bytes,
                                                int hx, int hy, bool is_xrgb) {
    XRenderPictFormat *fmt = XRenderFindStandardFormat(dpy, PictStandardARGB32);
    if (!fmt) {
        return None;
    }

    size_t buf_sz = (size_t)w * (size_t)h * 4u;
    uint32_t *buf = (uint32_t *)malloc(buf_sz);
    if (!buf) {
        return None;
    }

    /* Wayland ARGB8888 is premultiplied little-endian 0xAARRGGBB, matching PictStandardARGB32. */
    if (!is_xrgb && stride_bytes == w * 4) {
        memcpy(buf, src_base, buf_sz);
    } else {
        for (int y = 0; y < h; y++) {
            const uint8_t *row = src_base + (size_t)y * (size_t)stride_bytes;
            uint32_t *dst = buf + (size_t)y * (size_t)w;
            if (!is_xrgb) {
                memcpy(dst, row, (size_t)w * 4u);
            } else {
                for (int x = 0; x < w; x++) {
                    uint32_t px = 0;
                    memcpy(&px, row + (size_t)x * 4u, sizeof(px));
                    dst[x] = px | 0xFF000000u;
                }
            }
        }
    }

    XImage *xim = XCreateImage(dpy, NULL, 32, ZPixmap, 0, (char *)buf,
                               (unsigned int)w, (unsigned int)h, 32, w * 4);
    if (!xim) {
        free(buf);
        return None;
    }
    xim->byte_order = LSBFirst;
    xim->bitmap_bit_order = LSBFirst;

    if (root == None) {
        root = DefaultRootWindow(dpy);
    }
    Pixmap pm = XCreatePixmap(dpy, root, (unsigned int)w, (unsigned int)h, 32);
    if (pm == None) {
        xim->data = NULL;
        XDestroyImage(xim);
        free(buf);
        return None;
    }

    GC gc = XCreateGC(dpy, pm, 0, NULL);
    if (!gc) {
        XFreePixmap(dpy, pm);
        xim->data = NULL;
        XDestroyImage(xim);
        free(buf);
        return None;
    }

    XPutImage(dpy, pm, gc, xim, 0, 0, 0, 0, (unsigned int)w, (unsigned int)h);

    xim->data = NULL;
    XDestroyImage(xim);
    free(buf);
    XFreeGC(dpy, gc);

    Picture pic = XRenderCreatePicture(dpy, pm, fmt, 0, NULL);
    Cursor cur = None;
    if (pic != None) {
        cur = XRenderCreateCursor(dpy, pic, (unsigned int)hx, (unsigned int)hy);
        XRenderFreePicture(dpy, pic);
    }
    XFreePixmap(dpy, pm);

    return cur;
}

wl_cursor_cache_t *wl_cursor_cache_create(Display *dpy) {
    if (!dpy) {
        return NULL;
    }

    wl_cursor_cache_t *cache = (wl_cursor_cache_t *)calloc(1, sizeof(*cache));
    if (!cache) {
        return NULL;
    }

    cache->dpy = dpy;
    return cache;
}

void wl_cursor_cache_destroy(wl_cursor_cache_t *cache) {
    if (!cache) {
        return;
    }

    if (cache->dpy) {
        for (int i = 0; i < WL_CURSOR_CACHE_SLOTS; i++) {
            if (cache->entries[i].valid && cache->entries[i].cursor != None) {
                XFreeCursor(cache->dpy, cache->entries[i].cursor);
                cache->entries[i].cursor = None;
                cache->entries[i].valid = false;
            }
        }
    }

    free(cache);
}

Cursor wl_cursor_cache_get(wl_cursor_cache_t *cache, const uint32_t *pixels,
                           int w, int h, int stride_bytes, int hx, int hy, bool is_xrgb) {
    if (!cache || !cache->dpy || !pixels) {
        return None;
    }
    if (w <= 0 || h <= 0 || w > WL_CURSOR_MAX_DIM || h > WL_CURSOR_MAX_DIM) {
        return None;
    }
    if (stride_bytes < w * 4) {
        return None;
    }

    if (hx < 0) {
        hx = 0;
    } else if (hx >= w) {
        hx = w - 1;
    }
    if (hy < 0) {
        hy = 0;
    } else if (hy >= h) {
        hy = h - 1;
    }

    uint64_t hash = fnv1a_hash_pixels(pixels, w, h, stride_bytes, is_xrgb);

    /* O(1) fixed-size cache lookup with zero X11 calls on hit. */
    for (int i = 0; i < WL_CURSOR_CACHE_SLOTS; i++) {
        wl_cursor_cache_entry_t *e = &cache->entries[i];
        if (e->valid &&
            e->hash == hash &&
            e->w == w &&
            e->h == h &&
            e->hx == hx &&
            e->hy == hy &&
            e->is_xrgb == is_xrgb) {
            e->last_used = ++cache->tick;
            return e->cursor;
        }
    }

    Display *dpy = cache->dpy;
    Cursor cur = create_xrender_cursor_from_pixels(dpy, DefaultRootWindow(dpy),
                                                   (const uint8_t *)pixels,
                                                   w, h, stride_bytes, hx, hy, is_xrgb);
    if (cur == None) {
        return None;
    }

    /* Select an empty slot or evict the least-recently-used entry. */
    int slot = -1;
    int oldest_slot = 0;
    uint64_t oldest_tick = UINT64_MAX;

    for (int i = 0; i < WL_CURSOR_CACHE_SLOTS; i++) {
        if (!cache->entries[i].valid) {
            slot = i;
            break;
        }
        if (cache->entries[i].last_used < oldest_tick) {
            oldest_tick = cache->entries[i].last_used;
            oldest_slot = i;
        }
    }

    if (slot < 0) {
        slot = oldest_slot;
        if (cache->entries[slot].cursor != None) {
            XFreeCursor(dpy, cache->entries[slot].cursor);
        }
    }

    wl_cursor_cache_entry_t *e = &cache->entries[slot];
    e->valid     = true;
    e->hash      = hash;
    e->w         = w;
    e->h         = h;
    e->hx        = hx;
    e->hy        = hy;
    e->is_xrgb   = is_xrgb;
    e->last_used = ++cache->tick;
    e->cursor    = cur;

    return cur;
}

Cursor wl_cursor_create_xrender_argb(Display *dpy, Window root,
                                     const uint32_t *argb, int w, int h, int hx, int hy) {
    if (!dpy || !argb) {
        return None;
    }
    if (w <= 0 || h <= 0 || w > WL_CURSOR_MAX_DIM || h > WL_CURSOR_MAX_DIM) {
        return None;
    }

    if (hx < 0) {
        hx = 0;
    } else if (hx >= w) {
        hx = w - 1;
    }
    if (hy < 0) {
        hy = 0;
    } else if (hy >= h) {
        hy = h - 1;
    }

    return create_xrender_cursor_from_pixels(dpy, root, (const uint8_t *)argb,
                                             w, h, w * 4, hx, hy, false);
}

/* ============================================================================
 * Standard Linux Cursor Classifier (libXcursor Themes + X11 Core "cursor" Font)
 * ============================================================================ */

#define WL_STD_CUR_INIT_CAP   4096u
#define WL_STD_CUR_MAX_DIM    128

typedef struct wl_std_cur_slot {
    uint64_t hash;
    int8_t   shape; /* -1 = empty, >= 0 = WL_CUR_SHAPE_* */
} wl_std_cur_slot_t;

typedef struct wl_std_cur_table {
    wl_std_cur_slot_t *slots;
    size_t             capacity; /* always power of 2 */
    size_t             count;
} wl_std_cur_table_t;

struct wl_cursor_std_classifier {
    wl_std_cur_table_t exact;       /* Primary: FNV-1a(w, h, hx, hy, premul_argb) */
    wl_std_cur_table_t pixels_only; /* Secondary fallback: FNV-1a(w, h, premul_argb) */
};

/* Standard Xcursor ABI definitions (avoiding hard compile-time libXcursor-dev dependency). */
typedef unsigned int wl_xcursor_uint_t;

typedef struct wl_xcursor_image {
    wl_xcursor_uint_t  version;
    wl_xcursor_uint_t  size;
    wl_xcursor_uint_t  width;
    wl_xcursor_uint_t  height;
    wl_xcursor_uint_t  xhot;
    wl_xcursor_uint_t  yhot;
    wl_xcursor_uint_t  delay;
    wl_xcursor_uint_t *pixels;
} wl_xcursor_image_t;

typedef struct wl_xcursor_images {
    int                  nimage;
    wl_xcursor_image_t **images;
    char                *name;
} wl_xcursor_images_t;

typedef char *(*wl_xcursor_get_theme_fn)(Display *dpy);
typedef int (*wl_xcursor_get_default_size_fn)(Display *dpy);
typedef wl_xcursor_images_t *(*wl_xcursor_library_load_images_fn)(const char *file,
                                                                  const char *theme,
                                                                  int size);
typedef void (*wl_xcursor_images_destroy_fn)(wl_xcursor_images_t *images);

static uint64_t hash_cursor_argb_fnv1a(const uint8_t *rgba,
                                       int w, int h, int stride,
                                       int hx, int hy, bool is_xrgb,
                                       bool *out_all_transparent) {
    uint64_t hval = FNV1A_64_OFFSET_BASIS;
    hval = fnv1a_feed_u32_le(hval, (uint32_t)w);
    hval = fnv1a_feed_u32_le(hval, (uint32_t)h);
    hval = fnv1a_feed_u32_le(hval, (uint32_t)hx);
    hval = fnv1a_feed_u32_le(hval, (uint32_t)hy);

    bool all_transparent = !is_xrgb;
    const uint32_t alpha_or = is_xrgb ? 0xFF000000u : 0u;

    for (int y = 0; y < h; y++) {
        const uint8_t *row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; x++) {
            uint32_t px = 0;
            memcpy(&px, row + (size_t)x * 4u, sizeof(px));
            px |= alpha_or;
            if (all_transparent && ((px >> 24) & 0xFFu) >= 16u) {
                all_transparent = false;
            }
            hval = fnv1a_feed_u32_le(hval, px);
        }
    }

    if (out_all_transparent) {
        *out_all_transparent = all_transparent;
    }
    return hval;
}

static uint64_t hash_cursor_pixels_only_fnv1a(const uint8_t *rgba,
                                              int w, int h, int stride,
                                              bool is_xrgb) {
    uint64_t hval = FNV1A_64_OFFSET_BASIS;
    hval = fnv1a_feed_u32_le(hval, (uint32_t)w);
    hval = fnv1a_feed_u32_le(hval, (uint32_t)h);

    const uint32_t alpha_or = is_xrgb ? 0xFF000000u : 0u;

    for (int y = 0; y < h; y++) {
        const uint8_t *row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; x++) {
            uint32_t px = 0;
            memcpy(&px, row + (size_t)x * 4u, sizeof(px));
            px |= alpha_or;
            hval = fnv1a_feed_u32_le(hval, px);
        }
    }

    return hval;
}

static bool std_table_grow(wl_std_cur_table_t *tbl) {
    size_t new_cap = (tbl->capacity == 0) ? WL_STD_CUR_INIT_CAP : (tbl->capacity * 2u);
    wl_std_cur_slot_t *new_slots = (wl_std_cur_slot_t *)malloc(new_cap * sizeof(*new_slots));
    if (!new_slots) {
        return false;
    }

    for (size_t i = 0; i < new_cap; i++) {
        new_slots[i].hash = 0;
        new_slots[i].shape = -1;
    }

    size_t mask = new_cap - 1u;
    for (size_t i = 0; i < tbl->capacity; i++) {
        if (tbl->slots[i].shape < 0) {
            continue;
        }
        size_t pos = (size_t)(tbl->slots[i].hash & mask);
        while (new_slots[pos].shape >= 0) {
            pos = (pos + 1u) & mask;
        }
        new_slots[pos] = tbl->slots[i];
    }

    free(tbl->slots);
    tbl->slots = new_slots;
    tbl->capacity = new_cap;
    return true;
}

static bool std_table_insert(wl_std_cur_table_t *tbl, uint64_t hash, int shape) {
    if (tbl->capacity == 0 || (tbl->count + 1u) * 4u >= tbl->capacity * 3u) {
        if (!std_table_grow(tbl)) {
            return false;
        }
    }

    size_t mask = tbl->capacity - 1u;
    size_t pos = (size_t)(hash & mask);
    while (tbl->slots[pos].shape >= 0) {
        if (tbl->slots[pos].hash == hash) {
            /* Deduplicate: preserve first canonical shape for identical hash. */
            return true;
        }
        pos = (pos + 1u) & mask;
    }

    tbl->slots[pos].hash = hash;
    tbl->slots[pos].shape = (int8_t)shape;
    tbl->count++;
    return true;
}

static int std_table_lookup(const wl_std_cur_table_t *tbl, uint64_t hash) {
    if (!tbl || !tbl->slots || tbl->capacity == 0) {
        return WL_CUR_SHAPE_CUSTOM;
    }

    size_t mask = tbl->capacity - 1u;
    size_t pos = (size_t)(hash & mask);
    while (tbl->slots[pos].shape >= 0) {
        if (tbl->slots[pos].hash == hash) {
            return (int)tbl->slots[pos].shape;
        }
        pos = (pos + 1u) & mask;
    }
    return WL_CUR_SHAPE_CUSTOM;
}

static void std_classifier_insert_bitmap(wl_cursor_std_classifier_t *cls,
                                         const uint8_t *rgba,
                                         int w, int h, int stride,
                                         int hx, int hy, int shape) {
    uint64_t exact_hval = hash_cursor_argb_fnv1a(rgba, w, h, stride, hx, hy, false, NULL);
    (void)std_table_insert(&cls->exact, exact_hval, shape);
    uint64_t pix_hval = hash_cursor_pixels_only_fnv1a(rgba, w, h, stride, false);
    (void)std_table_insert(&cls->pixels_only, pix_hval, shape);
}

typedef struct wl_xcursor_name_map {
    const char *name;
    int         shape;
} wl_xcursor_name_map_t;

static const wl_xcursor_name_map_t k_xcursor_names[] = {
    /* ARROW */
    { "left_ptr",            WL_CUR_SHAPE_ARROW },
    { "default",             WL_CUR_SHAPE_ARROW },
    { "arrow",               WL_CUR_SHAPE_ARROW },
    { "top_left_arrow",      WL_CUR_SHAPE_ARROW },
    { "right_ptr",           WL_CUR_SHAPE_ARROW },
    { "context-menu",        WL_CUR_SHAPE_ARROW },
    { "help",                WL_CUR_SHAPE_ARROW },
    { "question_arrow",      WL_CUR_SHAPE_ARROW },
    { "copy",                WL_CUR_SHAPE_ARROW },
    { "dnd-ask",             WL_CUR_SHAPE_ARROW },
    { "dnd-copy",            WL_CUR_SHAPE_ARROW },
    { "X_cursor",            WL_CUR_SHAPE_ARROW },
    { "zoom-in",             WL_CUR_SHAPE_ARROW },
    { "zoom-out",            WL_CUR_SHAPE_ARROW },
    /* IBEAM */
    { "xterm",               WL_CUR_SHAPE_IBEAM },
    { "text",                WL_CUR_SHAPE_IBEAM },
    { "ibeam",               WL_CUR_SHAPE_IBEAM },
    { "vertical-text",       WL_CUR_SHAPE_IBEAM },
    { "caret",               WL_CUR_SHAPE_IBEAM },
    /* HAND */
    { "hand2",               WL_CUR_SHAPE_HAND },
    { "hand1",               WL_CUR_SHAPE_HAND },
    { "hand",                WL_CUR_SHAPE_HAND },
    { "pointer",             WL_CUR_SHAPE_HAND },
    { "pointing_hand",       WL_CUR_SHAPE_HAND },
    { "grab",                WL_CUR_SHAPE_HAND },
    { "grabbing",            WL_CUR_SHAPE_HAND },
    { "openhand",            WL_CUR_SHAPE_HAND },
    { "closedhand",          WL_CUR_SHAPE_HAND },
    { "link",                WL_CUR_SHAPE_HAND },
    { "alias",               WL_CUR_SHAPE_HAND },
    { "dnd-link",            WL_CUR_SHAPE_HAND },
    /* WAIT */
    { "watch",               WL_CUR_SHAPE_WAIT },
    { "wait",                WL_CUR_SHAPE_WAIT },
    { "clock",               WL_CUR_SHAPE_WAIT },
    /* APPSTARTING */
    { "left_ptr_watch",      WL_CUR_SHAPE_APPSTARTING },
    { "progress",            WL_CUR_SHAPE_APPSTARTING },
    { "half-busy",           WL_CUR_SHAPE_APPSTARTING },
    /* CROSS */
    { "crosshair",           WL_CUR_SHAPE_CROSS },
    { "cross",               WL_CUR_SHAPE_CROSS },
    { "cross_reverse",       WL_CUR_SHAPE_CROSS },
    { "diamond_cross",       WL_CUR_SHAPE_CROSS },
    { "tcross",              WL_CUR_SHAPE_CROSS },
    { "cell",                WL_CUR_SHAPE_CROSS },
    { "plus",                WL_CUR_SHAPE_CROSS },
    /* NO */
    { "not-allowed",         WL_CUR_SHAPE_NO },
    { "no-drop",             WL_CUR_SHAPE_NO },
    { "crossed_circle",      WL_CUR_SHAPE_NO },
    { "forbidden",           WL_CUR_SHAPE_NO },
    { "dnd-none",            WL_CUR_SHAPE_NO },
    { "pirate",              WL_CUR_SHAPE_NO },
    { "circle",              WL_CUR_SHAPE_NO },
    /* SIZEWE */
    { "sb_h_double_arrow",   WL_CUR_SHAPE_SIZEWE },
    { "ew-resize",           WL_CUR_SHAPE_SIZEWE },
    { "col-resize",          WL_CUR_SHAPE_SIZEWE },
    { "e-resize",            WL_CUR_SHAPE_SIZEWE },
    { "w-resize",            WL_CUR_SHAPE_SIZEWE },
    { "left_side",           WL_CUR_SHAPE_SIZEWE },
    { "right_side",          WL_CUR_SHAPE_SIZEWE },
    { "size_hor",            WL_CUR_SHAPE_SIZEWE },
    { "h_double_arrow",      WL_CUR_SHAPE_SIZEWE },
    { "split_h",             WL_CUR_SHAPE_SIZEWE },
    /* SIZENS */
    { "sb_v_double_arrow",   WL_CUR_SHAPE_SIZENS },
    { "ns-resize",           WL_CUR_SHAPE_SIZENS },
    { "row-resize",          WL_CUR_SHAPE_SIZENS },
    { "n-resize",            WL_CUR_SHAPE_SIZENS },
    { "s-resize",            WL_CUR_SHAPE_SIZENS },
    { "top_side",            WL_CUR_SHAPE_SIZENS },
    { "bottom_side",         WL_CUR_SHAPE_SIZENS },
    { "size_ver",            WL_CUR_SHAPE_SIZENS },
    { "v_double_arrow",      WL_CUR_SHAPE_SIZENS },
    { "split_v",             WL_CUR_SHAPE_SIZENS },
    /* SIZENWSE */
    { "nwse-resize",         WL_CUR_SHAPE_SIZENWSE },
    { "bd_double_arrow",     WL_CUR_SHAPE_SIZENWSE },
    { "nw-resize",           WL_CUR_SHAPE_SIZENWSE },
    { "se-resize",           WL_CUR_SHAPE_SIZENWSE },
    { "top_left_corner",     WL_CUR_SHAPE_SIZENWSE },
    { "bottom_right_corner", WL_CUR_SHAPE_SIZENWSE },
    { "size_fdiag",          WL_CUR_SHAPE_SIZENWSE },
    { "fdiag",               WL_CUR_SHAPE_SIZENWSE },
    /* SIZENESW */
    { "nesw-resize",         WL_CUR_SHAPE_SIZENESW },
    { "fd_double_arrow",     WL_CUR_SHAPE_SIZENESW },
    { "ne-resize",           WL_CUR_SHAPE_SIZENESW },
    { "sw-resize",           WL_CUR_SHAPE_SIZENESW },
    { "top_right_corner",    WL_CUR_SHAPE_SIZENESW },
    { "bottom_left_corner",  WL_CUR_SHAPE_SIZENESW },
    { "size_bdiag",          WL_CUR_SHAPE_SIZENESW },
    { "bdiag",               WL_CUR_SHAPE_SIZENESW },
    /* SIZEALL */
    { "fleur",               WL_CUR_SHAPE_SIZEALL },
    { "move",                WL_CUR_SHAPE_SIZEALL },
    { "all-scroll",          WL_CUR_SHAPE_SIZEALL },
    { "all-resize",          WL_CUR_SHAPE_SIZEALL },
    { "size_all",            WL_CUR_SHAPE_SIZEALL },
    { "dnd-move",            WL_CUR_SHAPE_SIZEALL },
};

static void load_xcursor_themes(wl_cursor_std_classifier_t *cls, Display *dpy) {
    /* XcursorGetTheme/XcursorGetDefaultSize register an XESetCloseDisplay(dpy, ...)
     * callback inside libXcursor.so.1; RTLD_NODELETE prevents dlclose() from unmapping
     * that callback before XCloseDisplay(dpy) runs (preventing shutdown SIGSEGV & LSan leak). */
    int dl_flags = RTLD_LAZY | RTLD_LOCAL;
#ifdef RTLD_NODELETE
    if (dpy) {
        dl_flags |= RTLD_NODELETE;
    }
#endif
    void *lib = dlopen("libXcursor.so.1", dl_flags);
    if (!lib) {
        lib = dlopen("libXcursor.so", dl_flags);
    }
    if (!lib) {
        return;
    }

    wl_xcursor_get_theme_fn fn_get_theme = NULL;
    wl_xcursor_get_default_size_fn fn_get_def_sz = NULL;
    wl_xcursor_library_load_images_fn fn_load_imgs = NULL;
    wl_xcursor_images_destroy_fn fn_destroy_imgs = NULL;

    void *sym = dlsym(lib, "XcursorGetTheme");
    memcpy(&fn_get_theme, &sym, sizeof(fn_get_theme));
    sym = dlsym(lib, "XcursorGetDefaultSize");
    memcpy(&fn_get_def_sz, &sym, sizeof(fn_get_def_sz));
    sym = dlsym(lib, "XcursorLibraryLoadImages");
    memcpy(&fn_load_imgs, &sym, sizeof(fn_load_imgs));
    sym = dlsym(lib, "XcursorImagesDestroy");
    memcpy(&fn_destroy_imgs, &sym, sizeof(fn_destroy_imgs));

    if (!fn_load_imgs || !fn_destroy_imgs) {
        dlclose(lib);
        return;
    }

    char active_theme_buf[128];
    active_theme_buf[0] = '\0';
    int def_sz = 24;
    if (dpy) {
        if (fn_get_theme) {
            const char *t = fn_get_theme(dpy);
            if (t && t[0] != '\0') {
                size_t tlen = strlen(t);
                if (tlen >= sizeof(active_theme_buf)) {
                    tlen = sizeof(active_theme_buf) - 1u;
                }
                memcpy(active_theme_buf, t, tlen);
                active_theme_buf[tlen] = '\0';
            }
        }
        if (fn_get_def_sz) {
            int s = fn_get_def_sz(dpy);
            if (s > 0 && s <= WL_STD_CUR_MAX_DIM) {
                def_sz = s;
            }
        }
    }

    const char *themes[3];
    int nthemes = 0;
    if (active_theme_buf[0] != '\0') {
        themes[nthemes++] = active_theme_buf;
    }
    const char *fallback_themes[2] = { "Adwaita", "default" };
    for (int i = 0; i < 2; i++) {
        bool dup = false;
        for (int j = 0; j < nthemes; j++) {
            if (strcmp(themes[j], fallback_themes[i]) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            themes[nthemes++] = fallback_themes[i];
        }
    }

    int raw_sizes[10] = { def_sz, 16, 20, 22, 24, 28, 32, 36, 48, 64 };
    int sizes[10];
    int nsizes = 0;
    for (int i = 0; i < 10; i++) {
        if (raw_sizes[i] <= 0 || raw_sizes[i] > WL_STD_CUR_MAX_DIM) {
            continue;
        }
        bool dup = false;
        for (int j = 0; j < nsizes; j++) {
            if (sizes[j] == raw_sizes[i]) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            sizes[nsizes++] = raw_sizes[i];
        }
    }

    size_t nnames = sizeof(k_xcursor_names) / sizeof(k_xcursor_names[0]);
    for (int ti = 0; ti < nthemes; ti++) {
        for (int si = 0; si < nsizes; si++) {
            for (size_t ni = 0; ni < nnames; ni++) {
                wl_xcursor_images_t *imgs = fn_load_imgs(k_xcursor_names[ni].name,
                                                         themes[ti], sizes[si]);
                if (!imgs) {
                    continue;
                }
                for (int k = 0; k < imgs->nimage; k++) {
                    const wl_xcursor_image_t *img = imgs->images ? imgs->images[k] : NULL;
                    if (!img || !img->pixels) {
                        continue;
                    }
                    if (img->width == 0 || img->height == 0 ||
                        img->width > WL_STD_CUR_MAX_DIM || img->height > WL_STD_CUR_MAX_DIM) {
                        continue;
                    }
                    int iw = (int)img->width;
                    int ih = (int)img->height;
                    int ihx = (int)img->xhot;
                    int ihy = (int)img->yhot;
                    std_classifier_insert_bitmap(cls, (const uint8_t *)img->pixels,
                                                 iw, ih, iw * 4, ihx, ihy,
                                                 k_xcursor_names[ni].shape);
                }
                fn_destroy_imgs(imgs);
            }
        }
    }

    dlclose(lib);
}

typedef struct wl_core_glyph_map {
    unsigned int glyph;
    unsigned int mask;
    int          shape;
} wl_core_glyph_map_t;

static const wl_core_glyph_map_t k_core_cursor_glyphs[] = {
    /* ARROW */
    { XC_left_ptr,            XC_left_ptr + 1,            WL_CUR_SHAPE_ARROW },
    { XC_X_cursor,            XC_X_cursor + 1,            WL_CUR_SHAPE_ARROW },
    { XC_arrow,               XC_arrow + 1,               WL_CUR_SHAPE_ARROW },
    { XC_top_left_arrow,      XC_top_left_arrow + 1,      WL_CUR_SHAPE_ARROW },
    { XC_right_ptr,           XC_right_ptr + 1,           WL_CUR_SHAPE_ARROW },
    { XC_center_ptr,          XC_center_ptr + 1,          WL_CUR_SHAPE_ARROW },
    { XC_draft_large,         XC_draft_large + 1,         WL_CUR_SHAPE_ARROW },
    { XC_draft_small,         XC_draft_small + 1,         WL_CUR_SHAPE_ARROW },
    { XC_question_arrow,      XC_question_arrow + 1,      WL_CUR_SHAPE_ARROW },
    /* IBEAM */
    { XC_xterm,               XC_xterm + 1,               WL_CUR_SHAPE_IBEAM },
    /* HAND */
    { XC_hand1,               XC_hand1 + 1,               WL_CUR_SHAPE_HAND },
    { XC_hand2,               XC_hand2 + 1,               WL_CUR_SHAPE_HAND },
    /* WAIT */
    { XC_watch,               XC_watch + 1,               WL_CUR_SHAPE_WAIT },
    { XC_clock,               XC_clock + 1,               WL_CUR_SHAPE_WAIT },
    /* CROSS */
    { XC_crosshair,           XC_crosshair + 1,           WL_CUR_SHAPE_CROSS },
    { XC_cross,               XC_cross + 1,               WL_CUR_SHAPE_CROSS },
    { XC_tcross,              XC_tcross + 1,              WL_CUR_SHAPE_CROSS },
    { XC_diamond_cross,       XC_diamond_cross + 1,       WL_CUR_SHAPE_CROSS },
    { XC_cross_reverse,       XC_cross_reverse + 1,       WL_CUR_SHAPE_CROSS },
    { XC_iron_cross,          XC_iron_cross + 1,          WL_CUR_SHAPE_CROSS },
    { XC_plus,                XC_plus + 1,                WL_CUR_SHAPE_CROSS },
    /* NO */
    { XC_pirate,              XC_pirate + 1,              WL_CUR_SHAPE_NO },
    { XC_circle,              XC_circle + 1,              WL_CUR_SHAPE_NO },
    /* SIZEWE */
    { XC_sb_h_double_arrow,   XC_sb_h_double_arrow + 1,   WL_CUR_SHAPE_SIZEWE },
    { XC_left_side,           XC_left_side + 1,           WL_CUR_SHAPE_SIZEWE },
    { XC_right_side,          XC_right_side + 1,          WL_CUR_SHAPE_SIZEWE },
    { XC_left_tee,            XC_left_tee + 1,            WL_CUR_SHAPE_SIZEWE },
    { XC_right_tee,           XC_right_tee + 1,           WL_CUR_SHAPE_SIZEWE },
    { XC_sb_left_arrow,       XC_sb_left_arrow + 1,       WL_CUR_SHAPE_SIZEWE },
    { XC_sb_right_arrow,      XC_sb_right_arrow + 1,      WL_CUR_SHAPE_SIZEWE },
    /* SIZENS */
    { XC_sb_v_double_arrow,   XC_sb_v_double_arrow + 1,   WL_CUR_SHAPE_SIZENS },
    { XC_top_side,            XC_top_side + 1,            WL_CUR_SHAPE_SIZENS },
    { XC_bottom_side,         XC_bottom_side + 1,         WL_CUR_SHAPE_SIZENS },
    { XC_top_tee,             XC_top_tee + 1,             WL_CUR_SHAPE_SIZENS },
    { XC_bottom_tee,          XC_bottom_tee + 1,          WL_CUR_SHAPE_SIZENS },
    { XC_double_arrow,        XC_double_arrow + 1,        WL_CUR_SHAPE_SIZENS },
    { XC_sb_up_arrow,         XC_sb_up_arrow + 1,         WL_CUR_SHAPE_SIZENS },
    { XC_sb_down_arrow,       XC_sb_down_arrow + 1,       WL_CUR_SHAPE_SIZENS },
    { XC_based_arrow_up,      XC_based_arrow_up + 1,      WL_CUR_SHAPE_SIZENS },
    { XC_based_arrow_down,    XC_based_arrow_down + 1,    WL_CUR_SHAPE_SIZENS },
    /* SIZENWSE */
    { XC_top_left_corner,     XC_top_left_corner + 1,     WL_CUR_SHAPE_SIZENWSE },
    { XC_bottom_right_corner, XC_bottom_right_corner + 1, WL_CUR_SHAPE_SIZENWSE },
    { XC_ul_angle,            XC_ul_angle + 1,            WL_CUR_SHAPE_SIZENWSE },
    { XC_lr_angle,            XC_lr_angle + 1,            WL_CUR_SHAPE_SIZENWSE },
    /* SIZENESW */
    { XC_top_right_corner,    XC_top_right_corner + 1,    WL_CUR_SHAPE_SIZENESW },
    { XC_bottom_left_corner,  XC_bottom_left_corner + 1,  WL_CUR_SHAPE_SIZENESW },
    { XC_ur_angle,            XC_ur_angle + 1,            WL_CUR_SHAPE_SIZENESW },
    { XC_ll_angle,            XC_ll_angle + 1,            WL_CUR_SHAPE_SIZENESW },
    /* SIZEALL */
    { XC_fleur,               XC_fleur + 1,               WL_CUR_SHAPE_SIZEALL },
    { XC_sizing,              XC_sizing + 1,              WL_CUR_SHAPE_SIZEALL },
};

/* Matches Xserver dix/glyphcurs.c CursorMetricsFromGlyph() bit-for-bit. */
static void cursor_metrics_from_char(const XCharStruct *cs,
                                     int *out_w, int *out_h,
                                     int *out_xhot, int *out_yhot) {
    int width = (int)cs->rbearing - (int)cs->lbearing;
    int height = (int)cs->descent + (int)cs->ascent;
    int xhot = 0;
    int yhot = 0;

    if (cs->lbearing > 0) {
        width += (int)cs->lbearing;
        xhot = 0;
    } else {
        xhot = -(int)cs->lbearing;
        if (cs->rbearing < 0) {
            width -= (int)cs->rbearing;
        }
    }

    if (cs->ascent < 0) {
        height -= (int)cs->ascent;
        yhot = 0;
    } else {
        yhot = (int)cs->ascent;
        if (cs->descent < 0) {
            height -= (int)cs->descent;
        }
    }

    *out_w = width;
    *out_h = height;
    *out_xhot = (xhot < 0) ? 0 : xhot;
    *out_yhot = (yhot < 0) ? 0 : yhot;
}

static void load_x11_core_cursor_font(wl_cursor_std_classifier_t *cls, Display *dpy) {
    if (!dpy) {
        return;
    }

    XFontStruct *fs = XLoadQueryFont(dpy, "cursor");
    if (!fs) {
        return;
    }
    if (!fs->per_char || fs->min_byte1 != 0 || fs->max_byte1 != 0) {
        XFreeFont(dpy, fs);
        return;
    }

    uint32_t *argb = (uint32_t *)malloc((size_t)WL_STD_CUR_MAX_DIM *
                                        (size_t)WL_STD_CUR_MAX_DIM * sizeof(uint32_t));
    if (!argb) {
        XFreeFont(dpy, fs);
        return;
    }

    Window root = DefaultRootWindow(dpy);
    unsigned int minc = fs->min_char_or_byte2;
    unsigned int maxc = fs->max_char_or_byte2;
    size_t nglyphs = sizeof(k_core_cursor_glyphs) / sizeof(k_core_cursor_glyphs[0]);

    for (size_t i = 0; i < nglyphs; i++) {
        unsigned int src_ch = k_core_cursor_glyphs[i].glyph;
        unsigned int msk_ch = k_core_cursor_glyphs[i].mask;
        if (src_ch < minc || src_ch > maxc || msk_ch < minc || msk_ch > maxc) {
            continue;
        }

        /* Xserver dix/cursor.c AllocGlyphCursor() uses mask glyph metrics for both bitmaps. */
        const XCharStruct *cs_m = &fs->per_char[msk_ch - minc];
        int w = 0;
        int h = 0;
        int xhot = 0;
        int yhot = 0;
        cursor_metrics_from_char(cs_m, &w, &h, &xhot, &yhot);

        if (w <= 0 || h <= 0 || w > WL_STD_CUR_MAX_DIM || h > WL_STD_CUR_MAX_DIM) {
            continue;
        }

        Pixmap pm = XCreatePixmap(dpy, root, (unsigned int)w, (unsigned int)h, 1);
        if (pm == None) {
            continue;
        }

        GC gc = XCreateGC(dpy, pm, 0, NULL);
        if (!gc) {
            XFreePixmap(dpy, pm);
            continue;
        }

        XSetFont(dpy, gc, fs->fid);
        XSetFunction(dpy, gc, GXcopy);

        /* Render source glyph bitmap */
        XSetForeground(dpy, gc, 0);
        XFillRectangle(dpy, pm, gc, 0, 0, (unsigned int)w, (unsigned int)h);
        XSetForeground(dpy, gc, 1);
        char s_byte = (char)(unsigned char)src_ch;
        XDrawString(dpy, pm, gc, xhot, yhot, &s_byte, 1);
        XImage *img_src = XGetImage(dpy, pm, 0, 0, (unsigned int)w, (unsigned int)h,
                                    1, XYPixmap);

        /* Render mask glyph bitmap */
        XSetForeground(dpy, gc, 0);
        XFillRectangle(dpy, pm, gc, 0, 0, (unsigned int)w, (unsigned int)h);
        XSetForeground(dpy, gc, 1);
        char m_byte = (char)(unsigned char)msk_ch;
        XDrawString(dpy, pm, gc, xhot, yhot, &m_byte, 1);
        XImage *img_msk = XGetImage(dpy, pm, 0, 0, (unsigned int)w, (unsigned int)h,
                                    1, XYPixmap);

        XFreeGC(dpy, gc);
        XFreePixmap(dpy, pm);

        if (img_src && img_msk) {
            /* Expand via Xwayland expand_source_and_mask() for both black-on-white & white-on-black. */
            for (int pal = 0; pal < 2; pal++) {
                uint32_t fg = (pal == 0) ? 0xFF000000u : 0xFFFFFFFFu;
                uint32_t bg = (pal == 0) ? 0xFFFFFFFFu : 0xFF000000u;
                for (int y = 0; y < h; y++) {
                    uint32_t *dst = argb + (size_t)y * (size_t)w;
                    for (int x = 0; x < w; x++) {
                        unsigned long sb = XGetPixel(img_src, x, y);
                        unsigned long mb = XGetPixel(img_msk, x, y);
                        dst[x] = mb ? (sb ? fg : bg) : 0x00000000u;
                    }
                }
                std_classifier_insert_bitmap(cls, (const uint8_t *)argb,
                                             w, h, w * 4, xhot, yhot,
                                             k_core_cursor_glyphs[i].shape);
            }
        }

        if (img_src) {
            XDestroyImage(img_src);
        }
        if (img_msk) {
            XDestroyImage(img_msk);
        }
    }

    free(argb);
    XFreeFont(dpy, fs);
}

wl_cursor_std_classifier_t *wl_cursor_std_classifier_create(Display *dpy, int *out_count) {
    if (out_count) {
        *out_count = 0;
    }

    wl_cursor_std_classifier_t *cls = (wl_cursor_std_classifier_t *)calloc(1, sizeof(*cls));
    if (!cls) {
        return NULL;
    }

    if (!std_table_grow(&cls->exact) || !std_table_grow(&cls->pixels_only)) {
        free(cls->exact.slots);
        free(cls->pixels_only.slots);
        free(cls);
        return NULL;
    }

    load_xcursor_themes(cls, dpy);
    load_x11_core_cursor_font(cls, dpy);

    if (out_count) {
        *out_count = (int)cls->exact.count;
    }
    return cls;
}

void wl_cursor_std_classifier_destroy(wl_cursor_std_classifier_t *cls) {
    if (!cls) {
        return;
    }
    free(cls->exact.slots);
    free(cls->pixels_only.slots);
    free(cls);
}

int wl_cursor_std_classify(const wl_cursor_std_classifier_t *cls,
                           const uint8_t *rgba,
                           int width, int height, int stride,
                           int hx, int hy, bool is_xrgb,
                           uint64_t *out_hash) {
    if (out_hash) {
        *out_hash = 0;
    }
    if (!rgba || width <= 0 || height <= 0 || stride < width * 4) {
        return WL_CUR_SHAPE_CUSTOM;
    }

    bool all_transparent = false;
    uint64_t hval = hash_cursor_argb_fnv1a(rgba, width, height, stride,
                                           hx, hy, is_xrgb, &all_transparent);
    if (out_hash) {
        *out_hash = hval;
    }

    /* Blank/fully-transparent ARGB cursor -> WL_CUR_SHAPE_NONE (12). */
    if (all_transparent) {
        return WL_CUR_SHAPE_NONE;
    }

    if (!cls) {
        return WL_CUR_SHAPE_CUSTOM;
    }

    /* 1. Primary exact lookup on (w, h, hx, hy, premul_argb). */
    int shape = std_table_lookup(&cls->exact, hval);
    if (shape >= 0) {
        return shape;
    }

    /* 2. Secondary pixel-only fallback on (w, h, premul_argb) without hotspot. */
    uint64_t pix_hval = hash_cursor_pixels_only_fnv1a(rgba, width, height, stride, is_xrgb);
    shape = std_table_lookup(&cls->pixels_only, pix_hval);
    if (shape >= 0) {
        return shape;
    }

    return WL_CUR_SHAPE_CUSTOM;
}
