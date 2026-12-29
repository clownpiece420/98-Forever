/*
 * viogpu9_drv.c - 16-bit Windows 98 SE DIBENG Primary Display Driver (viogpu9.drv)
 *
 * Compiled with Open Watcom v2 16-bit wcc (-3 -bd -ms -zu -s -os -bt=windows -zl).
 * Delegates 2D GDI drawing to Win98's DIBENG.DLL directly into our PR_SHARED
 * 32-bit linear framebuffer provided by viogpu9.vxd, flushing dirty rectangles
 * automatically on BeginAccess/EndAccess over VirtIO-GPU 1.0!
 */

#include "viogpu_ioctl.h"
#include "viogpu_ddhal.h"

typedef unsigned char  BYTE;
typedef unsigned short WORD;
typedef unsigned long  DWORD;
typedef signed short   SHORT;
typedef signed long    LONG;

#define FAR            __far
#define PASCAL         __pascal
#define LOADDS         __loadds

typedef void FAR *LPVOID;
typedef BYTE FAR *LPBYTE;
typedef WORD FAR *LPWORD;
typedef DWORD FAR *LPDWORD;
typedef char FAR *LPSTR;

/* Imported Windows 16-bit KERNEL & DIBENG functions (resolved in viogpu9_drv.lnk) */
extern WORD FAR PASCAL GetPrivateProfileInt(LPSTR lpApp, LPSTR lpKey, SHORT nDef, LPSTR lpFile);
extern WORD FAR PASCAL DIB_BITBLT(LPVOID lpDestDev, SHORT wDestX, SHORT wDestY,
                                  LPVOID lpSrcDev, SHORT wSrcX, SHORT wSrcY,
                                  WORD wXext, WORD wYext, DWORD dwRop3,
                                  LPVOID lpPBrush, LPVOID lpDrawMode);
extern WORD FAR PASCAL DIB_ENABLE(LPVOID lpDev, WORD wStyle, LPSTR lpDevType, LPSTR lpOutput, LPVOID lpStuff);
extern WORD FAR PASCAL DIB_CONTROL(LPVOID lpDev, WORD wFn, LPVOID lpIn, LPVOID lpOut);
extern void FAR PASCAL DIB_BEGINACCESS(LPVOID lpDev, SHORT l, SHORT t, SHORT r, SHORT b, WORD flags);
extern void FAR PASCAL DIB_ENDACCESS(LPVOID lpDev, WORD flags);
extern void FAR PASCAL DIB_SETCURSOREXT(LPVOID lpCursor, LPVOID lpDev);
extern void FAR PASCAL DIB_MOVECURSOREXT(SHORT absX, SHORT absY, LPVOID lpDev);
extern void FAR PASCAL DIB_CHECKCURSOREXT(LPVOID lpDev);
extern WORD FAR PASCAL DIB_SETPALETTEEXT(WORD wStart, WORD wCount, LPVOID lpPal, LPVOID lpDev);

/* 16-bit ASM helpers in drv_thunks.asm */
extern void  __cdecl dbg16_outb(BYTE ch);
extern DWORD __cdecl vxd_get_pm_api(WORD dev_id);
extern void  __cdecl int2f_notify(WORD ax_val);
extern void  __cdecl int10_set_text3(void);
extern int   __cdecl vdd_get_disp_cfg(DWORD vdd_api, WORD seg_di, WORD off_di, WORD sz);
extern void  __cdecl vdd_driver_unreg(DWORD vdd_api);
extern int   __cdecl viogpu_pm_setmode(DWORD api, WORD w, WORD h, WORD bpp,
                                       DWORD *out_fb, DWORD *out_stride, DWORD *out_size);
extern int   __cdecl viogpu_pm_flush(DWORD api, WORD x, WORD y, WORD w, WORD h);
extern void  __cdecl viogpu_pm_restore_vga(DWORD api);
extern int   __cdecl viogpu_pm_get_disp_info(DWORD api, WORD *out_w, WORD *out_h);
extern int   __cdecl viogpu_pm_get_cur_buf(DWORD api, DWORD *out_lin);
extern int   __cdecl viogpu_pm_get_ddraw_mem(DWORD api, DWORD *out_shm,
                                             DWORD *out_vram, DWORD *out_vsz);
extern int   __cdecl viogpu_pm_cursor_update(DWORD api, WORD hx, WORD hy, WORD vis, DWORD pix_flag);
extern int   __cdecl viogpu_pm_cursor_move(DWORD api, WORD x, WORD y, WORD vis);
extern void  __cdecl viogpu_pm_set_palette(DWORD api, WORD start, WORD count, DWORD flat_lin);
extern WORD  __cdecl dpmi_alloc_flat_sel(DWORD lin_base, DWORD byte_size);
extern void  __cdecl dpmi_free_sel(WORD sel);
extern void  __cdecl fb_fill32_rect(WORD sel, DWORD stride, WORD x, WORD y,
                                    WORD w, WORD h, DWORD color);
extern void  __cdecl fb_copy32_rect(WORD sel, DWORD stride, WORD dx, WORD dy,
                                    WORD sx, WORD sy, WORD w, WORD h);

/* ============================================================================
 * Win9x DIBENGINE, BITMAPINFOHEADER, GDIINFO, DISPLAYINFO & DISPVALMODE
 * ============================================================================ */
#define TYPE_DIBENG         0x5250u  /* 'PR' */
#define DE_MINIDRIVER       0x0001u
#define DE_BUSY             0x0010u
#define DE_VRAM             0x8000u

#define FB_ACCESS           0x0008u

#define VALMODE_YES         0u
#define VALMODE_NO_UNKNOWN  2u

#pragma pack(push, 1)

typedef struct _DIBENGINE {
    WORD   deType;           /* +0x00 */
    WORD   deWidth;          /* +0x02 */
    WORD   deHeight;         /* +0x04 */
    WORD   deWidthBytes;     /* +0x06 */
    BYTE   dePlanes;         /* +0x08 */
    BYTE   deBitsPixel;      /* +0x09 */
    DWORD  deReserved1;      /* +0x0A */
    DWORD  deDeltaScan;      /* +0x0E */
    DWORD  delpPDevice;      /* +0x12 */
    DWORD  deBitsOffset;     /* +0x16 */
    WORD   deBitsSelector;   /* +0x1A */
    WORD   deFlags;          /* +0x1C */
    WORD   deVersion;        /* +0x1E */
    DWORD  deBitmapInfo;     /* +0x20 */
    DWORD  deBeginAccess;    /* +0x24 */
    DWORD  deEndAccess;      /* +0x28 */
    DWORD  deDriverReserved; /* +0x2C */
} DIBENGINE; /* 48 bytes */

typedef struct _BMIH {
    DWORD biSize;
    LONG  biWidth;
    LONG  biHeight;
    WORD  biPlanes;
    WORD  biBitCount;
    DWORD biCompression;
    DWORD biSizeImage;
    LONG  biXPelsPerMeter;
    LONG  biYPelsPerMeter;
    DWORD biClrUsed;
    DWORD biClrImportant;
} BMIH; /* 40 bytes */

typedef struct _GDIINFO {
    WORD  dpVersion;         /* +0x00 */
    WORD  dpTechnology;      /* +0x02 */
    WORD  dpHorzSize;        /* +0x04 */
    WORD  dpVertSize;        /* +0x06 */
    WORD  dpHorzRes;         /* +0x08 */
    WORD  dpVertRes;         /* +0x0A */
    WORD  dpBitsPixel;       /* +0x0C */
    WORD  dpPlanes;          /* +0x0E */
    WORD  dpNumBrushes;      /* +0x10 */
    WORD  dpNumPens;         /* +0x12 */
    WORD  dpFutureUse;       /* +0x14 */
    WORD  dpNumFonts;        /* +0x16 */
    WORD  dpNumColors;       /* +0x18 */
    WORD  dpDEVICEsize;      /* +0x1A */
    WORD  dpCurves;          /* +0x1C */
    WORD  dpLines;           /* +0x1E */
    WORD  dpPolygonals;      /* +0x20 */
    WORD  dpText;            /* +0x22 */
    WORD  dpClip;            /* +0x24 */
    WORD  dpRaster;          /* +0x26 */
    WORD  dpAspectX;         /* +0x28 */
    WORD  dpAspectY;         /* +0x2A */
    WORD  dpAspectXY;        /* +0x2C */
    WORD  dpStyleLen;        /* +0x2E */
    WORD  dpMLoWinX;         /* +0x30 */
    WORD  dpMLoWinY;         /* +0x32 */
    WORD  dpMLoVptX;         /* +0x34 */
    WORD  dpMLoVptY;         /* +0x36 */
    WORD  dpMHiWinX;         /* +0x38 */
    WORD  dpMHiWinY;         /* +0x3A */
    WORD  dpMHiVptX;         /* +0x3C */
    WORD  dpMHiVptY;         /* +0x3E */
    WORD  dpELoWinX;         /* +0x40 */
    WORD  dpELoWinY;         /* +0x42 */
    WORD  dpELoVptX;         /* +0x44 */
    WORD  dpELoVptY;         /* +0x46 */
    WORD  dpEHiWinX;         /* +0x48 */
    WORD  dpEHiWinY;         /* +0x4A */
    WORD  dpEHiVptX;         /* +0x4C */
    WORD  dpEHiVptY;         /* +0x4E */
    WORD  dpTwpWinX;         /* +0x50 */
    WORD  dpTwpWinY;         /* +0x52 */
    WORD  dpTwpVptX;         /* +0x54 */
    WORD  dpTwpVptY;         /* +0x56 */
    WORD  dpLogPixelsX;      /* +0x58 */
    WORD  dpLogPixelsY;      /* +0x5A */
    WORD  dpDCManage;        /* +0x5C */
    WORD  dpCaps1;           /* +0x5E */
    WORD  dpSpotSizeX;       /* +0x60 */
    WORD  dpSpotSizeY;       /* +0x62 */
    WORD  dpPalColors;       /* +0x64 */
    WORD  dpPalReserved0;    /* +0x66 */
    WORD  dpNumPalReg;       /* +0x68 */
    WORD  dpPalReserved;     /* +0x6A */
    WORD  dpColorRes;        /* +0x6C */
} GDIINFO; /* 0x6E = 110 bytes */

typedef struct _DISPLAYINFO {
    WORD  diHdrSize;
    WORD  diInfoFlags;
    DWORD diDevNodeHandle;
    char  diDriverName[16];
    WORD  diXRes;
    WORD  diYRes;
    WORD  diDPI;
    BYTE  diPlanes;
    BYTE  diBpp;
    WORD  diRefreshRateMax;
    WORD  diRefreshRateMin;
    WORD  diLowHorz;
    WORD  diHighHorz;
    WORD  diLowVert;
    WORD  diHighVert;
    DWORD diMonitorDevNodeHandle;
    BYTE  diHorzSyncPolarity;
    BYTE  diVertSyncPolarity;
    WORD  diPad;
    DWORD diPad2;
} DISPLAYINFO; /* 0x38 = 56 bytes */

typedef struct _DISPVALMODE {
    WORD dvmSize;
    WORD dvmBpp;
    WORD dvmXRes;
    WORD dvmYRes;
} DISPVALMODE;

typedef struct _CURSORSHAPE {
    SHORT csHotX;
    SHORT csHotY;
    SHORT csWidth;
    SHORT csHeight;
    SHORT csWidthBytes;
    WORD  csColor;
} CURSORSHAPE;

#define DIB_COLORSOLID      0x01u
#define ROP3_BLACKNESS      0x00000042UL
#define ROP3_SRCCOPY        0x00CC0020UL
#define ROP3_PATCOPY        0x00F00021UL
#define ROP3_WHITENESS      0x00FF0062UL

typedef struct _DIB_BRUSH32 {
    BYTE  dp32BrushFlags;
    BYTE  dp32BrushBpp;
    WORD  dp32BrushStyle;
    DWORD dp32FgColor;
    WORD  dp32Hatch;
    DWORD dp32BgColor;
    BYTE  dp32BrushMono[32];
    BYTE  dp32BrushMask[32];
    DWORD dp32BrushPixel0;
} DIB_BRUSH32;

/* ============================================================================
 * Win98 SE 16-bit DirectDraw HAL (DCICOMMAND / DDHALINFO) Structures
 * Exact byte sizes verified against Win98 DDK / MinGW ddrawi.h!
 * ============================================================================ */
#define QUERYESCSUPPORT         8u
#define DCICOMMAND              3075u
#define OPENGL_GETINFO          0x1101u

typedef struct _OPENGL_ICD_INFO_16 {
    DWORD dwVersion;        /* MUST be 2 on Win98 SE OPENGL32.DLL */
    DWORD dwDriverVersion;  /* Passed to DrvValidateVersion() */
    char  szRegName[262];   /* ANSI registry value under HKLM\...\OpenGLDrivers */
} OPENGL_ICD_INFO_16;
#define DD_HAL_VERSION          0x0100u
#define DD_VERSION              0x0200UL
#define DD_RUNTIME_VERSION      0x0700UL

#define DDCREATEDRIVEROBJECT    10UL
#define DDGET32BITDRIVERNAME    11UL
#define DDNEWCALLBACKFNS        12UL
#define DDVERSIONINFO           13UL

#define DD_ROP_SPACE            8u

#define DDPF_PALETTEINDEXED8    0x00000020UL
#define DDPF_RGB                0x00000040UL
#define DDMODEINFO_PALETTIZED   0x0001u
#define VIDMEM_ISLINEAR         0x00000001UL

