/*
 * th20w.c - Freestanding Win98 SE WINMM Unicode joystick shim for Touhou 20.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = 0;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}

MMRESULT WINAPI shim_joyGetDevCapsW(UINT_PTR uJoyID, LPJOYCAPSW pjc, UINT cbjc) {
    if (!pjc || cbjc < sizeof(JOYCAPSW)) return MMSYSERR_INVALPARAM;
    JOYCAPSA jca;
    zero_mem(&jca, sizeof(jca));
    MMRESULT r = joyGetDevCapsA(uJoyID, &jca, sizeof(jca));
    if (r != JOYERR_NOERROR) return r;

    zero_mem(pjc, sizeof(*pjc));
    pjc->wMid        = jca.wMid;
    pjc->wPid        = jca.wPid;
    MultiByteToWideChar(CP_ACP, 0, jca.szPname, -1, pjc->szPname, MAXPNAMELEN);
    pjc->wXmin       = jca.wXmin;
    pjc->wXmax       = jca.wXmax;
    pjc->wYmin       = jca.wYmin;
    pjc->wYmax       = jca.wYmax;
    pjc->wZmin       = jca.wZmin;
    pjc->wZmax       = jca.wZmax;
    pjc->wNumButtons = jca.wNumButtons;
    pjc->wPeriodMin  = jca.wPeriodMin;
    pjc->wPeriodMax  = jca.wPeriodMax;
    pjc->wRmin       = jca.wRmin;
    pjc->wRmax       = jca.wRmax;
    pjc->wUmin       = jca.wUmin;
    pjc->wUmax       = jca.wUmax;
    pjc->wVmin       = jca.wVmin;
    pjc->wVmax       = jca.wVmax;
    pjc->wCaps       = jca.wCaps;
    pjc->wMaxAxes    = jca.wMaxAxes;
    pjc->wNumAxes    = jca.wNumAxes;
    pjc->wMaxButtons = jca.wMaxButtons;
    MultiByteToWideChar(CP_ACP, 0, jca.szRegKey, -1, pjc->szRegKey, MAXPNAMELEN);
    MultiByteToWideChar(CP_ACP, 0, jca.szOEMVxD, -1, pjc->szOEMVxD, MAX_JOYSTICKOEMVXDNAME);
    return JOYERR_NOERROR;
}
