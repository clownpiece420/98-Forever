/*
 * th98_k32.c - Minimal, freestanding Win98 SE KERNEL32 compatibility shim
 *              for Touhou 12 (UFO) & Touhou 15 (LoLK) without KernelEx.
 *
 * Build:
 *   make   (see Makefile)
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

static uint32_t g_ptr_cookie = 0xA55A1337u;
static char g_appdata_fallback[MAX_PATH];
static DWORD g_appdata_len = 0;

/* Static wide buffers for GetStartupInfoW (lifetime = process) */
static WCHAR g_si_reserved[256];
static WCHAR g_si_desktop[256];
static WCHAR g_si_title[512];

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

static const WCHAR *strip_ext_prefix(const WCHAR *ws) {
    if (ws && ws[0] == L'\\' && ws[1] == L'\\' && ws[2] == L'?' && ws[3] == L'\\')
        return ws + 4;
    return ws;
}

/* Convert NUL-terminated UTF-16 string to ANSI into caller stack buf or HeapAlloc */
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

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst;
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_ptr_cookie = (GetTickCount() ^ (GetCurrentProcessId() << 16) ^ 0xA55A1337u) | 1u;
        init_appdata_fallback();
    }
    return TRUE;
}

/* ---------- 1. Missing XP/2000+ APIs ---------- */

PVOID WINAPI shim_EncodePointer(PVOID ptr) {
    return (PVOID)((uintptr_t)ptr ^ (uintptr_t)g_ptr_cookie);
}

PVOID WINAPI shim_DecodePointer(PVOID ptr) {
    return (PVOID)((uintptr_t)ptr ^ (uintptr_t)g_ptr_cookie);
}

BOOL WINAPI shim_SetFilePointerEx(HANDLE hFile, LARGE_INTEGER liDist,
                                  PLARGE_INTEGER lpNewFilePointer, DWORD dwMoveMethod) {
    LONG hi = liDist.HighPart;
    DWORD lo = SetFilePointer(hFile, liDist.LowPart, &hi, dwMoveMethod);
    if (lo == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) {
        return FALSE;
    }
    if (lpNewFilePointer) {
        lpNewFilePointer->LowPart = lo;
        lpNewFilePointer->HighPart = hi;
    }
    return TRUE;
}

BOOL WINAPI shim_GetModuleHandleExW(DWORD dwFlags, LPCWSTR lpModuleName, HMODULE *phModule) {
    if (!phModule) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *phModule = NULL;

    HMODULE hm = NULL;
    if (dwFlags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!lpModuleName || !VirtualQuery((LPCVOID)lpModuleName, &mbi, sizeof(mbi))) {
            SetLastError(ERROR_MOD_NOT_FOUND);
            return FALSE;
        }
        hm = (HMODULE)mbi.AllocationBase;
        if (!hm) {
            SetLastError(ERROR_MOD_NOT_FOUND);
            return FALSE;
        }
        if (!(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
            char path[MAX_PATH];
            if (GetModuleFileNameA(hm, path, MAX_PATH) > 0) {
                LoadLibraryA(path);
            }
        }
        *phModule = hm;
        return TRUE;
    }

    if (!lpModuleName) {
        hm = GetModuleHandleA(NULL);
        if (!hm) return FALSE;
        if (!(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
            char path[MAX_PATH];
            if (GetModuleFileNameA(hm, path, MAX_PATH) > 0) {
                LoadLibraryA(path);
            }
        }
        *phModule = hm;
        return TRUE;
    }

    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpModuleName, buf, sizeof(buf), &hp);
    if (!ansi) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }
    hm = GetModuleHandleA(ansi);
    if (hm && !(dwFlags & GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT)) {
        LoadLibraryA(ansi);
    }
    free_if_heap(ansi, hp);
    if (!hm) return FALSE;
    *phModule = hm;
    return TRUE;
}

/* ---------- 2. Win98SE Quirk Fixes ---------- */

BOOL WINAPI shim_InitializeCriticalSectionAndSpinCount(LPCRITICAL_SECTION lpCS, DWORD dwSpinCount) {
    (void)dwSpinCount;
    InitializeCriticalSection(lpCS);
    return TRUE;
}

static uint32_t read_cpuid_edx(void) {
    uint32_t eax_r = 1, ebx_r, ecx_r, edx_r;
    __asm__ __volatile__(
        "cpuid"
        : "+a"(eax_r), "=b"(ebx_r), "=c"(ecx_r), "=d"(edx_r)
        :
        : "cc"
    );
    return edx_r;
}