#define DDHALINFO_ISPRIMARYDISPLAY  0x00000001UL
#define DDHALINFO_MODEXILLEGAL      0x00000002UL
#define DDHALINFO_GETDRIVERINFOSET  0x00000004UL
#define DDHALINFO_GETDRIVERINFO2    0x00000008UL

#define DDBD_8                  0x00000800UL
#define DDBD_16                 0x00000400UL
#define DDBD_24                 0x00000200UL
#define DDBD_32                 0x00000100UL

#define DDSCAPS_BACKBUFFER      0x00000004UL
#define DDSCAPS_COMPLEX         0x00000008UL
#define DDSCAPS_FLIP            0x00000010UL
#define DDSCAPS_FRONTBUFFER     0x00000020UL
#define DDSCAPS_OFFSCREENPLAIN  0x00000040UL
#define DDSCAPS_OVERLAY         0x00000080UL
#define DDSCAPS_PALETTE         0x00000100UL
#define DDSCAPS_PRIMARYSURFACE  0x00000200UL
#define DDSCAPS_TEXTURE         0x00001000UL
#define DDSCAPS_3DDEVICE        0x00002000UL
#define DDSCAPS_VIDEOMEMORY     0x00004000UL
#define DDSCAPS_ZBUFFER         0x00020000UL
#define DDSCAPS_MIPMAP          0x00400000UL
#define DDSCAPS_EXECUTEBUFFER   0x00800000UL
#define DDSCAPS_LOCALVIDMEM     0x10000000UL

#define DDCAPS_3D               0x00000001UL
#define DDCAPS_BLT              0x00000040UL
#define DDCAPS_BLTFOURCC        0x00000100UL
#define DDCAPS_BLTSTRETCH       0x00000200UL
#define DDCAPS_GDI              0x00000400UL
#define DDCAPS_PALETTE          0x00008000UL
#define DDCAPS_PALETTEVSYNC     0x00010000UL
#define DDCAPS_READSCANLINE     0x00020000UL
#define DDCAPS_COLORKEY         0x00400000UL
#define DDCAPS_ALPHA            0x00800000UL
#define DDCAPS_BLTCOLORFILL     0x04000000UL
#define DDCAPS_CANBLTSYSMEM     0x80000000UL

#define DDCAPS2_WIDESURFACES        0x00001000UL
#define DDCAPS2_COPYFOURCC          0x00008000UL
#define DDCAPS2_PRIMARYGAMMA        0x00020000UL
#define DDCAPS2_CANRENDERWINDOWED   0x00080000UL
#define DDCAPS2_FLIPNOVSYNC         0x00400000UL

#define DDCKEYCAPS_DESTBLT          0x00000001UL
#define DDCKEYCAPS_DESTBLTCLRSPACE  0x00000002UL
#define DDCKEYCAPS_SRCBLT           0x00000200UL
#define DDCKEYCAPS_SRCBLTCLRSPACE   0x00000400UL

#define DDPCAPS_8BIT                0x00000004UL
#define DDPCAPS_PRIMARYSURFACE      0x00000010UL
#define DDPCAPS_ALLOW256            0x00000040UL
#define DDPCAPS_VSYNC               0x00000080UL
#define DDPCAPS_ALPHA               0x00000400UL

#define DDHAL_PALCB32_DESTROYPALETTE 0x00000001UL
#define DDHAL_PALCB32_SETENTRIES     0x00000002UL

#define DDHAL_EXEBUFCB32_CANCREATEEXEBUF    0x00000001UL
#define DDHAL_EXEBUFCB32_CREATEEXEBUF       0x00000002UL
#define DDHAL_EXEBUFCB32_DESTROYEXEBUF      0x00000004UL
#define DDHAL_EXEBUFCB32_LOCKEXEBUF         0x00000008UL
#define DDHAL_EXEBUFCB32_UNLOCKEXEBUF       0x00000010UL

#define DDFXCAPS_BLTMIRRORLEFTRIGHT 0x00000040UL
#define DDFXCAPS_BLTMIRRORUPDOWN    0x00000080UL
#define DDFXCAPS_BLTSHRINKX         0x00000400UL
#define DDFXCAPS_BLTSHRINKXN        0x00000800UL
#define DDFXCAPS_BLTSHRINKY         0x00001000UL
#define DDFXCAPS_BLTSHRINKYN        0x00002000UL
#define DDFXCAPS_BLTSTRETCHX        0x00004000UL
#define DDFXCAPS_BLTSTRETCHXN       0x00008000UL
#define DDFXCAPS_BLTSTRETCHY        0x00010000UL
#define DDFXCAPS_BLTSTRETCHYN       0x00020000UL

#define DDHAL_CB32_DESTROYDRIVER        0x00000001UL
#define DDHAL_CB32_CREATESURFACE        0x00000002UL
#define DDHAL_CB32_WAITFORVERTICALBLANK 0x00000010UL
#define DDHAL_CB32_CANCREATESURFACE     0x00000020UL
#define DDHAL_CB32_CREATEPALETTE        0x00000040UL
#define DDHAL_CB32_GETSCANLINE          0x00000080UL
#define DDHAL_CB32_SETEXCLUSIVEMODE     0x00000100UL
#define DDHAL_CB32_FLIPTOGDISURFACE     0x00000200UL

#define DDHAL_SURFCB32_DESTROYSURFACE       0x00000001UL
#define DDHAL_SURFCB32_FLIP                 0x00000002UL
#define DDHAL_SURFCB32_LOCK                 0x00000008UL
#define DDHAL_SURFCB32_UNLOCK               0x00000010UL
#define DDHAL_SURFCB32_BLT                  0x00000020UL
#define DDHAL_SURFCB32_SETCOLORKEY          0x00000040UL
#define DDHAL_SURFCB32_ADDATTACHEDSURFACE   0x00000080UL
#define DDHAL_SURFCB32_GETBLTSTATUS         0x00000100UL
#define DDHAL_SURFCB32_GETFLIPSTATUS        0x00000200UL
#define DDHAL_SURFCB32_SETPALETTE           0x00002000UL

typedef WORD (FAR PASCAL *LPDDHAL_SETINFO_16)(LPVOID lpDDHalInfo, WORD bReset);

typedef struct _DCICMD_16 {
    DWORD dwCommand;
    DWORD dwParam1;
    DWORD dwParam2;
    DWORD dwVersion;
    DWORD dwReserved;
} DCICMD_16;

typedef struct _DD32BITDRIVERDATA_16 {
    char  szName[260];
    char  szEntryPoint[64];
    DWORD dwContext;
} DD32BITDRIVERDATA_16;

typedef struct _DDVERSIONDATA_16 {
    DWORD dwHALVersion;
    DWORD dwReserved1;
    DWORD dwReserved2;
} DDVERSIONDATA_16;

typedef struct _DDHALDDRAWFNS_16 {
    DWORD              dwSize;
    LPDDHAL_SETINFO_16 lpSetInfo;
    DWORD              lpVidMemAlloc;
    DWORD              lpVidMemFree;
} DDHALDDRAWFNS_16;

typedef struct _DDPIXELFORMAT_16 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwFourCC;
    DWORD dwRGBBitCount;
    DWORD dwRBitMask;
    DWORD dwGBitMask;
    DWORD dwBBitMask;
    DWORD dwRGBAlphaBitMask;
} DDPIXELFORMAT_16;

typedef struct _VIDMEM_16 {
    DWORD dwFlags;
    DWORD fpStart;
    DWORD fpEnd;
    DWORD ddsCaps;
    DWORD ddsCapsAlt;
    DWORD dwHeight;
} VIDMEM_16;

typedef struct _VIDMEMINFO_16 {
    DWORD            fpPrimary;
    DWORD            dwFlags;
    DWORD            dwDisplayWidth;
    DWORD            dwDisplayHeight;
    LONG             lDisplayPitch;
    DDPIXELFORMAT_16 ddpfDisplay;
    DWORD            dwOffscreenAlign;
    DWORD            dwOverlayAlign;
    DWORD            dwTextureAlign;
    DWORD            dwZBufferAlign;
    DWORD            dwAlphaAlign;
    DWORD            dwNumHeaps;
    LPVOID           pvmList;
} VIDMEMINFO_16;

typedef struct _DDCORECAPS_16 {
    DWORD dwSize;
    DWORD dwCaps;
    DWORD dwCaps2;
    DWORD dwCKeyCaps;
    DWORD dwFXCaps;
    DWORD dwFXAlphaCaps;
    DWORD dwPalCaps;
    DWORD dwSVCaps;
    DWORD dwAlphaBltConstBitDepths;
    DWORD dwAlphaBltPixelBitDepths;
    DWORD dwAlphaBltSurfaceBitDepths;
    DWORD dwAlphaOverlayConstBitDepths;
    DWORD dwAlphaOverlayPixelBitDepths;
    DWORD dwAlphaOverlaySurfaceBitDepths;
    DWORD dwZBufferBitDepths;
    DWORD dwVidMemTotal;
    DWORD dwVidMemFree;
    DWORD dwMaxVisibleOverlays;
    DWORD dwCurrVisibleOverlays;
    DWORD dwNumFourCCCodes;
    DWORD dwAlignBoundarySrc;
    DWORD dwAlignSizeSrc;
    DWORD dwAlignBoundaryDest;
    DWORD dwAlignSizeDest;
    DWORD dwAlignStrideAlign;
    DWORD dwRops[DD_ROP_SPACE];
    DWORD ddsCaps;
    DWORD dwMinOverlayStretch;
    DWORD dwMaxOverlayStretch;
    DWORD dwMinLiveVideoStretch;
    DWORD dwMaxLiveVideoStretch;
    DWORD dwMinHwCodecStretch;
    DWORD dwMaxHwCodecStretch;
    DWORD dwReserved1;
    DWORD dwReserved2;
    DWORD dwReserved3;
    DWORD dwSVBCaps;
    DWORD dwSVBCKeyCaps;
    DWORD dwSVBFXCaps;
    DWORD dwSVBRops[DD_ROP_SPACE];
    DWORD dwVSBCaps;
    DWORD dwVSBCKeyCaps;
    DWORD dwVSBFXCaps;
    DWORD dwVSBRops[DD_ROP_SPACE];
    DWORD dwSSBCaps;
    DWORD dwSSBCKeyCaps;
    DWORD dwSSBFXCaps;
    DWORD dwSSBRops[DD_ROP_SPACE];
    DWORD dwMaxVideoPorts;
    DWORD dwCurrVideoPorts;
    DWORD dwSVBCaps2;
} DDCORECAPS_16;

typedef struct _DDHALMODEINFO_16 {
    DWORD dwWidth;
    DWORD dwHeight;
    LONG  lPitch;
    DWORD dwBPP;
    WORD  wFlags;
    WORD  wRefreshRate;
    DWORD dwRBitMask;
    DWORD dwGBitMask;
    DWORD dwBBitMask;
    DWORD dwAlphaBitMask;
} DDHALMODEINFO_16;

typedef struct _DDHAL_DDCALLBACKS_16 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD DestroyDriver;
    DWORD CreateSurface;
    DWORD SetColorKey;
    DWORD SetMode;
    DWORD WaitForVerticalBlank;
    DWORD CanCreateSurface;
    DWORD CreatePalette;
    DWORD GetScanLine;
    DWORD SetExclusiveMode;
    DWORD FlipToGDISurface;
} DDHAL_DDCALLBACKS_16;

typedef struct _DDHAL_DDSURFACECALLBACKS_16 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD DestroySurface;
    DWORD Flip;
    DWORD SetClipList;
    DWORD Lock;
    DWORD Unlock;
    DWORD Blt;
    DWORD SetColorKey;
    DWORD AddAttachedSurface;
    DWORD GetBltStatus;
    DWORD GetFlipStatus;
    DWORD UpdateOverlay;
    DWORD SetOverlayPosition;
    DWORD reserved4;
    DWORD SetPalette;
} DDHAL_DDSURFACECALLBACKS_16;

typedef struct _DDHAL_DDPALETTECALLBACKS_16 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD DestroyPalette;
    DWORD SetEntries;
} DDHAL_DDPALETTECALLBACKS_16;

typedef struct _DDHAL_DDEXEBUFCALLBACKS_16 {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD CanCreateExecuteBuffer;
    DWORD CreateExecuteBuffer;
    DWORD DestroyExecuteBuffer;
    DWORD LockExecuteBuffer;
    DWORD UnlockExecuteBuffer;
} DDHAL_DDEXEBUFCALLBACKS_16;

typedef struct _DDHALINFO_16 {
    DWORD         dwSize;
    LPVOID        lpDDCallbacks;
    LPVOID        lpDDSurfaceCallbacks;
    LPVOID        lpDDPaletteCallbacks;
    VIDMEMINFO_16 vmiData;
    DDCORECAPS_16 ddCaps;
    DWORD         dwMonitorFrequency;
    DWORD         GetDriverInfo;
    DWORD         dwModeIndex;
    LPVOID        lpdwFourCC;
    DWORD         dwNumModes;
    LPVOID        lpModeInfo;
    DWORD         dwFlags;
    LPVOID        lpPDevice;
    DWORD         hInstance;
    DWORD         lpD3DGlobalDriverData;
    DWORD         lpD3DHALCallbacks;
    LPVOID        lpDDExeBufCallbacks;
} DDHALINFO_16;

