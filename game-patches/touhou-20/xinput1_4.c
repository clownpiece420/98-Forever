/*
 * xinput1_4.c - Minimal freestanding XINPUT1_4.dll stub for Win98 SE.
 * Reports ERROR_DEVICE_NOT_CONNECTED so Touhou 20 falls back to keyboard + DirectInput8.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}

DWORD WINAPI XInputGetState(DWORD dwUserIndex, LPVOID pState) {
    (void)dwUserIndex; (void)pState;
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputSetState(DWORD dwUserIndex, LPVOID pVibration) {
    (void)dwUserIndex; (void)pVibration;
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, LPVOID pCaps) {
    (void)dwUserIndex; (void)dwFlags; (void)pCaps;
    return ERROR_DEVICE_NOT_CONNECTED;
}
