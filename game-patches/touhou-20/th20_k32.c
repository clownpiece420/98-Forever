/*
 * th20_k32.c - Freestanding Win98 SE KERNEL32 Vista/Win7/UCRT compatibility shim
 *              for Touhou 20 ~ Fossilized Wonders (MSVC 2022) without KernelEx.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#ifndef LOAD_LIBRARY_SEARCH_MASK
#define LOAD_LIBRARY_SEARCH_MASK 0x00001F00u
#endif
#ifndef GET_MODULE_HANDLE_EX_FLAG_PIN
#define GET_MODULE_HANDLE_EX_FLAG_PIN                0x00000001u
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002u
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS       0x00000004u
#endif
#ifndef LOCALE_RETURN_NUMBER
#define LOCALE_RETURN_NUMBER 0x20000000u
#endif
#ifndef LCMAP_SORTKEY
#define LCMAP_SORTKEY 0x00000400u
#endif
#ifndef PF_XMMI_INSTRUCTIONS_AVAILABLE
#define PF_XMMI_INSTRUCTIONS_AVAILABLE   6u
#endif
#ifndef PF_XMMI64_INSTRUCTIONS_AVAILABLE
#define PF_XMMI64_INSTRUCTIONS_AVAILABLE 10u
#endif
#ifndef INVALID_SET_FILE_POINTER
#define INVALID_SET_FILE_POINTER ((DWORD)-1)
#endif
#ifndef FLS_OUT_OF_INDEXES
#define FLS_OUT_OF_INDEXES ((DWORD)0xFFFFFFFFu)
#endif
#ifndef INIT_ONCE_CHECK_ONLY
#define INIT_ONCE_CHECK_ONLY  0x00000001u
#define INIT_ONCE_ASYNC       0x00000002u
#define INIT_ONCE_INIT_FAILED 0x00000004u
#endif

/* Delayed-free quarantine ring for Win98SE HeapFree (prevents immediate page
 * decommit on Touhou 20's intrusive LinkInf iterator post-delete clear). */
#define HEAP_Q_SLOTS 128
typedef struct {
    HANDLE heap;
    LPVOID ptr;
} HeapQSlot;
static HeapQSlot g_heap_q[HEAP_Q_SLOTS];
static uint32_t  g_heap_q_head = 0;
static CRITICAL_SECTION g_heap_cs;

static HINSTANCE g_hSelf = NULL;
static uint32_t g_ptr_cookie = 0xA55A2025u;
static uint32_t g_rng_state = 0x9E3779B9u;
static char g_appdata_fallback[MAX_PATH];
static DWORD g_appdata_len = 0;

static WCHAR g_si_reserved[256];
static WCHAR g_si_desktop[256];
static WCHAR g_si_title[512];
static WCHAR g_cmdline_w[2048];
static LONG  g_cmdline_init = 0;

/* FLS state backed by Win98 TLS */
#define MAX_FLS_SLOTS 64
typedef VOID (WINAPI *MY_FLS_CB)(PVOID);
static MY_FLS_CB g_fls_cb[MAX_FLS_SLOTS];
static DWORD     g_fls_tls[MAX_FLS_SLOTS];
static LONG      g_fls_used[MAX_FLS_SLOTS];
static CRITICAL_SECTION g_fls_cs;

/* InitOnce context table (supports arbitrary unaligned context pointers) */
#define MAX_INIT_ONCE_SLOTS 128
typedef struct {
    PVOID *key;
    PVOID  ctx;
    LONG   state; /* 0=unused, 1=pending, 2=done */
} InitOnceEntry;
static InitOnceEntry g_io_tbl[MAX_INIT_ONCE_SLOTS];
static CRITICAL_SECTION g_io_cs;

/* Condition Variable internal state */
typedef struct {
    CRITICAL_SECTION cs;
    HANDLE           ev;
    volatile uint32_t gen;
} CondVarImpl;

/* Minimal structs for Vista+ APIs */
typedef struct {
    PVOID Ptr;
} MY_SRWLOCK;
typedef struct {
    PVOID Ptr;
} MY_CONDVAR;
typedef struct {
    PVOID Ptr;
} MY_INIT_ONCE;
typedef struct {
    uint64_t Alignment;
} MY_SLIST_HEADER;

typedef struct {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    DWORD         FileAttributes;
    DWORD         Pad;
} MY_FILE_BASIC_INFO;

typedef struct {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    DWORD         NumberOfLinks;
    BYTE          DeletePending;
    BYTE          Directory;
    WORD          Pad;
} MY_FILE_STANDARD_INFO;

typedef struct {
    DWORD FileAttributes;
    DWORD ReparseTag;
} MY_FILE_ATTR_TAG_INFO;

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = 0;
}

static void copy_mem(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
}

static size_t str_len_a(const char *s) {
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static size_t str_len_w(const WCHAR *s) {
    size_t n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static int str_ieq_a(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca -= 32;
        if (cb >= 'a' && cb <= 'z') cb -= 32;
        if (ca != cb) return 0;
    }
    return *a == *b;
}

static int str_ieq_w_a(const WCHAR *w, const char *a) {
    if (!w || !a) return 0;
    while (*w && *a) {
        WCHAR cw = *w++;
        WCHAR ca = (unsigned char)*a++;
        if (cw >= L'a' && cw <= L'z') cw -= 32;
        if (ca >= L'a' && ca <= L'z') ca -= 32;
        if (cw != ca) return 0;
    }
    return (*w == 0 && *a == 0);
}

static const WCHAR *strip_ext_prefix(const WCHAR *ws) {
    if (ws && ws[0] == L'\\' && ws[1] == L'\\' && ws[2] == L'?' && ws[3] == L'\\')
        return ws + 4;
    return ws;
}

static char *wstr_to_astr(const WCHAR *ws, char *stack_buf, int stack_cap, int *heap_out) {
    *heap_out = 0;
    if (!ws) return NULL;
    int need = WideCharToMultiByte(CP_ACP, 0, ws, -1, NULL, 0, NULL, NULL);
    if (need <= 0) {
        stack_buf[0] = '\0';
        return stack_buf;
    }
    if (need <= stack_cap) {
        WideCharToMultiByte(CP_ACP, 0, ws, -1, stack_buf, stack_cap, NULL, NULL);
        return stack_buf;
    }
    char *hp = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need);
    if (!hp) return NULL;
    WideCharToMultiByte(CP_ACP, 0, ws, -1, hp, need, NULL, NULL);
    *heap_out = 1;
    return hp;
}

static void free_if_heap(void *p, int is_heap) {
    if (is_heap && p) HeapFree(GetProcessHeap(), 0, p);
}

static void init_appdata_fallback(void) {
    DWORD n = GetWindowsDirectoryA(g_appdata_fallback, MAX_PATH - 24);
    if (n == 0 || n >= MAX_PATH - 24) {
        const char *fb = "C:\\WINDOWS\\Application Data";
        size_t l = str_len_a(fb);
        copy_mem(g_appdata_fallback, fb, l + 1);
        g_appdata_len = (DWORD)l;
    } else {
        const char *sfx = (g_appdata_fallback[n - 1] == '\\')
                              ? "Application Data"
                              : "\\Application Data";
        size_t sl = str_len_a(sfx);
        copy_mem(g_appdata_fallback + n, sfx, sl + 1);
        g_appdata_len = n + (DWORD)sl;
    }
    CreateDirectoryA(g_appdata_fallback, NULL);
}