BOOL WINAPI shim_IsProcessorFeaturePresent(DWORD feature) {
    if (feature == PF_XMMI_INSTRUCTIONS_AVAILABLE) {
        return (read_cpuid_edx() & (1u << 25)) ? TRUE : FALSE;
    }
    if (feature == PF_XMMI64_INSTRUCTIONS_AVAILABLE) {
        return (read_cpuid_edx() & (1u << 26)) ? TRUE : FALSE;
    }
    return IsProcessorFeaturePresent(feature);
}

DWORD WINAPI shim_GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize) {
    DWORD r = GetEnvironmentVariableA(lpName, lpBuffer, nSize);
    if (r == 0 && str_ieq_a(lpName, "APPDATA") && g_appdata_len > 0) {
        if (!lpBuffer || nSize <= g_appdata_len) {
            return g_appdata_len + 1;
        }
        copy_mem(lpBuffer, g_appdata_fallback, g_appdata_len + 1);
        return g_appdata_len;
    }
    return r;
}

/* ---------- 3. Unicode (*W) Thunks for Win98SE ---------- */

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
        g_si_reserved[255] = 0;
        lpSI->lpReserved = g_si_reserved;
    }
    if (sia.lpDesktop) {
        MultiByteToWideChar(CP_ACP, 0, sia.lpDesktop, -1, g_si_desktop, 256);
        g_si_desktop[255] = 0;
        lpSI->lpDesktop = g_si_desktop;
    }
    if (sia.lpTitle) {
        MultiByteToWideChar(CP_ACP, 0, sia.lpTitle, -1, g_si_title, 512);
        g_si_title[511] = 0;
        lpSI->lpTitle = g_si_title;
    }
}

DWORD WINAPI shim_GetModuleFileNameW(HMODULE hMod, LPWSTR lpFilename, DWORD nSize) {
    char buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameA(hMod, buf, sizeof(buf));
    if (n == 0) return 0;
    if (!lpFilename || nSize == 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    int wlen = MultiByteToWideChar(CP_ACP, 0, buf, (int)n, NULL, 0);
    if (wlen <= 0) return 0;
    if ((DWORD)wlen >= nSize) {
        WCHAR tmp[MAX_PATH * 2];
        int actual = MultiByteToWideChar(CP_ACP, 0, buf, (int)n, tmp, MAX_PATH * 2);
        DWORD copy_n = (nSize > 0) ? (nSize - 1) : 0;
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

HMODULE WINAPI shim_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    if (!lpLibFileName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpLibFileName), buf, sizeof(buf), &hp);
    if (!ansi) return NULL;
    DWORD clean_flags = dwFlags & ~LOAD_LIBRARY_SEARCH_MASK;
    HMODULE hm = LoadLibraryExA(ansi, hFile, clean_flags);
    free_if_heap(ansi, hp);
    return hm;
}

HANDLE WINAPI shim_CreateFileW(LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
                               LPSECURITY_ATTRIBUTES lpSA, DWORD dwCreationDisposition,
                               DWORD dwFlagsAndAttributes, HANDLE hTemplateFile) {
    if (!lpFileName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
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
    if (!lpPathName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpPathName), buf, sizeof(buf), &hp);
    if (!ansi) return FALSE;
    BOOL ok = CreateDirectoryA(ansi, lpSA);
    free_if_heap(ansi, hp);
    return ok;
}

BOOL WINAPI shim_DeleteFileW(LPCWSTR lpFileName) {
    if (!lpFileName) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    char buf[MAX_PATH * 2];
    int hp = 0;
    char *ansi = wstr_to_astr(strip_ext_prefix(lpFileName), buf, sizeof(buf), &hp);
    if (!ansi) return FALSE;
    BOOL ok = DeleteFileA(ansi);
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

HANDLE WINAPI shim_CreateSemaphoreW(LPSECURITY_ATTRIBUTES lpSA, LONG lInitCount,
                                    LONG lMaxCount, LPCWSTR lpName) {
    char buf[MAX_PATH];
    int hp = 0;
    char *ansi = wstr_to_astr(lpName, buf, sizeof(buf), &hp);
    HANDLE h = CreateSemaphoreA(lpSA, lInitCount, lMaxCount, ansi);
    free_if_heap(ansi, hp);
    return h;
}

VOID WINAPI shim_OutputDebugStringW(LPCWSTR lpOutputString) {
    if (!lpOutputString) return;
    char buf[1024];
    int hp = 0;
    char *ansi = wstr_to_astr(lpOutputString, buf, sizeof(buf), &hp);
    if (ansi) {
        OutputDebugStringA(ansi);
        free_if_heap(ansi, hp);
    }
}

LPWCH WINAPI shim_GetEnvironmentStringsW(VOID) {
    LPCH ablk = GetEnvironmentStrings();
    if (!ablk) return NULL;

    /* Walk double-NUL block to find length & check if APPDATA= exists */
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
    int alen = (int)(p - ablk) + 1; /* includes final double-NUL */
    int wlen = MultiByteToWideChar(CP_ACP, 0, ablk, alen, NULL, 0);
    if (wlen <= 0) {
        FreeEnvironmentStringsA(ablk);
        return NULL;
    }

    int extra_w = 0;
    char app_entry[MAX_PATH + 16];
    int app_entry_len = 0;
    if (!has_appdata && g_appdata_len > 0) {
        copy_mem(app_entry, "APPDATA=", 8);
        copy_mem(app_entry + 8, g_appdata_fallback, g_appdata_len + 1);
        app_entry_len = 8 + (int)g_appdata_len + 1; /* includes NUL */
        extra_w = MultiByteToWideChar(CP_ACP, 0, app_entry, app_entry_len, NULL, 0);
    }

    WCHAR *wblk = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)(wlen + extra_w + 2) * sizeof(WCHAR));
    if (!wblk) {
        FreeEnvironmentStringsA(ablk);
        return NULL;
    }
    MultiByteToWideChar(CP_ACP, 0, ablk, alen, wblk, wlen);
    FreeEnvironmentStringsA(ablk);

    if (extra_w > 0) {
        /* Insert APPDATA=... right before final terminating NUL */
        MultiByteToWideChar(CP_ACP, 0, app_entry, app_entry_len, wblk + (wlen - 1), extra_w);
        wblk[wlen - 1 + extra_w] = 0;
    }
    return wblk;
}