VIO_STATIC_ASSERT(sizeof(DCICMD_16) == 20,                   sz_DCICMD_16);
VIO_STATIC_ASSERT(sizeof(DD32BITDRIVERDATA_16) == 328,       sz_DD32BITDRIVERDATA_16);
VIO_STATIC_ASSERT(sizeof(DDVERSIONDATA_16) == 12,            sz_DDVERSIONDATA_16);
VIO_STATIC_ASSERT(sizeof(DDHALDDRAWFNS_16) == 16,            sz_DDHALDDRAWFNS_16);
VIO_STATIC_ASSERT(sizeof(DDPIXELFORMAT_16) == 32,            sz_DDPIXELFORMAT_16);
VIO_STATIC_ASSERT(sizeof(VIDMEM_16) == 24,                   sz_VIDMEM_16);
VIO_STATIC_ASSERT(sizeof(VIDMEMINFO_16) == 80,               sz_VIDMEMINFO_16);
VIO_STATIC_ASSERT(sizeof(DDCORECAPS_16) == 316,              sz_DDCORECAPS_16);
VIO_STATIC_ASSERT(sizeof(DDHALMODEINFO_16) == 36,            sz_DDHALMODEINFO_16);
VIO_STATIC_ASSERT(sizeof(DDHAL_DDCALLBACKS_16) == 48,        sz_DDHAL_DDCALLBACKS_16);
VIO_STATIC_ASSERT(sizeof(DDHAL_DDSURFACECALLBACKS_16) == 64, sz_DDHAL_DDSURFACECALLBACKS_16);
VIO_STATIC_ASSERT(sizeof(DDHAL_DDPALETTECALLBACKS_16) == 16, sz_DDHAL_DDPALETTECALLBACKS_16);
VIO_STATIC_ASSERT(sizeof(DDHAL_DDEXEBUFCALLBACKS_16) == 28,  sz_DDHAL_DDEXEBUFCALLBACKS_16);
VIO_STATIC_ASSERT(sizeof(DDHALINFO_16) == 460,               sz_DDHALINFO_16);

#pragma pack(pop)

/* ============================================================================
 * Global Driver State (DGROUP)
 * ============================================================================ */
DWORD g_lpDriverPDevice = 0;
WORD  g_wPalettized     = 0;

static DWORD g_viogpu_api  = 0;
static DWORD g_vdd_api     = 0;
static WORD  g_wWidth      = 800;
static WORD  g_wHeight     = 600;
static WORD  g_wBpp        = 32;
static WORD  g_wDPI        = 96;
static WORD  g_wPDevSize   = sizeof(DIBENGINE);

static DWORD g_fbLin       = 0;
static DWORD g_fbStride    = 0;
static DWORD g_fbSize      = 0;
static WORD  g_fbSel       = 0;
static WORD  g_bEnabled    = 0;
static WORD  g_bRepaintDis = 0;

/* Nested BeginAccess/EndAccess dirty bounding box */
static WORD  g_accDepth    = 0;
static WORD  g_skipFlush   = 0;
static WORD  g_dirtyValid  = 0;
static WORD  g_dirtyX0     = 0;
static WORD  g_dirtyY0     = 0;
static WORD  g_dirtyX1     = 0;
static WORD  g_dirtyY1     = 0;

/* Cursor state (VirtIO-GPU 64x64 BGRA hardware cursor with automatic DIBENG fallback) */
static SHORT g_curX           = 0;
static SHORT g_curY           = 0;
static SHORT g_curHotX        = 0;
static SHORT g_curHotY        = 0;
static WORD  g_curW           = 32;
static WORD  g_curH           = 32;
static WORD  g_curPosValid    = 0;
static WORD  g_curVisible     = 0;
static WORD  g_curFlushTicks  = 0;
static WORD  g_inCursorFlush  = 0;
static DWORD g_curLin         = 0;
static WORD  g_curSel         = 0;
static WORD  g_hwCursorAvail  = 0;
static WORD  g_hwCursorActive = 0;
static WORD  g_hwCurLogged    = 0;

static DISPLAYINFO g_dispInfo;
static DWORD       g_palStage[256]; /* Dedicated 1 KB staging buffer for Win16 SetPalette */
static WORD        g_gammaRamp[3][256]; /* Shadow Win9x 3x256 16-bit gamma ramp */
static WORD        g_gammaValid = 0;
static WORD        g_gammaDirty = 0;
static DWORD       g_gammaNonId = 0UL;

/* DirectDraw 2D+3D HAL state (DGROUP) */
#define DD_MAX_MODES 36u
static LPDDHAL_SETINFO_16          g_lpDDHAL_SetInfo = 0;
static WORD                        g_ddInitSeen      = 0;
static DWORD                       g_ddShmLin        = 0;
static WORD                        g_ddShmSel        = 0;
static DWORD                       g_ddVramLin       = 0;
static DWORD                       g_ddVramSz        = 0;
static DWORD                       g_tmp_dd_shm      = 0;
static DWORD                       g_tmp_dd_vram     = 0;
static DWORD                       g_tmp_dd_vsz      = 0;
static DDHALINFO_16                g_ddHalInfo;
static DDHAL_DDCALLBACKS_16        g_ddCallbacks;
static DDHAL_DDSURFACECALLBACKS_16 g_ddSurfCallbacks;
static DDHAL_DDPALETTECALLBACKS_16 g_ddPalCallbacks;
static DDHAL_DDEXEBUFCALLBACKS_16  g_ddExeBufCallbacks;
static VIDMEM_16                   g_ddVidMem[1];
static DDHALMODEINFO_16            g_ddModes[DD_MAX_MODES];
static DWORD g_ddFourCC[5] = {
    0x32595559UL, /* YUY2 */
    0x59565955UL, /* UYVY */
    0x32315659UL, /* YV12 */
    0x30323449UL, /* I420 */
    0x56555949UL  /* IYUV */
};

/* ============================================================================
 * Minimal Port 0xE9 Diagnostics & Memory Helpers
 * ============================================================================ */
static void dbg_str(const char *s) {
    while (*s) dbg16_outb((BYTE)*s++);
}

static void dbg_dec(WORD v) {
    char b[8];
    int i = 0;
    if (v == 0) { dbg16_outb('0'); return; }
    while (v > 0 && i < 7) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i > 0) dbg16_outb((BYTE)b[--i]);
}

static void dbg_hex32(DWORD v) {
    static const char hx[] = "0123456789ABCDEF";
    int i;
    for (i = 28; i >= 0; i -= 4) dbg16_outb((BYTE)hx[(v >> i) & 0xFu]);
}

static void far_zero(LPVOID dst, WORD len) {
    LPBYTE p = (LPBYTE)dst;
    while (len--) *p++ = 0;
}

static void far_strcpy(LPSTR dst, const char *src) {
    while (*src) *dst++ = *src++;
    *dst = '\0';
}

static WORD cur_ds(void);
#pragma aux cur_ds = "mov ax, ds" value [ax];

/* DPMI 0006h: Get Segment Base Address -> 32-bit linear base (0 on failure) */
static DWORD dpmi_get_seg_base(WORD sel);
#pragma aux dpmi_get_seg_base = \
    "mov ax, 0006h" \
    "int 31h" \
    "sbb ax, ax" \
    "not ax" \
    "and dx, ax" \
    "and cx, ax" \
    "mov ax, dx" \
    "mov dx, cx" \
    parm [bx] value [dx ax] modify exact [ax cx dx];

/* Zero-CRT 16x16->32 / 16 computation of (px * 254 + dpi * 5) / (dpi * 10) */
static WORD px_to_mm(WORD px, WORD dpi);
#pragma aux px_to_mm = \
    "mov cx, 254" \
    "mul cx" \
    "mov cx, bx" \
    "shl cx, 2" \
    "add cx, bx" \
    "add ax, cx" \
    "adc dx, 0" \
    "shl cx, 1" \
    "div cx" \
    parm [ax] [bx] value [ax] modify exact [ax cx dx];

/* ============================================================================
 * Native DirectDraw 2D HAL Handshake (viogpu9.drv <-> DDRAW16 <-> viogpudd.dll)
 * ============================================================================ */
static WORD dd_mode_refresh_hz(WORD w, WORD h) {
    if ((w == 640u && h == 480u) || (w == 800u && h == 600u) ||
        (w == 1024u && h == 768u) || (w == 1152u && h == 864u) ||
        (w == 1280u && h == 1024u)) {
        return 75u;
    }
    return 60u;
}

static int dd_ensure_shm(void) {
    viogpu_ddhal_shm_t FAR *shm;

    if (!g_viogpu_api || !g_fbLin) return 0;

    if (!g_ddShmSel || !g_ddShmLin || !g_ddVramLin) {
        g_tmp_dd_shm = 0; g_tmp_dd_vram = 0; g_tmp_dd_vsz = 0;
        if (viogpu_pm_get_ddraw_mem(g_viogpu_api, &g_tmp_dd_shm,
                                    &g_tmp_dd_vram, &g_tmp_dd_vsz) != 0) {
            dbg_str("[viogpu9.drv] DDHAL: VIOGPU_PM_GET_DDRAW_MEM failed\r\n");
            return 0;
        }
        if (!g_tmp_dd_shm || !g_tmp_dd_vram || g_tmp_dd_vsz < 0x00400000UL) {
            return 0;
        }
        g_ddShmSel = dpmi_alloc_flat_sel(g_tmp_dd_shm, 4096UL);
        if (!g_ddShmSel) return 0;
        g_ddShmLin  = g_tmp_dd_shm;
        g_ddVramLin = g_tmp_dd_vram;
        g_ddVramSz  = g_tmp_dd_vsz;

        shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
        if (shm->magic != VIOGPU_DDHAL_MAGIC || shm->version != VIOGPU_DDHAL_VERSION) {
            WORD c, i;
            far_zero((LPVOID)shm, sizeof(viogpu_ddhal_shm_t));
            shm->magic              = VIOGPU_DDHAL_MAGIC;
            shm->version            = VIOGPU_DDHAL_VERSION;
            shm->gamma_gen          = 0UL;
            shm->gamma_non_identity = 0UL;
            for (c = 0u; c < 3u; c++) {
                for (i = 0u; i < 256u; i++) {
                    shm->gamma_ramp[c][i] = (u16)(i * 257u);
                }
            }
        }
    }

    shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
    if (g_gammaDirty) {
        WORD c, i;
        for (c = 0u; c < 3u; c++) {
            for (i = 0u; i < 256u; i++) {
                shm->gamma_ramp[c][i] = g_gammaRamp[c][i];
            }
        }
        shm->gamma_non_identity = g_gammaNonId;
        shm->gamma_gen++;
        g_gammaDirty = 0u;
    }
    shm->width         = (DWORD)g_wWidth;
    shm->height        = (DWORD)g_wHeight;
    shm->bpp           = (DWORD)g_wBpp;
    shm->stride        = g_fbStride;
    shm->fb_linear     = g_fbLin;
    shm->fb_size       = g_fbSize;
    shm->vram_linear   = g_ddVramLin;
    shm->vram_size     = g_ddVramSz;
    shm->monitor_hz    = (DWORD)dd_mode_refresh_hz(g_wWidth, g_wHeight);
    shm->front_fp      = g_fbLin;
    shm->lock_dirty    = 0UL;
    shm->scanout_is_3d = 0UL;
    shm->lock_refcnt   = 0UL;
    g_ddInitSeen       = 1u;
    return 1;
}

static WORD dd_add_mode(WORD idx, WORD w, WORD h, WORD bpp, WORD FAR *found) {
    DWORD pitch;
    if (idx >= DD_MAX_MODES) return idx;
    pitch = (bpp == 32u) ? ((DWORD)w << 2) : ((bpp == 16u) ? ((DWORD)w << 1) : (DWORD)w);
    pitch = (pitch + 3UL) & ~3UL;
    g_ddModes[idx].dwWidth      = w;
    g_ddModes[idx].dwHeight     = h;
    g_ddModes[idx].lPitch       = (LONG)pitch;
    g_ddModes[idx].dwBPP        = bpp;
    g_ddModes[idx].wRefreshRate = dd_mode_refresh_hz(w, h);
    if (bpp == 32u) {
        g_ddModes[idx].wFlags         = 0u;
        g_ddModes[idx].dwRBitMask     = 0x00FF0000UL;
        g_ddModes[idx].dwGBitMask     = 0x0000FF00UL;
        g_ddModes[idx].dwBBitMask     = 0x000000FFUL;
        g_ddModes[idx].dwAlphaBitMask = 0UL;
    } else if (bpp == 16u) {
        g_ddModes[idx].wFlags         = 0u;
        g_ddModes[idx].dwRBitMask     = 0x0000F800UL;
        g_ddModes[idx].dwGBitMask     = 0x000007E0UL;
        g_ddModes[idx].dwBBitMask     = 0x0000001FUL;
        g_ddModes[idx].dwAlphaBitMask = 0UL;
    } else {
        g_ddModes[idx].wFlags         = DDMODEINFO_PALETTIZED;
        g_ddModes[idx].dwRBitMask     = 0UL;
        g_ddModes[idx].dwGBitMask     = 0UL;
        g_ddModes[idx].dwBBitMask     = 0UL;
        g_ddModes[idx].dwAlphaBitMask = 0UL;
    }
    if (w == g_wWidth && h == g_wHeight && bpp == g_wBpp) {
        g_ddModes[idx].lPitch = (LONG)g_fbStride;
        *found = idx;
    }
    return (WORD)(idx + 1u);
}