static void fls_run_thread_dtors(void) {
    for (int i = 0; i < MAX_FLS_SLOTS; i++) {
        if (g_fls_used[i] && g_fls_cb[i]) {
            PVOID v = TlsGetValue(g_fls_tls[i]);
            if (v) {
                TlsSetValue(g_fls_tls[i], NULL);
                g_fls_cb[i](v);
            }
        }
    }
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hSelf = hInst;
        g_ptr_cookie = (GetTickCount() ^ (GetCurrentProcessId() << 16) ^ 0xA55A2025u) | 1u;
        LARGE_INTEGER pc;
        pc.QuadPart = 0;
        QueryPerformanceCounter(&pc);
        g_rng_state = (GetTickCount() ^ pc.LowPart ^ (GetCurrentProcessId() << 13) ^ 0x9E3779B9u) | 1u;
        InitializeCriticalSection(&g_fls_cs);
        InitializeCriticalSection(&g_io_cs);
        InitializeCriticalSection(&g_heap_cs);
        init_appdata_fallback();
    } else if (reason == DLL_THREAD_DETACH) {
        fls_run_thread_dtors();
    }
    return TRUE;
}

/* RtlGenRandom (SystemFunction036) for MSVC 2022 std::random_device / rand_s */
BOOLEAN WINAPI shim_SystemFunction036(PVOID buf, ULONG len) {
    if (!buf) return FALSE;
    unsigned char *p = (unsigned char *)buf;
    LARGE_INTEGER pc;
    pc.QuadPart = 0;
    QueryPerformanceCounter(&pc);
    uint32_t x = g_rng_state ^ pc.LowPart ^ GetTickCount();
    if (!x) x = 0xA5A5F00Du;
    for (ULONG i = 0; i < len; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p[i] = (unsigned char)(x & 0xFFu);
    }
    g_rng_state = x;
    return TRUE;
}

VOID WINAPI shim_GetSystemTimePreciseAsFileTime(LPFILETIME lpFT) {
    GetSystemTimeAsFileTime(lpFT);
}

ULONGLONG WINAPI shim_GetTickCount64(VOID) {
    return (ULONGLONG)GetTickCount();
}

static int str_istart_a(const char *s, const char *pfx) {
    if (!s || !pfx) return 0;
    while (*pfx) {
        char a = *s++, b = *pfx++;
        if (!a) return 0;
        if (a >= 'a' && a <= 'z') a -= 32;
        if (b >= 'a' && b <= 'z') b -= 32;
        if (a != b) return 0;
    }
    return 1;
}

FARPROC WINAPI shim_GetProcAddress(HMODULE hMod, LPCSTR lpProcName) {
    FARPROC fp = GetProcAddress(hMod, lpProcName);
    if (fp) return fp;
    if (((uintptr_t)lpProcName >> 16) != 0) {
        if (str_ieq_a(lpProcName, "SystemFunction036"))
            return (FARPROC)(void *)(uintptr_t)shim_SystemFunction036;
        if (str_ieq_a(lpProcName, "GetSystemTimePreciseAsFileTime"))
            return (FARPROC)(void *)(uintptr_t)shim_GetSystemTimePreciseAsFileTime;
        if (str_ieq_a(lpProcName, "GetTickCount64"))
            return (FARPROC)(void *)(uintptr_t)shim_GetTickCount64;
    }
    return NULL;
}

/* ---------- 1. UTF-8 / CP932-safe WideChar <-> MultiByte ---------- */

