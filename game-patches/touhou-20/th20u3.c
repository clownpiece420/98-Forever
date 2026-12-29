/*
 * th20u3.c - Freestanding Win98 SE USER32 Unicode + RawInput shim for Touhou 20.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = 0;
}

static int is_int_res(LPCWSTR p) {
    return (((uintptr_t)p) >> 16) == 0;
}

static LPCSTR wstr_or_res_to_a(LPCWSTR ws, char *buf, int cap, int *heap_out) {
    *heap_out = 0;
    if (!ws) return NULL;
    if (is_int_res(ws)) return (LPCSTR)ws;
    int need = WideCharToMultiByte(CP_ACP, 0, ws, -1, NULL, 0, NULL, NULL);
    if (need <= 0) { buf[0] = '\0'; return buf; }
    if (need <= cap) {
        WideCharToMultiByte(CP_ACP, 0, ws, -1, buf, cap, NULL, NULL);
        return buf;
    }
    char *hp = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)need);
    if (!hp) return NULL;
    WideCharToMultiByte(CP_ACP, 0, ws, -1, hp, need, NULL, NULL);
    *heap_out = 1;
    return hp;
}

static void free_if_heap(const void *p, int is_heap) {
    if (is_heap && p) HeapFree(GetProcessHeap(), 0, (LPVOID)p);
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}

ATOM WINAPI shim_RegisterClassW(const WNDCLASSW *wcw) {
    if (!wcw) return 0;
    WNDCLASSA wca;
    zero_mem(&wca, sizeof(wca));
    wca.style         = wcw->style;
    wca.lpfnWndProc   = wcw->lpfnWndProc;
    wca.cbClsExtra    = wcw->cbClsExtra;
    wca.cbWndExtra    = wcw->cbWndExtra;
    wca.hInstance     = wcw->hInstance;
    wca.hIcon         = wcw->hIcon;
    wca.hCursor       = wcw->hCursor;
    wca.hbrBackground = wcw->hbrBackground;

    char mbuf[256], cbuf[256];
    int hm = 0, hc = 0;
    wca.lpszMenuName  = wstr_or_res_to_a(wcw->lpszMenuName, mbuf, sizeof(mbuf), &hm);
    wca.lpszClassName = wstr_or_res_to_a(wcw->lpszClassName, cbuf, sizeof(cbuf), &hc);
    ATOM a = RegisterClassA(&wca);
    free_if_heap(wca.lpszMenuName, hm);
    free_if_heap(wca.lpszClassName, hc);
    return a;
}

HWND WINAPI shim_CreateWindowExW(DWORD exStyle, LPCWSTR className, LPCWSTR windowName,
                                 DWORD style, int x, int y, int w, int h,
                                 HWND parent, HMENU menu, HINSTANCE hInst, LPVOID lpParam) {
    char cbuf[256], wbuf[512];
    int hc = 0, hw = 0;
    LPCSTR cls = wstr_or_res_to_a(className, cbuf, sizeof(cbuf), &hc);
    LPCSTR wnd = wstr_or_res_to_a(windowName, wbuf, sizeof(wbuf), &hw);
    HWND hwnd = CreateWindowExA(exStyle, cls, wnd, style, x, y, w, h, parent, menu, hInst, lpParam);
    free_if_heap(cls, hc);
    free_if_heap(wnd, hw);
    return hwnd;
}

LRESULT WINAPI shim_DefWindowProcW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return DefWindowProcA(hwnd, msg, wp, lp);
}

LRESULT WINAPI shim_SendMessageW(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SETTEXT && lp) {
        char buf[512]; int hp = 0;
        LPCSTR a = wstr_or_res_to_a((LPCWSTR)lp, buf, sizeof(buf), &hp);
        LRESULT r = SendMessageA(hwnd, msg, wp, (LPARAM)a);
        free_if_heap(a, hp);
        return r;
    }
    return SendMessageA(hwnd, msg, wp, lp);
}

BOOL WINAPI shim_PeekMessageW(LPMSG msg, HWND hwnd, UINT fMin, UINT fMax, UINT remove) {
    return PeekMessageA(msg, hwnd, fMin, fMax, remove);
}

LRESULT WINAPI shim_DispatchMessageW(const MSG *msg) {
    return DispatchMessageA(msg);
}

BOOL WINAPI shim_IsDialogMessageW(HWND hDlg, LPMSG lpMsg) {
    return IsDialogMessageA(hDlg, lpMsg);
}

LONG WINAPI shim_SetWindowLongW(HWND hwnd, int nIndex, LONG dwNewLong) {
    return SetWindowLongA(hwnd, nIndex, dwNewLong);
}

HWND WINAPI shim_CreateDialogParamW(HINSTANCE hInst, LPCWSTR lpTmpl, HWND parent,
                                    DLGPROC dlgProc, LPARAM initParam) {
    char tbuf[256]; int ht = 0;
    LPCSTR tmpl = wstr_or_res_to_a(lpTmpl, tbuf, sizeof(tbuf), &ht);
    HWND h = CreateDialogParamA(hInst, tmpl, parent, dlgProc, initParam);
    free_if_heap(tmpl, ht);
    return h;
}

HCURSOR WINAPI shim_LoadCursorW(HINSTANCE hInst, LPCWSTR lpCursorName) {
    char cbuf[256]; int hc = 0;
    LPCSTR cname = wstr_or_res_to_a(lpCursorName, cbuf, sizeof(cbuf), &hc);
    HCURSOR cur = LoadCursorA(hInst, cname);
    free_if_heap(cname, hc);
    return cur;
}

int WINAPI shim_MessageBoxW(HWND hwnd, LPCWSTR text, LPCWSTR caption, UINT type) {
    char tbuf[1024], cbuf[256];
    int ht = 0, hc = 0;
    LPCSTR at = wstr_or_res_to_a(text, tbuf, sizeof(tbuf), &ht);
    LPCSTR ac = wstr_or_res_to_a(caption, cbuf, sizeof(cbuf), &hc);
    int r = MessageBoxA(hwnd, at, ac, type);
    free_if_heap(at, ht);
    free_if_heap(ac, hc);
    return r;
}

BOOL WINAPI shim_SystemParametersInfoW(UINT uiAction, UINT uiParam, PVOID pvParam, UINT fWinIni) {
    return SystemParametersInfoA(uiAction, uiParam, pvParam, fWinIni);
}

BOOL WINAPI shim_EnumDisplaySettingsW(LPCWSTR lpszDeviceName, DWORD iModeNum, DEVMODEW *lpDevModeW) {
    if (!lpDevModeW) return FALSE;
    char dbuf[128]; int hd = 0;
    LPCSTR dev = wstr_or_res_to_a(lpszDeviceName, dbuf, sizeof(dbuf), &hd);

    DEVMODEA dma;
    zero_mem(&dma, sizeof(dma));
    dma.dmSize = sizeof(dma);
    BOOL ok = EnumDisplaySettingsA(dev, iModeNum, &dma);
    free_if_heap(dev, hd);
    if (!ok) return FALSE;

    WORD orig_size = lpDevModeW->dmSize;
    zero_mem(lpDevModeW, sizeof(DEVMODEW));
    MultiByteToWideChar(CP_ACP, 0, (LPCSTR)dma.dmDeviceName, -1, lpDevModeW->dmDeviceName, CCHDEVICENAME);
    lpDevModeW->dmDeviceName[CCHDEVICENAME - 1] = 0;
    lpDevModeW->dmSpecVersion      = dma.dmSpecVersion;
    lpDevModeW->dmDriverVersion    = dma.dmDriverVersion;
    lpDevModeW->dmSize             = orig_size ? orig_size : (WORD)sizeof(DEVMODEW);
    lpDevModeW->dmDriverExtra      = 0;
    lpDevModeW->dmFields           = dma.dmFields;
    lpDevModeW->dmPosition         = dma.dmPosition;
    lpDevModeW->dmDisplayOrientation = dma.dmDisplayOrientation;
    lpDevModeW->dmDisplayFixedOutput = dma.dmDisplayFixedOutput;
    lpDevModeW->dmColor            = dma.dmColor;
    lpDevModeW->dmDuplex           = dma.dmDuplex;
    lpDevModeW->dmYResolution      = dma.dmYResolution;
    lpDevModeW->dmTTOption         = dma.dmTTOption;
    lpDevModeW->dmCollate          = dma.dmCollate;
    MultiByteToWideChar(CP_ACP, 0, (LPCSTR)dma.dmFormName, -1, lpDevModeW->dmFormName, CCHFORMNAME);
    lpDevModeW->dmFormName[CCHFORMNAME - 1] = 0;
    lpDevModeW->dmLogPixels        = dma.dmLogPixels;
    lpDevModeW->dmBitsPerPel       = dma.dmBitsPerPel;
    lpDevModeW->dmPelsWidth        = dma.dmPelsWidth;
    lpDevModeW->dmPelsHeight       = dma.dmPelsHeight;
    lpDevModeW->dmDisplayFlags     = dma.dmDisplayFlags;
    lpDevModeW->dmDisplayFrequency = dma.dmDisplayFrequency;
    return TRUE;
}

BOOL WINAPI shim_RegisterRawInputDevices(LPCVOID pDevices, UINT uiNumDevices, UINT cbSize) {
    (void)pDevices; (void)uiNumDevices; (void)cbSize;
    return TRUE;
}

UINT WINAPI shim_GetRawInputData(HANDLE hRawInput, UINT uiCommand, LPVOID pData,
                                 PUINT pcbSize, UINT cbSizeHeader) {
    (void)hRawInput; (void)uiCommand; (void)pData; (void)cbSizeHeader;
    if (pcbSize) *pcbSize = 0;
    return (UINT)-1;
}