static WORD dd_populate_modes(WORD FAR *out_cur_idx) {
    static const WORD std_w[] = {
        640, 800, 1024, 1152, 1280, 1280, 1280, 1360,
        1440, 1600, 1600, 1920, 2560, 3840
    };
    static const WORD std_h[] = {
        480, 600, 768, 864, 720, 800, 1024, 768,
        900, 900, 1200, 1080, 1440, 2160
    };
    static const WORD m16_w[] = { 640, 800, 1024, 1152, 1280, 1280, 1280, 1440, 1600, 1600 };
    static const WORD m16_h[] = { 480, 600,  768,  864,  720,  800, 1024,  900,  900, 1200 };
    static const WORD m8_w[]  = { 640, 800, 1024, 1280 };
    static const WORD m8_h[]  = { 480, 600,  768, 1024 };
    WORD i, cnt = 0, found = 0xFFFFu;

    far_zero((LPVOID)g_ddModes, sizeof(g_ddModes));
    for (i = 0; i < (WORD)(sizeof(std_w) / sizeof(std_w[0])); i++) {
        cnt = dd_add_mode(cnt, std_w[i], std_h[i], 32u, &found);
    }
    for (i = 0; i < (WORD)(sizeof(m16_w) / sizeof(m16_w[0])); i++) {
        cnt = dd_add_mode(cnt, m16_w[i], m16_h[i], 16u, &found);
    }
    for (i = 0; i < (WORD)(sizeof(m8_w) / sizeof(m8_w[0])); i++) {
        cnt = dd_add_mode(cnt, m8_w[i], m8_h[i], 8u, &found);
    }
    if (found == 0xFFFFu && cnt < DD_MAX_MODES) {
        cnt = dd_add_mode(cnt, g_wWidth, g_wHeight, g_wBpp, &found);
    }
    *out_cur_idx = (found == 0xFFFFu) ? 0u : found;
    return cnt;
}

static int dd_create_driver_object(WORD bReset) {
    viogpu_ddhal_shm_t FAR *shm;
    WORD num_modes, cur_idx = 0;
    DWORD fx_caps;

    if (!g_lpDDHAL_SetInfo) {
        dbg_str("[viogpu9.drv] DDHAL: SetInfo pointer NULL\r\n");
        return 0;
    }
    if (!dd_ensure_shm()) return 0;

    shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
    num_modes = dd_populate_modes(&cur_idx);

    far_zero((LPVOID)&g_ddHalInfo, sizeof(g_ddHalInfo));
    far_zero((LPVOID)&g_ddCallbacks, sizeof(g_ddCallbacks));
    far_zero((LPVOID)&g_ddSurfCallbacks, sizeof(g_ddSurfCallbacks));
    far_zero((LPVOID)&g_ddPalCallbacks, sizeof(g_ddPalCallbacks));
    far_zero((LPVOID)&g_ddExeBufCallbacks, sizeof(g_ddExeBufCallbacks));
    far_zero((LPVOID)g_ddVidMem, sizeof(g_ddVidMem));

    /* Wire 32-bit driver callbacks from viogpudd.dll */
    g_ddCallbacks.dwSize = sizeof(g_ddCallbacks);
    if (shm->cb_DestroyDriver) {
        g_ddCallbacks.DestroyDriver = shm->cb_DestroyDriver;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_DESTROYDRIVER;
    }
    if (shm->cb_CreateSurface) {
        g_ddCallbacks.CreateSurface = shm->cb_CreateSurface;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_CREATESURFACE;
    }
    if (shm->cb_WaitForVerticalBlank) {
        g_ddCallbacks.WaitForVerticalBlank = shm->cb_WaitForVerticalBlank;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_WAITFORVERTICALBLANK;
    }
    if (shm->cb_CanCreateSurface) {
        g_ddCallbacks.CanCreateSurface = shm->cb_CanCreateSurface;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_CANCREATESURFACE;
    }
    if (shm->cb_CreatePalette) {
        g_ddCallbacks.CreatePalette = shm->cb_CreatePalette;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_CREATEPALETTE;
    }
    if (shm->cb_GetScanLine) {
        g_ddCallbacks.GetScanLine = shm->cb_GetScanLine;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_GETSCANLINE;
    }
    if (shm->cb_SetExclusiveMode) {
        g_ddCallbacks.SetExclusiveMode = shm->cb_SetExclusiveMode;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_SETEXCLUSIVEMODE;
    }
    if (shm->cb_FlipToGDISurface) {
        g_ddCallbacks.FlipToGDISurface = shm->cb_FlipToGDISurface;
        g_ddCallbacks.dwFlags |= DDHAL_CB32_FLIPTOGDISURFACE;
    }

    g_ddSurfCallbacks.dwSize = sizeof(g_ddSurfCallbacks);
    if (shm->cb_DestroySurface) {
        g_ddSurfCallbacks.DestroySurface = shm->cb_DestroySurface;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_DESTROYSURFACE;
    }
    if (shm->cb_Flip) {
        g_ddSurfCallbacks.Flip = shm->cb_Flip;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_FLIP;
    }
    if (shm->cb_Lock) {
        g_ddSurfCallbacks.Lock = shm->cb_Lock;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_LOCK;
    }
    if (shm->cb_Unlock) {
        g_ddSurfCallbacks.Unlock = shm->cb_Unlock;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_UNLOCK;
    }
    if (shm->cb_Blt) {
        g_ddSurfCallbacks.Blt = shm->cb_Blt;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_BLT;
    }
    if (shm->cb_SetColorKey) {
        g_ddSurfCallbacks.SetColorKey = shm->cb_SetColorKey;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_SETCOLORKEY;
    }
    if (shm->cb_AddAttachedSurface) {
        g_ddSurfCallbacks.AddAttachedSurface = shm->cb_AddAttachedSurface;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_ADDATTACHEDSURFACE;
    }
    if (shm->cb_GetBltStatus) {
        g_ddSurfCallbacks.GetBltStatus = shm->cb_GetBltStatus;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_GETBLTSTATUS;
    }
    if (shm->cb_GetFlipStatus) {
        g_ddSurfCallbacks.GetFlipStatus = shm->cb_GetFlipStatus;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_GETFLIPSTATUS;
    }
    if (shm->cb_SetPalette) {
        g_ddSurfCallbacks.SetPalette = shm->cb_SetPalette;
        g_ddSurfCallbacks.dwFlags |= DDHAL_SURFCB32_SETPALETTE;
    }

    g_ddPalCallbacks.dwSize    = sizeof(g_ddPalCallbacks);
    if (shm->cb_DestroyPalette) {
        g_ddPalCallbacks.DestroyPalette = shm->cb_DestroyPalette;
        g_ddPalCallbacks.dwFlags |= DDHAL_PALCB32_DESTROYPALETTE;
    }
    if (shm->cb_SetEntries) {
        g_ddPalCallbacks.SetEntries = shm->cb_SetEntries;
        g_ddPalCallbacks.dwFlags |= DDHAL_PALCB32_SETENTRIES;
    }

    g_ddExeBufCallbacks.dwSize = sizeof(g_ddExeBufCallbacks);
    if (shm->has_3d) {
        if (shm->cb_CanCreateExecuteBuffer) {
            g_ddExeBufCallbacks.CanCreateExecuteBuffer = shm->cb_CanCreateExecuteBuffer;
            g_ddExeBufCallbacks.dwFlags |= DDHAL_EXEBUFCB32_CANCREATEEXEBUF;
        }
        if (shm->cb_CreateExecuteBuffer) {
            g_ddExeBufCallbacks.CreateExecuteBuffer = shm->cb_CreateExecuteBuffer;
            g_ddExeBufCallbacks.dwFlags |= DDHAL_EXEBUFCB32_CREATEEXEBUF;
        }
        if (shm->cb_DestroyExecuteBuffer) {
            g_ddExeBufCallbacks.DestroyExecuteBuffer = shm->cb_DestroyExecuteBuffer;
            g_ddExeBufCallbacks.dwFlags |= DDHAL_EXEBUFCB32_DESTROYEXEBUF;
        }
        if (shm->cb_LockExecuteBuffer) {
            g_ddExeBufCallbacks.LockExecuteBuffer = shm->cb_LockExecuteBuffer;
            g_ddExeBufCallbacks.dwFlags |= DDHAL_EXEBUFCB32_LOCKEXEBUF;
        }
        if (shm->cb_UnlockExecuteBuffer) {
            g_ddExeBufCallbacks.UnlockExecuteBuffer = shm->cb_UnlockExecuteBuffer;
            g_ddExeBufCallbacks.dwFlags |= DDHAL_EXEBUFCB32_UNLOCKEXEBUF;
        }
    }

    /* Off-screen linear PR_SHARED VRAM heap (up to 96 MB: 2D backbuffers + sprites) */
    g_ddVidMem[0].dwFlags    = VIDMEM_ISLINEAR;
    g_ddVidMem[0].fpStart    = g_ddVramLin;
    g_ddVidMem[0].fpEnd      = g_ddVramLin + g_ddVramSz - 1UL;
    g_ddVidMem[0].ddsCaps    = 0UL;
    g_ddVidMem[0].ddsCapsAlt = 0UL;

    g_ddHalInfo.dwSize               = sizeof(g_ddHalInfo);
    g_ddHalInfo.lpDDCallbacks        = (LPVOID)&g_ddCallbacks;
    g_ddHalInfo.lpDDSurfaceCallbacks = (LPVOID)&g_ddSurfCallbacks;
    g_ddHalInfo.lpDDPaletteCallbacks = (LPVOID)&g_ddPalCallbacks;

    g_ddHalInfo.vmiData.fpPrimary                   = g_fbLin;
    g_ddHalInfo.vmiData.dwDisplayWidth              = (DWORD)g_wWidth;
    g_ddHalInfo.vmiData.dwDisplayHeight             = (DWORD)g_wHeight;
    g_ddHalInfo.vmiData.lDisplayPitch               = (LONG)g_fbStride;
    g_ddHalInfo.vmiData.ddpfDisplay.dwSize          = sizeof(DDPIXELFORMAT_16);
    if (g_wBpp == 32u) {
        g_ddHalInfo.vmiData.ddpfDisplay.dwFlags       = DDPF_RGB;
        g_ddHalInfo.vmiData.ddpfDisplay.dwRGBBitCount = 32UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwRBitMask    = 0x00FF0000UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwGBitMask    = 0x0000FF00UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwBBitMask    = 0x000000FFUL;
    } else if (g_wBpp == 16u) {
        g_ddHalInfo.vmiData.ddpfDisplay.dwFlags       = DDPF_RGB;
        g_ddHalInfo.vmiData.ddpfDisplay.dwRGBBitCount = 16UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwRBitMask    = 0x0000F800UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwGBitMask    = 0x000007E0UL;
        g_ddHalInfo.vmiData.ddpfDisplay.dwBBitMask    = 0x0000001FUL;
    } else {
        g_ddHalInfo.vmiData.ddpfDisplay.dwFlags       = DDPF_RGB | DDPF_PALETTEINDEXED8;
        g_ddHalInfo.vmiData.ddpfDisplay.dwRGBBitCount = 8UL;
    }
    g_ddHalInfo.vmiData.dwOffscreenAlign            = 16UL;
    g_ddHalInfo.vmiData.dwOverlayAlign              = 16UL;
    g_ddHalInfo.vmiData.dwTextureAlign              = 16UL;
    g_ddHalInfo.vmiData.dwZBufferAlign              = 16UL;
    g_ddHalInfo.vmiData.dwAlphaAlign                = 16UL;
    g_ddHalInfo.vmiData.dwNumHeaps                  = 1UL;
    g_ddHalInfo.vmiData.pvmList                     = (LPVOID)g_ddVidMem;

    fx_caps = DDFXCAPS_BLTMIRRORLEFTRIGHT | DDFXCAPS_BLTMIRRORUPDOWN |
              DDFXCAPS_BLTSHRINKX | DDFXCAPS_BLTSHRINKXN |
              DDFXCAPS_BLTSHRINKY | DDFXCAPS_BLTSHRINKYN |
              DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHXN |
              DDFXCAPS_BLTSTRETCHY | DDFXCAPS_BLTSTRETCHYN;

    g_ddHalInfo.ddCaps.dwSize        = sizeof(DDCORECAPS_16);
    g_ddHalInfo.ddCaps.dwCaps        = DDCAPS_GDI | DDCAPS_BLT | DDCAPS_BLTFOURCC |
                                       DDCAPS_BLTCOLORFILL | DDCAPS_BLTSTRETCH |
                                       DDCAPS_COLORKEY | DDCAPS_PALETTE |
                                       DDCAPS_PALETTEVSYNC | DDCAPS_READSCANLINE |
                                       DDCAPS_CANBLTSYSMEM;
    g_ddHalInfo.ddCaps.dwCaps2       = DDCAPS2_WIDESURFACES | DDCAPS2_COPYFOURCC |
                                       DDCAPS2_PRIMARYGAMMA |
                                       DDCAPS2_CANRENDERWINDOWED | DDCAPS2_FLIPNOVSYNC;
    g_ddHalInfo.ddCaps.dwCKeyCaps    = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    g_ddHalInfo.ddCaps.dwFXCaps      = fx_caps;
    g_ddHalInfo.ddCaps.dwPalCaps     = DDPCAPS_8BIT | DDPCAPS_PRIMARYSURFACE |
                                       DDPCAPS_ALLOW256 | DDPCAPS_VSYNC | DDPCAPS_ALPHA;
    g_ddHalInfo.ddCaps.dwVidMemTotal = g_ddVramSz;
    g_ddHalInfo.ddCaps.dwVidMemFree  = g_ddVramSz;
    g_ddHalInfo.ddCaps.dwNumFourCCCodes = 5UL;
    g_ddHalInfo.ddCaps.dwRops[6]     = 0x00001000UL; /* SRCCOPY (ROP3 0xCC) */
    g_ddHalInfo.ddCaps.ddsCaps       = DDSCAPS_PRIMARYSURFACE | DDSCAPS_OFFSCREENPLAIN |
                                       DDSCAPS_FLIP | DDSCAPS_FRONTBUFFER |
                                       DDSCAPS_BACKBUFFER | DDSCAPS_COMPLEX |
                                       DDSCAPS_PALETTE | DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM;
    g_ddHalInfo.ddCaps.dwSVBCaps     = DDCAPS_BLT | DDCAPS_BLTFOURCC | DDCAPS_BLTCOLORFILL |
                                       DDCAPS_BLTSTRETCH | DDCAPS_COLORKEY;
    g_ddHalInfo.ddCaps.dwSVBCKeyCaps = DDCKEYCAPS_SRCBLT | DDCKEYCAPS_DESTBLT;
    g_ddHalInfo.ddCaps.dwSVBFXCaps   = fx_caps;
    g_ddHalInfo.ddCaps.dwSVBRops[6]  = 0x00001000UL;
    g_ddHalInfo.ddCaps.dwSVBCaps2    = DDCAPS2_COPYFOURCC;

    g_ddHalInfo.dwMonitorFrequency   = (DWORD)dd_mode_refresh_hz(g_wWidth, g_wHeight);
    g_ddHalInfo.dwModeIndex          = (DWORD)cur_idx;
    g_ddHalInfo.lpdwFourCC           = (LPVOID)g_ddFourCC;
    g_ddHalInfo.dwNumModes           = (DWORD)num_modes;
    g_ddHalInfo.lpModeInfo           = (LPVOID)g_ddModes;
    g_ddHalInfo.dwFlags              = DDHALINFO_ISPRIMARYDISPLAY | DDHALINFO_MODEXILLEGAL;
    g_ddHalInfo.lpPDevice            = (LPVOID)g_lpDriverPDevice;
    g_ddHalInfo.hInstance            = (shm->hInstance32 != 0UL) ? shm->hInstance32 : (DWORD)cur_ds();
    g_ddHalInfo.lpDDExeBufCallbacks  = (LPVOID)&g_ddExeBufCallbacks;

    if (shm->has_3d && shm->cb_GetDriverInfo && shm->d3d_global_ptr && shm->d3d_callbacks_ptr) {
        g_ddHalInfo.ddCaps.dwCaps              |= DDCAPS_3D | DDCAPS_ALPHA;
        g_ddHalInfo.ddCaps.ddsCaps             |= DDSCAPS_3DDEVICE | DDSCAPS_ZBUFFER |
                                                  DDSCAPS_TEXTURE | DDSCAPS_MIPMAP |
                                                  DDSCAPS_EXECUTEBUFFER;
        g_ddHalInfo.ddCaps.dwZBufferBitDepths   = DDBD_16 | DDBD_24 | DDBD_32;
        g_ddHalInfo.GetDriverInfo               = shm->cb_GetDriverInfo;
        g_ddHalInfo.dwFlags                    |= DDHALINFO_GETDRIVERINFOSET | DDHALINFO_GETDRIVERINFO2;
        g_ddHalInfo.lpD3DGlobalDriverData       = shm->d3d_global_ptr;
        g_ddHalInfo.lpD3DHALCallbacks           = shm->d3d_callbacks_ptr;
    }

    dbg_str("[viogpu9.drv] DDHAL: hInst=0x"); dbg_hex32(shm->hInstance32);
    dbg_str(" blt=0x"); dbg_hex32(shm->cb_Blt);
    dbg_str(" 3D="); dbg_dec((WORD)(shm->has_3d ? 1 : 0));
    dbg_str(" gdi=0x"); dbg_hex32(shm->cb_GetDriverInfo);
    dbg_str(" cb=0x"); dbg_hex32(g_ddCallbacks.dwFlags);
    dbg_str(" scb=0x"); dbg_hex32(g_ddSurfCallbacks.dwFlags);
    dbg_str("\r\n");

    if (!g_lpDDHAL_SetInfo((LPVOID)&g_ddHalInfo, bReset)) {
        dbg_str("[viogpu9.drv] DDHAL: lpSetInfo returned FALSE\r\n");
        return 0;
    }
    dbg_str("[viogpu9.drv] DirectDraw 2D+3D HAL ACTIVE (");
    dbg_dec(g_wWidth); dbg_str("x"); dbg_dec(g_wHeight);
    dbg_str("@"); dbg_dec((WORD)g_ddHalInfo.dwMonitorFrequency);
    dbg_str("Hz, "); dbg_dec((WORD)(g_ddVramSz >> 20)); dbg_str("MB VRAM, 3D=");
    dbg_dec((WORD)(shm->has_3d ? 1 : 0)); dbg_str(")\r\n");
    return 1;
}