static int utf8_to_utf16(const char *src, int cb, WCHAR *dst, int cch) {
    if (!src) return 0;
    int slen = (cb < 0) ? (int)str_len_a(src) + 1 : cb;
    int i = 0, out = 0;
    while (i < slen) {
        unsigned char c = (unsigned char)src[i];
        uint32_t cp;
        if (c < 0x80) {
            cp = c; i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < slen) {
            cp = ((uint32_t)(c & 0x1F) << 6) | ((unsigned char)src[i+1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < slen) {
            cp = ((uint32_t)(c & 0x0F) << 12) | (((unsigned char)src[i+1] & 0x3F) << 6) |
                 ((unsigned char)src[i+2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < slen) {
            cp = ((uint32_t)(c & 0x07) << 18) | (((unsigned char)src[i+1] & 0x3F) << 12) |
                 (((unsigned char)src[i+2] & 0x3F) << 6) | ((unsigned char)src[i+3] & 0x3F);
            i += 4;
        } else {
            cp = 0xFFFD; i += 1;
        }
        if (cp <= 0xFFFF) {
            if (cch > 0) {
                if (out >= cch) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
                dst[out] = (WCHAR)cp;
            }
            out++;
        } else {
            cp -= 0x10000;
            if (cch > 0) {
                if (out + 1 >= cch) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
                dst[out]   = (WCHAR)(0xD800 + (cp >> 10));
                dst[out+1] = (WCHAR)(0xDC00 + (cp & 0x3FF));
            }
            out += 2;
        }
    }
    return out;
}

static int utf16_to_utf8(const WCHAR *src, int cch, char *dst, int cb) {
    if (!src) return 0;
    int slen = (cch < 0) ? (int)str_len_w(src) + 1 : cch;
    int i = 0, out = 0;
    while (i < slen) {
        uint32_t cp = src[i++];
        if (cp >= 0xD800 && cp <= 0xDBFF && i < slen &&
            src[i] >= 0xDC00 && src[i] <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | (src[i++] - 0xDC00));
        }
        if (cp < 0x80) {
            if (cb > 0) { if (out >= cb) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; } dst[out] = (char)cp; }
            out += 1;
        } else if (cp < 0x800) {
            if (cb > 0) {
                if (out + 1 >= cb) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
                dst[out]   = (char)(0xC0 | (cp >> 6));
                dst[out+1] = (char)(0x80 | (cp & 0x3F));
            }
            out += 2;
        } else if (cp < 0x10000) {
            if (cb > 0) {
                if (out + 2 >= cb) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
                dst[out]   = (char)(0xE0 | (cp >> 12));
                dst[out+1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                dst[out+2] = (char)(0x80 | (cp & 0x3F));
            }
            out += 3;
        } else {
            if (cb > 0) {
                if (out + 3 >= cb) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
                dst[out]   = (char)(0xF0 | (cp >> 18));
                dst[out+1] = (char)(0x80 | ((cp >> 12) & 0x3F));
                dst[out+2] = (char)(0x80 | ((cp >> 6) & 0x3F));
                dst[out+3] = (char)(0x80 | (cp & 0x3F));
            }
            out += 4;
        }
    }
    return out;
}

int WINAPI shim_MultiByteToWideChar(UINT cp, DWORD flags, LPCSTR src, int cb, LPWSTR dst, int cch) {
    if (cp == CP_UTF8) {
        return utf8_to_utf16(src, cb, dst, cch);
    }
    int r = MultiByteToWideChar(cp, flags, src, cb, dst, cch);
    if (r == 0 && cb != 0) {
        DWORD err = GetLastError();
        if (err == ERROR_INVALID_PARAMETER || err == ERROR_INVALID_FLAGS) {
            r = MultiByteToWideChar(CP_ACP, 0, src, cb, dst, cch);
        }
    }
    return r;
}

int WINAPI shim_WideCharToMultiByte(UINT cp, DWORD flags, LPCWSTR src, int cch,
                                    LPSTR dst, int cb, LPCSTR defch, LPBOOL usedDef) {
    if (cp == CP_UTF8) {
        if (usedDef) *usedDef = FALSE;
        return utf16_to_utf8(src, cch, dst, cb);
    }
    int r = WideCharToMultiByte(cp, flags, src, cch, dst, cb, defch, usedDef);
    if (r == 0 && cch != 0) {
        DWORD err = GetLastError();
        if (err == ERROR_INVALID_PARAMETER || err == ERROR_INVALID_FLAGS) {
            r = WideCharToMultiByte(CP_ACP, 0, src, cch, dst, cb, defch, usedDef);
        }
    }
    return r;
}

/* ---------- 2. Pointer Encoding, FLS, SRWLock, CondVar, InitOnce, SList ---------- */

PVOID WINAPI shim_EncodePointer(PVOID ptr) {
    return (PVOID)((uintptr_t)ptr ^ (uintptr_t)g_ptr_cookie);
}

PVOID WINAPI shim_DecodePointer(PVOID ptr) {
    return (PVOID)((uintptr_t)ptr ^ (uintptr_t)g_ptr_cookie);
}

DWORD WINAPI shim_FlsAlloc(MY_FLS_CB cb) {
    EnterCriticalSection(&g_fls_cs);
    for (int i = 0; i < MAX_FLS_SLOTS; i++) {
        if (!g_fls_used[i]) {
            DWORD tls = TlsAlloc();
            if (tls == TLS_OUT_OF_INDEXES) {
                LeaveCriticalSection(&g_fls_cs);
                return FLS_OUT_OF_INDEXES;
            }
            g_fls_tls[i] = tls;
            g_fls_cb[i]  = cb;
            g_fls_used[i] = 1;
            LeaveCriticalSection(&g_fls_cs);
            return (DWORD)i;
        }
    }
    LeaveCriticalSection(&g_fls_cs);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return FLS_OUT_OF_INDEXES;
}

BOOL WINAPI shim_FlsFree(DWORD idx) {
    if (idx >= MAX_FLS_SLOTS) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    EnterCriticalSection(&g_fls_cs);
    if (!g_fls_used[idx]) {
        LeaveCriticalSection(&g_fls_cs);
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    MY_FLS_CB cb = g_fls_cb[idx];
    DWORD tls = g_fls_tls[idx];
    PVOID val = TlsGetValue(tls);
    g_fls_used[idx] = 0;
    g_fls_cb[idx]   = NULL;
    TlsFree(tls);
    LeaveCriticalSection(&g_fls_cs);
    if (cb && val) cb(val);
    return TRUE;
}

PVOID WINAPI shim_FlsGetValue(DWORD idx) {
    if (idx >= MAX_FLS_SLOTS || !g_fls_used[idx]) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    return TlsGetValue(g_fls_tls[idx]);
}

BOOL WINAPI shim_FlsSetValue(DWORD idx, PVOID val) {
    if (idx >= MAX_FLS_SLOTS || !g_fls_used[idx]) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TlsSetValue(g_fls_tls[idx], val);
}

static LONG atomic_cas(volatile LONG *dst, LONG exch, LONG comp) {
    return InterlockedCompareExchange((LONG *)dst, exch, comp);
}

BOOLEAN WINAPI shim_TryAcquireSRWLockExclusive(MY_SRWLOCK *srw) {
    return (atomic_cas((volatile LONG *)&srw->Ptr, 1, 0) == 0) ? 1 : 0;
}

VOID WINAPI shim_AcquireSRWLockExclusive(MY_SRWLOCK *srw) {
    while (atomic_cas((volatile LONG *)&srw->Ptr, 1, 0) != 0) {
        Sleep(0);
    }
}

VOID WINAPI shim_ReleaseSRWLockExclusive(MY_SRWLOCK *srw) {
    InterlockedExchange((LONG *)&srw->Ptr, 0);
}

static CondVarImpl *get_condvar(MY_CONDVAR *cv) {
    CondVarImpl *c = (CondVarImpl *)cv->Ptr;
    if (c) return c;
    CondVarImpl *nc = (CondVarImpl *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CondVarImpl));
    if (!nc) return NULL;
    InitializeCriticalSection(&nc->cs);
    nc->ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    LONG prev = atomic_cas((volatile LONG *)&cv->Ptr, (LONG)(uintptr_t)nc, 0);
    if (prev != 0) {
        CloseHandle(nc->ev);
        DeleteCriticalSection(&nc->cs);
        HeapFree(GetProcessHeap(), 0, nc);
        return (CondVarImpl *)(uintptr_t)prev;
    }
    return nc;
}

BOOL WINAPI shim_SleepConditionVariableSRW(MY_CONDVAR *cv, MY_SRWLOCK *srw,
                                           DWORD dwMilliseconds, ULONG Flags) {
    (void)Flags;
    CondVarImpl *c = get_condvar(cv);
    if (!c) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    EnterCriticalSection(&c->cs);
    uint32_t start_gen = c->gen;
    ResetEvent(c->ev);
    LeaveCriticalSection(&c->cs);

    shim_ReleaseSRWLockExclusive(srw);

    DWORD t0 = (dwMilliseconds != INFINITE) ? GetTickCount() : 0;
    BOOL woken = FALSE;
    for (;;) {
        if (c->gen != start_gen) {
            woken = TRUE;
            break;
        }
        DWORD rem = INFINITE;
        if (dwMilliseconds != INFINITE) {
            DWORD el = GetTickCount() - t0;
            if (el >= dwMilliseconds) break;
            rem = dwMilliseconds - el;
        }
        DWORD wr = WaitForSingleObject(c->ev, rem);
        if (c->gen != start_gen) {
            woken = TRUE;
            break;
        }
        if (wr == WAIT_TIMEOUT) break;
    }

    shim_AcquireSRWLockExclusive(srw);
    if (!woken) SetLastError(ERROR_TIMEOUT);
    return woken;
}

VOID WINAPI shim_WakeAllConditionVariable(MY_CONDVAR *cv) {
    CondVarImpl *c = (CondVarImpl *)cv->Ptr;
    if (!c) return;
    EnterCriticalSection(&c->cs);
    c->gen++;
    SetEvent(c->ev);
    LeaveCriticalSection(&c->cs);
}

BOOL WINAPI shim_InitOnceBeginInitialize(MY_INIT_ONCE *io, DWORD flags, PBOOL pending, LPVOID *ctx) {
    if (!io || !pending) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (;;) {
        EnterCriticalSection(&g_io_cs);
        InitOnceEntry *slot = NULL;
        InitOnceEntry *free_slot = NULL;
        for (int i = 0; i < MAX_INIT_ONCE_SLOTS; i++) {
            if (g_io_tbl[i].state != 0 && g_io_tbl[i].key == &io->Ptr) {
                slot = &g_io_tbl[i];
                break;
            }
            if (!free_slot && g_io_tbl[i].state == 0) free_slot = &g_io_tbl[i];
        }
        if (slot && slot->state == 2) {
            *pending = FALSE;
            if (ctx) *ctx = slot->ctx;
            LeaveCriticalSection(&g_io_cs);
            return TRUE;
        }
        if (flags & INIT_ONCE_CHECK_ONLY) {
            *pending = FALSE;
            LeaveCriticalSection(&g_io_cs);
            SetLastError(ERROR_GEN_FAILURE);
            return FALSE;
        }
        if (!slot) {
            if (!free_slot) {
                LeaveCriticalSection(&g_io_cs);
                SetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return FALSE;
            }
            free_slot->key   = &io->Ptr;
            free_slot->ctx   = NULL;
            free_slot->state = 1;
            io->Ptr          = (PVOID)1;
            *pending         = TRUE;
            LeaveCriticalSection(&g_io_cs);
            return TRUE;
        }
        /* Another thread is currently initializing */
        LeaveCriticalSection(&g_io_cs);
        Sleep(0);
    }
}

BOOL WINAPI shim_InitOnceComplete(MY_INIT_ONCE *io, DWORD flags, LPVOID ctx) {
    if (!io) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    EnterCriticalSection(&g_io_cs);
    for (int i = 0; i < MAX_INIT_ONCE_SLOTS; i++) {
        if (g_io_tbl[i].state != 0 && g_io_tbl[i].key == &io->Ptr) {
            if (flags & INIT_ONCE_INIT_FAILED) {
                g_io_tbl[i].state = 0;
                g_io_tbl[i].key   = NULL;
                io->Ptr           = NULL;
            } else {
                g_io_tbl[i].ctx   = ctx;
                g_io_tbl[i].state = 2;
                io->Ptr           = (PVOID)2;
            }
            LeaveCriticalSection(&g_io_cs);
            return TRUE;
        }
    }
    LeaveCriticalSection(&g_io_cs);
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

VOID WINAPI shim_InitializeSListHead(MY_SLIST_HEADER *h) {
    if (h) h->Alignment = 0;
}

BOOL WINAPI shim_InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION cs, DWORD spin) {
    (void)spin;
    InitializeCriticalSection(cs);
    return TRUE;
}

BOOL WINAPI shim_InitializeCriticalSectionEx(LPCRITICAL_SECTION cs, DWORD spin, DWORD flags) {
    (void)spin; (void)flags;
    InitializeCriticalSection(cs);
    return TRUE;
}

BOOL WINAPI shim_HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem) {
    if (!lpMem) return TRUE;
    SIZE_T sz = HeapSize(hHeap, dwFlags, lpMem);
    if (sz != (SIZE_T)-1 && sz <= 512u * 1024u) {
        LPVOID evict_ptr = NULL;
        HANDLE evict_heap = NULL;
        EnterCriticalSection(&g_heap_cs);
        uint32_t idx = g_heap_q_head;
        evict_heap = g_heap_q[idx].heap;
        evict_ptr  = g_heap_q[idx].ptr;
        g_heap_q[idx].heap = hHeap;
        g_heap_q[idx].ptr  = lpMem;
        g_heap_q_head = (idx + 1u) & (HEAP_Q_SLOTS - 1u);
        LeaveCriticalSection(&g_heap_cs);
        if (evict_ptr) HeapFree(evict_heap, 0, evict_ptr);
        return TRUE;
    }
    return HeapFree(hHeap, dwFlags, lpMem);
}

BOOL WINAPI shim_HeapQueryInformation(HANDLE hHeap, DWORD infoClass, PVOID info,
                                      SIZE_T len, PSIZE_T retLen) {
    (void)hHeap; (void)infoClass; (void)info; (void)len;
    if (retLen) *retLen = 0;
    SetLastError(ERROR_INVALID_FUNCTION);
    return FALSE;
}

VOID WINAPI shim_FreeLibraryAndExitThread(HMODULE hMod, DWORD dwExitCode) {
    FreeLibrary(hMod);
    ExitThread(dwExitCode);
}

static uint32_t read_cpuid_edx(void) {
    uint32_t eax_r = 1, ebx_r, ecx_r, edx_r;
    __asm__ __volatile__("cpuid" : "+a"(eax_r), "=b"(ebx_r), "=c"(ecx_r), "=d"(edx_r) : : "cc");
    return edx_r;
}

BOOL WINAPI shim_IsProcessorFeaturePresent(DWORD feature) {
    if (feature == PF_XMMI_INSTRUCTIONS_AVAILABLE)
        return (read_cpuid_edx() & (1u << 25)) ? TRUE : FALSE;
    if (feature == PF_XMMI64_INSTRUCTIONS_AVAILABLE)
        return (read_cpuid_edx() & (1u << 26)) ? TRUE : FALSE;
    return IsProcessorFeaturePresent(feature);
}

/* ---------- 3. File, Find, Module, Env, Console & Locale APIs ---------- */

BOOL WINAPI shim_SetFilePointerEx(HANDLE hFile, LARGE_INTEGER liDist,
                                  PLARGE_INTEGER lpNewFilePointer, DWORD dwMoveMethod) {
    LONG hi = liDist.HighPart;
    DWORD lo = SetFilePointer(hFile, liDist.LowPart, &hi, dwMoveMethod);
    if (lo == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) return FALSE;
    if (lpNewFilePointer) {
        lpNewFilePointer->LowPart  = lo;
        lpNewFilePointer->HighPart = hi;
    }
    return TRUE;
}

BOOL WINAPI shim_GetFileInformationByHandleEx(HANDLE hFile, DWORD infoClass,
                                              LPVOID lpFileInfo, DWORD dwBufferSize) {
    BY_HANDLE_FILE_INFORMATION bhfi;
    zero_mem(&bhfi, sizeof(bhfi));
    if (!GetFileInformationByHandle(hFile, &bhfi)) return FALSE;

    if (infoClass == 0) { /* FileBasicInfo */
        if (dwBufferSize < sizeof(MY_FILE_BASIC_INFO)) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        MY_FILE_BASIC_INFO *bi = (MY_FILE_BASIC_INFO *)lpFileInfo;
        zero_mem(bi, sizeof(*bi));
        bi->CreationTime.LowPart    = bhfi.ftCreationTime.dwLowDateTime;
        bi->CreationTime.HighPart   = (LONG)bhfi.ftCreationTime.dwHighDateTime;
        bi->LastAccessTime.LowPart  = bhfi.ftLastAccessTime.dwLowDateTime;
        bi->LastAccessTime.HighPart = (LONG)bhfi.ftLastAccessTime.dwHighDateTime;
        bi->LastWriteTime.LowPart   = bhfi.ftLastWriteTime.dwLowDateTime;
        bi->LastWriteTime.HighPart  = (LONG)bhfi.ftLastWriteTime.dwHighDateTime;
        bi->ChangeTime              = bi->LastWriteTime;
        bi->FileAttributes          = bhfi.dwFileAttributes;
        return TRUE;
    }
    if (infoClass == 1) { /* FileStandardInfo */
        if (dwBufferSize < sizeof(MY_FILE_STANDARD_INFO)) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        MY_FILE_STANDARD_INFO *si = (MY_FILE_STANDARD_INFO *)lpFileInfo;
        zero_mem(si, sizeof(*si));
        si->EndOfFile.LowPart      = bhfi.nFileSizeLow;
        si->EndOfFile.HighPart     = (LONG)bhfi.nFileSizeHigh;
        si->AllocationSize         = si->EndOfFile;
        si->NumberOfLinks          = bhfi.nNumberOfLinks ? bhfi.nNumberOfLinks : 1u;
        si->DeletePending          = 0;
        si->Directory              = (bhfi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
        return TRUE;
    }
    if (infoClass == 9) { /* FileAttributeTagInfo */
        if (dwBufferSize < sizeof(MY_FILE_ATTR_TAG_INFO)) {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return FALSE;
        }
        MY_FILE_ATTR_TAG_INFO *ti = (MY_FILE_ATTR_TAG_INFO *)lpFileInfo;
        ti->FileAttributes = bhfi.dwFileAttributes;
        ti->ReparseTag     = 0;
        return TRUE;
    }
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}

static void find_data_a_to_w(const WIN32_FIND_DATAA *a, WIN32_FIND_DATAW *w) {
    zero_mem(w, sizeof(*w));
    w->dwFileAttributes = a->dwFileAttributes;
    w->ftCreationTime   = a->ftCreationTime;
    w->ftLastAccessTime = a->ftLastAccessTime;
    w->ftLastWriteTime  = a->ftLastWriteTime;
    w->nFileSizeHigh    = a->nFileSizeHigh;
    w->nFileSizeLow     = a->nFileSizeLow;
    w->dwReserved0      = a->dwReserved0;
    w->dwReserved1      = a->dwReserved1;
    MultiByteToWideChar(CP_ACP, 0, a->cFileName, -1, w->cFileName, MAX_PATH);
    w->cFileName[MAX_PATH - 1] = 0;
    MultiByteToWideChar(CP_ACP, 0, a->cAlternateFileName, -1, w->cAlternateFileName, 14);
    w->cAlternateFileName[13] = 0;
}

HANDLE WINAPI shim_FindFirstFileW(LPCWSTR lpFileName, LPWIN32_FIND_DATAW lpFindData) {
    if (!lpFileName || !lpFindData) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpFileName), buf, sizeof(buf), &hp);
    if (!ansi) return INVALID_HANDLE_VALUE;
    WIN32_FIND_DATAA fda;
    HANDLE h = FindFirstFileA(ansi, &fda);
    free_if_heap(ansi, hp);
    if (h != INVALID_HANDLE_VALUE) find_data_a_to_w(&fda, lpFindData);
    return h;
}

HANDLE WINAPI shim_FindFirstFileExW(LPCWSTR lpFileName, DWORD fInfoLevelId, LPVOID lpFindFileData,
                                    DWORD fSearchOp, LPVOID lpSearchFilter, DWORD dwAdditionalFlags) {
    (void)fInfoLevelId; (void)fSearchOp; (void)lpSearchFilter; (void)dwAdditionalFlags;
    return shim_FindFirstFileW(lpFileName, (LPWIN32_FIND_DATAW)lpFindFileData);
}

BOOL WINAPI shim_FindNextFileW(HANDLE hFind, LPWIN32_FIND_DATAW lpFindData) {
    WIN32_FIND_DATAA fda;
    if (!FindNextFileA(hFind, &fda)) return FALSE;
    find_data_a_to_w(&fda, lpFindData);
    return TRUE;
}

BOOL WINAPI shim_GetFileAttributesExW(LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInfo) {
    if (!lpFileName || !lpFileInfo) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpFileName), buf, sizeof(buf), &hp);
    if (!ansi) return FALSE;
    BOOL ok = GetFileAttributesExA(ansi, fInfoLevelId, lpFileInfo);
    free_if_heap(ansi, hp);
    return ok;
}