BOOL WINAPI shim_FreeEnvironmentStringsW(LPWCH lpszEnvBlock) {
    if (!lpszEnvBlock) return TRUE;
    return HeapFree(GetProcessHeap(), 0, lpszEnvBlock);
}

BOOL WINAPI shim_GetStringTypeW(DWORD dwInfoType, LPCWSTR lpSrcStr, int cchSrc, LPWORD lpCharType) {
    /* Try native Win98SE first (GetStringTypeW actually works on many Win98SE builds) */
    SetLastError(0);
    if (GetStringTypeW(dwInfoType, lpSrcStr, cchSrc, lpCharType)) return TRUE;
    if (GetLastError() != ERROR_CALL_NOT_IMPLEMENTED) return FALSE;

    if (!lpSrcStr || !lpCharType) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int len = (cchSrc < 0) ? (int)str_len_w(lpSrcStr) + 1 : cchSrc;
    for (int i = 0; i < len; i++) {
        char mb[4];
        WORD ct = 0;
        int n = WideCharToMultiByte(CP_ACP, 0, &lpSrcStr[i], 1, mb, sizeof(mb), NULL, NULL);
        if (n > 0) GetStringTypeA(LOCALE_USER_DEFAULT, dwInfoType, mb, n, &ct);
        lpCharType[i] = ct;
    }
    return TRUE;
}