/* ============================================================================
 * Mode Configuration & VxD Hardware Mode Setup
 * ============================================================================ */
static int is_valid_mode(WORD w, WORD h, WORD bpp) {
    if (bpp != 8u && bpp != 16u && bpp != 32u) return 0;
    if (w < 640 || w > 3840) return 0;
    if (h < 480 || h > 2160) return 0;
    if ((w & 3u) != 0) return 0;
    return 1;
}

static void read_display_config(void) {
    WORD w = 0, h = 0, bpp = 32, dpi = 96;
    const char *src = "DEF";

    /* 1. Honor Win98 Display Properties / ChangeDisplaySettings (VDD Registry Config) FIRST! */
    if (!g_vdd_api) g_vdd_api = vxd_get_pm_api(0x000Au);
    if (g_vdd_api) {
        far_zero((LPVOID)&g_dispInfo, sizeof(g_dispInfo));
        g_dispInfo.diHdrSize = sizeof(g_dispInfo);
        if (vdd_get_disp_cfg(g_vdd_api, cur_ds(), (WORD)(unsigned)&g_dispInfo,
                             sizeof(g_dispInfo)) == 0) {
            if (is_valid_mode(g_dispInfo.diXRes, g_dispInfo.diYRes, g_dispInfo.diBpp)) {
                w   = g_dispInfo.diXRes;
                h   = g_dispInfo.diYRes;
                bpp = g_dispInfo.diBpp;
                dpi = g_dispInfo.diDPI;
                src = "VDD";
            }
        }
    }

    /* 2. Fallback to SYSTEM.INI [display] if VDD had no valid mode */
    if (!is_valid_mode(w, h, bpp)) {
        WORD iw = GetPrivateProfileInt("display", "x_resolution", 0, "system.ini");
        WORD ih = GetPrivateProfileInt("display", "y_resolution", 0, "system.ini");
        WORD ib = GetPrivateProfileInt("display", "bpp", 32, "system.ini");
        if (is_valid_mode(iw, ih, ib)) {
            w   = iw;
            h   = ih;
            bpp = ib;
            dpi = GetPrivateProfileInt("display", "dpi", 96, "system.ini");
            src = "INI";
        }
    }

    /* 3. Fallback to Host Monitor EDID Preferred Mode via VIOGPU9.VXD */
    if (!is_valid_mode(w, h, bpp)) {
        if (!g_viogpu_api) g_viogpu_api = vxd_get_pm_api(VIOGPU9_DEV_ID);
        if (g_viogpu_api) {
            static WORD s_ew = 0, s_eh = 0;
            s_ew = 0; s_eh = 0;
            if (viogpu_pm_get_disp_info(g_viogpu_api, &s_ew, &s_eh) == 0 &&
                is_valid_mode(s_ew, s_eh, 32)) {
                w = s_ew;
                h = s_eh;
                bpp = 32;
                src = "EDID";
            }
        }
    }

    if (!is_valid_mode(w, h, bpp)) {
        w = 1024; h = 768; bpp = 32;
        src = "DEF";
    }
    if (dpi < 72 || dpi > 192) dpi = 96;

    g_wWidth      = w;
    g_wHeight     = h;
    g_wBpp        = bpp;
    g_wDPI        = dpi;
    g_wPalettized = (bpp == 8u) ? 1u : 0u;

    dbg_str("[viogpu9.drv] Config("); dbg_str(src); dbg_str("): ");
    dbg_dec(g_wWidth); dbg_str("x"); dbg_dec(g_wHeight); dbg_str("x"); dbg_dec(g_wBpp); dbg_str("\r\n");
}

static DWORD g_tmp_fb      = 0;
static DWORD g_tmp_stride  = 0;
static DWORD g_tmp_size    = 0;
static DWORD g_tmp_cur_lin = 0;

static void init_hw_cursor(void) {
    if (g_hwCursorAvail && g_curSel != 0) return;
    if (!g_viogpu_api) return;
    g_tmp_cur_lin = 0;
    if (viogpu_pm_get_cur_buf(g_viogpu_api, &g_tmp_cur_lin) == 0 && g_tmp_cur_lin != 0) {
        WORD csel = dpmi_alloc_flat_sel(g_tmp_cur_lin, 16384UL);
        if (csel != 0) {
            g_curLin        = g_tmp_cur_lin;
            g_curSel        = csel;
            g_hwCursorAvail = 1;
            dbg_str("[viogpu9.drv] Hardware cursorq READY!\r\n");
        }
    }
}

static int activate_hw_mode(void) {
    WORD new_sel;

    if (!g_viogpu_api) {
        g_viogpu_api = vxd_get_pm_api(VIOGPU9_DEV_ID);
        if (!g_viogpu_api) {
            dbg_str("[viogpu9.drv] ERROR: VIOGPU9.VXD PM API not found!\r\n");
            return 0;
        }
    }

    g_tmp_fb = 0; g_tmp_stride = 0; g_tmp_size = 0;
    if (viogpu_pm_setmode(g_viogpu_api, g_wWidth, g_wHeight, g_wBpp,
                          &g_tmp_fb, &g_tmp_stride, &g_tmp_size) != 0) {
        dbg_str("[viogpu9.drv] ERROR: VIOGPU_PM_SET_MODE failed!\r\n");
        return 0;
    }

    if (g_fbSel != 0 && g_fbLin == g_tmp_fb && g_fbSize == g_tmp_size) {
        g_fbStride = g_tmp_stride;
        init_hw_cursor();
        return 1;
    }

    new_sel = dpmi_alloc_flat_sel(g_tmp_fb, g_tmp_size);
    if (!new_sel) {
        dbg_str("[viogpu9.drv] ERROR: dpmi_alloc_flat_sel failed!\r\n");
        return 0;
    }

    if (g_fbSel) dpmi_free_sel(g_fbSel);
    g_fbSel    = new_sel;
    g_fbLin    = g_tmp_fb;
    g_fbStride = g_tmp_stride;
    g_fbSize   = g_tmp_size;
    init_hw_cursor();
    return 1;
}

/* ============================================================================
 * DIBENG BeginAccess / EndAccess Callbacks (Dirty-Rect VirtIO-GPU Flush!)
 * ============================================================================ */
void FAR PASCAL LOADDS BeginAccess(LPVOID lpDevice, SHORT left, SHORT top,
                                   SHORT right, SHORT bottom, WORD flags) {
    WORD x0, y0, x1, y1;

    DIB_BEGINACCESS(lpDevice, left, top, right, bottom, flags);

    if (!g_bEnabled) return;
    if (g_skipFlush > 0) {
        g_accDepth++;
        return;
    }

    /* P1-8: Clamp & accumulate dirty rectangle (DIBENG coords are inclusive!) */
    if (left == 0 && top == 0 && right == 0 && bottom == 0) {
        x0 = 0; y0 = 0; x1 = g_wWidth; y1 = g_wHeight;
    } else if (right < 0 || bottom < 0) {
        x0 = 0; y0 = 0; x1 = 0; y1 = 0;
    } else {
        x0 = (left < 0) ? 0u : (WORD)left;
        y0 = (top  < 0) ? 0u : (WORD)top;
        x1 = (WORD)((WORD)right + 1u);
        y1 = (WORD)((WORD)bottom + 1u);
        if (x0 > g_wWidth)  x0 = g_wWidth;
        if (y0 > g_wHeight) y0 = g_wHeight;
        if (x1 > g_wWidth)  x1 = g_wWidth;
        if (y1 > g_wHeight) y1 = g_wHeight;
    }

    if (x1 > x0 && y1 > y0) {
        if (!g_dirtyValid) {
            g_dirtyX0 = x0; g_dirtyY0 = y0;
            g_dirtyX1 = x1; g_dirtyY1 = y1;
            g_dirtyValid = 1;
        } else {
            if (x0 < g_dirtyX0) g_dirtyX0 = x0;
            if (y0 < g_dirtyY0) g_dirtyY0 = y0;
            if (x1 > g_dirtyX1) g_dirtyX1 = x1;
            if (y1 > g_dirtyY1) g_dirtyY1 = y1;
        }
    }
    g_accDepth++;
}