HANDLE WINAPI shim_CreateFileW(LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                               LPSECURITY_ATTRIBUTES lpSA, DWORD dwCreationDisposition,
                               DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    if (!lpFileName) { SetLastError(ERROR_INVALID_PARAMETER); return INVALID_HANDLE_VALUE; }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpFileName), buf, sizeof(buf), &hp);
    if (!ansi) return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileA(ansi, dwDesiredAccess, dwShareMode, lpSA,
                           dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
    free_if_heap(ansi, hp);
    return h;
}

BOOL WINAPI shim_CreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES lpSA) {
    if (!lpPathName) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpPathName), buf, sizeof(buf), &hp);
    if (!ansi) return FALSE;
    BOOL ok = CreateDirectoryA(ansi, lpSA);
    free_if_heap(ansi, hp);
    return ok;
}

HANDLE WINAPI shim_CreateEventW(LPSECURITY_ATTRIBUTES lpSA, BOOL bManualReset,
                                BOOL bInitialState, LPCWSTR lpName) {
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpName, buf, sizeof(buf), &hp);
    HANDLE h = CreateEventA(lpSA, bManualReset, bInitialState, ansi);
    free_if_heap(ansi, hp);
    return h;
}

HANDLE WINAPI shim_CreateMutexW(LPSECURITY_ATTRIBUTES lpSA, BOOL bInitialOwner, LPCWSTR lpName) {
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpName, buf, sizeof(buf), &hp);
    HANDLE h = CreateMutexA(lpSA, bInitialOwner, ansi);
    free_if_heap(ansi, hp);
    return h;
}