int WINAPI shim_LCMapStringW(LCID locale, DWORD dwMapFlags, LPCWSTR lpSrcStr, int cchSrc,
                             LPWSTR lpDestStr, int cchDest) {
    if (!lpSrcStr || cchSrc == 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    int slen = (cchSrc < 0) ? (int)str_len_w(lpSrcStr) + 1 : cchSrc;
    int alen = WideCharToMultiByte(CP_ACP, 0, lpSrcStr, slen, NULL, 0, NULL, NULL);
    if (alen <= 0) return 0;

    char sbuf[512];
    char *asrc = (alen <= (int)sizeof(sbuf)) ? sbuf : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)alen);
    if (!asrc) return 0;
    WideCharToMultiByte(CP_ACP, 0, lpSrcStr, slen, asrc, alen, NULL, NULL);

    int ret = 0;
    if (dwMapFlags & LCMAP_SORTKEY) {
        /* Output is raw bytes, cchDest is byte count */
        ret = LCMapStringA(locale, dwMapFlags, asrc, alen, (LPSTR)lpDestStr, cchDest);
    } else {
        int need_a = LCMapStringA(locale, dwMapFlags, asrc, alen, NULL, 0);
        if (need_a > 0) {
            char dbuf[512];
            char *adst = (need_a <= (int)sizeof(dbuf)) ? dbuf : (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need_a);
            if (adst) {
                int got = LCMapStringA(locale, dwMapFlags, asrc, alen, adst, need_a);
                if (got > 0) {
                    ret = MultiByteToWideChar(CP_ACP, 0, adst, got,
                                              (cchDest > 0) ? lpDestStr : NULL, cchDest);
                }
                if (adst != dbuf) HeapFree(GetProcessHeap(), 0, adst);
            }
        }
    }
    if (asrc != sbuf) HeapFree(GetProcessHeap(), 0, asrc);
    return ret;
}

int WINAPI shim_CompareStringW(LCID locale, DWORD dwCmpFlags,
                               LPCWSTR lpS1, int cch1, LPCWSTR lpS2, int cch2) {
    if (!lpS1 || !lpS2) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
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
    s1[a1] = '\0';
    s2[a2] = '\0';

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
    if (!lpLCData || cchData < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    return MultiByteToWideChar(CP_ACP, 0, abuf, got, lpLCData, cchData);
}

int WINAPI shim_GetDateFormatW(LCID locale, DWORD dwFlags, const SYSTEMTIME *lpDate,
                               LPCWSTR lpFormat, LPWSTR lpDateStr, int cchDate) {
    char fbuf[128];
    int hp = 0;
    char *afmt = wstr_to_astr(lpFormat, fbuf, sizeof(fbuf), &hp);
    char abuf[256];
    int got = GetDateFormatA(locale, dwFlags, lpDate, afmt, abuf, sizeof(abuf));
    free_if_heap(afmt, hp);
    if (got <= 0) return 0;
    int need = MultiByteToWideChar(CP_ACP, 0, abuf, got, NULL, 0);
    if (cchDate == 0) return need;
    if (!lpDateStr || cchDate < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    return MultiByteToWideChar(CP_ACP, 0, abuf, got, lpDateStr, cchDate);
}

int WINAPI shim_GetTimeFormatW(LCID locale, DWORD dwFlags, const SYSTEMTIME *lpTime,
                               LPCWSTR lpFormat, LPWSTR lpTimeStr, int cchTime) {
    char fbuf[128];
    int hp = 0;
    char *afmt = wstr_to_astr(lpFormat, fbuf, sizeof(fbuf), &hp);
    char abuf[256];
    int got = GetTimeFormatA(locale, dwFlags, lpTime, afmt, abuf, sizeof(abuf));
    free_if_heap(afmt, hp);
    if (got <= 0) return 0;
    int need = MultiByteToWideChar(CP_ACP, 0, abuf, got, NULL, 0);
    if (cchTime == 0) return need;
    if (!lpTimeStr || cchTime < need) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    return MultiByteToWideChar(CP_ACP, 0, abuf, got, lpTimeStr, cchTime);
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

BOOL WINAPI shim_ReadConsoleW(HANDLE hConsoleInput, LPVOID lpBuffer,
                              DWORD nNumberOfCharsToRead, LPDWORD lpNumberOfCharsRead,
                              LPVOID lpReserved) {
    if (lpNumberOfCharsRead) *lpNumberOfCharsRead = 0;
    if (!lpBuffer || nNumberOfCharsToRead == 0) return TRUE;
    char sbuf[512];
    DWORD cap = (nNumberOfCharsToRead <= sizeof(sbuf)) ? nNumberOfCharsToRead : (DWORD)sizeof(sbuf);
    DWORD aread = 0;
    BOOL ok = ReadConsoleA(hConsoleInput, sbuf, cap, &aread, lpReserved);
    if (!ok) return FALSE;
    int wgot = MultiByteToWideChar(CP_ACP, 0, sbuf, (int)aread, (LPWSTR)lpBuffer, (int)nNumberOfCharsToRead);
    if (lpNumberOfCharsRead) *lpNumberOfCharsRead = (wgot > 0) ? (DWORD)wgot : 0;
    return TRUE;
}
