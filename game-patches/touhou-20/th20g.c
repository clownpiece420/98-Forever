/*
 * th20g.c - Freestanding Win98 SE GDI32 Unicode font/text shim for Touhou 20.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    while (n--) *p++ = 0;
}

static void copy_mem(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
}

BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved) {
    (void)hInst; (void)reason; (void)reserved;
    return TRUE;
}

HFONT WINAPI shim_CreateFontW(int cHeight, int cWidth, int cEscapement, int cOrientation,
                              int cWeight, DWORD bItalic, DWORD bUnderline, DWORD bStrikeOut,
                              DWORD iCharSet, DWORD iOutPrecision, DWORD iClipPrecision,
                              DWORD iQuality, DWORD iPitchAndFamily, LPCWSTR pszFaceName) {
    char face[LF_FACESIZE * 2];
    LPCSTR aface = NULL;
    if (pszFaceName) {
        WideCharToMultiByte(CP_ACP, 0, pszFaceName, -1, face, sizeof(face), NULL, NULL);
        face[sizeof(face) - 1] = '\0';
        aface = face;
    }
    return CreateFontA(cHeight, cWidth, cEscapement, cOrientation, cWeight,
                       bItalic, bUnderline, bStrikeOut, iCharSet, iOutPrecision,
                       iClipPrecision, iQuality, iPitchAndFamily, aface);
}

typedef struct {
    FONTENUMPROCW cb;
    LPARAM        lp;
} EnumFontCtx;

static int CALLBACK enum_font_thunk(const LOGFONTA *lfa, const TEXTMETRICA *tma,
                                    DWORD fontType, LPARAM lParam) {
    EnumFontCtx *ctx = (EnumFontCtx *)lParam;
    if (!ctx || !ctx->cb) return 0;

    ENUMLOGFONTEXW elfw;
    NEWTEXTMETRICEXW ntmw;
    zero_mem(&elfw, sizeof(elfw));
    zero_mem(&ntmw, sizeof(ntmw));

    if (lfa) {
        const ENUMLOGFONTEXA *elfa = (const ENUMLOGFONTEXA *)lfa;
        copy_mem(&elfw.elfLogFont, &elfa->elfLogFont, offsetof(LOGFONTA, lfFaceName));
        MultiByteToWideChar(CP_ACP, 0, elfa->elfLogFont.lfFaceName, -1, elfw.elfLogFont.lfFaceName, LF_FACESIZE);
        MultiByteToWideChar(CP_ACP, 0, (LPCSTR)elfa->elfFullName, -1, elfw.elfFullName, LF_FULLFACESIZE);
        MultiByteToWideChar(CP_ACP, 0, (LPCSTR)elfa->elfStyle, -1, elfw.elfStyle, LF_FACESIZE);
        MultiByteToWideChar(CP_ACP, 0, (LPCSTR)elfa->elfScript, -1, elfw.elfScript, LF_FACESIZE);
    }
    if (tma) {
        const NEWTEXTMETRICEXA *ntma = (const NEWTEXTMETRICEXA *)tma;
        ntmw.ntmTm.tmHeight           = ntma->ntmTm.tmHeight;
        ntmw.ntmTm.tmAscent           = ntma->ntmTm.tmAscent;
        ntmw.ntmTm.tmDescent          = ntma->ntmTm.tmDescent;
        ntmw.ntmTm.tmInternalLeading  = ntma->ntmTm.tmInternalLeading;
        ntmw.ntmTm.tmExternalLeading  = ntma->ntmTm.tmExternalLeading;
        ntmw.ntmTm.tmAveCharWidth     = ntma->ntmTm.tmAveCharWidth;
        ntmw.ntmTm.tmMaxCharWidth     = ntma->ntmTm.tmMaxCharWidth;
        ntmw.ntmTm.tmWeight           = ntma->ntmTm.tmWeight;
        ntmw.ntmTm.tmOverhang         = ntma->ntmTm.tmOverhang;
        ntmw.ntmTm.tmDigitizedAspectX = ntma->ntmTm.tmDigitizedAspectX;
        ntmw.ntmTm.tmDigitizedAspectY = ntma->ntmTm.tmDigitizedAspectY;
        ntmw.ntmTm.tmFirstChar        = (WCHAR)(unsigned char)ntma->ntmTm.tmFirstChar;
        ntmw.ntmTm.tmLastChar         = (WCHAR)(unsigned char)ntma->ntmTm.tmLastChar;
        ntmw.ntmTm.tmDefaultChar      = (WCHAR)(unsigned char)ntma->ntmTm.tmDefaultChar;
        ntmw.ntmTm.tmBreakChar        = (WCHAR)(unsigned char)ntma->ntmTm.tmBreakChar;
        ntmw.ntmTm.tmItalic           = ntma->ntmTm.tmItalic;
        ntmw.ntmTm.tmUnderlined       = ntma->ntmTm.tmUnderlined;
        ntmw.ntmTm.tmStruckOut        = ntma->ntmTm.tmStruckOut;
        ntmw.ntmTm.tmPitchAndFamily   = ntma->ntmTm.tmPitchAndFamily;
        ntmw.ntmTm.tmCharSet          = ntma->ntmTm.tmCharSet;
        ntmw.ntmTm.ntmFlags           = ntma->ntmTm.ntmFlags;
        ntmw.ntmTm.ntmSizeEM          = ntma->ntmTm.ntmSizeEM;
        ntmw.ntmTm.ntmCellHeight      = ntma->ntmTm.ntmCellHeight;
        ntmw.ntmTm.ntmAvgWidth        = ntma->ntmTm.ntmAvgWidth;
        ntmw.ntmFontSig               = ntma->ntmFontSig;
    }
    return ctx->cb((const LOGFONTW *)&elfw, (const TEXTMETRICW *)&ntmw, fontType, ctx->lp);
}

int WINAPI shim_EnumFontFamiliesExW(HDC hdc, LPLOGFONTW lfw, FONTENUMPROCW cb,
                                    LPARAM lParam, DWORD dwFlags) {
    LOGFONTA lfa;
    LPLOGFONTA plfa = NULL;
    if (lfw) {
        zero_mem(&lfa, sizeof(lfa));
        copy_mem(&lfa, lfw, offsetof(LOGFONTA, lfFaceName));
        WideCharToMultiByte(CP_ACP, 0, lfw->lfFaceName, -1, lfa.lfFaceName, LF_FACESIZE, NULL, NULL);
        lfa.lfFaceName[LF_FACESIZE - 1] = '\0';
        plfa = &lfa;
    }
    EnumFontCtx ctx = { cb, lParam };
    return EnumFontFamiliesExA(hdc, plfa, enum_font_thunk, (LPARAM)&ctx, dwFlags);
}

BOOL WINAPI shim_TextOutW(HDC hdc, int x, int y, LPCWSTR lpStr, int c) {
    if (TextOutW(hdc, x, y, lpStr, c)) return TRUE;
    if (!lpStr || c <= 0) return TRUE;
    char buf[512];
    int n = WideCharToMultiByte(CP_ACP, 0, lpStr, c, buf, sizeof(buf), NULL, NULL);
    if (n <= 0) return FALSE;
    return TextOutA(hdc, x, y, buf, n);
}

BOOL WINAPI shim_GetTextExtentPoint32W(HDC hdc, LPCWSTR lpStr, int c, LPSIZE psizl) {
    if (GetTextExtentPoint32W(hdc, lpStr, c, psizl)) return TRUE;
    if (!lpStr || c <= 0) {
        if (psizl) { psizl->cx = 0; psizl->cy = 0; }
        return TRUE;
    }
    char buf[512];
    int n = WideCharToMultiByte(CP_ACP, 0, lpStr, c, buf, sizeof(buf), NULL, NULL);
    if (n <= 0) return FALSE;
    return GetTextExtentPoint32A(hdc, buf, n, psizl);
}