DWORD WINAPI shim_GetCurrentDirectoryW(DWORD nBufLen, LPWSTR lpBuf) {
    char abuf[MAX_PATH * 2];
    DWORD n = GetCurrentDirectoryA(sizeof(abuf), abuf);
    if (n == 0) return 0;
    int need = MultiByteToWideChar(CP_ACP, 0, abuf, -1, NULL, 0);
    if (need <= 0) return 0;
    if (!lpBuf || nBufLen < (DWORD)need) return (DWORD)need;
    MultiByteToWideChar(CP_ACP, 0, abuf, -1, lpBuf, (int)nBufLen);
    return (DWORD)(need - 1);
}

BOOL WINAPI shim_SetCurrentDirectoryW(LPCWSTR lpPathName) {
    if (!lpPathName) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpPathName), buf, sizeof(buf), &hp);
    if (!ansi) return FALSE;
    BOOL ok = SetCurrentDirectoryA(ansi);
    free_if_heap(ansi, hp);
    return ok;
}

DWORD WINAPI shim_GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize) {
    DWORD r = GetEnvironmentVariableA(lpName, lpBuffer, nSize);
    if (r == 0 && str_ieq_a(lpName, "APPDATA") && g_appdata_len > 0) {
        if (!lpBuffer || nSize <= g_appdata_len) return g_appdata_len + 1;
        copy_mem(lpBuffer, g_appdata_fallback, g_appdata_len + 1);
        return g_appdata_len;
    }
    return r;
}

DWORD WINAPI shim_GetEnvironmentVariableW(LPCWSTR lpName, LPWSTR lpBuffer, DWORD nSize) {
    if (!lpName) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    char nbuf[256];
    int hp = 0;
    char *aname = wstr_to_astr(lpName, nbuf, sizeof(nbuf), &hp);
    if (!aname) return 0;
    char vbuf[4096];
    DWORD r = shim_GetEnvironmentVariableA(aname, vbuf, sizeof(vbuf));
    free_if_heap(aname, hp);
    if (r == 0) {
        if (str_ieq_w_a(lpName, "APPDATA") && g_appdata_len > 0) {
            copy_mem(vbuf, g_appdata_fallback, g_appdata_len + 1);
            r = g_appdata_len;
        } else {
            return 0;
        }
    }
    int need = MultiByteToWideChar(CP_ACP, 0, vbuf, -1, NULL, 0);
    if (need <= 0) return 0;
    if (!lpBuffer || nSize < (DWORD)need) return (DWORD)need;
    MultiByteToWideChar(CP_ACP, 0, vbuf, -1, lpBuffer, (int)nSize);
    return (DWORD)(need - 1);
}