void FAR PASCAL LOADDS EndAccess(LPVOID lpDevice, WORD flags) {
    DIB_ENDACCESS(lpDevice, flags);

    if (g_accDepth > 0) g_accDepth--;

    if (g_bEnabled && g_accDepth == 0 && g_skipFlush == 0 && g_dirtyValid && g_viogpu_api) {
        WORD x = g_dirtyX0;
        WORD y = g_dirtyY0;
        WORD w = (g_dirtyX1 > g_dirtyX0) ? (g_dirtyX1 - g_dirtyX0) : 0;
        WORD h = (g_dirtyY1 > g_dirtyY0) ? (g_dirtyY1 - g_dirtyY0) : 0;
        g_dirtyValid = 0;
        if (w > 0 && h > 0) {
            viogpu_pm_flush(g_viogpu_api, x, y, w, h);
        }
        /* Only need software cursor re-flush if DIBENG fallback cursor is active */
        if (!g_hwCursorActive) {
            g_curFlushTicks = 3;
        }
    }
}

/* ============================================================================
 * Cursor Wrappers (SetCursor @102, MoveCursor @103, CheckCursor @104)
 *
 * Uses VirtIO-GPU 64x64 BGRA hardware cursorq (VQ 1) directly via PR_SHARED
 * buffer g_curSel: 0 Win98 GDI stamps, 0 dirty-rect flushes on mouse move,
 * and native X11/GPU hardware cursor plane latency on the host compositor!
 * Automatically falls back to DIBENG software cursor for unsupported formats.
 * ============================================================================ */
static void flush_clamped_rect(SHORT x0, SHORT y0, SHORT x1, SHORT y1) {
    if (!g_bEnabled || !g_viogpu_api) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (SHORT)g_wWidth)  x1 = (SHORT)g_wWidth;
    if (y1 > (SHORT)g_wHeight) y1 = (SHORT)g_wHeight;
    if (x1 > x0 && y1 > y0) {
        viogpu_pm_flush(g_viogpu_api, (WORD)x0, (WORD)y0,
                        (WORD)(x1 - x0), (WORD)(y1 - y0));
    }
}

static void get_cursor_box(SHORT cx, SHORT cy, SHORT hx, SHORT hy, WORD cw, WORD ch,
                           SHORT FAR *ox0, SHORT FAR *oy0, SHORT FAR *ox1, SHORT FAR *oy1) {
    if (cw < 16 || cw > 64) cw = 32;
    if (ch < 16 || ch > 64) ch = 32;
    *ox0 = cx - hx - 2;
    *oy0 = cy - hy - 2;
    *ox1 = *ox0 + (SHORT)cw + 4;
    *oy1 = *oy0 + (SHORT)ch + 4;
}

/* Convert Win98 CURSORSHAPE (1bpp mono or 32bpp native color) into 64x64 BGRA cur_fb.
 * Returns 1 on success, 0 if unsupported (caller falls back to DIBENG). */
static int convert_cursor_to_hw(CURSORSHAPE FAR *cs) {
    WORD cw, ch, andStride, xorStride, x, y, i;
    BYTE planes, bpp;
    LPBYTE andBase, xorBase;
    LPDWORD dst;
    WORD hasXor = 0;

    if (!g_hwCursorAvail || !g_curSel || !cs) return 0;
    if (cs->csWidth <= 0 || cs->csHeight <= 0 || cs->csWidth > 64 || cs->csHeight > 64) return 0;

    cw     = (WORD)cs->csWidth;
    ch     = (WORD)cs->csHeight;
    planes = (BYTE)(cs->csColor & 0xFFu);
    bpp    = (BYTE)((cs->csColor >> 8) & 0xFFu);

    if (planes != 1 || (bpp != 1 && bpp != 32)) {
        if (g_hwCurLogged < 4) {
            g_hwCurLogged++;
            dbg_str("[viogpu9.drv] Cursor fallback csColor=");
            dbg_dec(cs->csColor); dbg_str(" "); dbg_dec(cw); dbg_str("x"); dbg_dec(ch);
            dbg_str("\r\n");
        }
        return 0;
    }

    dst = (LPDWORD)(((DWORD)g_curSel) << 16);
    for (i = 0; i < 4096u; i++) dst[i] = 0UL;

    andBase = (LPBYTE)(cs + 1);
    if (bpp == 1) {
        andStride = (WORD)cs->csWidthBytes;
        if (andStride == 0) andStride = (WORD)(((cw + 15u) >> 4) << 1);
        xorBase = andBase + (DWORD)andStride * (DWORD)ch;

        for (y = 0; y < ch; y++) {
            LPBYTE arow = andBase + (DWORD)y * (DWORD)andStride;
            LPBYTE xrow = xorBase + (DWORD)y * (DWORD)andStride;
            LPDWORD drow = dst + (y << 6);
            for (x = 0; x < cw; x++) {
                BYTE mask = (BYTE)(0x80u >> (x & 7u));
                BYTE a = (arow[x >> 3] & mask) ? 1u : 0u;
                BYTE b = (xrow[x >> 3] & mask) ? 1u : 0u;
                if (!a) {
                    drow[x] = b ? 0xFFFFFFFFUL : 0xFF000000UL;
                } else if (b) {
                    /* Inverted/XOR pixel (e.g. Win98 I-beam / crosshair): mark for halo pass */
                    drow[x] = 0x01000000UL;
                    hasXor = 1;
                }
            }
        }

        if (hasXor) {
            /* Give XOR cursors (I-beam, Paint crosshair) a crisp 1px white halo around black core */
            for (y = 0; y < 64u; y++) {
                LPDWORD drow = dst + (y << 6);
                for (x = 0; x < 64u; x++) {
                    if (drow[x] == 0UL) {
                        if ((x > 0   && drow[x - 1] == 0x01000000UL) ||
                            (x < 63u && drow[x + 1] == 0x01000000UL) ||
                            (y > 0   && dst[((y - 1) << 6) + x] == 0x01000000UL) ||
                            (y < 63u && dst[((y + 1) << 6) + x] == 0x01000000UL)) {
                            drow[x] = 0xFFFFFFFFUL;
                        }
                    }
                }
            }
            for (i = 0; i < 4096u; i++) {
                if (dst[i] == 0x01000000UL) dst[i] = 0xFF000000UL;
            }
        }
    } else {
        /* 32bpp device-format color cursor: 1bpp WORD-aligned AND mask + 32bpp BGRX XOR mask */
        andStride = (WORD)(((cw + 15u) >> 4) << 1);
        xorStride = (WORD)cs->csWidthBytes;
        if (xorStride < (WORD)(cw << 2)) xorStride = (WORD)(cw << 2);
        xorBase = andBase + (DWORD)andStride * (DWORD)ch;

        for (y = 0; y < ch; y++) {
            LPBYTE arow = andBase + (DWORD)y * (DWORD)andStride;
            LPDWORD xrow = (LPDWORD)(xorBase + (DWORD)y * (DWORD)xorStride);
            LPDWORD drow = dst + (y << 6);
            for (x = 0; x < cw; x++) {
                BYTE mask = (BYTE)(0x80u >> (x & 7u));
                BYTE a = (arow[x >> 3] & mask) ? 1u : 0u;
                DWORD px = xrow[x] & 0x00FFFFFFUL;
                if (!a) {
                    drow[x] = 0xFF000000UL | px;
                } else if (px != 0UL) {
                    drow[x] = 0xFF000000UL | px;
                }
            }
        }
    }

    return 1;
}

/* @102 SetCursor */
void FAR PASCAL LOADDS SetCursor(LPVOID lpCursor) {
    SHORT oldHx = g_curHotX, oldHy = g_curHotY;
    WORD  oldW  = g_curW,    oldH  = g_curH;
    WORD  wasSw = (!g_hwCursorActive && g_curVisible) ? 1u : 0u;

    if (lpCursor == 0) {
        g_curVisible = 0;
        if (g_bEnabled && g_hwCursorAvail && g_viogpu_api) {
            if (wasSw) {
                DIB_SETCURSOREXT((LPVOID)0, (LPVOID)g_lpDriverPDevice);
                if (g_curPosValid && !g_inCursorFlush) {
                    SHORT x0, y0, x1, y1;
                    g_inCursorFlush = 1;
                    get_cursor_box(g_curX, g_curY, oldHx, oldHy, oldW, oldH, &x0, &y0, &x1, &y1);
                    flush_clamped_rect(x0, y0, x1, y1);
                    g_inCursorFlush = 0;
                }
            }
            g_hwCursorActive = 1;
            viogpu_pm_cursor_update(g_viogpu_api, 0, 0, 0, 0UL);
            return;
        }
    } else if (g_bEnabled && g_hwCursorAvail && g_viogpu_api) {
        CURSORSHAPE FAR *cs = (CURSORSHAPE FAR *)lpCursor;
        if (convert_cursor_to_hw(cs)) {
            SHORT hx = cs->csHotX;
            SHORT hy = cs->csHotY;
            if (hx < 0 || hx >= 64) hx = 0;
            if (hy < 0 || hy >= 64) hy = 0;
            g_curHotX    = hx;
            g_curHotY    = hy;
            g_curW       = (WORD)cs->csWidth;
            g_curH       = (WORD)cs->csHeight;
            g_curVisible = 1;

            /* Erase any previous DIBENG software cursor once before handing off to cursorq */
            if (!g_hwCursorActive) {
                DIB_SETCURSOREXT((LPVOID)0, (LPVOID)g_lpDriverPDevice);
                if (wasSw && g_curPosValid && !g_inCursorFlush) {
                    SHORT x0, y0, x1, y1;
                    g_inCursorFlush = 1;
                    get_cursor_box(g_curX, g_curY, oldHx, oldHy, oldW, oldH, &x0, &y0, &x1, &y1);
                    flush_clamped_rect(x0, y0, x1, y1);
                    g_inCursorFlush = 0;
                }
                g_hwCursorActive = 1;
                /* P1-11: Sync HW cursor coordinates when switching from SW back to HW */
                if (g_curPosValid) {
                    WORD cx = (g_curX < 0) ? 0u : (WORD)g_curX;
                    WORD cy = (g_curY < 0) ? 0u : (WORD)g_curY;
                    viogpu_pm_cursor_move(g_viogpu_api, cx, cy, 0u);
                }
                if (!g_hwCurLogged) {
                    g_hwCurLogged = 1;
                    dbg_str("[viogpu9.drv] Hardware cursor ACTIVE (");
                    dbg_dec(g_curW); dbg_str("x"); dbg_dec(g_curH);
                    dbg_str(" csColor="); dbg_dec(cs->csColor); dbg_str(")\r\n");
                }
            }

            viogpu_pm_cursor_update(g_viogpu_api, (WORD)hx, (WORD)hy, 1u, 1UL);
            return;
        }
    }

    /* Software DIBENG cursor fallback path */
    if (g_hwCursorActive && g_viogpu_api) {
        viogpu_pm_cursor_update(g_viogpu_api, 0, 0, 0, 0UL);
        g_hwCursorActive = 0;
    }

    /* P1-11: Sync DIBENG cursor position before showing SW fallback cursor */
    if (g_curPosValid) {
        DIB_MOVECURSOREXT(g_curX, g_curY, (LPVOID)g_lpDriverPDevice);
    }
    DIB_SETCURSOREXT(lpCursor, (LPVOID)g_lpDriverPDevice);

    if (lpCursor != 0) {
        CURSORSHAPE FAR *cs = (CURSORSHAPE FAR *)lpCursor;
        SHORT hx = cs->csHotX;
        SHORT hy = cs->csHotY;
        SHORT cw = cs->csWidth;
        SHORT ch = cs->csHeight;
        if (cw < 16 || cw > 64) cw = 32;
        if (ch < 16 || ch > 64) ch = 32;
        if (hx < -64 || hx > 64) hx = 0;
        if (hy < -64 || hy > 64) hy = 0;
        g_curHotX    = hx;
        g_curHotY    = hy;
        g_curW       = (WORD)cw;
        g_curH       = (WORD)ch;
        g_curVisible = 1;
    } else {
        g_curVisible = 0;
    }

    if (g_bEnabled && g_curPosValid && !g_inCursorFlush) {
        SHORT ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
        g_inCursorFlush = 1;
        get_cursor_box(g_curX, g_curY, oldHx, oldHy, oldW, oldH, &ax0, &ay0, &ax1, &ay1);
        get_cursor_box(g_curX, g_curY, g_curHotX, g_curHotY, g_curW, g_curH, &bx0, &by0, &bx1, &by1);
        if (bx0 < ax0) ax0 = bx0;
        if (by0 < ay0) ay0 = by0;
        if (bx1 > ax1) ax1 = bx1;
        if (by1 > ay1) ay1 = by1;
        flush_clamped_rect(ax0, ay0, ax1, ay1);
        g_curFlushTicks = 2;
        g_inCursorFlush = 0;
    } else {
        g_curFlushTicks = 3;
    }
}

