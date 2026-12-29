/*
 * gdiplus_stub.c - Minimal freestanding gdiplus.dll stub for Touhou 20 on Win98 SE.
 * Touhou 20 only uses GDI+ for PNG screenshot saving; startup/shutdown succeed cleanly.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}

LPVOID WINAPI GdipAlloc(SIZE_T size) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

VOID WINAPI GdipFree(LPVOID ptr) {
    if (ptr) HeapFree(GetProcessHeap(), 0, ptr);
}

DWORD WINAPI GdiplusStartup(ULONG_PTR *token, LPCVOID input, LPVOID output) {
    (void)input; (void)output;
    if (token) *token = 0x50494447u;
    return 0; /* Ok */
}

VOID WINAPI GdiplusShutdown(ULONG_PTR token) {
    (void)token;
}

DWORD WINAPI GdipCreateBitmapFromHBITMAP(HBITMAP hbm, HPALETTE hpal, LPVOID *bitmap) {
    (void)hbm; (void)hpal;
    if (bitmap) *bitmap = NULL;
    return 2; /* InvalidParameter / gracefully skips screenshot */
}

DWORD WINAPI GdipCloneImage(LPVOID image, LPVOID *clone) {
    (void)image;
    if (clone) *clone = NULL;
    return 2;
}

DWORD WINAPI GdipDisposeImage(LPVOID image) {
    (void)image;
    return 0;
}

DWORD WINAPI GdipSaveImageToFile(LPVOID image, LPCWSTR filename, LPCVOID clsid, LPCVOID params) {
    (void)image; (void)filename; (void)clsid; (void)params;
    return 1; /* GenericError */
}

DWORD WINAPI GdipGetImageEncodersSize(UINT *numEncoders, UINT *size) {
    if (numEncoders) *numEncoders = 0;
    if (size) *size = 0;
    return 0; /* Ok */
}

DWORD WINAPI GdipGetImageEncoders(UINT numEncoders, UINT size, LPVOID encoders) {
    (void)numEncoders; (void)size; (void)encoders;
    return 0; /* Ok */
}