BOOL WINAPI shim_SetEnvironmentVariableW(LPCWSTR lpName, LPCWSTR lpValue) {
    if (!lpName) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    char nbuf[256], vbuf[1024];
    int hn = 0, hv = 0;
    char *an = wstr_to_astr(lpName, nbuf, sizeof(nbuf), &hn);
    char *av = wstr_to_astr(lpValue, vbuf, sizeof(vbuf), &hv);
    BOOL ok = SetEnvironmentVariableA(an, av);
    free_if_heap(an, hn);
    free_if_heap(av, hv);
    return ok;
}

LPWCH WINAPI shim_GetEnvironmentStringsW(VOID) {
    LPCH ablk = GetEnvironmentStrings();
    if (!ablk) return NULL;
    const char *p = ablk;
    int has_appdata = 0;
    while (*p) {
        if ((p[0] == 'A' || p[0] == 'a') && (p[1] == 'P' || p[1] == 'p') &&
            (p[2] == 'P' || p[2] == 'p') && (p[3] == 'D' || p[3] == 'd') &&
            (p[4] == 'A' || p[4] == 'a') && (p[5] == 'T' || p[5] == 't') &&
            (p[6] == 'A' || p[6] == 'a') && p[7] == '=') {
            has_appdata = 1;
        }
        p += str_len_a(p) + 1;
    }
    int alen = (int)(p - ablk) + 1;
    int wlen = MultiByteToWideChar(CP_ACP, 0, ablk, alen, NULL, 0);
    if (wlen <= 0) { FreeEnvironmentStringsA(ablk); return NULL; }

    int extra_w = 0;
    char app_entry[MAX_PATH + 16];
    int app_entry_len = 0;
    if (!has_appdata && g_appdata_len > 0) {
        copy_mem(app_entry, "APPDATA=", 8);
        copy_mem(app_entry + 8, g_appdata_fallback, g_appdata_len + 1);
        app_entry_len = 8 + (int)g_appdata_len + 1;
        extra_w = MultiByteToWideChar(CP_ACP, 0, app_entry, app_entry_len, NULL, 0);
    }
    WCHAR *wblk = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)(wlen + extra_w + 2) * sizeof(WCHAR));
    if (!wblk) { FreeEnvironmentStringsA(ablk); return NULL; }
    MultiByteToWideChar(CP_ACP, 0, ablk, alen, wblk, wlen);
    FreeEnvironmentStringsA(ablk);
    if (extra_w > 0) {
        MultiByteToWideChar(CP_ACP, 0, app_entry, app_entry_len, wblk + (wlen - 1), extra_w);
        wblk[wlen - 1 + extra_w] = 0;
    }
    return wblk;
}

BOOL WINAPI shim_FreeEnvironmentStringsW(LPWCH blk) {
    if (!blk) return TRUE;
    return HeapFree(GetProcessHeap(), 0, blk);
}

LPWSTR WINAPI shim_GetCommandLineW(VOID) {
    if (!g_cmdline_init) {
        LPCSTR ca = GetCommandLineA();
        if (ca) {
            MultiByteToWideChar(CP_ACP, 0, ca, -1, g_cmdline_w, 2048);
            g_cmdline_w[2047] = 0;
        } else {
            g_cmdline_w[0] = 0;
        }
        g_cmdline_init = 1;
    }
    return g_cmdline_w;
}

DWORD WINAPI shim_GetConsoleTitleW(LPWSTR lpTitle, DWORD nSize) {
    char abuf[512];
    DWORD n = GetConsoleTitleA(abuf, sizeof(abuf));
    if (n == 0 || !lpTitle || nSize == 0) return 0;
    int got = MultiByteToWideChar(CP_ACP, 0, abuf, -1, lpTitle, (int)nSize);
    return (got > 0) ? (DWORD)(got - 1) : 0;
}