/* @103 MoveCursor */
void FAR PASCAL LOADDS MoveCursor(SHORT absX, SHORT absY) {
    SHORT oldX = g_curX;
    SHORT oldY = g_curY;
    WORD  hadPos = g_curPosValid;

    g_curX = absX;
    g_curY = absY;
    g_curPosValid = 1;

    /* Fast path: VirtIO-GPU hardware cursorq (0 framebuffer writes, 0 dirty flushes!) */
    if (g_bEnabled && g_hwCursorActive && g_viogpu_api) {
        WORD cx = (absX < 0) ? 0u : (WORD)absX;
        WORD cy = (absY < 0) ? 0u : (WORD)absY;
        viogpu_pm_cursor_move(g_viogpu_api, cx, cy, g_curVisible);
        return;
    }

    DIB_MOVECURSOREXT(absX, absY, (LPVOID)g_lpDriverPDevice);

    if (!g_bEnabled || g_inCursorFlush || g_accDepth > 0) {
        g_curFlushTicks = 3;
        return;
    }

    g_inCursorFlush = 1;
    {
        SHORT nx0, ny0, nx1, ny1;
        get_cursor_box(absX, absY, g_curHotX, g_curHotY, g_curW, g_curH, &nx0, &ny0, &nx1, &ny1);
        if (hadPos) {
            SHORT ox0, oy0, ox1, oy1, ux0, uy0, ux1, uy1;
            get_cursor_box(oldX, oldY, g_curHotX, g_curHotY, g_curW, g_curH, &ox0, &oy0, &ox1, &oy1);
            ux0 = (ox0 < nx0) ? ox0 : nx0;
            uy0 = (oy0 < ny0) ? oy0 : ny0;
            ux1 = (ox1 > nx1) ? ox1 : nx1;
            uy1 = (oy1 > ny1) ? oy1 : ny1;
            if ((ux1 - ux0) <= 128 && (uy1 - uy0) <= 128) {
                flush_clamped_rect(ux0, uy0, ux1, uy1);
            } else {
                flush_clamped_rect(ox0, oy0, ox1, oy1);
                flush_clamped_rect(nx0, ny0, nx1, ny1);
            }
        } else {
            flush_clamped_rect(nx0, ny0, nx1, ny1);
        }
    }
    g_inCursorFlush = 0;
}

/* @104 CheckCursor */
void FAR PASCAL LOADDS CheckCursor(void) {
    if (g_hwCursorActive) return;

    DIB_CHECKCURSOREXT((LPVOID)g_lpDriverPDevice);

    if (g_bEnabled && g_curPosValid && g_accDepth == 0 &&
        g_curFlushTicks > 0 && !g_inCursorFlush) {
        SHORT x0, y0, x1, y1;
        g_curFlushTicks--;
        g_inCursorFlush = 1;
        get_cursor_box(g_curX, g_curY, g_curHotX, g_curHotY, g_curW, g_curH, &x0, &y0, &x1, &y1);
        flush_clamped_rect(x0, y0, x1, y1);
        g_inCursorFlush = 0;
    }
}

/* ============================================================================
 * Populate GDIINFO & DIBENGINE Helpers
 * ============================================================================ */
static void fill_gdiinfo(GDIINFO FAR *gi) {
    WORD dpi, horz_mm, vert_mm, neg_dpi;

    /* P1-9: DPI-derived physical screen dimensions (mm) & standard Win mapping extents */
    dpi = (g_wDPI >= 72u && g_wDPI <= 192u) ? g_wDPI : 96u;
    horz_mm = px_to_mm(g_wWidth, dpi);
    vert_mm = px_to_mm(g_wHeight, dpi);
    if (horz_mm == 0u) horz_mm = 1u;
    if (vert_mm == 0u) vert_mm = 1u;
    neg_dpi = (WORD)(-(SHORT)dpi);

    gi->dpVersion     = 0x0400u;
    gi->dpTechnology  = 1u;          /* DT_RASDISPLAY */
    gi->dpHorzSize    = horz_mm;     /* mm */
    gi->dpVertSize    = vert_mm;
    gi->dpHorzRes     = g_wWidth;
    gi->dpVertRes     = g_wHeight;
    gi->dpBitsPixel   = g_wBpp;
    gi->dpPlanes      = 1u;
    gi->dpNumBrushes  = 0xFFFFu;
    gi->dpNumPens     = 0xFFFFu;
    gi->dpNumFonts    = 0u;
    gi->dpNumColors   = (g_wBpp == 8u) ? 20u : 0xFFFFu;
    gi->dpText       |= 0x2004u;     /* TC_RA_ABLE | TC_CP_STROKE */
    gi->dpRaster     |= 0x0200u;     /* RC_DIBTODEV */
    if (g_wBpp == 8u) gi->dpRaster |= 0x0100u;  /* RC_PALETTE */
    else              gi->dpRaster &= (WORD)~0x0100u;

    gi->dpMLoWinX     = 254u;
    gi->dpMLoWinY     = 254u;
    gi->dpMLoVptX     = dpi;
    gi->dpMLoVptY     = neg_dpi;

    gi->dpMHiWinX     = 2540u;
    gi->dpMHiWinY     = 2540u;
    gi->dpMHiVptX     = dpi;
    gi->dpMHiVptY     = neg_dpi;

    gi->dpELoWinX     = 100u;
    gi->dpELoWinY     = 100u;
    gi->dpELoVptX     = dpi;
    gi->dpELoVptY     = neg_dpi;

    gi->dpEHiWinX     = 1000u;
    gi->dpEHiWinY     = 1000u;
    gi->dpEHiVptX     = dpi;
    gi->dpEHiVptY     = neg_dpi;

    gi->dpTwpWinX     = 1440u;
    gi->dpTwpWinY     = 1440u;
    gi->dpTwpVptX     = dpi;
    gi->dpTwpVptY     = neg_dpi;

    gi->dpLogPixelsX  = dpi;
    gi->dpLogPixelsY  = dpi;
    gi->dpDCManage    = 0x0004u;     /* DC_SPDevice */
    gi->dpCaps1      |= 0x0DA0u;     /* C1_COLORCURSOR | C1_BYTE_PACKED | C1_GLYPH_INDEX | C1_REINIT_ABLE | C1_GAMMA_RAMP */
    if (g_wBpp == 8u) {
        gi->dpPalColors   = 256u;
        gi->dpNumPalReg   = 256u;
        gi->dpPalReserved = 20u;
        gi->dpColorRes    = 24u;
    } else {
        gi->dpPalColors   = 0u;
        gi->dpNumPalReg   = 0u;
        gi->dpPalReserved = 0u;
        gi->dpColorRes    = 0u;
    }

    g_wPDevSize = gi->dpDEVICEsize;
    if (g_wPDevSize < sizeof(DIBENGINE)) g_wPDevSize = sizeof(DIBENGINE);
    /* Always reserve room for 256-entry RGBQUAD table so live ReEnable to 8/16-bpp never overflows! */
    gi->dpDEVICEsize = g_wPDevSize + sizeof(BMIH) + 256u * 4u;
}

static void fill_dibengine(DIBENGINE FAR *de) {
    BMIH FAR *bmi = (BMIH FAR *)((LPBYTE)de + g_wPDevSize);
    LPDWORD extra = (LPDWORD)(bmi + 1);

    far_zero(bmi, sizeof(BMIH));
    bmi->biSize        = sizeof(BMIH);
    bmi->biWidth       = (LONG)g_wWidth;
    bmi->biHeight      = (LONG)g_wHeight;
    bmi->biPlanes      = 1u;
    bmi->biBitCount    = g_wBpp;
    if (g_wBpp == 16u) {
        bmi->biCompression = 3UL; /* BI_BITFIELDS (RGB565) */
        extra[0] = 0x0000F800UL;
        extra[1] = 0x000007E0UL;
        extra[2] = 0x0000001FUL;
    } else if (g_wBpp == 8u) {
        static const BYTE lut3[8] = { 0, 36, 73, 109, 146, 182, 219, 255 };
        static const BYTE lut2[4] = { 0, 85, 170, 255 };
        WORD i;
        bmi->biCompression = 0UL;
        bmi->biClrUsed     = 256UL;
        for (i = 0; i < 256u; i++) {
            DWORD r = (DWORD)lut3[(i >> 5) & 7u];
            DWORD g = (DWORD)lut3[(i >> 2) & 7u];
            DWORD b = (DWORD)lut2[i & 3u];
            extra[i] = (r << 16) | (g << 8) | b;
        }
    } else {
        bmi->biCompression = 0UL; /* BI_RGB */
    }

    de->deType           = TYPE_DIBENG;
    de->deWidth          = g_wWidth;
    de->deHeight         = g_wHeight;
    de->deWidthBytes     = (WORD)g_fbStride;
    de->dePlanes         = 1u;
    de->deBitsPixel      = (BYTE)g_wBpp;
    de->deReserved1      = 0UL;
    de->deDeltaScan      = g_fbStride;
    de->delpPDevice      = 0UL;
    de->deBitsOffset     = 0UL;
    de->deBitsSelector   = g_fbSel;
    de->deFlags          = DE_MINIDRIVER | DE_VRAM |
                           ((g_wBpp == 8u) ? 0x0002u : ((g_wBpp == 16u) ? 0x0040u : 0u)); /* PALETTIZED | FIVE6FIVE */
    de->deVersion        = 0x0400u;
    de->deBitmapInfo     = (DWORD)bmi;
    de->deBeginAccess    = (DWORD)(void FAR *)BeginAccess;
    de->deEndAccess      = (DWORD)(void FAR *)EndAccess;
}

/* @22 SetPalette (syncs 8-bpp DIBENG palette changes directly to VIOGPU9.VXD LUT!) */
WORD FAR PASCAL LOADDS SetPalette(WORD wStart, WORD wCount, LPVOID lpPalette) {
    WORD rc = DIB_SETPALETTEEXT(wStart, wCount, lpPalette, (LPVOID)g_lpDriverPDevice);
    if (g_bEnabled && g_wBpp == 8u && lpPalette != 0 && wCount > 0 && wStart < 256u &&
        g_viogpu_api) {
        /* P1-10: Use dedicated 1 KB DGROUP staging buffer (never call dd_ensure_shm!) */
        DWORD ds_base = dpmi_get_seg_base(cur_ds());
        if (ds_base != 0UL) {
            WORD n = wCount;
            WORD i;
            LPDWORD src = (LPDWORD)lpPalette;
            if (n > (WORD)(256u - wStart)) n = (WORD)(256u - wStart);
            for (i = 0; i < n; i++) g_palStage[i] = src[i];
            viogpu_pm_set_palette(g_viogpu_api, wStart, n,
                                  ds_base + (DWORD)(unsigned)g_palStage);
        }
    }
    return rc;
}

/* ============================================================================
 * Exported Windows 98 SE Display Driver Entry Points
 * ============================================================================ */

/* @5 Enable */
WORD FAR PASCAL LOADDS Enable(LPVOID lpDevice, WORD wStyle, LPSTR lpDevType,
                              LPSTR lpOutputFile, LPVOID lpStuff) {
    if (wStyle & 1u) {
        /* InquireInfo: fill GDIINFO */
        GDIINFO FAR *gi = (GDIINFO FAR *)lpDevice;
        read_display_config();
        dbg_str("[viogpu9.drv] Enable(InquireInfo) ");
        dbg_dec(g_wWidth); dbg_str("x"); dbg_dec(g_wHeight); dbg_str("x"); dbg_dec(g_wBpp); dbg_str("\r\n");

        far_zero(gi, sizeof(GDIINFO));
        DIB_ENABLE(lpDevice, wStyle, lpDevType, lpOutputFile, lpStuff);
        fill_gdiinfo(gi);
        return sizeof(GDIINFO);
    } else {
        /* EnableDevice: activate VirtIO-GPU scanout & fill DIBENGINE */
        DIBENGINE FAR *de = (DIBENGINE FAR *)lpDevice;
        g_lpDriverPDevice = (DWORD)lpDevice;
        read_display_config();
        dbg_str("[viogpu9.drv] Enable(Device) ");
        dbg_dec(g_wWidth); dbg_str("x"); dbg_dec(g_wHeight); dbg_str("x"); dbg_dec(g_wBpp); dbg_str("\r\n");

        if (!activate_hw_mode()) return 0;

        DIB_ENABLE(lpDevice, wStyle, lpDevType, lpOutputFile, lpStuff);
        fill_dibengine(de);

        g_accDepth      = 0;
        g_dirtyValid    = 0;
        g_curFlushTicks = 4;
        g_bEnabled      = 1;

        /* Initial full-screen flush */
        viogpu_pm_flush(g_viogpu_api, 0, 0, g_wWidth, g_wHeight);

        /* P1-12: Refresh DDHAL SHM & re-register after ReEnable or fullscreen DOS-box return */
        if (g_ddInitSeen && dd_ensure_shm()) {
            viogpu_ddhal_shm_t FAR *shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
            if (shm->driver_active == 1UL) {
                if (g_lpDDHAL_SetInfo != 0) {
                    dd_create_driver_object(1u);
                }
            } else {
                g_lpDDHAL_SetInfo = 0;
            }
        }

        dbg_str("[viogpu9.drv] Desktop scanout ACTIVE!\r\n");
        return 1;
    }
}

/* @31 ReEnable (live resolution switch without reboot, per MS KB Q141486) */
WORD FAR PASCAL LOADDS ReEnable(LPVOID lpDevice, LPVOID lpGDIInfo) {
    dbg_str("[viogpu9.drv] ReEnable\r\n");
    g_bEnabled = 0;
    if (lpGDIInfo) {
        if (!Enable(lpGDIInfo, 1u, (LPSTR)0, (LPSTR)0, (LPVOID)0)) return 0;
    }
    if (lpDevice) {
        if (!Enable(lpDevice, 0u, (LPSTR)0, (LPSTR)0, (LPVOID)0)) return 0;
    }
    return 1;
}

/* @4 Disable */
WORD FAR PASCAL LOADDS Disable(LPVOID lpDevice) {
    DIBENGINE FAR *de = (DIBENGINE FAR *)lpDevice;
    dbg_str("[viogpu9.drv] Disable -> quiescing scanout\r\n");

    g_bEnabled = 0;
    if (g_ddShmSel != 0) {
        viogpu_ddhal_shm_t FAR *shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
        if (shm->driver_active == 0UL) {
            g_lpDDHAL_SetInfo = 0;
        }
    }
    if (de) de->deFlags |= DE_BUSY;

    if (g_viogpu_api) {
        if (g_hwCursorActive) {
            viogpu_pm_cursor_update(g_viogpu_api, 0, 0, 0, 0UL);
        }
        viogpu_pm_restore_vga(g_viogpu_api);
    }
    if (g_ddShmSel) {
        dpmi_free_sel(g_ddShmSel);
        g_ddShmSel = 0;
    }
    g_ddShmLin  = 0;
    g_ddVramLin = 0;
    g_ddVramSz  = 0;
    if (g_curSel) {
        dpmi_free_sel(g_curSel);
        g_curSel = 0;
    }
    g_curLin         = 0;
    g_hwCursorAvail  = 0;
    g_hwCursorActive = 0;
    if (g_fbSel) {
        dpmi_free_sel(g_fbSel);
        g_fbSel = 0;
    }
    dbg_str("[viogpu9.drv] Disable DONE\r\n");
    return 1;
}

/* @1 BitBlt: 32-bit fast-path SRCCOPY/PATCOPY/BLACKNESS/WHITENESS + read-only flush filter */
WORD FAR PASCAL LOADDS BitBlt(LPVOID lpDestDev, SHORT wDestX, SHORT wDestY,
                              LPVOID lpSrcDev, SHORT wSrcX, SHORT wSrcY,
                              WORD wXext, WORD wYext, DWORD dwRop3,
                              LPVOID lpPBrush, LPVOID lpDrawMode) {
    /* 1. Read-only screen-to-memory blit (e.g. CS_SAVEBITS behind menus, screenshots):
     *    suppress dirty-rect marking so unchanged screen reads send 0 VirtIO-GPU flushes! */
    if (g_bEnabled && g_lpDriverPDevice != 0 &&
        (DWORD)lpDestDev != g_lpDriverPDevice &&
        (DWORD)lpSrcDev  == g_lpDriverPDevice) {
        WORD rc;
        g_skipFlush++;
        rc = DIB_BITBLT(lpDestDev, wDestX, wDestY, lpSrcDev, wSrcX, wSrcY,
                        wXext, wYext, dwRop3, lpPBrush, lpDrawMode);
        if (g_skipFlush > 0) g_skipFlush--;
        return rc;
    }

    /* 2. Direct 32-bit flat framebuffer acceleration when primary display is destination
     *    and hardware cursor is active (zero DIBENG dispatch overhead, single async flush!) */
    if (g_bEnabled && g_wBpp == 32u && g_hwCursorActive && g_fbSel != 0 && g_accDepth == 0 &&
        g_lpDriverPDevice != 0 && (DWORD)lpDestDev == g_lpDriverPDevice &&
        ((((DIBENGINE FAR *)lpDestDev)->deFlags & DE_BUSY) == 0u) &&
        wXext > 0 && wYext > 0 && !g_bRepaintDis) {

        /* Fast-path screen-to-screen SRCCOPY (window moves, scrolling!) */
        if (dwRop3 == ROP3_SRCCOPY && (DWORD)lpSrcDev == g_lpDriverPDevice) {
            if (wDestX >= 0 && wDestY >= 0 && wSrcX >= 0 && wSrcY >= 0 &&
                ((LONG)wDestX + (LONG)wXext) <= (LONG)g_wWidth &&
                ((LONG)wDestY + (LONG)wYext) <= (LONG)g_wHeight &&
                ((LONG)wSrcX  + (LONG)wXext) <= (LONG)g_wWidth &&
                ((LONG)wSrcY  + (LONG)wYext) <= (LONG)g_wHeight) {
                if (wDestX != wSrcX || wDestY != wSrcY) {
                    fb_copy32_rect(g_fbSel, g_fbStride,
                                   (WORD)wDestX, (WORD)wDestY,
                                   (WORD)wSrcX, (WORD)wSrcY, wXext, wYext);
                    if (g_viogpu_api) {
                        viogpu_pm_flush(g_viogpu_api, (WORD)wDestX, (WORD)wDestY, wXext, wYext);
                    }
                }
                return 1;
            }
        }

        /* Fast-path solid rectangle fills (PATCOPY solid brush, BLACKNESS, WHITENESS) */
        if (dwRop3 == ROP3_BLACKNESS || dwRop3 == ROP3_WHITENESS || dwRop3 == ROP3_PATCOPY) {
            int ok_solid = 0;
            DWORD fill_col = 0UL;
            if (dwRop3 == ROP3_BLACKNESS) {
                fill_col = 0x00000000UL;
                ok_solid = 1;
            } else if (dwRop3 == ROP3_WHITENESS) {
                fill_col = 0x00FFFFFFUL;
                ok_solid = 1;
            } else if (lpPBrush != 0) {
                DIB_BRUSH32 FAR *br = (DIB_BRUSH32 FAR *)lpPBrush;
                if (br->dp32BrushStyle == 0u &&
                    (br->dp32BrushFlags & DIB_COLORSOLID) &&
                    br->dp32BrushBpp == 32u) {
                    fill_col = br->dp32BrushPixel0 & 0x00FFFFFFUL;
                    ok_solid = 1;
                }
            }
            if (ok_solid) {
                LONG x0 = (LONG)wDestX;
                LONG y0 = (LONG)wDestY;
                LONG x1 = x0 + (LONG)wXext;
                LONG y1 = y0 + (LONG)wYext;
                if (x0 < 0) x0 = 0;
                if (y0 < 0) y0 = 0;
                if (x1 > (LONG)g_wWidth)  x1 = (LONG)g_wWidth;
                if (y1 > (LONG)g_wHeight) y1 = (LONG)g_wHeight;
                if (x1 > x0 && y1 > y0) {
                    WORD cw = (WORD)(x1 - x0);
                    WORD ch = (WORD)(y1 - y0);
                    fb_fill32_rect(g_fbSel, g_fbStride, (WORD)x0, (WORD)y0, cw, ch, fill_col);
                    if (g_viogpu_api) {
                        viogpu_pm_flush(g_viogpu_api, (WORD)x0, (WORD)y0, cw, ch);
                    }
                }
                return 1;
            }
        }
    }

    return DIB_BITBLT(lpDestDev, wDestX, wDestY, lpSrcDev, wSrcX, wSrcY,
                      wXext, wYext, dwRop3, lpPBrush, lpDrawMode);
}

/* @3 Control (Win98 GDI Escape / DirectDraw DCICOMMAND + OpenGL ICD Handshake) */
LONG FAR PASCAL LOADDS Control(LPVOID lpDevice, WORD wFunc, LPVOID lpIn, LPVOID lpOut) {
    if (wFunc == QUERYESCSUPPORT && lpIn != 0) {
        WORD q = *(LPWORD)lpIn;
        if (q == DCICOMMAND) {
            return (LONG)DD_HAL_VERSION;
        }
        if (q == OPENGL_GETINFO) {
            return 1L;
        }
    } else if (wFunc == OPENGL_GETINFO && lpOut != 0) {
        OPENGL_ICD_INFO_16 FAR *ogl = (OPENGL_ICD_INFO_16 FAR *)lpOut;
        far_zero(ogl, sizeof(OPENGL_ICD_INFO_16));
        ogl->dwVersion       = 2UL;          /* Win98 SE OPENGL32.DLL requires ulVersion == 2 */
        ogl->dwDriverVersion = 0x00010000UL; /* Matched by viogpugl.dll DrvValidateVersion() */
        far_strcpy(ogl->szRegName, "VIOGPU");
        dbg_str("[viogpu9.drv] OPENGL_GETINFO -> VIOGPU (viogpugl.dll)\r\n");
        return 1L;
    } else if (wFunc == DCICOMMAND && lpIn != 0) {
        DCICMD_16 FAR *cmd = (DCICMD_16 FAR *)lpIn;
        if (cmd->dwVersion != DD_VERSION) {
            return 0L;
        }
        switch (cmd->dwCommand) {
            case DDVERSIONINFO:
                if (lpOut != 0) {
                    DDVERSIONDATA_16 FAR *ver = (DDVERSIONDATA_16 FAR *)lpOut;
                    far_zero(ver, sizeof(DDVERSIONDATA_16));
                    ver->dwHALVersion = DD_RUNTIME_VERSION;
                }
                return 1L;

            case DDNEWCALLBACKFNS:
                if (cmd->dwParam1 != 0UL) {
                    DDHALDDRAWFNS_16 FAR *pfns = (DDHALDDRAWFNS_16 FAR *)cmd->dwParam1;
                    g_lpDDHAL_SetInfo = pfns->lpSetInfo;
                    return 1L;
                }
                return 0L;

            case DDGET32BITDRIVERNAME:
                if (lpOut != 0 && dd_ensure_shm()) {
                    DD32BITDRIVERDATA_16 FAR *d32 = (DD32BITDRIVERDATA_16 FAR *)lpOut;
                    far_zero(d32, sizeof(DD32BITDRIVERDATA_16));
                    far_strcpy(d32->szName, "viogpudd.dll");
                    far_strcpy(d32->szEntryPoint, "DriverInit");
                    d32->dwContext = g_ddShmLin;
                    dbg_str("[viogpu9.drv] DDHAL: DDGET32BITDRIVERNAME -> viogpudd.dll\r\n");
                    return 1L;
                }
                return 0L;

            case DDCREATEDRIVEROBJECT:
                if (lpOut != 0 && dd_create_driver_object(0u)) {
                    *(LPDWORD)lpOut = g_ddHalInfo.hInstance;
                    return 1L;
                }
                return 0L;

            default:
                return 0L;
        }
    }
    return (LONG)(SHORT)DIB_CONTROL(lpDevice, wFunc, lpIn, lpOut);
}

/* @32 DDIGammaRamp (fSet: 0 = GetDeviceGammaRamp, non-zero = SetDeviceGammaRamp) */
WORD FAR PASCAL LOADDS DDIGammaRamp(LPVOID lpDevice, WORD fSet, LPVOID lpRamp) {
    LPWORD ramp;
    WORD c, i;

    (void)lpDevice;
    if (!lpRamp) return 0u;
    ramp = (LPWORD)lpRamp;

    if (!fSet) {
        /* GET: read current 3x256 16-bit gamma ramp (SHM if active, else shadow or identity) */
        if (g_ddShmSel != 0u) {
            viogpu_ddhal_shm_t FAR *shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
            /* Stage through DGROUP to avoid ES segment-register thrashing in 16-bit PM */
            for (c = 0u; c < 3u; c++) {
                for (i = 0u; i < 256u; i++) {
                    g_gammaRamp[c][i] = shm->gamma_ramp[c][i];
                }
            }
            g_gammaValid = 1u;
            for (c = 0u; c < 3u; c++) {
                WORD base = (WORD)(c << 8);
                for (i = 0u; i < 256u; i++) {
                    ramp[base + i] = g_gammaRamp[c][i];
                }
            }
        } else if (g_gammaValid) {
            for (c = 0u; c < 3u; c++) {
                WORD base = (WORD)(c << 8);
                for (i = 0u; i < 256u; i++) {
                    ramp[base + i] = g_gammaRamp[c][i];
                }
            }
        } else {
            for (c = 0u; c < 3u; c++) {
                WORD base = (WORD)(c << 8);
                for (i = 0u; i < 256u; i++) {
                    ramp[base + i] = (WORD)(i * 257u);
                }
            }
        }
        return 1u;
    } else {
        /* SET: copy 3x256 16-bit gamma ramp and detect non-identity.
         * Win9x apps pass either (i << 8) or (i * 257) for identity; both have (val >> 8) == i. */
        DWORD non_id = 0UL;
        for (c = 0u; c < 3u; c++) {
            WORD base = (WORD)(c << 8);
            for (i = 0u; i < 256u; i++) {
                WORD v = ramp[base + i];
                g_gammaRamp[c][i] = v;
                if ((WORD)(v >> 8) != i) {
                    non_id = 1UL;
                }
            }
        }
        g_gammaNonId = non_id;
        g_gammaValid = 1u;

        if (g_ddShmSel != 0u) {
            viogpu_ddhal_shm_t FAR *shm = (viogpu_ddhal_shm_t FAR *)(((DWORD)g_ddShmSel) << 16);
            for (c = 0u; c < 3u; c++) {
                for (i = 0u; i < 256u; i++) {
                    shm->gamma_ramp[c][i] = g_gammaRamp[c][i];
                }
            }
            shm->gamma_non_identity = non_id;
            shm->gamma_gen++;
            g_gammaDirty = 0u;
        } else {
            g_gammaDirty = 1u;
        }
        return 1u;
    }
}

/* @450 GetDriverResourceID */
WORD FAR PASCAL LOADDS GetDriverResourceID(WORD wResID, LPSTR lpResType) {
    (void)lpResType;
    return wResID;
}

/* @500 UserRepaintDisable */
void FAR PASCAL LOADDS UserRepaintDisable(WORD bDisable) {
    g_bRepaintDis = bDisable;
}

/* @700 ValidateMode */
WORD FAR PASCAL LOADDS ValidateMode(DISPVALMODE FAR *lpVal) {
    if (!lpVal) return VALMODE_NO_UNKNOWN;
    if (is_valid_mode(lpVal->dvmXRes, lpVal->dvmYRes, lpVal->dvmBpp)) {
        return VALMODE_YES;
    }
    return VALMODE_NO_UNKNOWN;
}