DWORD WINAPI shim_FormatMessageW(DWORD dwFlags, LPCVOID lpSource, DWORD dwMsgId, DWORD dwLangId,
                                 LPWSTR lpBuffer, DWORD nSize, va_list *Args) {
    char abuf[2048];
    DWORD clean = dwFlags & ~FORMAT_MESSAGE_ALLOCATE_BUFFER;
    DWORD r = FormatMessageA(clean, lpSource, dwMsgId, dwLangId, abuf, sizeof(abuf), Args);
    if (r == 0) return 0;
    int need = MultiByteToWideChar(CP_ACP, 0, abuf, -1, NULL, 0);
    if (need <= 0) return 0;
    if (dwFlags & FORMAT_MESSAGE_ALLOCATE_BUFFER) {
        LPWSTR *outp = (LPWSTR *)lpBuffer;
        DWORD alloc_chars = ((DWORD)need > nSize) ? (DWORD)need : nSize;
        LPWSTR mem = (LPWSTR)LocalAlloc(LMEM_FIXED, alloc_chars * sizeof(WCHAR));
        if (!mem) return 0;
        MultiByteToWideChar(CP_ACP, 0, abuf, -1, mem, (int)alloc_chars);
        *outp = mem;
        return (DWORD)(need - 1);
    }
    if (!lpBuffer || nSize < (DWORD)need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    MultiByteToWideChar(CP_ACP, 0, abuf, -1, lpBuffer, (int)nSize);
    return (DWORD)(need - 1);
}

BOOL WINAPI shim_GetCPInfoExW(UINT cp, DWORD dwFlags, LPCPINFOEXW lpInfo) {
    if (!lpInfo) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    CPINFOEXA ia;
    zero_mem(&ia, sizeof(ia));
    if (!GetCPInfoExA(cp, dwFlags, &ia)) {
        CPINFO ci;
        if (!GetCPInfo(cp, &ci)) {
            if (!GetCPInfo(CP_ACP, &ci)) return FALSE;
        }
        zero_mem(lpInfo, sizeof(*lpInfo));
        lpInfo->MaxCharSize = ci.MaxCharSize;
        copy_mem(lpInfo->DefaultChar, ci.DefaultChar, MAX_DEFAULTCHAR);
        copy_mem(lpInfo->LeadByte, ci.LeadByte, MAX_LEADBYTES);
        lpInfo->UnicodeDefaultChar = L'?';
        lpInfo->CodePage = cp;
        return TRUE;
    }
    zero_mem(lpInfo, sizeof(*lpInfo));
    lpInfo->MaxCharSize = ia.MaxCharSize;
    copy_mem(lpInfo->DefaultChar, ia.DefaultChar, MAX_DEFAULTCHAR);
    copy_mem(lpInfo->LeadByte, ia.LeadByte, MAX_LEADBYTES);
    lpInfo->UnicodeDefaultChar = ia.UnicodeDefaultChar;
    lpInfo->CodePage = ia.CodePage;
    MultiByteToWideChar(CP_ACP, 0, ia.CodePageName, -1, lpInfo->CodePageName, MAX_PATH);
    return TRUE;
}

VOID WINAPI shim_GetStartupInfoW(LPSTARTUPINFOW lpSI) {
    if (!lpSI) return;
    STARTUPINFOA sia;
    zero_mem(&sia, sizeof(sia));
    sia.cb = sizeof(sia);
    GetStartupInfoA(&sia);

    zero_mem(lpSI, sizeof(*lpSI));
    lpSI->cb              = sizeof(*lpSI);
    lpSI->dwX             = sia.dwX;
    lpSI->dwY             = sia.dwY;
    lpSI->dwXSize         = sia.dwXSize;
    lpSI->dwYSize         = sia.dwYSize;
    lpSI->dwXCountChars   = sia.dwXCountChars;
    lpSI->dwYCountChars   = sia.dwYCountChars;
    lpSI->dwFillAttribute = sia.dwFillAttribute;
    lpSI->dwFlags         = sia.dwFlags;
    lpSI->wShowWindow     = sia.wShowWindow;
    lpSI->cbReserved2     = sia.cbReserved2;
    lpSI->lpReserved2     = sia.lpReserved2;
    lpSI->hStdInput       = sia.hStdInput;
    lpSI->hStdOutput      = sia.hStdOutput;
    lpSI->hStdError       = sia.hStdError;
    if (sia.lpReserved) {
        MultiByteToWideChar(CP_ACP, 0, sia.lpReserved, -1, g_si_reserved, 256);
        g_si_reserved[255] = 0; lpSI->lpReserved = g_si_reserved;
    }
    if (sia.lpDesktop) {
        MultiByteToWideChar(CP_ACP, 0, sia.lpDesktop, -1, g_si_desktop, 256);
        g_si_desktop[255] = 0; lpSI->lpDesktop = g_si_desktop;
    }
    if (sia.lpTitle) {
        MultiByteToWideChar(CP_ACP, 0, sia.lpTitle, -1, g_si_title, 512);
        g_si_title[511] = 0; lpSI->lpTitle = g_si_title;
    }
}

DWORD WINAPI shim_GetModuleFileNameW(HMODULE hMod, LPWSTR lpFilename, DWORD nSize) {
    char buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(hMod, buf, sizeof(buf));
    if (n == 0) return 0;
    if (!lpFilename || nSize == 0) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    int wlen = MultiByteToWideChar(CP_ACP, 0, buf, (int)n, NULL, 0);
    if (wlen <= 0) return 0;
    if ((DWORD)wlen >= nSize) {
        WCHAR tmp[MAX_PATH * 2];
        int actual = MultiByteToWideChar(CP_ACP, 0, buf, (int)n, tmp, MAX_PATH * 2);
        DWORD copy_n = nSize - 1;
        if ((DWORD)actual < copy_n) copy_n = (DWORD)actual;
        copy_mem(lpFilename, tmp, copy_n * sizeof(WCHAR));
        lpFilename[copy_n] = 0;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return nSize;
    }
    MultiByteToWideChar(CP_ACP, 0, buf, (int)n, lpFilename, (int)nSize);
    lpFilename[wlen] = 0;
    return (DWORD)wlen;
}

HMODULE WINAPI shim_GetModuleHandleW(LPCWSTR lpModuleName) {
    if (!lpModuleName) return GetModuleHandleA(NULL);
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpModuleName, buf, sizeof(buf), &hp);
    if (!ansi) return NULL;
    HMODULE hm = GetModuleHandleA(ansi);
    free_if_heap(ansi, hp);
    return hm;
}

BOOL WINAPI shim_GetModuleHandleExW(DWORD dwFlags, LPCWSTR lpModuleName, HMODULE *phModule) {
    if (!phModule) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *phModule = NULL;
    HMODULE hm = NULL;
    if (dwFlags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!lpModuleName || !VirtualQuery((LPCVOID)lpModuleName, &mbi, sizeof(mbi))) {
            SetLastError(ERROR_MOD_NOT_FOUND);
            return FALSE;
        }
        hm = (HMODULE)mbi.AllocationBase;
        if (!hm) { SetLastError(ERROR_MOD_NOT_FOUND); return FALSE; }
        if (!(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
            char path[MAX_PATH];
            if (GetModuleFileNameA(hm, path, MAX_PATH) > 0) LoadLibraryA(path);
        }
        *phModule = hm;
        return TRUE;
    }
    if (!lpModuleName) {
        hm = GetModuleHandleA(NULL);
        if (!hm) return FALSE;
        if (!(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
            char path[MAX_PATH];
            if (GetModuleFileNameA(hm, path, MAX_PATH) > 0) LoadLibraryA(path);
        }
        *phModule = hm;
        return TRUE;
    }
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpModuleName, buf, sizeof(buf), &hp);
    if (!ansi) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    hm = GetModuleHandleA(ansi);
    if (hm && !(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) LoadLibraryA(ansi);
    free_if_heap(ansi, hp);
    if (!hm) return FALSE;
    *phModule = hm;
    return TRUE;
}

HMODULE WINAPI shim_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    if (!lpLibFileName) { SetLastError(ERROR_INVALID_PARAMETER); return NULL; }
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpLibFileName), buf, sizeof(buf), &hp);
    if (!ansi) return NULL;
    if (str_istart_a(ansi, "api-ms-win-security-systemfunctions")) {
        free_if_heap(ansi, hp);
        return (HMODULE)g_hSelf;
    }
    DWORD clean = dwFlags & ~LOAD_LIBRARY_SEARCH_MASK;
    HMODULE hm = LoadLibraryExA(ansi, hFile, clean);
    free_if_heap(ansi, hp);
    return hm;
}

BOOL WINAPI shim_GetStringTypeW(DWORD dwInfoType, LPCWSTR lpSrcStr, int cchSrc, LPWORD lpCharType) {
    SetLastError(0);
    if (GetStringTypeW(dwInfoType, lpSrcStr, cchSrc, lpCharType)) return TRUE;
    if (GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) return FALSE;
    if (!lpSrcStr || !lpCharType) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    int len = (cchSrc < 0) ? (int)str_len_w(lpSrcStr) + 1 : cchSrc;
    for (int i = 0; i < len; i++) {
        char mb[4]; WORD ct = 0;
        int n = WideCharToMultiByte(CP_ACP, 0, &lpSrcStr[i], 1, mb, sizeof(mb), NULL, NULL);
        if (n > 0) GetStringTypeA(LOCALE_USER_DEFAULT, dwInfoType, mb, n, &ct);
        lpCharType[i] = ct;
    }
    return TRUE;
}

int WINAPI shim_LCMapStringW(LCID locale, DWORD dwMapFlags, LPCWSTR lpSrcStr, int cchSrc,
                             LPWSTR lpDestStr, int cchDest) {
    if (!lpSrcStr || cchSrc == 0) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    int slen = (cchSrc < 0) ? (int)str_len_w(lpSrcStr) + 1 : cchSrc;
    int alen = WideCharToMultiByte(CP_ACP, 0, lpSrcStr, slen, NULL, 0, NULL, NULL);
    if (alen <= 0) return 0;
    char sbuf[512];
    char *asrc = (alen <= (int)sizeof(sbuf)) ? sbuf : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)alen);
    if (!asrc) return 0;
    WideCharToMultiByte(CP_ACP, 0, lpSrcStr, slen, asrc, alen, NULL, NULL);
    int ret = 0;
    if (dwMapFlags & LCMAP_SORTKEY) {
        ret = LCMapStringA(locale, dwMapFlags, asrc, alen, (LPSTR)lpDestStr, cchDest);
    } else {
        int need_a = LCMapStringA(locale, dwMapFlags, asrc, alen, NULL, 0);
        if (need_a > 0) {
            char dbuf[512];
            char *adst = (need_a <= (int)sizeof(dbuf)) ? dbuf : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need_a);
            if (adst) {
                int got = LCMapStringA(locale, dwMapFlags, asrc, alen, adst, need_a);
                if (got > 0) {
                    ret = MultiByteToWideChar(CP_ACP, 0, adst, got, (cchDest > 0) ? lpDestStr : NULL, cchDest);
                }
                if (adst != dbuf) HeapFree(GetProcessHeap(), 0, adst);
            }
        }
    }
    if (asrc != sbuf) HeapFree(GetProcessHeap(), 0, asrc);
    return ret;
}

static LCID locale_name_to_lcid(LPCWSTR name) {
    if (!name || name[0] == 0) return LOCALE_INVARIANT;
    if (str_ieq_w_a(name, "!x-sys-default-locale")) return LOCALE_USER_DEFAULT;
    if (str_ieq_w_a(name, "en-US")) return 0x0409u;
    if (str_ieq_w_a(name, "ja-JP")) return 0x0411u;
    return LOCALE_USER_DEFAULT;
}

int WINAPI shim_LCMapStringEx(LPCWSTR lpLocaleName, DWORD dwMapFlags, LPCWSTR lpSrcStr, int cchSrc,
                              LPWSTR lpDestStr, int cchDest, LPVOID lpVerInfo, LPVOID lpRes, LPARAM sortHandle) {
    (void)lpVerInfo; (void)lpRes; (void)sortHandle;
    return shim_LCMapStringW(locale_name_to_lcid(lpLocaleName), dwMapFlags, lpSrcStr, cchSrc, lpDestStr, cchDest);
}

int WINAPI shim_CompareStringW(LCID locale, DWORD dwCmpFlags,
                               LPCWSTR lpS1, int cch1, LPCWSTR lpS2, int cch2) {
    if (!lpS1 || !lpS2) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    int l1 = (cch1 < 0) ? (int)str_len_w(lpS1) : cch1;
    int l2 = (cch2 < 0) ? (int)str_len_w(lpS2) : cch2;
    int a1 = (l1 > 0) ? WideCharToMultiByte(CP_ACP, 0, lpS1, l1, NULL, 0, NULL, NULL) : 0;
    int a2 = (l2 > 0) ? WideCharToMultiByte(CP_ACP, 0, lpS2, l2, NULL, 0, NULL, NULL) : 0;
    char b1[256], b2[256];
    char *s1 = (a1 < (int)sizeof(b1)) ? b1 : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)a1 + 1);
    char *s2 = (a2 < (int)sizeof(b2)) ? b2 : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)a2 + 1);
    if (!s1 || !s2) {
        if (s1 && s1 != b1) HeapFree(GetProcessHeap(), 0, s1);
        if (s2 && s2 != b2) HeapFree(GetProcessHeap(), 0, s2);
        return 0;
    }
    if (a1 > 0) WideCharToMultiByte(CP_ACP, 0, lpS1, l1, s1, a1, NULL, NULL);
    if (a2 > 0) WideCharToMultiByte(CP_ACP, 0, lpS2, l2, s2, a2, NULL, NULL);
    s1[a1] = '\0'; s2[a2] = '\0';
    int ret = CompareStringA(locale, dwCmpFlags, s1, a1, s2, a2);
    if (s1 != b1) HeapFree(GetProcessHeap(), 0, s1);
    if (s2 != b2) HeapFree(GetProcessHeap(), 0, s2);
    return ret;
}

int WINAPI shim_GetLocaleInfoW(LCID locale, LCTYPE lcType, LPWSTR lpLCData, int cchData) {
    if (lcType & LOCALE_RETURN_NUMBER) {
        return GetLocaleInfoA(locale, lcType, (LPSTR)lpLCData, cchData * (int)sizeof(WCHAR));
    }
    char abuf[512];
    int got = GetLocaleInfoA(locale, lcType, abuf, sizeof(abuf));
    if (got <= 0) return 0;
    int need = MultiByteToWideChar(CP_ACP, 0, abuf, got, NULL, 0);
    if (cchData == 0) return need;
    if (!lpLCData || cchData < need) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    return MultiByteToWideChar(CP_ACP, 0, abuf, got, lpLCData, cchData);
}

int WINAPI shim_GetLocaleInfoEx(LPCWSTR lpLocaleName, LCTYPE lcType, LPWSTR lpLCData, int cchData) {
    return shim_GetLocaleInfoW(locale_name_to_lcid(lpLocaleName), lcType, lpLCData, cchData);
}

static LOCALE_ENUMPROCW g_enum_loc_cb = NULL;
static BOOL CALLBACK enum_locales_thunk(LPSTR lpLocaleString) {
    if (!g_enum_loc_cb) return FALSE;
    WCHAR wbuf[32];
    MultiByteToWideChar(CP_ACP, 0, lpLocaleString, -1, wbuf, 32);
    wbuf[31] = 0;
    return g_enum_loc_cb(wbuf);
}

BOOL WINAPI shim_EnumSystemLocalesW(LOCALE_ENUMPROCW lpLocaleEnumProc, DWORD dwFlags) {
    LOCALE_ENUMPROCW prev = g_enum_loc_cb;
    g_enum_loc_cb = lpLocaleEnumProc;
    BOOL ok = EnumSystemLocalesA(enum_locales_thunk, dwFlags);
    g_enum_loc_cb = prev;
    return ok;
}

BOOL WINAPI shim_WriteConsoleW(HANDLE hConsoleOutput, const VOID *lpBuffer,
                               DWORD nNumberOfCharsToWrite, LPDWORD lpNumberOfCharsWritten,
                               LPVOID lpReserved) {
    if (lpNumberOfCharsWritten) *lpNumberOfCharsWritten = 0;
    if (!lpBuffer || nNumberOfCharsToWrite == 0) return TRUE;
    int need = WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)lpBuffer, (int)nNumberOfCharsToWrite,
                                   NULL, 0, NULL, NULL);
    if (need <= 0) return FALSE;
    char sbuf[512];
    char *abuf = (need <= (int)sizeof(sbuf)) ? sbuf : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need);
    if (!abuf) return FALSE;
    WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)lpBuffer, (int)nNumberOfCharsToWrite, abuf, need, NULL, NULL);
    DWORD written = 0;
    BOOL ok = WriteConsoleA(hConsoleOutput, abuf, (DWORD)need, &written, lpReserved);
    if (!ok) ok = WriteFile(hConsoleOutput, abuf, (DWORD)need, &written, NULL);
    if (abuf != sbuf) HeapFree(GetProcessHeap(), 0, abuf);
    if (ok && lpNumberOfCharsWritten) *lpNumberOfCharsWritten = nNumberOfCharsToWrite;
    return ok;
}
