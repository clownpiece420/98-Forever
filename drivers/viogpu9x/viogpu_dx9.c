/*
 * viogpu_dx9.c - Native DirectX 9.0c Hardware HAL Module for viogpu9x
 *
 * Compiled into viogpudd.dll (zero-CRT, -nostdlib, -Wstack-usage=2000,
 * shared arena 0xB0100000). Keeps DX1-DX8.1 hot paths untouched when ctx->dx9 == NULL.
 *
 * Stage 1 implements the full Native DX9.0c DDI foundation:
 *   - GetDriverInfo2 DX9: GETDDIVERSION(4), GETD3DCAPS9(304B), DX9 GETFORMATCOUNT/GETFORMAT,
 *     GETD3DQUERYCOUNT/GETD3DQUERY, GETEXTENDEDMODECOUNT/GETEXTENDEDMODE,
 *     GETADAPTERGROUP, GETMULTISAMPLEQUALITYLEVELS
 *   - Decoupled Vertex Declarations (D3DVERTEXELEMENT9, all 17 D3DDECLTYPE_*) & VS Funcs
 *   - DX9 DP2 Opcodes 71..96:
 *       CREATE/DELETE/SETVERTEXSHADERDECL, CREATE/DELETE/SETVERTEXSHADERFUNC,
 *       SET{V,P}SCONST{I,B}, SETSCISSORRECT, SETSTREAMSOURCE2, SETSTREAMSOURCEFREQ,
 *       BLT (color + depth/stencil), SURFACEBLT, COLORFILL, GENERATEMIPSUBLEVELS,
 *       SETRENDERTARGET2 (MRT 0..3 + NULL RT), SETDEPTHSTENCIL (Z >= RT),
 *       CREATE/DELETE/ISSUEQUERY + RESPONSEQUERY/RESPONSECONTINUE
 *   - DX9 Pipeline States: Scissor intersect, Separate Alpha Blend + BlendFactor,
 *     Independent MRT ColorWriteMasks, Two-Sided Stencil, SlopeScaled & Constant DepthBias,
 *     SRGBWRITEENABLE (sRGB RT surface), D3DTSS_SRGBTEXTURE (sRGB sampler view),
 *     D3DTSS_CONSTANT, Float RT unclamped fragment color, VirGL 1.1.0 Instancing 1:1 VBO fix.
 */

#include "viogpu_dx9.h"

static inline int dx9_memeq_dw(const void *a, const void *b, uint32_t ndw) {
    const uint32_t *pa = (const uint32_t *)a;
    const uint32_t *pb = (const uint32_t *)b;
    uint32_t i;
    for (i = 0u; i < ndw; i++) {
        if (pa[i] != pb[i]) return 0;
    }
    return 1;
}

/* ============================================================================
 * DX9 Format & Query Capability Tables (GetDriverInfo2)
 * ============================================================================ */
typedef struct {
    DWORD fmt;
    DWORD ops;
} dx9_fmt_entry_t;

#define DX9_OP_TEX_ALL \
    (MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE)
#define DX9_OP_TEX_2DCUBE \
    (MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE)
#define DX9_OP_RT \
    (MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET | MY_D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET)
#define DX9_OP_ZS \
    (MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH)

static const dx9_fmt_entry_t g_dx9_formats[] = {
    /* Primary display & standard 32/16-bit color formats (MEMBEROFGROUP_ARGB + CONVERT_TO_ARGB enable ARGB/YUV->ARGB blts!) */
    { MY_D3DFMT_X8R8G8B8,       MY_D3DFORMAT_OP_DISPLAYMODE | MY_D3DFORMAT_OP_3DACCELERATION |
                                DX9_OP_TEX_ALL | DX9_OP_RT | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_MEMBEROFGROUP_ARGB | MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_SRGBREAD | MY_D3DFORMAT_OP_SRGBWRITE |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A8R8G8B8,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_SRGBREAD | MY_D3DFORMAT_OP_SRGBWRITE |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_R5G6B5,         MY_D3DFORMAT_OP_DISPLAYMODE | MY_D3DFORMAT_OP_3DACCELERATION |
                                DX9_OP_TEX_ALL | DX9_OP_RT | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_MEMBEROFGROUP_ARGB | MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_X1R5G5B5,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB | MY_D3DFORMAT_OP_AUTOGENMIPMAP },
    { MY_D3DFMT_A1R5G5B5,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_MEMBEROFGROUP_ARGB | MY_D3DFORMAT_OP_CONVERT_TO_ARGB },
    { MY_D3DFMT_A4R4G4B4,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN },
    { MY_D3DFMT_X4R4G4B4,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN },
    { MY_D3DFMT_R8G8B8,         DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN },
    { MY_D3DFMT_R3G3B2,         DX9_OP_TEX_ALL },
    { MY_D3DFMT_A8R3G3B2,       DX9_OP_TEX_ALL },

    /* DX9 RGBA / 10-bit / 16-bit integer formats */
    { MY_D3DFMT_A8B8G8R8,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_SRGBREAD | MY_D3DFORMAT_OP_SRGBWRITE |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_X8B8G8R8,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_SRGBREAD | MY_D3DFORMAT_OP_SRGBWRITE |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A2B10G10R10,    DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A2R10G10B10,    DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_MEMBEROFGROUP_ARGB |
                                MY_D3DFORMAT_OP_CONVERT_TO_ARGB |
                                MY_D3DFORMAT_OP_AUTOGENMIPMAP | MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_G16R16,         DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A16B16G16R16,   DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },

    /* Alpha, Palette, Luminance */
    { MY_D3DFMT_A8,             DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_P8,             DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN },
    { MY_D3DFMT_A8P8,           DX9_OP_TEX_ALL },
    { MY_D3DFMT_L8,             DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A8L8,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A4L4,           DX9_OP_TEX_ALL },
    { MY_D3DFMT_L16,            DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },

    /* Signed Bump / Normal formats */
    { MY_D3DFMT_V8U8,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_L6V5U5,         DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_X8L8V8U8,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_Q8W8V8U8,       DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_V16U16,         DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_W11V11U10,      DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_A2W10V10U10,    DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_Q16W16V16U16,   DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_CxV8U8,         DX9_OP_TEX_2DCUBE | MY_D3DFORMAT_OP_BUMPMAP },

    /* IEEE FP16 / FP32 HDR Render Targets & Textures */
    { MY_D3DFMT_R16F,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_G16R16F,        DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A16B16G16R16F,  DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_R32F,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_G32R32F,        DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },
    { MY_D3DFMT_A32B32G32R32F,  DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                                MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_AUTOGENMIPMAP |
                                MY_D3DFORMAT_OP_VERTEXTEXTURE },

    /* Block-compressed S3TC + BC4/BC5 (ATI1/ATI2) + YUV */
    { MY_D3DFMT_DXT1,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_SRGBREAD },
    { MY_D3DFMT_DXT2,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_SRGBREAD },
    { MY_D3DFMT_DXT3,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_SRGBREAD },
    { MY_D3DFMT_DXT4,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_SRGBREAD },
    { MY_D3DFMT_DXT5,           DX9_OP_TEX_ALL | MY_D3DFORMAT_OP_OFFSCREENPLAIN |
                                MY_D3DFORMAT_OP_SRGBREAD },
    /* Note: ATI1/ATI2 (3Dc) cannot be created in D3DPOOL_SYSTEMMEM/MANAGED on Win98 DDRAW.DLL
     * because Win98 DDRAW rejects unknown FourCCs in sysmem before calling HAL CreateSurface32. */
    { MY_D3DFMT_YUY2,           MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_CONVERT_TO_ARGB },
    { MY_D3DFMT_UYVY,           MY_D3DFORMAT_OP_OFFSCREENPLAIN | MY_D3DFORMAT_OP_CONVERT_TO_ARGB },

    /* Depth / Stencil + Vendor INTZ & NULL */
    { MY_D3DFMT_D16_LOCKABLE,   DX9_OP_ZS },
    { MY_D3DFMT_D16,            DX9_OP_ZS },
    { MY_D3DFMT_D15S1,          DX9_OP_ZS },
    { MY_D3DFMT_D24X8,          DX9_OP_ZS },
    { MY_D3DFMT_D24S8,          DX9_OP_ZS },
    { MY_D3DFMT_D24X4S4,        DX9_OP_ZS },
    { MY_D3DFMT_D32,            DX9_OP_ZS },
    { MY_D3DFMT_D32F_LOCKABLE,  DX9_OP_ZS },
    { MY_D3DFMT_D24FS8,         DX9_OP_ZS },
    { MY_D3DFMT_NULL,           MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET },
};

static const DWORD g_dx9_queries[] = {
    MY_D3DQUERYTYPE_VCACHE,
    MY_D3DQUERYTYPE_EVENT,
    MY_D3DQUERYTYPE_OCCLUSION,
    MY_D3DQUERYTYPE_TIMESTAMP,
    MY_D3DQUERYTYPE_TIMESTAMPDISJOINT,
    MY_D3DQUERYTYPE_TIMESTAMPFREQ,
};

/* ============================================================================
 * Format Classification Helpers
 * ============================================================================ */
uint32_t viogpu_dx9_pipe_fmt_to_srgb(uint32_t pipe_fmt) {
    switch (pipe_fmt) {
    case PIPE_FORMAT_B8G8R8A8_UNORM: return PIPE_FORMAT_B8G8R8A8_SRGB;
    case PIPE_FORMAT_B8G8R8X8_UNORM: return PIPE_FORMAT_B8G8R8X8_SRGB;
    case PIPE_FORMAT_R8G8B8A8_UNORM: return PIPE_FORMAT_R8G8B8A8_SRGB;
    case PIPE_FORMAT_R8G8B8X8_UNORM: return PIPE_FORMAT_R8G8B8X8_SRGB;
    case PIPE_FORMAT_DXT1_RGB:       return PIPE_FORMAT_DXT1_SRGB;
    case PIPE_FORMAT_DXT1_RGBA:      return PIPE_FORMAT_DXT1_SRGBA;
    case PIPE_FORMAT_DXT3_RGBA:      return PIPE_FORMAT_DXT3_SRGBA;
    case PIPE_FORMAT_DXT5_RGBA:      return PIPE_FORMAT_DXT5_SRGBA;
    default:                         return pipe_fmt;
    }
}

int viogpu_dx9_pipe_fmt_is_float(uint32_t pipe_fmt) {
    switch (pipe_fmt) {
    case PIPE_FORMAT_R16_FLOAT:
    case PIPE_FORMAT_R16G16_FLOAT:
    case PIPE_FORMAT_R16G16B16A16_FLOAT:
    case PIPE_FORMAT_R32_FLOAT:
    case PIPE_FORMAT_R32G32_FLOAT:
    case PIPE_FORMAT_R32G32B32_FLOAT:
    case PIPE_FORMAT_R32G32B32A32_FLOAT:
        return 1;
    default:
        return 0;
    }
}

static int dx9_is_zs_ddpf(const DDPIXELFORMAT *pf) {
    if (!pf) return 0;
    if (pf->dwFlags & DDPF_ZBUFFER) return 1;
    if (pf->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) {
        DWORD f = pf->dwFourCC;
        if (f == MY_D3DFMT_D16 || f == MY_D3DFMT_D16_LOCKABLE ||
            f == MY_D3DFMT_D15S1 || f == MY_D3DFMT_D24X8 ||
            f == MY_D3DFMT_D24S8 || f == MY_D3DFMT_D24X4S4 ||
            f == MY_D3DFMT_D32 || f == MY_D3DFMT_D32F_LOCKABLE ||
            f == MY_D3DFMT_D24FS8 || f == MY_D3DFMT_INTZ) {
            return 1;
        }
    }
    return 0;
}

static int dx9_zs_has_stencil(const DDPIXELFORMAT *pf) {
    if (!pf) return 0;
    if (pf->dwFlags & DDPF_STENCILBUFFER) return 1;
    if (pf->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) {
        DWORD f = pf->dwFourCC;
        if (f == MY_D3DFMT_D15S1 || f == MY_D3DFMT_D24S8 ||
            f == MY_D3DFMT_D24X4S4 || f == MY_D3DFMT_D24FS8 ||
            f == MY_D3DFMT_INTZ) {
            return 1;
        }
    }
    return 0;
}

/* Native VirGL format mapping for DX9 formats (including RTT float/16-bit/10-bit/RGBA8!).
 * Returns 1 if mapped natively, 0 to fall back to existing DX7/DX8 mapper. */
int viogpu_dx9_ddpf_to_virgl(const DDPIXELFORMAT *pf, int is_rtt, int is_vol, int ck_en,
                             uint32_t *out_pipe_fmt, uint32_t *out_swizzle,
                             uint32_t *out_elem_or_blk, int *out_is_dxt,
                             int *out_is_snorm) {
    DWORD f = 0u;
    if (!pf || ck_en) return 0;

    if ((pf->dwFlags & DDPF_D3DFORMAT) || (pf->dwFlags & DDPF_FOURCC)) {
        f = pf->dwFourCC;
    } else if (pf->dwFlags & DDPF_RGB) {
        /* Recognize A8B8G8R8 / X8B8G8R8 / A2B10G10R10 / A2R10G10B10 / G16R16 when passed as DDPF_RGB */
        if (pf->dwRGBBitCount == 32u) {
            DWORD am = (pf->dwFlags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0u;
            if (pf->dwRBitMask == 0x000000FFu && pf->dwGBitMask == 0x0000FF00u &&
                pf->dwBBitMask == 0x00FF0000u) {
                f = (am == 0xFF000000u) ? MY_D3DFMT_A8B8G8R8 : MY_D3DFMT_X8B8G8R8;
            } else if (pf->dwRBitMask == 0x000003FFu && pf->dwGBitMask == 0x000FFC00u &&
                       pf->dwBBitMask == 0x3FF00000u && am == 0xC0000000u) {
                f = MY_D3DFMT_A2B10G10R10;
            } else if (pf->dwRBitMask == 0x3FF00000u && pf->dwGBitMask == 0x000FFC00u &&
                       pf->dwBBitMask == 0x000003FFu && am == 0xC0000000u) {
                f = MY_D3DFMT_A2R10G10B10;
            } else if (pf->dwRBitMask == 0x0000FFFFu && pf->dwGBitMask == 0xFFFF0000u &&
                       pf->dwBBitMask == 0u && am == 0u) {
                f = MY_D3DFMT_G16R16;
            }
        }
    }
    if (f == 0u) return 0;

    *out_swizzle  = VGL_SWIZ_XYZW;
    *out_is_dxt   = 0;
    *out_is_snorm = 0;

    switch (f) {
    case MY_D3DFMT_A8B8G8R8:
        *out_pipe_fmt = PIPE_FORMAT_R8G8B8A8_UNORM; *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_X8B8G8R8:
        *out_pipe_fmt = PIPE_FORMAT_R8G8B8X8_UNORM; *out_swizzle = VGL_SWIZ_XYZ1;
        *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_A2B10G10R10:
        *out_pipe_fmt = PIPE_FORMAT_R10G10B10A2_UNORM; *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_A2R10G10B10:
        *out_pipe_fmt = PIPE_FORMAT_B10G10R10A2_UNORM; *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_G16R16:
        *out_pipe_fmt = PIPE_FORMAT_R16G16_UNORM; *out_swizzle = VGL_SWIZ_XY11;
        *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_A16B16G16R16:
        *out_pipe_fmt = PIPE_FORMAT_R16G16B16A16_UNORM; *out_elem_or_blk = 8u; return 1;
    case MY_D3DFMT_L16:
        if (is_rtt) return 0;
        *out_pipe_fmt = PIPE_FORMAT_L16_UNORM; *out_swizzle = VGL_SWIZ_XXX1;
        *out_elem_or_blk = 2u; return 1;
    case MY_D3DFMT_Q16W16V16U16:
        if (is_rtt) return 0;
        *out_pipe_fmt = PIPE_FORMAT_R16G16B16A16_SNORM; *out_elem_or_blk = 8u;
        *out_is_snorm = 1; return 1;
    case MY_D3DFMT_R16F:
        *out_pipe_fmt = PIPE_FORMAT_R16_FLOAT; *out_swizzle = VGL_SWIZ(0u, 5u, 5u, 5u);
        *out_elem_or_blk = 2u; return 1;
    case MY_D3DFMT_G16R16F:
        *out_pipe_fmt = PIPE_FORMAT_R16G16_FLOAT; *out_swizzle = VGL_SWIZ_XY11;
        *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_A16B16G16R16F:
        *out_pipe_fmt = PIPE_FORMAT_R16G16B16A16_FLOAT; *out_elem_or_blk = 8u; return 1;
    case MY_D3DFMT_R32F:
        *out_pipe_fmt = PIPE_FORMAT_R32_FLOAT; *out_swizzle = VGL_SWIZ(0u, 5u, 5u, 5u);
        *out_elem_or_blk = 4u; return 1;
    case MY_D3DFMT_G32R32F:
        *out_pipe_fmt = PIPE_FORMAT_R32G32_FLOAT; *out_swizzle = VGL_SWIZ_XY11;
        *out_elem_or_blk = 8u; return 1;
    case MY_D3DFMT_A32B32G32R32F:
        *out_pipe_fmt = PIPE_FORMAT_R32G32B32A32_FLOAT; *out_elem_or_blk = 16u; return 1;
    case MY_D3DFMT_ATI1:
        if (is_rtt || is_vol) return 0;
        *out_pipe_fmt = PIPE_FORMAT_RGTC1_UNORM; *out_swizzle = VGL_SWIZ_XXX1;
        *out_elem_or_blk = 8u; *out_is_dxt = 1; return 1;
    case MY_D3DFMT_ATI2:
        if (is_rtt || is_vol) return 0;
        /* D3D9 3Dc / ATI2N maps block0->G, block1->R, B=1, A=1 (swapped vs GL RGTC2!) */
        *out_pipe_fmt = PIPE_FORMAT_RGTC2_UNORM; *out_swizzle = VGL_SWIZ(1u, 0u, 5u, 5u);
        *out_elem_or_blk = 16u; *out_is_dxt = 1; return 1;
    default:
        return 0;
    }
}

/* ============================================================================
 * DX9 Context Lifecycle
 * ============================================================================ */
static void dx9_init_state_defaults(d3d_dx9_state_t *dx9) {
    uint32_t s;
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        dx9->tss_const[s] = 0x00000000u;
    }
    for (s = 0u; s < 8u; s++) {
        dx9->ext_tss[s][D3DTSS_ADDRESSU]         = D3DTADDRESS_WRAP;
        dx9->ext_tss[s][D3DTSS_ADDRESSV]         = D3DTADDRESS_WRAP;
        dx9->ext_tss[s][MY_D3DTSS_ADDRESSW]      = D3DTADDRESS_WRAP;
        dx9->ext_tss[s][D3DTSS_MAGFILTER]        = D3DTFG_POINT;
        dx9->ext_tss[s][D3DTSS_MINFILTER]        = D3DTFN_POINT;
        dx9->ext_tss[s][D3DTSS_MIPFILTER]        = 0u;
        dx9->ext_tss[s][MY_D3DTSS_MAXANISOTROPY] = 1u;
    }
    dx9->ext_samp_dirty_mask = 0xFFu;
    dx9->ext_sview_active    = 0u;
    for (s = 0u; s < 4u; s++) {
        dx9->vtx_samp[s][D3DTSS_ADDRESSU]         = D3DTADDRESS_WRAP;
        dx9->vtx_samp[s][D3DTSS_ADDRESSV]         = D3DTADDRESS_WRAP;
        dx9->vtx_samp[s][MY_D3DTSS_ADDRESSW]      = D3DTADDRESS_WRAP;
        dx9->vtx_samp[s][D3DTSS_MAGFILTER]        = D3DTFG_POINT;
        dx9->vtx_samp[s][D3DTSS_MINFILTER]        = D3DTFN_POINT;
        dx9->vtx_samp[s][D3DTSS_MIPFILTER]        = 0u;
        dx9->vtx_samp[s][MY_D3DTSS_MAXANISOTROPY] = 1u;
    }
    dx9->vtx_samp_dirty_mask      = 0x0Fu;
    dx9->vtx_tex_dirty            = 1u;
    dx9->vtx_sview_active         = 0u;
    dx9->any_bound_sysmem_vtx_tex = 0u;
    dx9->vs_constf_dirty     = 1u;
    dx9->ps_constf_dirty     = 1u;
    dx9->vs_constf_dirty_min = 0u;
    dx9->ps_constf_dirty_min = 0u;
    dx9->vs_constib_dirty    = 3u;
    dx9->ps_constib_dirty    = 3u;
    dx9->tss_const_dirty     = 1u;
    dx9->blend_factor_valid  = 0u;
    dx9->bound_blend_factor  = 0xFFFFFFFFu;
    dx9->scissor_set         = 0u;
}

d3d_dx9_state_t *viogpu_dx9_ensure_ctx(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9;
    if (!ctx) return NULL;
    if (ctx->dx9) return ctx->dx9;
    dx9 = (d3d_dx9_state_t *)VirtualAlloc(NULL, sizeof(d3d_dx9_state_t),
                                          MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!dx9) return NULL;
    d3d_zero(dx9, sizeof(*dx9));
    dx9_init_state_defaults(dx9);
    /* Seed DX9 constant banks from any pre-existing DX8 constants so DP2 single-bank dedup stays exact! */
    d3d_memcpy(dx9->vs_constf, ctx->vs8_consts, sizeof(ctx->vs8_consts));
    d3d_memcpy(dx9->ps_constf, ctx->ps8_consts, sizeof(ctx->ps8_consts));
    dx9->scissor_rect.left   = 0;
    dx9->scissor_rect.top    = 0;
    dx9->scissor_rect.right  = (LONG)ctx->rt_w;
    dx9->scissor_rect.bottom = (LONG)ctx->rt_h;
    ctx->dx9 = dx9;
    return dx9;
}

void viogpu_dx9_init_defaults(d3d_ctx_t *ctx) {
    if (!ctx) return;
    /* DX9 default render states (safe to set even on DX1-8 rs[] since they are >= 174) */
    ctx->rs[MY_D3DRS_SCISSORTESTENABLE]        = 0u;
    ctx->rs[MY_D3DRS_SLOPESCALEDEPTHBIAS]      = 0u;
    ctx->rs[MY_D3DRS_ANTIALIASEDLINEENABLE]    = 0u;
    ctx->rs[MY_D3DRS_MINTESSELLATIONLEVEL]     = f2u(1.0f);
    ctx->rs[MY_D3DRS_MAXTESSELLATIONLEVEL]     = f2u(1.0f);
    ctx->rs[MY_D3DRS_TWOSIDEDSTENCILMODE]      = 0u;
    ctx->rs[MY_D3DRS_CCW_STENCILFAIL]          = D3DSTENCILOP_KEEP;
    ctx->rs[MY_D3DRS_CCW_STENCILZFAIL]         = D3DSTENCILOP_KEEP;
    ctx->rs[MY_D3DRS_CCW_STENCILPASS]          = D3DSTENCILOP_KEEP;
    ctx->rs[MY_D3DRS_CCW_STENCILFUNC]          = D3DCMP_ALWAYS;
    ctx->rs[MY_D3DRS_COLORWRITEENABLE1]        = MY_D3DCOLORWRITEENABLE_ALL;
    ctx->rs[MY_D3DRS_COLORWRITEENABLE2]        = MY_D3DCOLORWRITEENABLE_ALL;
    ctx->rs[MY_D3DRS_COLORWRITEENABLE3]        = MY_D3DCOLORWRITEENABLE_ALL;
    ctx->rs[MY_D3DRS_BLENDFACTOR]              = 0xFFFFFFFFu;
    ctx->rs[MY_D3DRS_SRGBWRITEENABLE]          = 0u;
    ctx->rs[MY_D3DRS_DEPTHBIAS]                = 0u;
    ctx->rs[MY_D3DRS_SEPARATEALPHABLENDENABLE] = 0u;
    ctx->rs[MY_D3DRS_SRCBLENDALPHA]            = D3DBLEND_ONE;
    ctx->rs[MY_D3DRS_DESTBLENDALPHA]           = D3DBLEND_ZERO;
    ctx->rs[MY_D3DRS_BLENDOPALPHA]             = MY_D3DBLENDOP_ADD;
    if (ctx->dx9) {
        d3d_surf_t *rt_root = ctx->rt_surf;
        if (rt_root && rt_root->cube_root && rt_root->cube_root->used) rt_root = rt_root->cube_root;
        else if (rt_root && rt_root->mip_root && rt_root->mip_root->used) rt_root = rt_root->mip_root;
        dx9_init_state_defaults(ctx->dx9);
        ctx->dx9->mrt_surf[0]     = ctx->rt_surf;
        ctx->dx9->mrt_res_id[0]   = ctx->active_rt_res_id;
        ctx->dx9->mrt_surf_h[0]   = ctx->active_rt_surf_h;
        ctx->dx9->mrt_pipe_fmt[0] = (ctx->rt_is_rtt && rt_root && rt_root->tex_pipe_fmt)
                                    ? rt_root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
        ctx->dx9->mrt_is_null[0]  = 0u;
        ctx->dx9->mrt_bound_mask  = ctx->active_rt_surf_h ? 1u : 0u;
        ctx->dx9->scissor_rect.left   = 0;
        ctx->dx9->scissor_rect.top    = 0;
        ctx->dx9->scissor_rect.right  = (LONG)ctx->rt_w;
        ctx->dx9->scissor_rect.bottom = (LONG)ctx->rt_h;
    }
}

void viogpu_dx9_destroy_ctx(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9;
    uint32_t i;
    if (!ctx || !ctx->dx9) return;
    dx9 = ctx->dx9;
    ctx->dx9 = NULL;

    if (dx9->dummy_vbo_res)  gpu_destroy_res(ctx, dx9->dummy_vbo_res);
    if (dx9->q_host_res_id)  gpu_destroy_res(ctx, dx9->q_host_res_id);
    if (dx9->qbo_res_id)     gpu_destroy_res(ctx, dx9->qbo_res_id);
    if (dx9->staging_res_id) gpu_destroy_res(ctx, dx9->staging_res_id);
    if (dx9->yuv_res_id)     gpu_destroy_res(ctx, dx9->yuv_res_id);

    if (dx9->vsfuncs) {
        for (i = 0u; i < DX9_MAX_VSFUNCS; i++) {
            if (dx9->vsfuncs[i].used) {
                if (dx9->vsfuncs[i].code)        VirtualFree(dx9->vsfuncs[i].code, 0, MEM_RELEASE);
                if (dx9->vsfuncs[i].def_consts)  VirtualFree(dx9->vsfuncs[i].def_consts, 0, MEM_RELEASE);
                if (dx9->vsfuncs[i].def_consts9) VirtualFree(dx9->vsfuncs[i].def_consts9, 0, MEM_RELEASE);
            }
        }
        VirtualFree(dx9->vsfuncs, 0, MEM_RELEASE);
    }
    if (dx9->vdecls)         VirtualFree(dx9->vdecls, 0, MEM_RELEASE);
    if (dx9->queries)        VirtualFree(dx9->queries, 0, MEM_RELEASE);
    if (dx9->sb_ext)         VirtualFree(dx9->sb_ext, 0, MEM_RELEASE);
    if (dx9->shader_scratch) VirtualFree(dx9->shader_scratch, 0, MEM_RELEASE);
    if (dx9->tgsi_buf)       VirtualFree(dx9->tgsi_buf, 0, MEM_RELEASE);
    VirtualFree(dx9, 0, MEM_RELEASE);
}

void viogpu_dx9_on_surf_release(d3d_ctx_t *ctx, d3d_surf_t *s, uint32_t old_res_id) {
    d3d_dx9_state_t *dx9;
    uint32_t i, k;
    int need_unbind_sv = 0, need_unbind_vtx_sv = 0, need_rebind_fb = 0;
    if (!ctx || !ctx->dx9) return;
    dx9 = ctx->dx9;

    /* Detach matching MRT slots by surface pointer OR backing res_id BEFORE destroying views/surfaces */
    for (i = 0u; i < DX9_MAX_MRTS; i++) {
        int match = 0;
        if (old_res_id != 0u && dx9->mrt_res_id[i] == old_res_id) match = 1;
        if (s && (dx9->mrt_surf[i] == s ||
                  (dx9->mrt_surf[i] && (dx9->mrt_surf[i]->cube_root == s || dx9->mrt_surf[i]->mip_root == s)))) {
            match = 1;
        }
        if (match) {
            dx9->mrt_surf[i]    = NULL;
            dx9->mrt_res_id[i]  = 0u;
            dx9->mrt_surf_h[i]  = 0u;
            dx9->mrt_is_null[i] = 0u;
            dx9->mrt_bound_mask &= (uint8_t)~(1u << i);
            ctx->fb_dirty = 1;
            need_rebind_fb = 1;
        }
    }

    if (old_res_id != 0u) {
        if (dx9->srgb_aux_count > 0u) {
            /* Pass 1: unbind any active sRGB sampler views or sRGB RT surfaces BEFORE destroying them */
            for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
                if (dx9->srgb_aux[i].used && dx9->srgb_aux[i].res_id == old_res_id && dx9->srgb_aux[i].handle) {
                    uint32_t vh = dx9->srgb_aux[i].handle;
                    if (dx9->srgb_aux[i].is_sview) {
                        for (k = 0u; k < MAX_TEX_STAGES; k++) {
                            if (ctx->bound_sview[k] == vh) {
                                ctx->bound_sview[k] = ctx->white_sview;
                                need_unbind_sv = 1;
                            }
                        }
                        if (dx9->ext_sview_active) {
                            for (k = 0u; k < 8u; k++) {
                                if (dx9->bound_ext_sview[k] == vh) {
                                    need_unbind_sv = 1;
                                    break;
                                }
                            }
                        }
                        if (dx9->vtx_sview_active) {
                            uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
                            for (k = 0u; k < 4u; k++) {
                                if (dx9->bound_vtx_sview[k] == vh) {
                                    dx9->bound_vtx_sview[k] = fb_vsv;
                                    need_unbind_vtx_sv = 1;
                                }
                            }
                        }
                    } else if (dx9->bound_srgb_write) {
                        ctx->fb_dirty = 1;
                        need_rebind_fb = 1;
                    }
                }
            }
            if (need_unbind_sv && ctx->white_sview) {
                cb_ensure(ctx, 3u + MAX_TEX_STAGES);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + MAX_TEX_STAGES));
                cb_push(ctx, PIPE_SHADER_FRAGMENT);
                cb_push(ctx, 0u);
                for (k = 0u; k < MAX_TEX_STAGES; k++) {
                    uint32_t v = ctx->bound_sview[k] ? ctx->bound_sview[k] : ctx->white_sview;
                    cb_push(ctx, v);
                    ctx->bound_sview[k] = v;
                }
                if (dx9->ext_sview_active) {
                    for (k = 0u; k < 8u; k++) dx9->bound_ext_sview[k] = 0u;
                    dx9->ext_sview_active = 0u;
                }
                ctx->dirty |= CTX_DIRTY_TEX;
            }
            if (need_unbind_vtx_sv && (ctx->black_sview || ctx->white_sview)) {
                uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
                cb_ensure(ctx, 7u);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 6u));
                cb_push(ctx, PIPE_SHADER_VERTEX);
                cb_push(ctx, 0u);
                for (k = 0u; k < 4u; k++) {
                    uint32_t v = dx9->bound_vtx_sview[k] ? dx9->bound_vtx_sview[k] : fb_vsv;
                    cb_push(ctx, v);
                    dx9->bound_vtx_sview[k] = v;
                }
                dx9->vtx_tex_dirty = 1u;
            }
        }
        /* Always rebind FB if an MRT or sRGB RT was detached, even when srgb_aux_count == 0! */
        if (need_rebind_fb) {
            if (ctx->active_rt_surf_h || ctx->active_zs_surf_h || (dx9->mrt_bound_mask & 0x0Fu)) {
                viogpu_dx9_bind_fb(ctx);
            }
            if (ctx->fb_dirty) {
                cb_ensure(ctx, 3u);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
                cb_push(ctx, 0u);
                cb_push(ctx, 0u);
                ctx->fb_dirty = 0;
            }
        }
        /* Pass 2: now safe to destroy VirGL objects for old_res_id */
        if (dx9->srgb_aux_count > 0u) {
            for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
                if (dx9->srgb_aux[i].used && dx9->srgb_aux[i].res_id == old_res_id) {
                    cb_destroy_object(ctx,
                                      dx9->srgb_aux[i].is_sview ? VIRGL_OBJECT_SAMPLER_VIEW : VIRGL_OBJECT_SURFACE,
                                      dx9->srgb_aux[i].handle);
                    dx9->srgb_aux[i].used   = 0u;
                    dx9->srgb_aux[i].handle = 0u;
                    if (dx9->srgb_aux_count > 0u) dx9->srgb_aux_count--;
                }
            }
        }
    }
}

int viogpu_dx9_sview_matches_res(const d3d_dx9_state_t *dx9, uint32_t res_id, uint32_t sv_h) {
    uint32_t i;
    if (!dx9 || !res_id || !sv_h || dx9->srgb_aux_count == 0u) return 0;
    for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
        if (dx9->srgb_aux[i].used && dx9->srgb_aux[i].is_sview &&
            dx9->srgb_aux[i].res_id == res_id && dx9->srgb_aux[i].handle == sv_h) {
            return 1;
        }
    }
    return 0;
}

/* ============================================================================
 * Auxiliary sRGB VIRGL_OBJECT_SURFACE / VIRGL_OBJECT_SAMPLER_VIEW Cache
 * ============================================================================ */
static int dx9_srgb_aux_is_pinned(const d3d_ctx_t *ctx, const dx9_srgb_aux_t *e) {
    uint32_t k;
    if (!e->used || !e->handle) return 0;
    if (e->is_sview) {
        for (k = 0u; k < MAX_TEX_STAGES; k++) {
            if (ctx->bound_sview[k] == e->handle) return 1;
        }
        if (ctx->dx9) {
            for (k = 0u; k < 8u; k++) {
                if (ctx->dx9->bound_ext_sview[k] == e->handle) return 1;
            }
            for (k = 0u; k < 4u; k++) {
                if (ctx->dx9->bound_vtx_sview[k] == e->handle) return 1;
            }
        }
    } else if (ctx->dx9 && ctx->dx9->bound_srgb_write) {
        for (k = 0u; k < DX9_MAX_MRTS; k++) {
            if ((ctx->dx9->mrt_bound_mask & (1u << k)) && ctx->dx9->mrt_res_id[k] == e->res_id) return 1;
        }
    }
    return 0;
}

static uint32_t dx9_srgb_aux_pick_victim(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t i, best = 0u, best_age = 0u;
    int found_unpinned = 0;
    for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
        if (!dx9->srgb_aux[i].used) return i;
    }
    for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
        uint32_t age = dx9->srgb_aux_seq - dx9->srgb_aux[i].last_use;
        int pinned = dx9_srgb_aux_is_pinned(ctx, &dx9->srgb_aux[i]);
        if (!pinned) {
            if (!found_unpinned || age > best_age) {
                found_unpinned = 1; best = i; best_age = age;
            }
        } else if (!found_unpinned && (i == 0u || age > best_age)) {
            best = i; best_age = age;
        }
    }
    if (dx9->srgb_aux[best].used) {
        if (dx9->srgb_aux[best].handle) {
            uint32_t vh = dx9->srgb_aux[best].handle;
            if (dx9->srgb_aux[best].is_sview) {
                for (i = 0u; i < MAX_TEX_STAGES; i++) {
                    if (ctx->bound_sview[i] == vh) {
                        ctx->bound_sview[i] = 0u;
                        ctx->dirty |= CTX_DIRTY_TEX;
                    }
                }
                for (i = 0u; i < 8u; i++) {
                    if (dx9->bound_ext_sview[i] == vh) {
                        dx9->bound_ext_sview[i] = 0u;
                        ctx->dirty |= CTX_DIRTY_TEX;
                    }
                }
                for (i = 0u; i < 4u; i++) {
                    if (dx9->bound_vtx_sview[i] == vh) {
                        dx9->bound_vtx_sview[i] = 0u;
                        dx9->vtx_sview_active   = 0u;
                        dx9->vtx_tex_dirty      = 1u;
                    }
                }
            }
            cb_destroy_object(ctx,
                              dx9->srgb_aux[best].is_sview ? VIRGL_OBJECT_SAMPLER_VIEW : VIRGL_OBJECT_SURFACE,
                              vh);
        }
        dx9->srgb_aux[best].used = 0u;
        if (dx9->srgb_aux_count > 0u) dx9->srgb_aux_count--;
    }
    return best;
}

static uint32_t dx9_get_srgb_surface(d3d_ctx_t *ctx, uint32_t res_id, uint32_t lin_fmt,
                                     uint32_t level, uint32_t layer) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t srgb_fmt = viogpu_dx9_pipe_fmt_to_srgb(lin_fmt);
    uint32_t i, best, h;
    if (!dx9 || !res_id || srgb_fmt == 0u || srgb_fmt == lin_fmt) return 0u;

    dx9->srgb_aux_seq++;
    if (dx9->srgb_aux_count > 0u) {
        for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
            dx9_srgb_aux_t *e = &dx9->srgb_aux[i];
            if (e->used && !e->is_sview && e->res_id == res_id &&
                e->pipe_fmt == srgb_fmt && e->level == (uint8_t)level && e->layer == (uint8_t)layer) {
                e->last_use = dx9->srgb_aux_seq;
                return e->handle;
            }
        }
    }
    best = dx9_srgb_aux_pick_victim(ctx);
    h = ctx->next_handle++;
    cb_ensure(ctx, 6u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
    cb_push(ctx, h);
    cb_push(ctx, res_id);
    cb_push(ctx, srgb_fmt);
    cb_push(ctx, level);
    cb_push(ctx, (layer & 0xFFFFu) | ((layer & 0xFFFFu) << 16));

    dx9->srgb_aux[best].used     = 1u;
    dx9->srgb_aux[best].is_sview = 0u;
    dx9->srgb_aux[best].level    = (uint8_t)level;
    dx9->srgb_aux[best].layer    = (uint8_t)layer;
    dx9->srgb_aux[best].res_id   = res_id;
    dx9->srgb_aux[best].pipe_fmt = srgb_fmt;
    dx9->srgb_aux[best].swizzle  = 0u;
    dx9->srgb_aux[best].handle   = h;
    dx9->srgb_aux[best].last_use = dx9->srgb_aux_seq;
    dx9->srgb_aux_count++;
    return h;
}

uint32_t viogpu_dx9_get_srgb_sview(d3d_ctx_t *ctx, d3d_surf_t *ts, int lvl0_only) {
    d3d_dx9_state_t *dx9;
    uint32_t base_fmt, srgb_fmt, swiz, last_lvl, layers, i, best, h;
    if (!ctx || !ctx->dx9 || !ts || !ts->tex_res_id) return 0u;
    dx9 = ctx->dx9;
    base_fmt = ts->tex_pipe_fmt ? ts->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
    srgb_fmt = viogpu_dx9_pipe_fmt_to_srgb(base_fmt);
    if (srgb_fmt == 0u || srgb_fmt == base_fmt) return 0u;

    swiz     = ts->tex_pipe_fmt ? ts->tex_swizzle : VGL_SWIZ_XYZW;
    last_lvl = (!lvl0_only && ts->tex_levels > 1u) ? (ts->tex_levels - 1u) : 0u;
    layers   = (!ts->tex_is_vol && ts->is_cubemap && ts->width == ts->height) ? (0u | (5u << 16)) : 0u;

    dx9->srgb_aux_seq++;
    if (dx9->srgb_aux_count > 0u) {
        for (i = 0u; i < DX9_MAX_SRGB_AUX; i++) {
            dx9_srgb_aux_t *e = &dx9->srgb_aux[i];
            if (e->used && e->is_sview && e->res_id == ts->tex_res_id &&
                e->pipe_fmt == srgb_fmt && e->level == (uint8_t)last_lvl && e->swizzle == swiz) {
                e->last_use = dx9->srgb_aux_seq;
                return e->handle;
            }
        }
    }
    best = dx9_srgb_aux_pick_victim(ctx);
    h = ctx->next_handle++;
    cb_ensure(ctx, 7u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
    cb_push(ctx, h);
    cb_push(ctx, ts->tex_res_id);
    cb_push(ctx, srgb_fmt);
    cb_push(ctx, layers);
    cb_push(ctx, (last_lvl & 0xFFu) << 8);
    cb_push(ctx, swiz);

    dx9->srgb_aux[best].used     = 1u;
    dx9->srgb_aux[best].is_sview = 1u;
    dx9->srgb_aux[best].level    = (uint8_t)last_lvl;
    dx9->srgb_aux[best].layer    = 0u;
    dx9->srgb_aux[best].res_id   = ts->tex_res_id;
    dx9->srgb_aux[best].pipe_fmt = srgb_fmt;
    dx9->srgb_aux[best].swizzle  = swiz;
    dx9->srgb_aux[best].handle   = h;
    dx9->srgb_aux[best].last_use = dx9->srgb_aux_seq;
    dx9->srgb_aux_count++;
    return h;
}

/* ============================================================================
 * GetDriverInfo2 DX9 Handler (Caps9, Formats9, DDI Version, Queries, Modes)
 * ============================================================================ */
static void fill_d3dcaps9(MY_D3DCAPS9 *c) {
    d3d_zero(c, sizeof(*c));
    viogpu_d3d_fill_caps8((MY_D3DCAPS8 *)c);

    c->Caps2 |= MY_D3DCAPS2_DYNAMICTEXTURES | MY_D3DCAPS2_CANAUTOGENMIPMAP;
    c->Caps3 |= MY_D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION |
                MY_D3DCAPS3_COPY_TO_VIDMEM | MY_D3DCAPS3_COPY_TO_SYSTEMMEM;

    c->PrimitiveMiscCaps |= MY_D3DPMISCCAPS_FOGINFVF |
                            MY_D3DPMISCCAPS_INDEPENDENTWRITEMASKS |
                            MY_D3DPMISCCAPS_PERSTAGECONSTANT |
                            MY_D3DPMISCCAPS_SEPARATEALPHABLEND |
                            MY_D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS |
                            MY_D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING |
                            MY_D3DPMISCCAPS_FOGVERTEXCLAMPED;

    /* Clear retired DX7 LINEPATTERNREP (0x4) and advertise DX9 scissor + depth bias */
    c->RasterCaps = (c->RasterCaps & ~0x00000004UL) |
                    MY_D3DPRASTERCAPS_SCISSORTEST |
                    MY_D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS |
                    MY_D3DPRASTERCAPS_DEPTHBIAS;

    c->SrcBlendCaps  |= MY_D3DPBLENDCAPS_BLENDFACTOR;
    c->DestBlendCaps |= MY_D3DPBLENDCAPS_BLENDFACTOR;
    c->StencilCaps   |= MY_D3DSTENCILCAPS_TWOSIDED;

    /* Win98 DDRAW.DLL enforces power-of-2 on 2D mipmaps & cubemaps while supporting single-level
     * 2D NP2 textures -> advertise POW2 | NONPOW2CONDITIONAL (keep MIPVOLUMEMAP enabled). */
    c->TextureCaps |= D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL |
                      MY_D3DPTEXTURECAPS_CUBEMAP_POW2 | MY_D3DPTEXTURECAPS_VOLUMEMAP_POW2;

    c->MaxTextureWidth       = 4096u;
    c->MaxTextureHeight      = 4096u;
    c->MaxTextureRepeat      = 8192u;
    c->MaxTextureAspectRatio = 4096u;

    /* Stage 3 exposes full Shader Model 3.0 (vs_3_0, ps_3_0, VTF) */
    c->VertexShaderVersion    = MY_D3DVS_VERSION(3u, 0u);
    c->MaxVertexShaderConst   = DX9_MAX_VS_CONSTF;
    c->PixelShaderVersion     = MY_D3DPS_VERSION(3u, 0u);
    c->PixelShader1xMaxValue  = 65504.0f;

    /* Mandatory DX9 DDI fields */
    c->DevCaps2 = MY_D3DDEVCAPS2_STREAMOFFSET |
                  MY_D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES |
                  MY_D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET;
    c->MaxNpatchTessellationLevel = 0.0f;
    c->Reserved5                  = 0u;
    c->MasterAdapterOrdinal       = 0u;
    c->AdapterOrdinalInGroup      = 0u;
    c->NumberOfAdaptersInGroup    = 1u;
    c->DeclTypes = MY_D3DDTCAPS_UBYTE4 | MY_D3DDTCAPS_UBYTE4N |
                   MY_D3DDTCAPS_SHORT2N | MY_D3DDTCAPS_SHORT4N |
                   MY_D3DDTCAPS_USHORT2N | MY_D3DDTCAPS_USHORT4N |
                   MY_D3DDTCAPS_UDEC3 | MY_D3DDTCAPS_DEC3N |
                   MY_D3DDTCAPS_FLOAT16_2 | MY_D3DDTCAPS_FLOAT16_4;
    c->NumSimultaneousRTs    = DX9_MAX_MRTS;
    c->StretchRectFilterCaps = MY_D3DPTFILTERCAPS_MINFPOINT | MY_D3DPTFILTERCAPS_MINFLINEAR |
                               MY_D3DPTFILTERCAPS_MAGFPOINT | MY_D3DPTFILTERCAPS_MAGFLINEAR;
    c->VS20Caps.Caps                    = 1u;    /* D3DVS20CAPS_PREDICATION */
    c->VS20Caps.DynamicFlowControlDepth = 24;
    c->VS20Caps.NumTemps                = 32;
    c->VS20Caps.StaticFlowControlDepth  = 4;
    c->PS20Caps.Caps                    = 0x1Fu; /* ARBITRARYSWIZZLE|GRADIENT|PREDICATION|NODEP|NOTEX */
    c->PS20Caps.DynamicFlowControlDepth = 24;
    c->PS20Caps.NumTemps                = 32;
    c->PS20Caps.StaticFlowControlDepth  = 4;
    c->PS20Caps.NumInstructionSlots     = 512;
    c->VertexTextureFilterCaps          = MY_D3DPTFILTERCAPS_MINFPOINT | MY_D3DPTFILTERCAPS_MINFLINEAR |
                                          MY_D3DPTFILTERCAPS_MIPFPOINT | MY_D3DPTFILTERCAPS_MIPFLINEAR |
                                          MY_D3DPTFILTERCAPS_MAGFPOINT | MY_D3DPTFILTERCAPS_MAGFLINEAR;
    c->MaxVShaderInstructionsExecuted   = 65535u;
    c->MaxPShaderInstructionsExecuted   = 65535u;
    c->MaxVertexShader30InstructionSlots = 4096u;
    c->MaxPixelShader30InstructionSlots  = 4096u;
}

/* Per-PID DX9 format enumeration mode (cleared on DX8 GetDriverInfo2 calls so hybrid apps never mix lists) */
static DWORD g_dx9_fmt_pids[32];

static int dx9_fmt_mode_get(DWORD pid) {
    uint32_t i;
    for (i = 0u; i < 32u; i++) {
        if (g_dx9_fmt_pids[i] == pid && pid != 0u) return 1;
    }
    return 0;
}

static void dx9_fmt_mode_set(DWORD pid, int en) {
    uint32_t i;
    if (!pid) return;
    for (i = 0u; i < 32u; i++) {
        if (g_dx9_fmt_pids[i] == pid) {
            if (!en) g_dx9_fmt_pids[i] = 0u;
            return;
        }
    }
    if (en) {
        for (i = 0u; i < 32u; i++) {
            if (g_dx9_fmt_pids[i] == 0u) { g_dx9_fmt_pids[i] = pid; return; }
        }
        g_dx9_fmt_pids[pid & 31u] = pid;
    }
}

void viogpu_dx9_note_non_dx9_gdi2(DWORD pid) {
    dx9_fmt_mode_set(pid, 0);
}

int viogpu_dx9_handle_gdi2(LPDDHAL_GETDRIVERINFODATA pd,
                           const MY_DD_GETDRIVERINFO2DATA *pgdi2,
                           DWORD *out_ret) {
    /* Per WDK DD_GETDRIVERINFO2DATA spec, outer pd->dwExpectedSize is undefined/unused;
     * ONLY pgdi2->dwExpectedSize is valid! */
    DWORD exp = pgdi2->dwExpectedSize ? pgdi2->dwExpectedSize : pd->dwExpectedSize;
    DWORD pid = GetCurrentProcessId();
    DWORD nfmt = (DWORD)(sizeof(g_dx9_formats) / sizeof(g_dx9_formats[0]));
    DWORD nqry = (DWORD)(sizeof(g_dx9_queries) / sizeof(g_dx9_queries[0]));

    switch (pgdi2->dwType) {
    case MY_D3DGDI2_TYPE_GETDDIVERSION: {
        MY_DD_GETDDIVERSIONDATA *p = (MY_DD_GETDDIVERSIONDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*p)) {
            pd->dwActualSize = (DWORD)sizeof(*p);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        p->dwDDIVersion = MY_DX9_DDI_VERSION;
        if (dxver_tbl_get(pid) < 0x0900u) dxver_tbl_set(pid, 0x0900u);
        pd->dwActualSize = (DWORD)sizeof(*p);
        pd->ddRVal       = DD_OK;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETD3DCAPS9: {
        MY_D3DCAPS9 c9;
        DWORD cpy = (exp < (DWORD)sizeof(c9)) ? exp : (DWORD)sizeof(c9);
        if (dxver_tbl_get(pid) < 0x0900u) dxver_tbl_set(pid, 0x0900u);
        fill_d3dcaps9(&c9);
        if (cpy > 0u) d3d_memcpy(pd->lpvData, &c9, cpy);
        pd->dwActualSize = cpy;
        pd->ddRVal       = DD_OK;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETFORMATCOUNT: {
        MY_DD_GETFORMATCOUNTDATA *pfc = (MY_DD_GETFORMATCOUNTDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*pfc)) return 0;
        /* DirectX 9.0 passes 0x900; DirectX 9.0b/9.0c pass DD_RUNTIME_VERSION = 0x902 in dwReserved! */
        if ((pfc->dwReserved & 0xFFFFFF00UL) != MY_D3D9_FORMAT_SENTINEL) {
            dx9_fmt_mode_set(pid, 0);
            return 0; /* DX8 caller: fall through to unmodified g_dx8_formats[] */
        }
        dx9_fmt_mode_set(pid, 1);
        if (dxver_tbl_get(pid) < 0x0900u) dxver_tbl_set(pid, pfc->dwReserved);
        pfc->dwFormatCount = nfmt;
        pd->dwActualSize   = (DWORD)sizeof(*pfc);
        pd->ddRVal         = DD_OK;
        *out_ret           = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETFORMAT: {
        MY_DD_GETFORMATDATA *pfd = (MY_DD_GETFORMATDATA *)pd->lpvData;
        DWORD idx;
        if (exp < (DWORD)sizeof(*pfd)) return 0;
        if ((pfd->format.dwSize & 0xFFFFFF00UL) != MY_D3D9_FORMAT_SENTINEL && !dx9_fmt_mode_get(pid)) {
            return 0; /* DX8 caller: fall through to unmodified g_dx8_formats[] */
        }
        idx = pfd->dwFormatIndex;
        if (idx < nfmt) {
            d3d_zero(&pfd->format, sizeof(pfd->format));
            pfd->format.dwSize     = sizeof(DDPIXELFORMAT);
            pfd->format.dwFlags    = DDPF_D3DFORMAT;
            pfd->format.dwFourCC   = g_dx9_formats[idx].fmt;
            /* Private FourCC formats (ATI1/ATI2) require dwPrivateFormatBitCount (dwRGBBitCount) for MANAGED/SCRATCH */
            if (g_dx9_formats[idx].ops & MY_D3DFORMAT_OP_PIXELSIZE) {
                pfd->format.dwRGBBitCount = 8u;
            }
            pfd->format.dwRBitMask = g_dx9_formats[idx].ops;
            pfd->format.dwGBitMask = 0u; /* MultiSampleCaps = none */
            pd->dwActualSize       = (DWORD)sizeof(*pfd);
            pd->ddRVal             = DD_OK;
        } else {
            pd->dwActualSize = 0u;
            pd->ddRVal       = DDERR_INVALIDPARAMS;
        }
        *out_ret = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETD3DQUERYCOUNT: {
        MY_DD_GETD3DQUERYCOUNTDATA *pq = (MY_DD_GETD3DQUERYCOUNTDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*pq)) {
            pd->dwActualSize = (DWORD)sizeof(*pq);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        pq->dwNumQueries = nqry;
        pd->dwActualSize = (DWORD)sizeof(*pq);
        pd->ddRVal       = DD_OK;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETD3DQUERY: {
        MY_DD_GETD3DQUERYDATA *pq = (MY_DD_GETD3DQUERYDATA *)pd->lpvData;
        DWORD idx;
        if (exp < (DWORD)sizeof(*pq)) {
            pd->dwActualSize = (DWORD)sizeof(*pq);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        idx = pq->dwQueryIndex;
        if (idx < nqry) {
            pq->QueryType    = g_dx9_queries[idx];
            pd->dwActualSize = (DWORD)sizeof(*pq);
            pd->ddRVal       = DD_OK;
        } else {
            pd->dwActualSize = 0u;
            pd->ddRVal       = DDERR_INVALIDPARAMS;
        }
        *out_ret = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETEXTENDEDMODECOUNT: {
        MY_DD_GETEXTENDEDMODECOUNTDATA *pm = (MY_DD_GETEXTENDEDMODECOUNTDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*pm)) {
            pd->dwActualSize = (DWORD)sizeof(*pm);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        pm->dwModeCount  = 0u;
        pd->dwActualSize = (DWORD)sizeof(*pm);
        pd->ddRVal       = DD_OK;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETEXTENDEDMODE:
        pd->dwActualSize = 0u;
        pd->ddRVal       = DDERR_INVALIDPARAMS;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;

    case MY_D3DGDI2_TYPE_GETADAPTERGROUP: {
        MY_DD_GETADAPTERGROUPDATA *pa = (MY_DD_GETADAPTERGROUPDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*pa)) {
            pd->dwActualSize = (DWORD)sizeof(*pa);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        pa->ulUniqueAdapterGroupId = 1u;
        pa->dwReserved1            = 0u;
        pa->dwReserved2            = 0u;
        pd->dwActualSize           = (DWORD)sizeof(*pa);
        pd->ddRVal                 = DD_OK;
        *out_ret                   = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_GETMULTISAMPLEQUALITYLEVELS: {
        MY_DD_GETMULTISAMPLEQUALITYLEVELSDATA *pm = (MY_DD_GETMULTISAMPLEQUALITYLEVELSDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(*pm)) {
            pd->dwActualSize = (DWORD)sizeof(*pm);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            *out_ret         = DDHAL_DRIVER_HANDLED;
            return 1;
        }
        pm->QualityLevels = 0u;
        pd->dwActualSize  = (DWORD)sizeof(*pm);
        pd->ddRVal        = DD_OK;
        *out_ret          = DDHAL_DRIVER_HANDLED;
        return 1;
    }

    case MY_D3DGDI2_TYPE_DEFERRED_AGP_AWARE:
    case MY_D3DGDI2_TYPE_FREE_DEFERRED_AGP:
    case MY_D3DGDI2_TYPE_DEFER_AGP_FREES:
        pd->dwActualSize = exp;
        pd->ddRVal       = DD_OK;
        *out_ret         = DDHAL_DRIVER_HANDLED;
        return 1;

    default:
        return 0;
    }
}

/* ============================================================================
 * DX9 Vertex Declaration (D3DVERTEXELEMENT9) & VS Function Management
 * ============================================================================ */
static uint32_t dx9_decltype_to_pipe_fmt(uint8_t dt, uint32_t *out_bytes, uint32_t *out_ncomp) {
    switch (dt) {
    case MY_D3DDECLTYPE_FLOAT1:    *out_bytes = 4u;  *out_ncomp = 1u; return PIPE_FORMAT_R32_FLOAT;
    case MY_D3DDECLTYPE_FLOAT2:    *out_bytes = 8u;  *out_ncomp = 2u; return PIPE_FORMAT_R32G32_FLOAT;
    case MY_D3DDECLTYPE_FLOAT3:    *out_bytes = 12u; *out_ncomp = 3u; return PIPE_FORMAT_R32G32B32_FLOAT;
    case MY_D3DDECLTYPE_FLOAT4:    *out_bytes = 16u; *out_ncomp = 4u; return PIPE_FORMAT_R32G32B32A32_FLOAT;
    case MY_D3DDECLTYPE_D3DCOLOR:  *out_bytes = 4u;  *out_ncomp = 4u; return PIPE_FORMAT_B8G8R8A8_UNORM;
    case MY_D3DDECLTYPE_UBYTE4:    *out_bytes = 4u;  *out_ncomp = 4u; return PIPE_FORMAT_R8G8B8A8_USCALED;
    case MY_D3DDECLTYPE_SHORT2:    *out_bytes = 4u;  *out_ncomp = 2u; return PIPE_FORMAT_R16G16_SSCALED;
    case MY_D3DDECLTYPE_SHORT4:    *out_bytes = 8u;  *out_ncomp = 4u; return PIPE_FORMAT_R16G16B16A16_SSCALED;
    case MY_D3DDECLTYPE_UBYTE4N:   *out_bytes = 4u;  *out_ncomp = 4u; return PIPE_FORMAT_R8G8B8A8_UNORM;
    case MY_D3DDECLTYPE_SHORT2N:   *out_bytes = 4u;  *out_ncomp = 2u; return PIPE_FORMAT_R16G16_SNORM;
    case MY_D3DDECLTYPE_SHORT4N:   *out_bytes = 8u;  *out_ncomp = 4u; return PIPE_FORMAT_R16G16B16A16_SNORM;
    case MY_D3DDECLTYPE_USHORT2N:  *out_bytes = 4u;  *out_ncomp = 2u; return PIPE_FORMAT_R16G16_UNORM;
    case MY_D3DDECLTYPE_USHORT4N:  *out_bytes = 8u;  *out_ncomp = 4u; return PIPE_FORMAT_R16G16B16A16_UNORM;
    case MY_D3DDECLTYPE_UDEC3:     *out_bytes = 4u;  *out_ncomp = 3u; return PIPE_FORMAT_R10G10B10A2_USCALED;
    case MY_D3DDECLTYPE_DEC3N:     *out_bytes = 4u;  *out_ncomp = 3u; return PIPE_FORMAT_R10G10B10A2_SNORM;
    case MY_D3DDECLTYPE_FLOAT16_2: *out_bytes = 4u;  *out_ncomp = 2u; return PIPE_FORMAT_R16G16_FLOAT;
    case MY_D3DDECLTYPE_FLOAT16_4: *out_bytes = 8u;  *out_ncomp = 4u; return PIPE_FORMAT_R16G16B16A16_FLOAT;
    default:                       *out_bytes = 0u;  *out_ncomp = 0u; return 0u;
    }
}

static inline uint32_t dx9_ve_pair_hash(DWORD decl_hdl, DWORD func_hdl, uint32_t inst_sig) {
    uint32_t h = (decl_hdl * 2654435761u) ^ (func_hdl * 2246822519u) ^ (inst_sig * 3266489917u);
    return h ^ (h >> 13);
}

static void dx9_ve_pair_ht_insert(d3d_dx9_state_t *dx9, uint32_t slot_idx) {
    const dx9_ve_pair_t *p = &dx9->ve_pairs[slot_idx];
    uint32_t mask = DX9_VE_PAIR_HT_SIZE - 1u;
    uint32_t b = dx9_ve_pair_hash(p->decl_hdl, p->func_hdl, p->inst_sig) & mask;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    while (dx9->ve_pair_ht[b] != 0u) {
        if (dx9->ve_pair_ht[b] == val) return;
        b = (b + 1u) & mask;
    }
    dx9->ve_pair_ht[b] = val;
}

static void dx9_ve_pair_ht_remove(d3d_dx9_state_t *dx9, uint32_t slot_idx,
                                  DWORD decl_hdl, DWORD func_hdl, uint32_t inst_sig) {
    uint32_t mask = DX9_VE_PAIR_HT_SIZE - 1u;
    uint32_t b = dx9_ve_pair_hash(decl_hdl, func_hdl, inst_sig) & mask;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    uint32_t bi, bj;
    while (dx9->ve_pair_ht[b] != 0u) {
        if (dx9->ve_pair_ht[b] == val) break;
        b = (b + 1u) & mask;
    }
    if (dx9->ve_pair_ht[b] == 0u) return;
    bi = b; bj = b;
    for (;;) {
        const dx9_ve_pair_t *q;
        uint32_t r;
        bj = (bj + 1u) & mask;
        if (dx9->ve_pair_ht[bj] == 0u) { dx9->ve_pair_ht[bi] = 0u; break; }
        q = &dx9->ve_pairs[(uint32_t)dx9->ve_pair_ht[bj] - 1u];
        r = dx9_ve_pair_hash(q->decl_hdl, q->func_hdl, q->inst_sig) & mask;
        if (((bi - r) & mask) < ((bj - r) & mask)) {
            dx9->ve_pair_ht[bi] = dx9->ve_pair_ht[bj];
            bi = bj;
        }
    }
}

static void dx9_invalidate_ve_pairs_for(d3d_ctx_t *ctx, DWORD decl_hdl, DWORD func_hdl) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t i;
    if (!dx9) return;
    for (i = 0u; i < DX9_VE_PAIR_CACHE_SIZE; i++) {
        dx9_ve_pair_t *p = &dx9->ve_pairs[i];
        if (!p->used) continue;
        if ((decl_hdl != 0u && p->decl_hdl == decl_hdl) ||
            (func_hdl != 0u && p->func_hdl == func_hdl)) {
            dx9_ve_pair_ht_remove(dx9, i, p->decl_hdl, p->func_hdl, p->inst_sig);
            if (dx9->last_ve_pair == p) dx9->last_ve_pair = NULL;
            if (p->ve_handle) {
                if (ctx->bound_ve == p->ve_handle) ctx->bound_ve = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_VERTEX_ELEMENTS, p->ve_handle);
            }
            p->used      = 0u;
            p->ve_handle = 0u;
        }
    }
}

static dx9_vdecl_t *dx9_vdecl_find(d3d_dx9_state_t *dx9, DWORD handle) {
    uint32_t i;
    if (!dx9 || !dx9->vdecls || !handle) return NULL;
    i = (handle * 2654435761u) & DX9_VDECL_HT_MASK;
    while (dx9->vdecl_ht[i] != 0u) {
        dx9_vdecl_t *v = &dx9->vdecls[dx9->vdecl_ht[i] - 1u];
        if (v->used && v->handle == handle) return v;
        i = (i + 1u) & DX9_VDECL_HT_MASK;
    }
    return NULL;
}

static void dx9_vdecl_ht_insert(d3d_dx9_state_t *dx9, uint32_t slot_idx) {
    uint32_t i = (dx9->vdecls[slot_idx].handle * 2654435761u) & DX9_VDECL_HT_MASK;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    while (dx9->vdecl_ht[i] != 0u) {
        if (dx9->vdecl_ht[i] == val) return;
        i = (i + 1u) & DX9_VDECL_HT_MASK;
    }
    dx9->vdecl_ht[i] = val;
}

static void dx9_vdecl_ht_remove(d3d_dx9_state_t *dx9, uint32_t slot_idx, DWORD handle) {
    uint32_t i = (handle * 2654435761u) & DX9_VDECL_HT_MASK, j;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    while (dx9->vdecl_ht[i] != 0u) {
        if (dx9->vdecl_ht[i] == val) break;
        i = (i + 1u) & DX9_VDECL_HT_MASK;
    }
    if (dx9->vdecl_ht[i] == 0u) return;
    j = i;
    for (;;) {
        uint32_t r;
        j = (j + 1u) & DX9_VDECL_HT_MASK;
        if (dx9->vdecl_ht[j] == 0u) { dx9->vdecl_ht[i] = 0u; return; }
        r = (dx9->vdecls[dx9->vdecl_ht[j] - 1u].handle * 2654435761u) & DX9_VDECL_HT_MASK;
        if (((i - r) & DX9_VDECL_HT_MASK) < ((j - r) & DX9_VDECL_HT_MASK)) {
            dx9->vdecl_ht[i] = dx9->vdecl_ht[j];
            i = j;
        }
    }
}

static void dx9_vdecl_delete(d3d_ctx_t *ctx, DWORD handle) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    dx9_vdecl_t *v = dx9_vdecl_find(dx9, handle);
    uint32_t idx;
    if (!v) return;
    dx9_invalidate_ve_pairs_for(ctx, handle, 0u);
    if (v->ff_ve_handle) {
        if (ctx->bound_ve == v->ff_ve_handle) ctx->bound_ve = 0u;
        cb_destroy_object(ctx, VIRGL_OBJECT_VERTEX_ELEMENTS, v->ff_ve_handle);
        v->ff_ve_handle = 0u;
    }
    if (dx9->cur_vdecl_hdl == handle) {
        dx9->cur_vdecl_hdl = 0u;
        dx9->cur_vdecl_obj = NULL;
        ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
    }
    if (ctx->last_draw_decl_hdl == handle) {
        ctx->last_draw_decl_hdl = 0u;
        ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
    }
    idx = (uint32_t)(v - dx9->vdecls);
    dx9_vdecl_ht_remove(dx9, idx, handle);
    v->used   = 0;
    v->handle = 0u;
}

static HRESULT dx9_vdecl_create(d3d_ctx_t *ctx, DWORD handle,
                                const MY_D3DVERTEXELEMENT9 *elems, uint32_t num_elems) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    dx9_vdecl_t *slot = NULL;
    uint32_t i, out_n = 0u;
    fvf_layout_t *L;

    if (!dx9 || !handle || num_elems > 64u) return DDERR_INVALIDPARAMS;
    if (!dx9->vdecls) {
        dx9->vdecls = (dx9_vdecl_t *)VirtualAlloc(NULL, sizeof(dx9_vdecl_t) * DX9_MAX_VDECLS,
                                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->vdecls) return DDERR_OUTOFMEMORY;
        d3d_zero(dx9->vdecls, sizeof(dx9_vdecl_t) * DX9_MAX_VDECLS);
        d3d_zero(dx9->vdecl_ht, sizeof(dx9->vdecl_ht));
    }
    if (dx9_vdecl_find(dx9, handle)) dx9_vdecl_delete(ctx, handle);

    for (i = 0u; i < DX9_MAX_VDECLS; i++) {
        uint32_t p = (dx9->vdecl_alloc_hint + i) % DX9_MAX_VDECLS;
        if (!dx9->vdecls[p].used) {
            slot = &dx9->vdecls[p];
            dx9->vdecl_alloc_hint = (p + 1u) % DX9_MAX_VDECLS;
            break;
        }
    }
    if (!slot) return DDERR_OUTOFMEMORY;
    d3d_zero(slot, sizeof(*slot));

    L = &slot->ff_layout;
    for (i = 0u; i < num_elems; i++) {
        const MY_D3DVERTEXELEMENT9 *e = &elems[i];
        uint32_t ebytes = 0u, ncomp = 0u, pfmt, end_off;
        if (e->Stream == 0xFFu || e->Type == MY_D3DDECLTYPE_UNUSED) break;
        if (e->Stream >= VS8_MAX_STREAMS || out_n >= VS8_MAX_ELEMS) return DDERR_INVALIDPARAMS;
        pfmt = dx9_decltype_to_pipe_fmt(e->Type, &ebytes, &ncomp);
        if (pfmt == 0u || ebytes == 0u) return DDERR_INVALIDPARAMS;

        slot->elems[out_n]         = *e;
        slot->elem_pipe_fmt[out_n] = pfmt;
        slot->stream_used_mask    |= (uint16_t)(1u << e->Stream);
        end_off = (uint32_t)e->Offset + ebytes;
        if (end_off > (uint32_t)slot->stream_min_stride[e->Stream]) {
            slot->stream_min_stride[e->Stream] = (uint16_t)end_off;
        }

        /* Populate FFP layout mapping from D3DDECLUSAGE / UsageIndex */
        L->elem_off[out_n]    = e->Offset;
        L->elem_fmt[out_n]    = pfmt;
        L->elem_stream[out_n] = (uint8_t)e->Stream;
        switch (e->Usage) {
        case MY_D3DDECLUSAGE_POSITION:
            if (e->UsageIndex == 0u) {
                L->pos_in = out_n;
                L->is_rhw = 0;
            } else if (e->UsageIndex == 1u) {
                L->has_pos2 = 1;
                L->pos2_in  = out_n;
            }
            break;
        case MY_D3DDECLUSAGE_POSITIONT:
            if (e->UsageIndex == 0u) {
                L->pos_in = out_n;
                L->is_rhw = 1;
            }
            break;
        case MY_D3DDECLUSAGE_BLENDWEIGHT:
            if (e->UsageIndex == 0u) {
                L->has_beta = 1;
                L->beta_in  = out_n;
                L->beta_cnt = ncomp;
            }
            break;
        case MY_D3DDECLUSAGE_BLENDINDICES:
            if (e->UsageIndex == 0u) {
                L->has_blend_idx         = 1;
                L->blend_idx_in          = out_n;
                L->blend_idx_is_d3dcolor = (e->Type == MY_D3DDECLTYPE_D3DCOLOR) ? 1 : 0;
            }
            break;
        case MY_D3DDECLUSAGE_NORMAL:
            if (e->UsageIndex == 0u) {
                L->has_normal = 1;
                L->norm_in    = out_n;
            } else if (e->UsageIndex == 1u) {
                L->has_norm2 = 1;
                L->norm2_in  = out_n;
            }
            break;
        case MY_D3DDECLUSAGE_PSIZE:
            if (e->UsageIndex == 0u) {
                L->has_psize = 1;
                L->psize_in  = out_n;
            }
            break;
        case MY_D3DDECLUSAGE_COLOR:
            if (e->UsageIndex == 0u) {
                L->has_diff = 1;
                L->diff_in  = out_n;
            } else if (e->UsageIndex == 1u) {
                L->has_spec = 1;
                L->spec_in  = out_n;
            }
            break;
        case MY_D3DDECLUSAGE_TEXCOORD:
            if (e->UsageIndex < 8u) {
                L->uv_in[e->UsageIndex] = out_n;
                L->uv_nf[e->UsageIndex] = ncomp;
                if ((uint32_t)e->UsageIndex + 1u > L->ntex) L->ntex = (uint32_t)e->UsageIndex + 1u;
            }
            break;
        default:
            break;
        }
        out_n++;
    }
    slot->num_elems = out_n;
    L->n_elems      = out_n;

    /* Create persistent FFP VE handle (non-instanced direct stream indices) */
    if (out_n > 0u) {
        slot->ff_ve_handle = ctx->next_handle++;
        cb_ensure(ctx, 2u + out_n * 4u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + out_n * 4u));
        cb_push(ctx, slot->ff_ve_handle);
        for (i = 0u; i < out_n; i++) {
            cb_push(ctx, (uint32_t)slot->elems[i].Offset);
            cb_push(ctx, 0u);
            cb_push(ctx, (uint32_t)slot->elems[i].Stream);
            cb_push(ctx, slot->elem_pipe_fmt[i]);
        }
    }

    slot->used   = 1;
    slot->handle = handle;
    dx9_vdecl_ht_insert(dx9, (uint32_t)(slot - dx9->vdecls));
    return D3D_OK;
}

/* ---- DX9 Vertex Shader Functions (decoupled from declarations!) ---- */
static dx9_vsfunc_t *dx9_vsfunc_find(d3d_dx9_state_t *dx9, DWORD handle) {
    uint32_t i;
    if (!dx9 || !dx9->vsfuncs || !handle) return NULL;
    i = (handle * 2654435761u) & DX9_VSFUNC_HT_MASK;
    while (dx9->vsfunc_ht[i] != 0u) {
        dx9_vsfunc_t *f = &dx9->vsfuncs[dx9->vsfunc_ht[i] - 1u];
        if (f->used && f->handle == handle) return f;
        i = (i + 1u) & DX9_VSFUNC_HT_MASK;
    }
    return NULL;
}

static void dx9_vsfunc_ht_insert(d3d_dx9_state_t *dx9, uint32_t slot_idx) {
    uint32_t i = (dx9->vsfuncs[slot_idx].handle * 2654435761u) & DX9_VSFUNC_HT_MASK;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    while (dx9->vsfunc_ht[i] != 0u) {
        if (dx9->vsfunc_ht[i] == val) return;
        i = (i + 1u) & DX9_VSFUNC_HT_MASK;
    }
    dx9->vsfunc_ht[i] = val;
}

static void dx9_vsfunc_ht_remove(d3d_dx9_state_t *dx9, uint32_t slot_idx, DWORD handle) {
    uint32_t i = (handle * 2654435761u) & DX9_VSFUNC_HT_MASK, j;
    uint16_t val = (uint16_t)(slot_idx + 1u);
    while (dx9->vsfunc_ht[i] != 0u) {
        if (dx9->vsfunc_ht[i] == val) break;
        i = (i + 1u) & DX9_VSFUNC_HT_MASK;
    }
    if (dx9->vsfunc_ht[i] == 0u) return;
    j = i;
    for (;;) {
        uint32_t r;
        j = (j + 1u) & DX9_VSFUNC_HT_MASK;
        if (dx9->vsfunc_ht[j] == 0u) { dx9->vsfunc_ht[i] = 0u; return; }
        r = (dx9->vsfuncs[dx9->vsfunc_ht[j] - 1u].handle * 2654435761u) & DX9_VSFUNC_HT_MASK;
        if (((i - r) & DX9_VSFUNC_HT_MASK) < ((j - r) & DX9_VSFUNC_HT_MASK)) {
            dx9->vsfunc_ht[i] = dx9->vsfunc_ht[j];
            i = j;
        }
    }
}

static void dx9_vsfunc_delete(d3d_ctx_t *ctx, DWORD handle) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    dx9_vsfunc_t *f = dx9_vsfunc_find(dx9, handle);
    uint32_t idx, k;
    int was_active;
    if (!f) return;
    was_active = (dx9->cur_vsfunc_hdl == handle ||
                  ctx->last_draw_prog_vs == &f->vs8_bridge ||
                  (f->virgl_vs_handle && ctx->bound_vs == f->virgl_vs_handle)) ? 1 : 0;
    for (k = 0u; k < 4u; k++) {
        if (f->vtf_vars[k].used && f->vtf_vars[k].virgl_vs_handle) {
            if (ctx->bound_vs == f->vtf_vars[k].virgl_vs_handle) {
                was_active = 1;
                ctx->bound_vs = 0u;
            }
            cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, f->vtf_vars[k].virgl_vs_handle);
            f->vtf_vars[k].used            = 0u;
            f->vtf_vars[k].key             = 0u;
            f->vtf_vars[k].virgl_vs_handle = 0u;
        }
    }
    dx9_invalidate_ve_pairs_for(ctx, 0u, handle);
    if (f->virgl_vs_handle) {
        if (ctx->bound_vs == f->virgl_vs_handle) ctx->bound_vs = 0u;
        cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, f->virgl_vs_handle);
        f->virgl_vs_handle = 0u;
    }
    if (ctx->last_draw_prog_vs == &f->vs8_bridge) ctx->last_draw_prog_vs = NULL;
    if (ctx->last_vs8_def_obj == &f->vs8_bridge)  ctx->last_vs8_def_obj  = NULL;
    if (dx9->last_vs9_def_obj == f)               dx9->last_vs9_def_obj  = NULL;
    if (f->code)        { VirtualFree(f->code, 0, MEM_RELEASE);        f->code = NULL; }
    if (f->def_consts)  { VirtualFree(f->def_consts, 0, MEM_RELEASE);  f->def_consts = NULL; }
    if (f->def_consts9) { VirtualFree(f->def_consts9, 0, MEM_RELEASE); f->def_consts9 = NULL; }
    if (dx9->cur_vsfunc_hdl == handle) {
        dx9->cur_vsfunc_hdl = 0u;
        dx9->cur_vsfunc_obj = NULL;
    }
    if (was_active) {
        ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE |
                      CTX_DIRTY_RS | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
    }
    idx = (uint32_t)(f - dx9->vsfuncs);
    dx9_vsfunc_ht_remove(dx9, idx, handle);
    f->used   = 0;
    f->handle = 0u;
}

/* Scan D3DSIO_DCL tokens in DX9 vs_1_1 bytecode to build synthetic input map for viogpu_vs8_compile() */
static int dx9_parse_vs_dcls(const uint32_t *code, uint32_t ndw, dx9_vsfunc_t *out) {
    uint32_t pc = 1u, i;
    uint8_t seen_vreg[VS8_MAX_VREGS];
    d3d_zero(seen_vreg, sizeof(seen_vreg));
    for (i = 0u; i < VS8_MAX_VREGS; i++) out->synth_decl.vreg_to_in[i] = -1;
    out->num_dcls = 0u;

    while (pc < ndw) {
        uint32_t tok = code[pc++];
        uint32_t op  = tok & MY_D3DSI_OPCODE_MASK;
        if (op == MY_D3DSIO_END) break;
        if (op == MY_D3DSIO_NOP) continue;
        if (op == MY_D3DSIO_COMMENT) {
            uint32_t csz = (tok & MY_D3DSI_COMMENTSIZE_MASK) >> MY_D3DSI_COMMENTSIZE_SHIFT;
            if (csz > ndw - pc) return 0;
            pc += csz;
            continue;
        }
        if (op == 31u /* D3DSIO_DCL */) {
            uint32_t usage_tok, dst_tok, rtype, rnum;
            if (2u > ndw - pc) return 0;
            usage_tok = code[pc++];
            dst_tok   = code[pc++];
            rtype     = (dst_tok & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
            rnum      = dst_tok & MY_D3DSP_REGNUM_MASK;
            if (rtype == MY_D3DSPR_INPUT && rnum < VS8_MAX_VREGS && !seen_vreg[rnum] &&
                out->num_dcls < VS8_MAX_ELEMS) {
                uint32_t k = out->num_dcls++;
                seen_vreg[rnum]                   = 1u;
                out->dcl_vreg[k]                  = (uint8_t)rnum;
                out->dcl_usage[k]                 = (uint8_t)(usage_tok & 0x1Fu);
                out->dcl_uindex[k]                = (uint8_t)((usage_tok >> 16) & 0x0Fu);
                out->synth_decl.vreg_to_in[rnum]  = (int8_t)k;
                out->synth_decl.elem_vreg[k]      = (uint8_t)rnum;
                out->synth_decl.elem_stream[k]    = 0u;
                out->synth_decl.elem_offset[k]    = (uint16_t)(k * 16u);
                out->synth_decl.elem_pipe_fmt[k]  = PIPE_FORMAT_R32G32B32A32_FLOAT;
                out->synth_decl.elem_dtype[k]     = MY_D3DVSDT_FLOAT4;
            }
            continue;
        }
        /* Skip constant declarations (fxc/d3dx9 routinely emit DEF before or interleaved with DCL!) */
        if (op == 81u /* D3DSIO_DEF */ || op == 48u /* D3DSIO_DEFI */) {
            if (5u > ndw - pc) return 0;
            pc += 5u;
            continue;
        }
        if (op == 47u /* D3DSIO_DEFB */) {
            if (2u > ndw - pc) return 0;
            pc += 2u;
            continue;
        }
        /* DCLs always precede executable instructions in valid DX9 shaders. */
        break;
    }

    /* Fallback if a vs_1_1 shader omitted D3DSIO_DCL: map v0..v15 using standard DX8 D3DVSDE semantics */
    if (out->num_dcls == 0u) {
        static const uint8_t def_u[15] = {
            MY_D3DDECLUSAGE_POSITION, MY_D3DDECLUSAGE_BLENDWEIGHT, MY_D3DDECLUSAGE_BLENDINDICES,
            MY_D3DDECLUSAGE_NORMAL, MY_D3DDECLUSAGE_PSIZE, MY_D3DDECLUSAGE_COLOR, MY_D3DDECLUSAGE_COLOR,
            MY_D3DDECLUSAGE_TEXCOORD, MY_D3DDECLUSAGE_TEXCOORD, MY_D3DDECLUSAGE_TEXCOORD,
            MY_D3DDECLUSAGE_TEXCOORD, MY_D3DDECLUSAGE_TEXCOORD, MY_D3DDECLUSAGE_TEXCOORD,
            MY_D3DDECLUSAGE_TEXCOORD, MY_D3DDECLUSAGE_TEXCOORD
        };
        static const uint8_t def_i[15] = { 0, 0, 0, 0, 0, 0, 1, 0, 1, 2, 3, 4, 5, 6, 7 };
        for (i = 0u; i < 15u; i++) {
            out->dcl_vreg[i]                 = (uint8_t)i;
            out->dcl_usage[i]                = def_u[i];
            out->dcl_uindex[i]               = def_i[i];
            out->synth_decl.vreg_to_in[i]    = (int8_t)i;
            out->synth_decl.elem_vreg[i]     = (uint8_t)i;
            out->synth_decl.elem_pipe_fmt[i] = PIPE_FORMAT_R32G32B32A32_FLOAT;
            out->synth_decl.elem_dtype[i]    = MY_D3DVSDT_FLOAT4;
        }
        out->num_dcls = 15u;
    }
    out->synth_decl.num_elems        = out->num_dcls;
    out->synth_decl.stream_used_mask = 1u;
    return 1;
}

#define DX9_TGSI_BUF_BYTES  65536u

static int dx9_ensure_shader_bufs(d3d_dx9_state_t *dx9) {
    if (!dx9) return 0;
    if (!dx9->shader_scratch) {
        dx9->shader_scratch = VirtualAlloc(NULL, VS9_SCRATCH_BYTES,
                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->shader_scratch) return 0;
    }
    if (!dx9->tgsi_buf) {
        dx9->tgsi_buf = (char *)VirtualAlloc(NULL, DX9_TGSI_BUF_BYTES,
                                             MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->tgsi_buf) return 0;
    }
    return 1;
}

static HRESULT dx9_vsfunc_create(d3d_ctx_t *ctx, DWORD handle,
                                 const uint32_t *code, uint32_t code_bytes) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    dx9_vsfunc_t *slot = NULL;
    uint32_t i, ndw;
    int is_sm2;

    if (!dx9 || !handle || !code || code_bytes < 8u || (code_bytes & 3u) != 0u || code_bytes > 65536u) {
        return DDERR_INVALIDPARAMS;
    }
    ndw = code_bytes >> 2;
    is_sm2 = (code[0] == MY_D3DVS_VERSION(2u, 0u) || code[0] == MY_D3DVS_VERSION(2u, 1u) ||
              code[0] == MY_D3DVS_VERSION(3u, 0u)) ? 1 : 0;
    if (!is_sm2 && code[0] != MY_D3DVS_VERSION(1u, 0u) && code[0] != MY_D3DVS_VERSION(1u, 1u)) {
        return DDERR_UNSUPPORTED;
    }
    if (!dx9->vsfuncs) {
        dx9->vsfuncs = (dx9_vsfunc_t *)VirtualAlloc(NULL, sizeof(dx9_vsfunc_t) * DX9_MAX_VSFUNCS,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->vsfuncs) return DDERR_OUTOFMEMORY;
        d3d_zero(dx9->vsfuncs, sizeof(dx9_vsfunc_t) * DX9_MAX_VSFUNCS);
        d3d_zero(dx9->vsfunc_ht, sizeof(dx9->vsfunc_ht));
    }
    if (dx9_vsfunc_find(dx9, handle)) dx9_vsfunc_delete(ctx, handle);

    for (i = 0u; i < DX9_MAX_VSFUNCS; i++) {
        uint32_t p = (dx9->vsfunc_alloc_hint + i) % DX9_MAX_VSFUNCS;
        if (!dx9->vsfuncs[p].used) {
            slot = &dx9->vsfuncs[p];
            dx9->vsfunc_alloc_hint = (p + 1u) % DX9_MAX_VSFUNCS;
            break;
        }
    }
    if (!slot) return DDERR_OUTOFMEMORY;
    d3d_zero(slot, sizeof(*slot));

    if (is_sm2) {
        vs9_compile_opts_t opts;
        int rc;
        if (!dx9_ensure_shader_bufs(dx9)) return DDERR_OUTOFMEMORY;
        d3d_zero(&opts, sizeof(opts));
        opts.allow_sm3 = 1u;
        rc = viogpu_vs9_compile(code, ndw, &opts, dx9->tgsi_buf, DX9_TGSI_BUF_BYTES,
                                &slot->info9, dx9->shader_scratch, VS9_SCRATCH_BYTES);
        if (rc != VS9_OK) {
            d3d_dbg_event("DX9_VS2_FAIL", handle, (uint32_t)rc, code[0]);
            return (rc == VS9_ERR_UNSUPPORTED) ? DDERR_UNSUPPORTED : DDERR_INVALIDPARAMS;
        }

        slot->code = (uint32_t *)VirtualAlloc(NULL, code_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!slot->code) return DDERR_OUTOFMEMORY;
        d3d_memcpy(slot->code, code, code_bytes);
        slot->code_dwords = ndw;
        slot->version     = code[0];
        slot->is_vs9      = 1u;
        slot->num_dcls    = slot->info9.num_dcls;
        for (i = 0u; i < VS8_MAX_VREGS; i++) {
            slot->synth_decl.vreg_to_in[i] = (i < VS9_MAX_VREGS) ? slot->info9.vreg_to_in[i] : -1;
        }
        for (i = 0u; i < slot->num_dcls && i < VS8_MAX_ELEMS; i++) {
            slot->dcl_vreg[i]                 = slot->info9.dcl_vreg[i];
            slot->dcl_usage[i]                = slot->info9.dcl_usage[i];
            slot->dcl_uindex[i]               = slot->info9.dcl_uindex[i];
            slot->synth_decl.elem_vreg[i]     = slot->info9.dcl_vreg[i];
            slot->synth_decl.elem_stream[i]   = 0u;
            slot->synth_decl.elem_offset[i]   = (uint16_t)(i * 16u);
            slot->synth_decl.elem_pipe_fmt[i] = PIPE_FORMAT_R32G32B32A32_FLOAT;
            slot->synth_decl.elem_dtype[i]    = MY_D3DVSDT_FLOAT4;
        }
        slot->synth_decl.num_elems        = slot->num_dcls;
        slot->synth_decl.stream_used_mask = 1u;

        if (slot->info9.has_def_f && slot->info9.uses_addr) {
            slot->def_consts9 = (vs9_def_consts_t *)VirtualAlloc(NULL, sizeof(vs9_def_consts_t),
                                                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!slot->def_consts9) {
                VirtualFree(slot->code, 0, MEM_RELEASE);
                slot->code = NULL;
                return DDERR_OUTOFMEMORY;
            }
            viogpu_vs9_prescan(code, ndw, 1, NULL, slot->def_consts9);
        }

        slot->virgl_vs_handle = ctx->next_handle++;
        cb_create_shader(ctx, slot->virgl_vs_handle, PIPE_SHADER_VERTEX, dx9->tgsi_buf);

        d3d_zero(&slot->vs8_bridge, sizeof(slot->vs8_bridge));
        slot->vs8_bridge.used                = 1;
        slot->vs8_bridge.handle              = handle;
        slot->vs8_bridge.has_code            = 1;
        slot->vs8_bridge.decl                = slot->synth_decl;
        slot->vs8_bridge.virgl_vs_handle     = slot->virgl_vs_handle;
        slot->vs8_bridge.info.writes_pts     = slot->info9.writes_pts;
        slot->vs8_bridge.info.writes_fog     = slot->info9.writes_fog;
        slot->vs8_bridge.info.writes_od0     = slot->info9.writes_od0;
        slot->vs8_bridge.info.writes_od1     = slot->info9.writes_od1;
        slot->vs8_bridge.info.writes_od1_a   = slot->info9.writes_od1_a;
        slot->vs8_bridge.info.tex_out_mask   = slot->info9.tex_out_mask;
        slot->vs8_bridge.info.max_const_used = (slot->info9.max_constf_used > 255u)
                                               ? 255u : (uint8_t)slot->info9.max_constf_used;
    } else {
        if (!dx9_parse_vs_dcls(code, ndw, slot)) return DDERR_INVALIDPARAMS;

        if (!viogpu_vs8_compile(code, ndw, &slot->synth_decl, 0,
                                ctx->tgsi_scratch, (uint32_t)sizeof(ctx->tgsi_scratch), &slot->info)) {
            d3d_dbg_event("DX9_VS1_FAIL", handle, code[0], ndw);
            return DDERR_INVALIDPARAMS;
        }

        slot->code = (uint32_t *)VirtualAlloc(NULL, code_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!slot->code) return DDERR_OUTOFMEMORY;
        d3d_memcpy(slot->code, code, code_bytes);
        slot->code_dwords = ndw;
        slot->version     = code[0];

        if (slot->info.has_def_consts && slot->info.uses_addr) {
            slot->def_consts = (vs8_decl_consts_t *)VirtualAlloc(NULL, sizeof(vs8_decl_consts_t),
                                                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!slot->def_consts) {
                VirtualFree(slot->code, 0, MEM_RELEASE);
                slot->code = NULL;
                return DDERR_OUTOFMEMORY;
            }
            d3d_zero(slot->def_consts, sizeof(*slot->def_consts));
            viogpu_vs8_extract_defs(code, ndw, slot->def_consts);
        }

        slot->virgl_vs_handle = ctx->next_handle++;
        cb_create_shader(ctx, slot->virgl_vs_handle, PIPE_SHADER_VERTEX, ctx->tgsi_scratch);

        /* Populate dx8_vs_t bridge so bind_dx8_prog_vs & sync_dx8_vs_ubo_consts work identically! */
        d3d_zero(&slot->vs8_bridge, sizeof(slot->vs8_bridge));
        slot->vs8_bridge.used            = 1;
        slot->vs8_bridge.handle          = handle;
        slot->vs8_bridge.has_code        = 1;
        slot->vs8_bridge.decl            = slot->synth_decl;
        slot->vs8_bridge.def_consts      = slot->def_consts;
        slot->vs8_bridge.info            = slot->info;
        slot->vs8_bridge.virgl_vs_handle = slot->virgl_vs_handle;
    }

    slot->used   = 1;
    slot->handle = handle;
    dx9_vsfunc_ht_insert(dx9, (uint32_t)(slot - dx9->vsfuncs));
    return D3D_OK;
}

/* ============================================================================
 * DX9 Render Target / MRT / Depth-Stencil / Scissor / Pipeline State Helpers
 * ============================================================================ */
void viogpu_dx9_compute_scissor(const d3d_ctx_t *ctx, int32_t *x0, int32_t *y0,
                                int32_t *x1, int32_t *y1) {
    int32_t fb_w = (int32_t)ctx->rt_w;
    int32_t fb_h = (int32_t)ctx->rt_h;
    int32_t vx = (int32_t)ctx->vp_x;
    int32_t vy = (int32_t)ctx->vp_y;
    int32_t vw, vh, rx0, ry0, rx1, ry1;

    /* For D3DFMT_NULL RT0 (depth-only shadow pass), rasterization extends to Z-buffer size! */
    if (ctx->dx9 && ctx->dx9->mrt_is_null[0] && ctx->zs_surf) {
        fb_w = (int32_t)ctx->zs_surf->width;
        fb_h = (int32_t)ctx->zs_surf->height;
    }
    vw  = (int32_t)(ctx->vp_w ? ctx->vp_w : (uint32_t)fb_w);
    vh  = (int32_t)(ctx->vp_h ? ctx->vp_h : (uint32_t)fb_h);
    rx0 = vx; ry0 = vy; rx1 = vx + vw; ry1 = vy + vh;

    if (rx0 < 0) rx0 = 0;
    if (ry0 < 0) ry0 = 0;
    if (rx1 > fb_w) rx1 = fb_w;
    if (ry1 > fb_h) ry1 = fb_h;

    if (ctx->dx9 && ctx->rs[MY_D3DRS_SCISSORTESTENABLE] && ctx->dx9->scissor_set) {
        const RECTL *sr = &ctx->dx9->scissor_rect;
        if (sr->left   > rx0) rx0 = sr->left;
        if (sr->top    > ry0) ry0 = sr->top;
        if (sr->right  < rx1) rx1 = sr->right;
        if (sr->bottom < ry1) ry1 = sr->bottom;
    }
    if (rx1 < rx0) rx1 = rx0;
    if (ry1 < ry0) ry1 = ry0;
    *x0 = rx0; *y0 = ry0; *x1 = rx1; *y1 = ry1;
}

static uint32_t dx9_ensure_rt_surface(d3d_ctx_t *ctx, d3d_surf_t *rt, int is_mrt0,
                                      uint32_t *out_res_id, uint32_t *out_pipe_fmt,
                                      uint32_t *out_level, uint32_t *out_layer) {
    *out_res_id   = 0u;
    *out_pipe_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
    *out_level    = 0u;
    *out_layer    = 0u;
    if (!rt) return 0u;
    if ((rt->dx9_flags & D3D_SURF_DX9_NULL_RT) ||
        ((rt->ddpf.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) && rt->ddpf.dwFourCC == MY_D3DFMT_NULL)) {
        rt->dx9_flags |= D3D_SURF_DX9_NULL_RT;
        return 0u;
    }
    if (is_mrt0 && rt == ctx->bb_surf && ctx->bb_res_id && ctx->bb_surf_h) {
        *out_res_id   = ctx->bb_res_id;
        *out_pipe_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
        return ctx->bb_surf_h;
    }
    /* 2D / Cubemap / Mip-sublevel RTT */
    {
        d3d_surf_t *root = rt;
        uint32_t lv = 0u, layer = 0u;
        int is_cube = 0;
        if (rt->cube_root && rt->cube_root->used) {
            root    = rt->cube_root;
            layer   = (rt->cube_face < 6u) ? (uint32_t)rt->cube_face : 0u;
            lv      = (uint32_t)rt->mip_level;
            is_cube = 1;
        } else if (rt->is_cubemap) {
            root    = rt;
            layer   = (rt->cube_face < 6u) ? (uint32_t)rt->cube_face : 0u;
            is_cube = 1;
        } else if (rt->mip_level > 0u && rt->mip_root && rt->mip_root->used) {
            root = rt->mip_root;
            lv   = (uint32_t)rt->mip_level;
        }
        if (!surf_ensure_gpu_tex(ctx, root, 1, 0, NULL, NULL)) return 0u;
        *out_res_id   = root->tex_res_id;
        *out_pipe_fmt = root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
        *out_level    = lv;
        *out_layer    = layer;
        if (is_cube && lv == 0u) {
            if (!root->rtt_cube_surf[layer]) {
                root->rtt_cube_surf[layer] = ctx->next_handle++;
                cb_ensure(ctx, 6u);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
                cb_push(ctx, root->rtt_cube_surf[layer]);
                cb_push(ctx, root->tex_res_id);
                cb_push(ctx, *out_pipe_fmt);
                cb_push(ctx, 0u);
                cb_push(ctx, layer | (layer << 16));
            }
            return root->rtt_cube_surf[layer];
        }
        if (rt != root && rt->rtt_surf_h &&
            (rt->owner_ctx != ctx || rt->rtt_surf_res_id != root->tex_res_id)) {
            surf_release_gpu_tex(rt);
        }
        if (!rt->rtt_surf_h) {
            rt->owner_ctx       = ctx;
            rt->rtt_surf_res_id = root->tex_res_id;
            rt->rtt_surf_h      = ctx->next_handle++;
            cb_ensure(ctx, 6u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
            cb_push(ctx, rt->rtt_surf_h);
            cb_push(ctx, root->tex_res_id);
            cb_push(ctx, *out_pipe_fmt);
            cb_push(ctx, lv);
            cb_push(ctx, is_cube ? (layer | (layer << 16)) : 0u);
        }
        return rt->rtt_surf_h;
    }
}

/* Only 32-bit 8888 formats advertised with D3DFORMAT_OP_SRGBWRITE support sRGB writes!
 * (16-bit R5G6B5 RTTs use internal BGRA8 on GPU and MUST remain linear!) */
static int dx9_surf_supports_srgb_write(const d3d_surf_t *ms) {
    if (!ms) return 1;
    if (ms->ddpf.dwFlags & DDPF_D3DFORMAT) {
        DWORD f = ms->ddpf.dwFourCC;
        return (f == MY_D3DFMT_X8R8G8B8 || f == MY_D3DFMT_A8R8G8B8 ||
                f == MY_D3DFMT_A8B8G8R8 || f == MY_D3DFMT_X8B8G8R8) ? 1 : 0;
    }
    if ((ms->ddpf.dwFlags & DDPF_RGB) && ms->ddpf.dwRGBBitCount == 32u) {
        if ((ms->ddpf.dwRBitMask == 0x00FF0000u && ms->ddpf.dwGBitMask == 0x0000FF00u &&
             ms->ddpf.dwBBitMask == 0x000000FFu) ||
            (ms->ddpf.dwRBitMask == 0x000000FFu && ms->ddpf.dwGBitMask == 0x0000FF00u &&
             ms->ddpf.dwBBitMask == 0x00FF0000u)) {
            return 1;
        }
    }
    return 0;
}

/* Custom FBO binder for DX9 contexts: handles MRT 0..3, NULL RT (nr_cbufs=0), and SRGBWRITEENABLE! */
int viogpu_dx9_bind_fb(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t cbufs[DX9_MAX_MRTS];
    uint32_t nr_cbufs = 0u, i;
    int srgb_en = ctx->rs[MY_D3DRS_SRGBWRITEENABLE] ? 1 : 0;
    uint32_t zs_h = (ctx->zs_surf && ctx->active_zs_surf_h) ? ctx->active_zs_surf_h : 0u;
    uint8_t any_flt = 0u;

    if (!dx9) return 0;

    /* Sync slot 0 from ctx->rt_surf / active_rt_surf_h if non-NULL (resolve cube/mip root format!) */
    if (!dx9->mrt_is_null[0] && ctx->active_rt_surf_h != 0u) {
        d3d_surf_t *rt_root = ctx->rt_surf;
        if (rt_root && rt_root->cube_root && rt_root->cube_root->used) rt_root = rt_root->cube_root;
        else if (rt_root && rt_root->mip_root && rt_root->mip_root->used) rt_root = rt_root->mip_root;
        dx9->mrt_surf[0]     = ctx->rt_surf;
        dx9->mrt_res_id[0]   = ctx->active_rt_res_id;
        dx9->mrt_surf_h[0]   = ctx->active_rt_surf_h;
        dx9->mrt_pipe_fmt[0] = (ctx->rt_is_rtt && rt_root && rt_root->tex_pipe_fmt)
                               ? rt_root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
        dx9->mrt_bound_mask |= 1u;
    }

    for (i = 0u; i < DX9_MAX_MRTS; i++) {
        cbufs[i] = 0u;
        if ((dx9->mrt_bound_mask & (1u << i)) && !dx9->mrt_is_null[i] && dx9->mrt_surf_h[i]) {
            uint32_t sh = dx9->mrt_surf_h[i];
            if (viogpu_dx9_pipe_fmt_is_float(dx9->mrt_pipe_fmt[i])) any_flt = 1u;
            if (srgb_en && dx9->mrt_res_id[i] && dx9_surf_supports_srgb_write(dx9->mrt_surf[i])) {
                d3d_surf_t *ms = dx9->mrt_surf[i];
                uint32_t lv = ms ? (uint32_t)ms->mip_level : 0u;
                uint32_t ly = (ms && (ms->cube_root || ms->is_cubemap) && ms->cube_face < 6u)
                              ? (uint32_t)ms->cube_face : 0u;
                uint32_t srgb_h = dx9_get_srgb_surface(ctx, dx9->mrt_res_id[i], dx9->mrt_pipe_fmt[i], lv, ly);
                if (srgb_h) sh = srgb_h;
            }
            cbufs[i] = sh;
            nr_cbufs = i + 1u;
        }
    }

    if (nr_cbufs == 0u && zs_h == 0u) return 1;

    /* NEVER pass nr_cbufs > 0 with cbuf[0] == 0 (VirGL raises VIRGL_ERROR_CTX_ILLEGAL_SURFACE!).
     * For NULL RT (depth-only shadow pass), nr_cbufs == 0 and zs_h != 0! */
    cb_ensure(ctx, 3u + nr_cbufs);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u + nr_cbufs));
    cb_push(ctx, nr_cbufs);
    cb_push(ctx, zs_h);
    for (i = 0u; i < nr_cbufs; i++) cb_push(ctx, cbufs[i]);

    dx9->bound_srgb_write = (uint8_t)srgb_en;
    if (dx9->any_float_rt != any_flt) {
        dx9->any_float_rt = any_flt;
        ctx->dirty |= CTX_DIRTY_RS;
    }
    ctx->fb_dirty = 0;
    return 1;
}

uint32_t viogpu_dx9_get_rt_clear_mask(const d3d_ctx_t *ctx) {
    uint32_t mask = 0u, i;
    if (!ctx || !ctx->dx9) return PIPE_CLEAR_COLOR0;
    for (i = 0u; i < DX9_MAX_MRTS; i++) {
        if ((ctx->dx9->mrt_bound_mask & (1u << i)) && !ctx->dx9->mrt_is_null[i] &&
            ctx->dx9->mrt_surf_h[i]) {
            mask |= (PIPE_CLEAR_COLOR0 << i);
        }
    }
    return mask;
}

/* DX9 Blend State: Separate Alpha Blend + BlendFactor + Independent MRT Write Masks */
static int dx9_rt_has_alpha(const d3d_surf_t *s) {
    if (!s) return 0;
    if (s->ddpf.dwFlags & DDPF_D3DFORMAT) {
        DWORD f = s->ddpf.dwFourCC;
        return (f == MY_D3DFMT_A8R8G8B8 || f == MY_D3DFMT_A8B8G8R8 ||
                f == MY_D3DFMT_A2B10G10R10 || f == MY_D3DFMT_A2R10G10B10 ||
                f == MY_D3DFMT_A16B16G16R16 || f == MY_D3DFMT_A16B16G16R16F ||
                f == MY_D3DFMT_A32B32G32R32F || f == MY_D3DFMT_A1R5G5B5 ||
                f == MY_D3DFMT_A4R4G4B4) ? 1 : 0;
    }
    return ((s->ddpf.dwFlags & DDPF_ALPHAPIXELS) && s->ddpf.dwRGBAlphaBitMask != 0u) ? 1 : 0;
}

static uint32_t dx9_blend_to_pipe(DWORD b) {
    if (b == MY_D3DBLEND_BLENDFACTOR)    return PIPE_BLENDFACTOR_CONST_COLOR;
    if (b == MY_D3DBLEND_INVBLENDFACTOR) return PIPE_BLENDFACTOR_INV_CONST_COLOR;
    return viogpu_d3d_blend_to_pipe(b);
}

static uint32_t dx9_blend_alpha_to_pipe(DWORD b) {
    if (b == MY_D3DBLEND_BLENDFACTOR)    return PIPE_BLENDFACTOR_CONST_ALPHA;
    if (b == MY_D3DBLEND_INVBLENDFACTOR) return PIPE_BLENDFACTOR_INV_CONST_ALPHA;
    return viogpu_d3d_blend_to_pipe(b);
}

static uint32_t dx9_remap_no_dst_alpha(uint32_t f) {
    if (f == PIPE_BLENDFACTOR_DST_ALPHA)     return PIPE_BLENDFACTOR_ONE;
    if (f == PIPE_BLENDFACTOR_INV_DST_ALPHA) return PIPE_BLENDFACTOR_ZERO;
    return f;
}

int viogpu_dx9_bind_blend_state(d3d_ctx_t *ctx, int any_ck_active) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t en    = ctx->rs[D3DRENDERSTATE_ALPHABLENDENABLE] ? 1u : 0u;
    uint32_t sep   = ctx->rs[MY_D3DRS_SEPARATEALPHABLENDENABLE] ? 1u : 0u;
    uint32_t src_c, dst_c, bop_c, src_a, dst_a, bop_a;
    uint32_t cm[4];
    int need_indep, uses_bfactor, ps_masked_rt0;
    uint32_t b_s0, s2[4], h;

    if (!dx9) return 0;

    /* D3D9 spec: render targets NOT written by the active pixel shader must remain unmodified!
     * Mask per-RT color write enables by the active shader's mrt_write_mask so VirGL/GL never
     * broadcasts OUT[0] into unwritten MRTs. */
    {
        uint8_t ps_mrt_mask = (ctx->cur_ps_obj && ctx->cur_ps_obj->is_sm2)
                              ? ctx->cur_ps_obj->info9.mrt_write_mask : 1u;
        cm[0] = (ps_mrt_mask & 1u) ? (ctx->rs[MY_D3DRS_COLORWRITEENABLE]  & 0xFu) : 0u;
        cm[1] = (!(dx9->mrt_bound_mask & 2u) || (ps_mrt_mask & 2u))
                ? (ctx->rs[MY_D3DRS_COLORWRITEENABLE1] & 0xFu) : 0u;
        cm[2] = (!(dx9->mrt_bound_mask & 4u) || (ps_mrt_mask & 4u))
                ? (ctx->rs[MY_D3DRS_COLORWRITEENABLE2] & 0xFu) : 0u;
        cm[3] = (!(dx9->mrt_bound_mask & 8u) || (ps_mrt_mask & 8u))
                ? (ctx->rs[MY_D3DRS_COLORWRITEENABLE3] & 0xFu) : 0u;
        ps_masked_rt0 = (cm[0] != (ctx->rs[MY_D3DRS_COLORWRITEENABLE] & 0xFu)) ? 1 : 0;
    }

    need_indep = (dx9->mrt_bound_mask > 1u &&
                  (cm[1] != cm[0] || cm[2] != cm[0] || cm[3] != cm[0])) ? 1 : 0;
    uses_bfactor = (en && (ctx->rs[D3DRENDERSTATE_SRCBLEND] == MY_D3DBLEND_BLENDFACTOR ||
                           ctx->rs[D3DRENDERSTATE_SRCBLEND] == MY_D3DBLEND_INVBLENDFACTOR ||
                           ctx->rs[D3DRENDERSTATE_DESTBLEND] == MY_D3DBLEND_BLENDFACTOR ||
                           ctx->rs[D3DRENDERSTATE_DESTBLEND] == MY_D3DBLEND_INVBLENDFACTOR ||
                           (sep && (ctx->rs[MY_D3DRS_SRCBLENDALPHA] == MY_D3DBLEND_BLENDFACTOR ||
                                    ctx->rs[MY_D3DRS_SRCBLENDALPHA] == MY_D3DBLEND_INVBLENDFACTOR ||
                                    ctx->rs[MY_D3DRS_DESTBLENDALPHA] == MY_D3DBLEND_BLENDFACTOR ||
                                    ctx->rs[MY_D3DRS_DESTBLENDALPHA] == MY_D3DBLEND_INVBLENDFACTOR)))) ? 1 : 0;

    /* Fast bailout BEFORE any cross-TU blend enum translations when no DX9 blend feature is active! */
    if (!sep && !need_indep && !uses_bfactor && !ps_masked_rt0 && dx9->mrt_bound_mask <= 1u) return 0;

    src_c = dx9_blend_to_pipe(ctx->rs[D3DRENDERSTATE_SRCBLEND]);
    dst_c = dx9_blend_to_pipe(ctx->rs[D3DRENDERSTATE_DESTBLEND]);
    bop_c = viogpu_d3d_blendop_to_pipe(ctx->rs[MY_D3DRS_BLENDOP]);
    src_a = sep ? dx9_blend_alpha_to_pipe(ctx->rs[MY_D3DRS_SRCBLENDALPHA])
                : dx9_blend_alpha_to_pipe(ctx->rs[D3DRENDERSTATE_SRCBLEND]);
    dst_a = sep ? dx9_blend_alpha_to_pipe(ctx->rs[MY_D3DRS_DESTBLENDALPHA])
                : dx9_blend_alpha_to_pipe(ctx->rs[D3DRENDERSTATE_DESTBLEND]);
    bop_a = sep ? viogpu_d3d_blendop_to_pipe(ctx->rs[MY_D3DRS_BLENDOPALPHA]) : bop_c;

    if (!need_indep && en && dx9->mrt_bound_mask > 1u &&
        (src_c == PIPE_BLENDFACTOR_DST_ALPHA || src_c == PIPE_BLENDFACTOR_INV_DST_ALPHA ||
         dst_c == PIPE_BLENDFACTOR_DST_ALPHA || dst_c == PIPE_BLENDFACTOR_INV_DST_ALPHA ||
         src_a == PIPE_BLENDFACTOR_DST_ALPHA || src_a == PIPE_BLENDFACTOR_INV_DST_ALPHA ||
         dst_a == PIPE_BLENDFACTOR_DST_ALPHA || dst_a == PIPE_BLENDFACTOR_INV_DST_ALPHA)) {
        int a0 = dx9_rt_has_alpha(dx9->mrt_surf[0]);
        uint32_t mi;
        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
            if ((dx9->mrt_bound_mask & (1u << mi)) && dx9_rt_has_alpha(dx9->mrt_surf[mi]) != a0) {
                need_indep = 1;
                break;
            }
        }
    }

    /* Fast path: if no DX9-only blend feature is active, let standard cached DX8 blend CSO handle it! */
    if (!sep && !need_indep && !uses_bfactor && !ps_masked_rt0) return 0;

    if (uses_bfactor) {
        DWORD bf = ctx->rs[MY_D3DRS_BLENDFACTOR];
        if (!dx9->blend_factor_valid || dx9->bound_blend_factor != bf) {
            float r = (float)((bf >> 16) & 0xFFu) / 255.0f;
            float g = (float)((bf >>  8) & 0xFFu) / 255.0f;
            float b = (float)((bf      ) & 0xFFu) / 255.0f;
            float a = (float)((bf >> 24) & 0xFFu) / 255.0f;
            uint32_t *p = cb_alloc(ctx, 5u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_BLEND_COLOR, 0u, 4u);
            p[1] = f2u(r); p[2] = f2u(g); p[3] = f2u(b); p[4] = f2u(a);
            dx9->bound_blend_factor = bf;
            dx9->blend_factor_valid = 1u;
        }
    }

    if (ctx->rs[D3DRENDERSTATE_SRCBLEND] == 12u) {
        src_c = PIPE_BLENDFACTOR_SRC_ALPHA;
        dst_c = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
        if (!sep) { src_a = src_c; dst_a = dst_c; }
    } else if (ctx->rs[D3DRENDERSTATE_SRCBLEND] == 13u) {
        src_c = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
        dst_c = PIPE_BLENDFACTOR_SRC_ALPHA;
        if (!sep) { src_a = src_c; dst_a = dst_c; }
    }
    if (!en && any_ck_active &&
        ctx->rs[D3DRENDERSTATE_COLORKEYENABLE] && ctx->rs[D3DRENDERSTATE_COLORKEYBLENDENABLE]) {
        en = 1u; bop_c = bop_a = PIPE_BLEND_ADD;
        src_c = src_a = PIPE_BLENDFACTOR_SRC_ALPHA;
        dst_c = dst_a = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
    }
    if (!en) {
        bop_c = bop_a = PIPE_BLEND_ADD;
        src_c = src_a = PIPE_BLENDFACTOR_ONE;
        dst_c = dst_a = PIPE_BLENDFACTOR_ZERO;
    }

    b_s0 = (ctx->rs[D3DRENDERSTATE_DITHERENABLE] ? (1u << 2) : 0u) | (need_indep ? 1u : 0u);
    {
        uint32_t mi, n_rt = need_indep ? DX9_MAX_MRTS : 1u;
        for (mi = 0u; mi < DX9_MAX_MRTS; mi++) {
            if (mi < n_rt) {
                uint32_t sc = src_c, dc = dst_c, sa = src_a, da = dst_a;
                d3d_surf_t *ms = (mi == 0u) ? ctx->rt_surf : dx9->mrt_surf[mi];
                if (en && !dx9_rt_has_alpha(ms)) {
                    sc = dx9_remap_no_dst_alpha(sc);
                    dc = dx9_remap_no_dst_alpha(dc);
                    sa = dx9_remap_no_dst_alpha(sa);
                    da = dx9_remap_no_dst_alpha(da);
                }
                s2[mi] = VGL_BLEND_S2(en, bop_c, sc, dc, bop_a, sa, da, cm[mi]);
            } else {
                s2[mi] = 0u;
            }
        }
    }

    /* Reuse shared Knuth-R blend_cache helper when !need_indep (zero VirGL handle leaks!) */
    if (!need_indep) {
        h = ctx_get_or_create_blend_cso(ctx, b_s0, s2[0]);
        if (ctx->bound_blend != h) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u);
            p[1] = h;
            ctx->bound_blend       = h;
            ctx->bound_blend_cmask = (uint8_t)cm[0];
        }
        return 1;
    }

    /* Independent MRT blend CSO (bounded 64-slot LRU cache -> zero VirGL handle leaks!) */
    {
        uint32_t i, best = 0u, best_age = 0u, mru = dx9->ext_blend_mru;
        int k;
        dx9->ext_cso_seq++;
        h = 0u;
        if (mru < DX9_EXT_CSO_CACHE_SIZE && dx9->ext_blend[mru].used &&
            dx9->ext_blend[mru].s0 == b_s0 &&
            dx9->ext_blend[mru].s2[0] == s2[0] && dx9->ext_blend[mru].s2[1] == s2[1] &&
            dx9->ext_blend[mru].s2[2] == s2[2] && dx9->ext_blend[mru].s2[3] == s2[3]) {
            dx9->ext_blend[mru].last_use = dx9->ext_cso_seq;
            h = dx9->ext_blend[mru].handle;
        } else {
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (dx9->ext_blend[i].used && dx9->ext_blend[i].s0 == b_s0 &&
                    dx9->ext_blend[i].s2[0] == s2[0] && dx9->ext_blend[i].s2[1] == s2[1] &&
                    dx9->ext_blend[i].s2[2] == s2[2] && dx9->ext_blend[i].s2[3] == s2[3]) {
                    dx9->ext_blend[i].last_use = dx9->ext_cso_seq;
                    dx9->ext_blend_mru = (uint8_t)i;
                    h = dx9->ext_blend[i].handle;
                    break;
                }
            }
        }
        if (!h) {
            int found_unb = 0;
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (!dx9->ext_blend[i].used) { best = i; break; }
                if (dx9->ext_blend[i].handle != ctx->bound_blend) {
                    uint32_t age = dx9->ext_cso_seq - dx9->ext_blend[i].last_use;
                    if (!found_unb || age > best_age) { found_unb = 1; best = i; best_age = age; }
                } else if (!found_unb && i == 0u) {
                    best = i;
                }
            }
            if (dx9->ext_blend[best].used && dx9->ext_blend[best].handle) {
                if (ctx->bound_blend == dx9->ext_blend[best].handle) ctx->bound_blend = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_BLEND, dx9->ext_blend[best].handle);
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 12u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
            cb_push(ctx, h);
            cb_push(ctx, b_s0);
            cb_push(ctx, 0u);
            for (k = 0; k < 4; k++) cb_push(ctx, s2[k]);
            for (k = 0; k < 4; k++) cb_push(ctx, 0u);
            dx9->ext_blend[best].used     = 1u;
            dx9->ext_blend[best].s0       = b_s0;
            for (k = 0; k < 4; k++) dx9->ext_blend[best].s2[k] = s2[k];
            dx9->ext_blend[best].handle   = h;
            dx9->ext_blend[best].last_use = dx9->ext_cso_seq;
            dx9->ext_blend_mru            = (uint8_t)best;
        }
        if (ctx->bound_blend != h) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u);
            p[1] = h;
            ctx->bound_blend       = h;
            ctx->bound_blend_cmask = (uint8_t)cm[0];
        }
    }
    return 1;
}

/* DX9 Two-Sided Stencil DSA State (D3DRS_TWOSIDEDSTENCILMODE + CCW_STENCIL*) */
int viogpu_dx9_bind_dsa_state(d3d_ctx_t *ctx, int any_ck_active) {
    int has_zs = (ctx->zs_surf != NULL && ctx->active_zs_surf_h != 0u) ? 1 : 0;
    uint32_t sen = (has_zs && ctx->rs[D3DRENDERSTATE_STENCILENABLE]) ? 1u : 0u;
    uint32_t two = (sen && ctx->rs[MY_D3DRS_TWOSIDEDSTENCILMODE]) ? 1u : 0u;
    uint32_t zen, zwr, zfn, aen, afn, aref, s_max, s0, s1, s2, h;
    float af;

    if (!ctx->dx9 || !two) return 0; /* Standard DX8 cached DSA path handles all 1-sided cases! */

    zen   = (has_zs && ctx->rs[D3DRENDERSTATE_ZENABLE]) ? 1u : 0u;
    zwr   = (zen && ctx->rs[D3DRENDERSTATE_ZWRITEENABLE]) ? 1u : 0u;
    zfn   = viogpu_d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_ZFUNC]);
    aen   = ctx->rs[D3DRENDERSTATE_ALPHATESTENABLE] ? 1u : 0u;
    afn   = viogpu_d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_ALPHAFUNC]);
    aref  = ctx->rs[D3DRENDERSTATE_ALPHAREF] & 0xFFu;
    s_max = viogpu_d3d_zs_stencil_mask(ctx);
    if (!aen && any_ck_active && ctx->rs[D3DRENDERSTATE_COLORKEYENABLE]) {
        aen = 1u; afn = PIPE_FUNC_GREATER; aref = 0u;
    }

    {
        uint32_t smask = ctx->rs[D3DRENDERSTATE_STENCILMASK] & s_max;
        uint32_t swm   = ctx->rs[D3DRENDERSTATE_STENCILWRITEMASK] & s_max;
        /* Front face (CW in D3D9 with our top-down viewport) -> S1; Back face (CCW) -> S2 */
        s1 = VGL_DSA_S1(1u,
                        viogpu_d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILFUNC]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILFAIL]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILPASS]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILZFAIL]),
                        smask, swm);
        s2 = VGL_DSA_S1(1u,
                        viogpu_d3d_cmp_to_pipe(ctx->rs[MY_D3DRS_CCW_STENCILFUNC]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[MY_D3DRS_CCW_STENCILFAIL]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[MY_D3DRS_CCW_STENCILPASS]),
                        viogpu_d3d_stencil_op_to_pipe(ctx->rs[MY_D3DRS_CCW_STENCILZFAIL]),
                        smask, swm);
    }
    if (!zen) zfn = PIPE_FUNC_LESS;
    if (!aen) { afn = PIPE_FUNC_ALWAYS; aref = 0u; }
    s0 = VGL_DSA_S0(zen, zwr, zfn, aen, afn);
    af = (float)aref / 255.0f;

    {
        d3d_dx9_state_t *dx9 = ctx->dx9;
        uint32_t af_u = f2u(af), i, best = 0u, best_age = 0u, mru = dx9->ext_dsa_mru;
        dx9->ext_cso_seq++;
        h = 0u;
        if (mru < DX9_EXT_CSO_CACHE_SIZE && dx9->ext_dsa[mru].used &&
            dx9->ext_dsa[mru].s0 == s0 && dx9->ext_dsa[mru].s1 == s1 &&
            dx9->ext_dsa[mru].s2 == s2 && dx9->ext_dsa[mru].af_u == af_u) {
            dx9->ext_dsa[mru].last_use = dx9->ext_cso_seq;
            h = dx9->ext_dsa[mru].handle;
        } else {
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (dx9->ext_dsa[i].used && dx9->ext_dsa[i].s0 == s0 &&
                    dx9->ext_dsa[i].s1 == s1 && dx9->ext_dsa[i].s2 == s2 &&
                    dx9->ext_dsa[i].af_u == af_u) {
                    dx9->ext_dsa[i].last_use = dx9->ext_cso_seq;
                    dx9->ext_dsa_mru = (uint8_t)i;
                    h = dx9->ext_dsa[i].handle;
                    break;
                }
            }
        }
        if (!h) {
            int found_unb = 0;
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (!dx9->ext_dsa[i].used) { best = i; break; }
                if (dx9->ext_dsa[i].handle != ctx->bound_dsa) {
                    uint32_t age = dx9->ext_cso_seq - dx9->ext_dsa[i].last_use;
                    if (!found_unb || age > best_age) { found_unb = 1; best = i; best_age = age; }
                } else if (!found_unb && i == 0u) {
                    best = i;
                }
            }
            if (dx9->ext_dsa[best].used && dx9->ext_dsa[best].handle) {
                if (ctx->bound_dsa == dx9->ext_dsa[best].handle) ctx->bound_dsa = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_DSA, dx9->ext_dsa[best].handle);
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 6u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
            cb_push(ctx, h);
            cb_push(ctx, s0);
            cb_push(ctx, s1);
            cb_push(ctx, s2);
            cb_push(ctx, af_u);
            dx9->ext_dsa[best].used     = 1u;
            dx9->ext_dsa[best].s0       = s0;
            dx9->ext_dsa[best].s1       = s1;
            dx9->ext_dsa[best].s2       = s2;
            dx9->ext_dsa[best].af_u     = af_u;
            dx9->ext_dsa[best].handle   = h;
            dx9->ext_dsa[best].last_use = dx9->ext_cso_seq;
            dx9->ext_dsa_mru            = (uint8_t)best;
        }
        if (ctx->bound_dsa != h) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u);
            p[1] = h;
            ctx->bound_dsa = h;
        }
    }

    {
        uint32_t sref = ctx->rs[D3DRENDERSTATE_STENCILREF] & s_max;
        uint32_t packed = sref | (sref << 8);
        if (ctx->bound_stencil_ref != packed) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u);
            p[1] = packed;
            ctx->bound_stencil_ref = packed;
        }
    }
    ctx->bound_zs_smask = (uint8_t)s_max;
    return 1;
}

/* DX9 Rasterizer State: SlopeScaledDepthBias, DepthBias, Float-RT unclamped fragment color,
 * and SM 3.0 unclamped vertex color (COLOR[0..1]!). */
int viogpu_dx9_bind_rs_state(d3d_ctx_t *ctx, int is_rhw, int prog_vs_active,
                             int is_pts, int per_vtx_psize, int sprite_en) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    float dbias = u2f(ctx->rs[MY_D3DRS_DEPTHBIAS]);
    float sbias = u2f(ctx->rs[MY_D3DRS_SLOPESCALEDEPTHBIAS]);
    int has_dx9_bias = (dbias != 0.0f || sbias != 0.0f) ? 1 : 0;
    int unclamp_frag = (dx9 && dx9->any_float_rt) ? 1 : 0;
    int unclamp_vtx  = (dx9 && prog_vs_active && dx9->cur_vsfunc_obj &&
                        dx9->cur_vsfunc_obj->is_vs9 && dx9->cur_vsfunc_obj->info9.is_sm3) ? 1 : 0;
    uint32_t flat, cull, fill, clip_mask, s3, pts_size_u, sprite_mask, s0, h;
    float ou, os;

    if (!dx9 || (!has_dx9_bias && !unclamp_frag && !unclamp_vtx)) return 0; /* Standard DX8 cached RS handles common case! */

    flat      = (ctx->rs[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT) ? 1u : 0u;
    cull      = PIPE_FACE_NONE;
    fill      = PIPE_POLYGON_MODE_FILL;
    clip_mask = (!is_rhw && ctx->rs[D3DRENDERSTATE_CLIPPING])
                ? (ctx->rs[D3DRENDERSTATE_CLIPPLANEENABLE] & 0x3Fu) : 0u;
    s3          = (clip_mask << 24);
    pts_size_u  = f2u(1.0f);
    sprite_mask = 0u;

    if (ctx->rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CCW) cull = PIPE_FACE_BACK;
    else if (ctx->rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CW) cull = PIPE_FACE_FRONT;
    if (ctx->rs[D3DRENDERSTATE_FILLMODE] == D3DFILL_WIREFRAME) fill = PIPE_POLYGON_MODE_LINE;
    else if (ctx->rs[D3DRENDERSTATE_FILLMODE] == D3DFILL_POINT) fill = PIPE_POLYGON_MODE_POINT;

    s0 = VGL_RS_S0_EX(flat, cull, fill, 0u, unclamp_vtx ? 0u : 1u, unclamp_frag ? 0u : 1u);
    if (is_rhw) s0 &= ~VIRGL_RS_S0_DEPTH_CLIP;
    if (has_dx9_bias) {
        s0 |= VIRGL_RS_S0_OFFSET_TRI | VIRGL_RS_S0_OFFSET_LINE | VIRGL_RS_S0_OFFSET_POINT;
    }
    if (ctx->rs[D3DRENDERSTATE_LASTPIXEL]) s0 |= (1u << 28);

    if (is_pts || fill == PIPE_POLYGON_MODE_POINT) {
        if (per_vtx_psize) {
            s0 |= VIRGL_RS_S0_POINT_SIZE_PER_VERTEX;
        } else {
            float ps = u2f(ctx->rs[MY_D3DRS_POINTSIZE]);
            float pmin = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MIN]);
            float pmax = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MAX]);
            if (!(pmin >= 0.0f && pmin <= 64.0f)) pmin = (pmin > 64.0f) ? 64.0f : 0.0f;
            if (!(pmax >= 0.0f && pmax <= 64.0f)) pmax = (pmax > 64.0f) ? 64.0f : 0.0f;
            if (pmax < pmin) pmax = pmin;
            if (!(ps >= pmin)) ps = pmin;
            if (ps > pmax) ps = pmax;
            pts_size_u = f2u(ps);
        }
        if (is_pts && sprite_en) {
            s0 |= VIRGL_RS_S0_POINT_QUAD_RASTER | VIRGL_RS_S0_SPRITE_COORD_MODE(PIPE_SPRITE_COORD_UPPER_LEFT);
            sprite_mask = 0x1FEu;
        }
    }

    /* D3D9 DEPTHBIAS is in normalized [0..1] depth units; NVIDIA/Gallium glPolygonOffset on
     * PIPE_FORMAT_S8_UINT_Z24_UNORM uses minimum resolvable unit r = 2 / 2^24 = 1 / 8388608! */
    ou = dbias * 8388608.0f;
    os = sbias;

    {
        uint32_t ou_u = f2u(ou), os_u = f2u(os), i, best = 0u, best_age = 0u, mru = dx9->ext_rs_mru;
        dx9->ext_cso_seq++;
        h = 0u;
        if (mru < DX9_EXT_CSO_CACHE_SIZE && dx9->ext_rs[mru].used &&
            dx9->ext_rs[mru].s0 == s0 && dx9->ext_rs[mru].pts_u == pts_size_u &&
            dx9->ext_rs[mru].sp_m == sprite_mask && dx9->ext_rs[mru].s3 == s3 &&
            dx9->ext_rs[mru].ou_u == ou_u && dx9->ext_rs[mru].os_u == os_u) {
            dx9->ext_rs[mru].last_use = dx9->ext_cso_seq;
            h = dx9->ext_rs[mru].handle;
        } else {
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (dx9->ext_rs[i].used && dx9->ext_rs[i].s0 == s0 &&
                    dx9->ext_rs[i].pts_u == pts_size_u && dx9->ext_rs[i].sp_m == sprite_mask &&
                    dx9->ext_rs[i].s3 == s3 && dx9->ext_rs[i].ou_u == ou_u &&
                    dx9->ext_rs[i].os_u == os_u) {
                    dx9->ext_rs[i].last_use = dx9->ext_cso_seq;
                    dx9->ext_rs_mru = (uint8_t)i;
                    h = dx9->ext_rs[i].handle;
                    break;
                }
            }
        }
        if (!h) {
            int found_unb = 0;
            for (i = 0u; i < DX9_EXT_CSO_CACHE_SIZE; i++) {
                if (!dx9->ext_rs[i].used) { best = i; break; }
                if (dx9->ext_rs[i].handle != ctx->bound_rs) {
                    uint32_t age = dx9->ext_cso_seq - dx9->ext_rs[i].last_use;
                    if (!found_unb || age > best_age) { found_unb = 1; best = i; best_age = age; }
                } else if (!found_unb && i == 0u) {
                    best = i;
                }
            }
            if (dx9->ext_rs[best].used && dx9->ext_rs[best].handle) {
                if (ctx->bound_rs == dx9->ext_rs[best].handle) ctx->bound_rs = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_RASTERIZER, dx9->ext_rs[best].handle);
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 10u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_RASTERIZER, 9u));
            cb_push(ctx, h);
            cb_push(ctx, s0);
            cb_push(ctx, pts_size_u);
            cb_push(ctx, sprite_mask);
            cb_push(ctx, s3);
            cb_push(ctx, f2u(1.0f));
            cb_push(ctx, ou_u);
            cb_push(ctx, os_u);
            cb_push(ctx, 0u);
            dx9->ext_rs[best].used     = 1u;
            dx9->ext_rs[best].s0       = s0;
            dx9->ext_rs[best].pts_u    = pts_size_u;
            dx9->ext_rs[best].sp_m     = sprite_mask;
            dx9->ext_rs[best].s3       = s3;
            dx9->ext_rs[best].ou_u     = ou_u;
            dx9->ext_rs[best].os_u     = os_u;
            dx9->ext_rs[best].handle   = h;
            dx9->ext_rs[best].last_use = dx9->ext_cso_seq;
            dx9->ext_rs_mru            = (uint8_t)best;
        }
        if (ctx->bound_rs != h) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u);
            p[1] = h;
            ctx->bound_rs = h;
        }
    }
    return 1;
}

/* ============================================================================
 * GPU Blit (StretchRect / DepthBlit), SurfaceBlt, ColorFill, GenerateMipSubLevels
 * ============================================================================ */
static void dx9_emit_virgl_blit(d3d_ctx_t *ctx, uint32_t mask, uint32_t filter,
                                uint32_t dst_res, uint32_t dst_lvl, uint32_t dst_fmt,
                                int32_t dx, int32_t dy, int32_t dz, int32_t dw, int32_t dh,
                                uint32_t src_res, uint32_t src_lvl, uint32_t src_fmt,
                                int32_t sx, int32_t sy, int32_t sz, int32_t sw, int32_t sh) {
    uint32_t *p = cb_alloc(ctx, 22u);
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_BLIT, 0u, 21u);
    p[1]  = (mask & 0xFFu) | ((filter & 3u) << 8);
    p[2]  = 0u;
    p[3]  = 0u;
    p[4]  = dst_res;
    p[5]  = dst_lvl;
    p[6]  = dst_fmt;
    p[7]  = (uint32_t)dx;
    p[8]  = (uint32_t)dy;
    p[9]  = (uint32_t)dz;
    p[10] = (uint32_t)dw;
    p[11] = (uint32_t)dh;
    p[12] = 1u;
    p[13] = src_res;
    p[14] = src_lvl;
    p[15] = src_fmt;
    p[16] = (uint32_t)sx;
    p[17] = (uint32_t)sy;
    p[18] = (uint32_t)sz;
    p[19] = (uint32_t)sw;
    p[20] = (uint32_t)sh;
    p[21] = 1u;
}

/* Ensure a color surface is present & up to date on the GPU for BLT/COLORFILL */
static int dx9_ensure_color_gpu(d3d_ctx_t *ctx, d3d_surf_t *s, uint32_t mip_lvl, int as_dst,
                                int full_overwrite, uint32_t *out_res, uint32_t *out_fmt,
                                uint32_t *out_lvl, uint32_t *out_layer, uint32_t *out_surf_h) {
    d3d_surf_t *root = s;
    uint32_t lv = mip_lvl, layer = 0u;
    *out_res = 0u; *out_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
    *out_lvl = 0u; *out_layer = 0u;
    if (out_surf_h) *out_surf_h = 0u;
    if (!s) return 0;

    if (s == ctx->bb_surf && ctx->bb_res_id) {
        if ((!as_dst || !full_overwrite) && (s->cpu_dirty_2d || (s == ctx->rt_surf && ctx->rt_needs_upload))) {
            /* Upload CPU backbuffer pixels into bb_res_id */
            if (s->fp_vidmem && s->width > 0u && s->height > 0u) {
                uint32_t w = (ctx->bb_w < s->width) ? ctx->bb_w : s->width;
                uint32_t h = (ctx->bb_h < s->height) ? ctx->bb_h : s->height;
                if (ctx->bb_backing && w * h * 4u <= ctx->bb_w * ctx->bb_h * 4u) {
                    cb_flush(ctx);
                    convert_ddpf_to_bgra8(&s->ddpf, NULL, NULL, 0,
                                          (const uint8_t *)(uintptr_t)s->fp_vidmem, s->pitch,
                                          ctx->bb_backing, w, h, 0);
                    gpu_xfer_to_3d_box(ctx, ctx->bb_res_id, 0u, 0u, 0u, 0u, w, h, 1u, w * 4u, 0u, 0u);
                }
            }
            s->cpu_dirty_2d = 0;
            if (s == ctx->rt_surf) ctx->rt_needs_upload = 0;
        }
        *out_res   = ctx->bb_res_id;
        *out_fmt   = PIPE_FORMAT_B8G8R8A8_UNORM;
        *out_lvl   = 0u;
        *out_layer = 0u;
        if (out_surf_h) *out_surf_h = ctx->bb_surf_h;
        return 1;
    }

    if (s->cube_root && s->cube_root->used) {
        root  = s->cube_root;
        layer = (s->cube_face < 6u) ? (uint32_t)s->cube_face : 0u;
        if (lv == 0u) lv = (uint32_t)s->mip_level;
    } else if (s->is_cubemap) {
        root  = s;
        layer = (s->cube_face < 6u) ? (uint32_t)s->cube_face : 0u;
    } else if (s->mip_root && s->mip_root->used) {
        root = s->mip_root;
        if (lv == 0u) lv = (uint32_t)s->mip_level;
    }

    if (!surf_ensure_gpu_tex(ctx, root, as_dst ? 1 : 0, 0, NULL, NULL)) return 0;

    if ((!as_dst || !full_overwrite) &&
        (s->cpu_dirty_2d || (root->tex_dirty && !root->gpu_dirty))) {
        d3d_mip_snap_t snaps[12];
        uint32_t sn = surf_fill_mip_snaps(s, NULL, snaps);
        uint32_t slv = (lv < sn) ? lv : 0u;
        if (sn > 0u && snaps[slv].fp && snaps[slv].w > 0u && snaps[slv].h > 0u) {
            int flushed = 0;
            tex_upload_subbox(ctx, root, lv, 0u, 0u, layer,
                              snaps[slv].w, snaps[slv].h, 1u,
                              snaps[slv].w, snaps[slv].h,
                              (const uint8_t *)(uintptr_t)snaps[slv].fp,
                              snaps[slv].pitch, snaps[slv].slice_pitch,
                              NULL, NULL, 0, 0, &flushed);
            root->tex_uploaded_once = 1u;
            if (root->is_cubemap && layer < 6u) {
                root->cube_dirty_mask &= (uint8_t)~(1u << layer);
                if (root->cube_dirty_mask == 0u && root->tex_levels <= 1u) root->tex_dirty = 0;
            } else if (lv == 0u && root->tex_levels <= 1u) {
                root->tex_dirty = 0;
            }
            s->cpu_dirty_2d = 0;
        }
    }

    *out_res   = root->tex_res_id;
    *out_fmt   = root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
    *out_lvl   = (lv < root->tex_levels) ? lv : 0u;
    *out_layer = layer;

    if (out_surf_h) {
        uint32_t dummy_r, dummy_f, dummy_l, dummy_ly;
        *out_surf_h = dx9_ensure_rt_surface(ctx, s, 0, &dummy_r, &dummy_f, &dummy_l, &dummy_ly);
    }
    return 1;
}

static void dx9_mark_color_gpu_dirty(d3d_ctx_t *ctx, d3d_surf_t *dst, uint32_t dst_lvl, int full_ow) {
    d3d_surf_t *root = dst;
    if (dst == ctx->bb_surf && ctx->bb_res_id) {
        ctx->bb_dirty_3d = 1;
        if (full_ow && dst == ctx->rt_surf) ctx->rt_needs_upload = 0;
        dst->cpu_dirty_2d = 0;
        if (!ctx->bb_surf || ctx->bb_surf->fp_vidmem == ctx->last_pres_fp) ctx->last_pres_valid = 0;
        return;
    }
    if (dst->cube_root && dst->cube_root->used) {
        uint32_t f = (dst->cube_face < 6u) ? (uint32_t)dst->cube_face : 0u;
        root = dst->cube_root;
        root->cube_gpu_dirty  |= (uint8_t)(1u << f);
        root->cube_dirty_mask &= (uint8_t)~(1u << f);
        root->gpu_dirty        = 1u;
        if (root->cube_dirty_mask == 0u) root->tex_dirty = 0;
    } else if (dst->mip_root && dst->mip_root->used) {
        root = dst->mip_root;
        root->gpu_dirty = 1u;
        root->tex_dirty = 0;
    }
    dst->gpu_dirty    = 1u;
    dst->tex_dirty    = 0;
    dst->cpu_dirty_2d = 0;
    if (dst_lvl == 0u && root->tex_levels > 1u &&
        ((root->dx9_flags | dst->dx9_flags) & D3D_SURF_DX9_AUTOGEN)) {
        viogpu_dx9_generate_mips(ctx, root, D3DTFG_LINEAR);
    }
    if (dst == ctx->rt_surf && full_ow) ctx->rt_needs_upload = 0;
    viogpu_d3d_bump_tex_mod_gen();
    ctx->dirty |= CTX_DIRTY_TEX;
}

void viogpu_dx9_upload_dirty_mrts(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t mi;
    if (!dx9 || !dx9->mrt_needs_upload_mask) return;
    for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
        if ((dx9->mrt_needs_upload_mask & (1u << mi)) && (dx9->mrt_bound_mask & (1u << mi)) && dx9->mrt_surf[mi]) {
            uint32_t r, f, l, ly;
            dx9_ensure_color_gpu(ctx, dx9->mrt_surf[mi], 0u, 1, 0, &r, &f, &l, &ly, NULL);
        }
    }
    dx9->mrt_needs_upload_mask = 0u;
}

void viogpu_dx9_generate_mips(d3d_ctx_t *ctx, d3d_surf_t *ts, DWORD filter) {
    d3d_surf_t *root = ts;
    uint32_t lv, faces, f, fmt, vfilt;
    if (!ctx || !ts) return;
    if (ts->cube_root && ts->cube_root->used) root = ts->cube_root;
    else if (ts->mip_root && ts->mip_root->used) root = ts->mip_root;
    /* Ensure GPU resource exists and level 0 is uploaded before downsampling! */
    if (!root->tex_res_id || (root->tex_dirty && !root->gpu_dirty)) {
        uint32_t dummy_r, dummy_f, dummy_l, dummy_ly;
        dx9_ensure_color_gpu(ctx, root, 0u, 0, 0, &dummy_r, &dummy_f, &dummy_l, &dummy_ly, NULL);
    }
    if (!root->tex_res_id || root->tex_levels <= 1u || root->tex_is_vol || root->tex_is_dxt) return;

    fmt   = root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
    vfilt = (filter == D3DTFG_POINT || filter == 1u) ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
    faces = (root->is_cubemap && root->width == root->height) ? 6u : 1u;

    for (f = 0u; f < faces; f++) {
        uint32_t sw = root->tex_w, sh = root->tex_h;
        for (lv = 0u; lv + 1u < root->tex_levels; lv++) {
            uint32_t dw = (sw > 1u) ? (sw >> 1) : 1u;
            uint32_t dh = (sh > 1u) ? (sh >> 1) : 1u;
            dx9_emit_virgl_blit(ctx, PIPE_MASK_RGBA, vfilt,
                                root->tex_res_id, lv + 1u, fmt,
                                0, 0, (int32_t)f, (int32_t)dw, (int32_t)dh,
                                root->tex_res_id, lv, fmt,
                                0, 0, (int32_t)f, (int32_t)sw, (int32_t)sh);
            sw = dw; sh = dh;
        }
    }
    root->rtt_mip0_only = 0u;
    root->tex_dirty     = 0;
    root->gpu_dirty     = 1u;
    viogpu_d3d_bump_tex_mod_gen();
    ctx->dirty |= CTX_DIRTY_TEX;
}

static inline uint32_t dx9_clamp8(int v) {
    return (v < 0) ? 0u : ((v > 255) ? 255u : (uint32_t)v);
}

static inline uint32_t dx9_yuv_to_bgra8(uint8_t y, uint8_t u, uint8_t v) {
    int c = (int)y - 16;
    int d = (int)u - 128;
    int e = (int)v - 128;
    int c298 = 298 * c;
    uint32_t r = dx9_clamp8((c298 + 409 * e + 128) >> 8);
    uint32_t g = dx9_clamp8((c298 - 100 * d - 208 * e + 128) >> 8);
    uint32_t b = dx9_clamp8((c298 + 516 * d + 128) >> 8);
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static int dx9_blt_yuv_to_rgb(d3d_ctx_t *ctx, d3d_surf_t *src, d3d_surf_t *dst,
                              int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                              int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                              uint32_t safe_dlv, uint32_t vfilt, int full_ow) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    DWORD fcc = src->ddpf.dwFourCC;
    int is_uyvy = (fcc == MY_D3DFMT_UYVY) ? 1 : 0;
    uint32_t dres, dfmt, dlv, dly;
    uint32_t spitch, row_bytes, need_bytes;
    uint32_t y, x;
    uint8_t *tmp = NULL;
    int tmp_is_valloc = 0;
    const uint8_t *sbase;

    if (!src->fp_vidmem || sw <= 0 || sh <= 0) return 0;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + sw > (int32_t)src->width)  sw = (int32_t)src->width  - sx;
    if (sy + sh > (int32_t)src->height) sh = (int32_t)src->height - sy;
    if (sw <= 0 || sh <= 0) return 0;

    if (!dx9_ensure_color_gpu(ctx, dst, safe_dlv, 1, full_ow, &dres, &dfmt, &dlv, &dly, NULL)) return 0;

    /* Ensure cached GPU BGRA8 texture of at least (sw x sh) */
    if (!dx9->yuv_res_id || dx9->yuv_w < (uint32_t)sw || dx9->yuv_h < (uint32_t)sh) {
        viogpu_res_info_t rinfo;
        uint32_t nw = ((uint32_t)sw > dx9->yuv_w) ? (uint32_t)sw : dx9->yuv_w;
        uint32_t nh = ((uint32_t)sh > dx9->yuv_h) ? (uint32_t)sh : dx9->yuv_h;
        if (dx9->yuv_res_id) {
            ctx_defer_destroy_res(ctx, dx9->yuv_res_id, 0u);
            dx9->yuv_res_id = 0u;
        }
        if (!gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                               VIRGL_BIND_SAMPLER_VIEW, nw, nh, 0u, 0u, &rinfo)) {
            return 0;
        }
        dx9->yuv_res_id = rinfo.res_id;
        dx9->yuv_w      = nw;
        dx9->yuv_h      = nh;
    }

    row_bytes  = (uint32_t)sw * 4u;
    need_bytes = row_bytes * (uint32_t)sh;
    tmp = (uint8_t *)VirtualAlloc(NULL, need_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!tmp) return 0;
    tmp_is_valloc = 1;

    spitch = src->pitch ? src->pitch : (src->width * 2u);
    sbase  = (const uint8_t *)(uintptr_t)src->fp_vidmem;
    for (y = 0u; y < (uint32_t)sh; y++) {
        const uint8_t *srow = sbase + ((uint32_t)sy + y) * spitch;
        uint32_t *drow = (uint32_t *)(tmp + y * row_bytes);
        for (x = 0u; x < (uint32_t)sw; x++) {
            uint32_t gx = (uint32_t)sx + x;
            const uint8_t *pair = srow + (gx & ~1u) * 2u;
            uint8_t yv, uv, vv;
            if (is_uyvy) {
                uv = pair[0];
                yv = (gx & 1u) ? pair[3] : pair[1];
                vv = pair[2];
            } else {
                yv = (gx & 1u) ? pair[2] : pair[0];
                uv = pair[1];
                vv = pair[3];
            }
            drow[x] = dx9_yuv_to_bgra8(yv, uv, vv);
        }
    }

    /* Upload converted BGRA8 image in-band via INLINE_WRITE strips (<= INLINE_WRITE_MAX each) */
    if (row_bytes <= INLINE_WRITE_MAX) {
        uint32_t strip_h = INLINE_WRITE_MAX / row_bytes;
        uint32_t ry;
        if (strip_h == 0u) strip_h = 1u;
        for (ry = 0u; ry < (uint32_t)sh; ry += strip_h) {
            uint32_t ch = (uint32_t)sh - ry;
            if (ch > strip_h) ch = strip_h;
            cb_inline_write_tex_box(ctx, dx9->yuv_res_id, 0u, 0u, ry, 0u,
                                    (uint32_t)sw, ch, 1u, row_bytes, row_bytes * ch,
                                    tmp + ry * row_bytes, row_bytes * ch);
        }
    } else {
        /* Fallback row-by-row chunks if a single row exceeds INLINE_WRITE_MAX */
        for (y = 0u; y < (uint32_t)sh; y++) {
            uint32_t cx;
            for (cx = 0u; cx < (uint32_t)sw; cx += (INLINE_WRITE_MAX / 4u)) {
                uint32_t cw = (uint32_t)sw - cx;
                if (cw > (INLINE_WRITE_MAX / 4u)) cw = (INLINE_WRITE_MAX / 4u);
                cb_inline_write_tex_box(ctx, dx9->yuv_res_id, 0u, cx, y, 0u,
                                        cw, 1u, 1u, cw * 4u, cw * 4u,
                                        tmp + y * row_bytes + cx * 4u, cw * 4u);
            }
        }
    }
    if (tmp_is_valloc) VirtualFree(tmp, 0, MEM_RELEASE);

    dx9_emit_virgl_blit(ctx, PIPE_MASK_RGBA, vfilt,
                        dres, dlv, dfmt, dx, dy, (int32_t)dly, dw, dh,
                        dx9->yuv_res_id, 0u, PIPE_FORMAT_B8G8R8A8_UNORM, 0, 0, 0, sw, sh);
    dx9_mark_color_gpu_dirty(ctx, dst, dlv, full_ow);
    return 1;
}

static void dx9_exec_blt(d3d_ctx_t *ctx, const MY_DP2BLT *blts, WORD cnt) {
    WORD i;
    for (i = 0u; i < cnt; i++) {
        const MY_DP2BLT *b = &blts[i];
        d3d_surf_t *src = find_surf_by_handle(ctx->dd_lcl, b->dwSource);
        d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, b->dwDest);
        int32_t sx = b->rSource.left, sy = b->rSource.top;
        int32_t sw = b->rSource.right - b->rSource.left;
        int32_t sh = b->rSource.bottom - b->rSource.top;
        int32_t dx = b->rDest.left, dy = b->rDest.top;
        int32_t dw = b->rDest.right - b->rDest.left;
        int32_t dh = b->rDest.bottom - b->rDest.top;
        if (!src || !dst) continue;
        if (sw <= 0 || sh <= 0) {
            uint32_t sl = (b->dwSourceMipLevel < 16u) ? b->dwSourceMipLevel : 0u;
            sx = 0; sy = 0;
            sw = (int32_t)((src->width  >> sl) ? (src->width  >> sl) : 1u);
            sh = (int32_t)((src->height >> sl) ? (src->height >> sl) : 1u);
        }
        if (dw <= 0 || dh <= 0) {
            uint32_t dl = (b->dwDestMipLevel < 16u) ? b->dwDestMipLevel : 0u;
            dx = 0; dy = 0;
            dw = (int32_t)((dst->width  >> dl) ? (dst->width  >> dl) : 1u);
            dh = (int32_t)((dst->height >> dl) ? (dst->height >> dl) : 1u);
        }
        if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) continue;

        /* Depth / Stencil Blit (StretchRect between depth-stencil surfaces!) */
        if (dx9_is_zs_ddpf(&src->ddpf) || dx9_is_zs_ddpf(&dst->ddpf) ||
            src->is_zs_res || dst->is_zs_res) {
            uint32_t sres = 0u, dres = 0u;
            uint32_t mask = (dx9_zs_has_stencil(&src->ddpf) && dx9_zs_has_stencil(&dst->ddpf))
                            ? PIPE_MASK_ZS : PIPE_MASK_Z;
            if (src == ctx->bb_zs_surf && !src->is_zs_res && ctx->bb_zs_res_id) {
                sres = ctx->bb_zs_res_id;
            } else {
                surf_ensure_zs_gpu(ctx, src, src->width, src->height);
                sres = src->tex_res_id;
            }
            if (dst == ctx->bb_zs_surf && !dst->is_zs_res && ctx->bb_zs_res_id) {
                dres = ctx->bb_zs_res_id;
            } else {
                surf_ensure_zs_gpu(ctx, dst, dst->width, dst->height);
                dres = dst->tex_res_id;
            }
            if (!sres || !dres) continue;
            /* OpenGL mandates NEAREST for depth/stencil blits */
            dx9_emit_virgl_blit(ctx, mask, PIPE_TEX_FILTER_NEAREST,
                                dres, 0u, PIPE_FORMAT_S8_UINT_Z24_UNORM,
                                dx, dy, 0, dw, dh,
                                sres, 0u, PIPE_FORMAT_S8_UINT_Z24_UNORM,
                                sx, sy, 0, sw, sh);
            if (dst == ctx->bb_zs_surf && !dst->is_zs_res) ctx->bb_zs_dirty_3d = 1;
            else dst->gpu_dirty = 1u;
            dst->cpu_dirty_2d = 0;
            if (dst == ctx->zs_surf) ctx->zs_needs_upload = 0;
            continue;
        }

        /* Color Blit (StretchRect between backbuffers, RTs, textures, offscreenplain, YUV->RGB) */
        {
            uint32_t sres, sfmt, slv, sly, dres, dfmt, dlv, dly;
            uint32_t safe_slv = (b->dwSourceMipLevel < 16u) ? b->dwSourceMipLevel : 0u;
            uint32_t safe_dlv = (b->dwDestMipLevel   < 16u) ? b->dwDestMipLevel   : 0u;
            uint32_t src_mw = (src->width  >> safe_slv) ? (src->width  >> safe_slv) : 1u;
            uint32_t src_mh = (src->height >> safe_slv) ? (src->height >> safe_slv) : 1u;
            uint32_t dst_mw = (dst->width  >> safe_dlv) ? (dst->width  >> safe_dlv) : 1u;
            uint32_t dst_mh = (dst->height >> safe_dlv) ? (dst->height >> safe_dlv) : 1u;
            int full_ow = (dx == 0 && dy == 0 && dw >= (int32_t)dst_mw && dh >= (int32_t)dst_mh) ? 1 : 0;
            uint32_t vfilt = (b->Flags & MY_DP2BLT_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;

            /* YUY2 / UYVY -> ARGB hardware-accelerated color-space conversion + stretch */
            if ((src->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) &&
                (src->ddpf.dwFourCC == MY_D3DFMT_YUY2 || src->ddpf.dwFourCC == MY_D3DFMT_UYVY)) {
                dx9_blt_yuv_to_rgb(ctx, src, dst, sx, sy, sw, sh, dx, dy, dw, dh,
                                   safe_dlv, vfilt, full_ow);
                continue;
            }

            /* Compressed DXT/ATI same-size copy -> RESOURCE_COPY_REGION with strict VirGL box validation */
            if (((src->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(src->ddpf.dwFourCC)) ||
                ((dst->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(dst->ddpf.dwFourCC))) {
                if (!dx9_ensure_color_gpu(ctx, src, safe_slv, 0, 0, &sres, &sfmt, &slv, &sly, NULL)) continue;
                if (!dx9_ensure_color_gpu(ctx, dst, safe_dlv, 0, full_ow, &dres, &dfmt, &dlv, &dly, NULL)) continue;
                if (sfmt == dfmt && sw == dw && sh == dh &&
                    sx >= 0 && sy >= 0 && dx >= 0 && dy >= 0 &&
                    (uint32_t)(sx + sw) <= src_mw && (uint32_t)(sy + sh) <= src_mh &&
                    (uint32_t)(dx + dw) <= dst_mw && (uint32_t)(dy + dh) <= dst_mh) {
                    uint32_t *p = cb_alloc(ctx, 14u);
                    p[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u);
                    p[1]  = dres; p[2] = dlv; p[3] = (uint32_t)dx; p[4] = (uint32_t)dy; p[5] = dly;
                    p[6]  = sres; p[7] = slv; p[8] = (uint32_t)sx; p[9] = (uint32_t)sy; p[10] = sly;
                    p[11] = (uint32_t)sw; p[12] = (uint32_t)sh; p[13] = 1u;
                    dx9_mark_color_gpu_dirty(ctx, dst, dlv, full_ow);
                }
                continue;
            }

            if (!dx9_ensure_color_gpu(ctx, src, safe_slv, 0, 0, &sres, &sfmt, &slv, &sly, NULL)) continue;
            if (!dx9_ensure_color_gpu(ctx, dst, safe_dlv, 1, full_ow, &dres, &dfmt, &dlv, &dly, NULL)) continue;

            dx9_emit_virgl_blit(ctx, PIPE_MASK_RGBA, vfilt,
                                dres, dlv, dfmt, dx, dy, (int32_t)dly, dw, dh,
                                sres, slv, sfmt, sx, sy, (int32_t)sly, sw, sh);
            dx9_mark_color_gpu_dirty(ctx, dst, dlv, full_ow);
        }
    }
}

static void dx9_exec_surface_blt(d3d_ctx_t *ctx, const MY_DP2BLT *blts, WORD cnt) {
    WORD i;
    for (i = 0u; i < cnt; i++) {
        const MY_DP2BLT *b = &blts[i];
        d3d_surf_t *src = find_surf_by_handle(ctx->dd_lcl, b->dwSource);
        d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, b->dwDest);
        d3d_mip_snap_t sm[12], dm[12];
        uint32_t sn, dn, slv, dlv;
        int32_t sx = b->rSource.left, sy = b->rSource.top;
        int32_t sw = b->rSource.right - b->rSource.left;
        int32_t sh = b->rSource.bottom - b->rSource.top;
        int32_t dx = b->rDest.left, dy = b->rDest.top;
        if (!src || !dst) continue;

        sn = surf_fill_mip_snaps(src, NULL, sm);
        dn = surf_fill_mip_snaps(dst, NULL, dm);
        slv = (b->dwSourceMipLevel < sn) ? b->dwSourceMipLevel : 0u;
        dlv = (b->dwDestMipLevel   < dn) ? b->dwDestMipLevel   : 0u;
        if (sn == 0u || !sm[slv].fp) continue;
        /* Full-surface UpdateSurface (pSourceRect == NULL) may pass empty {0,0,0,0} rSource! */
        if (sw <= 0 || sh <= 0) {
            sx = 0; sy = 0;
            sw = (int32_t)sm[slv].w;
            sh = (int32_t)sm[slv].h;
        }
        if (b->rDest.right <= b->rDest.left || b->rDest.bottom <= b->rDest.top) {
            if (dx < 0) dx = 0;
            if (dy < 0) dy = 0;
        }
        if (sx < 0) { dx -= sx; sw += sx; sx = 0; }
        if (sy < 0) { dy -= sy; sh += sy; sy = 0; }
        if (dx < 0) { sx -= dx; sw += dx; dx = 0; }
        if (dy < 0) { sy -= dy; sh += dy; dy = 0; }
        if (sx + sw > (int32_t)sm[slv].w) sw = (int32_t)sm[slv].w - sx;
        if (sy + sh > (int32_t)sm[slv].h) sh = (int32_t)sm[slv].h - sy;
        if (sw <= 0 || sh <= 0) continue;

        /* If destination already lives on GPU (backbuffer or live GPU-dirty RTT/texture), upload rect directly to GPU! */
        if (dst == ctx->bb_surf && ctx->bb_res_id && ctx->bb_dirty_3d) {
            if (dx + sw > (int32_t)ctx->bb_w) sw = (int32_t)ctx->bb_w - dx;
            if (dy + sh > (int32_t)ctx->bb_h) sh = (int32_t)ctx->bb_h - dy;
            if (sw > 0 && sh > 0 && ctx->bb_backing) {
                uint32_t bpp_b = ddpf_bytes_per_pixel(&src->ddpf);
                if (bpp_b > 0u && (uint32_t)(sw * sh * 4) <= ctx->bb_w * ctx->bb_h * 4u) {
                    cb_flush(ctx);
                    convert_ddpf_to_bgra8(&src->ddpf, NULL, NULL, 0,
                                          (const uint8_t *)(uintptr_t)sm[slv].fp +
                                          (uint32_t)sy * sm[slv].pitch + (uint32_t)sx * bpp_b,
                                          sm[slv].pitch, ctx->bb_backing, (uint32_t)sw, (uint32_t)sh, 0);
                    gpu_xfer_to_3d_box(ctx, ctx->bb_res_id, 0u, (uint32_t)dx, (uint32_t)dy, 0u,
                                       (uint32_t)sw, (uint32_t)sh, 1u, (uint32_t)sw * 4u, 0u, 0u);
                }
            }
            continue;
        }

        {
            d3d_surf_t *root = (dst->cube_root && dst->cube_root->used) ? dst->cube_root
                               : ((dst->mip_root && dst->mip_root->used) ? dst->mip_root : dst);
            uint32_t layer = (dst->cube_root || dst->is_cubemap) && dst->cube_face < 6u
                             ? (uint32_t)dst->cube_face : 0u;
            uint32_t eff_lv = (b->dwDestMipLevel > 0u) ? b->dwDestMipLevel : (uint32_t)dst->mip_level;
            int need_gpu_direct = ((root->dx9_flags & D3D_SURF_DX9_LIGHTMIP) || eff_lv >= dn) ? 1 : 0;
            int dst_is_gpu_live = (root->tex_res_id && root->owner_ctx == ctx &&
                                   (root->gpu_dirty || dst->gpu_dirty ||
                                    (root->is_cubemap && (root->cube_gpu_dirty & (1u << layer))))) ? 1 : 0;
            if (need_gpu_direct && (!root->tex_res_id || root->owner_ctx != ctx)) {
                surf_ensure_gpu_tex(ctx, root, 0, 0, NULL, NULL);
            }
            if ((dst_is_gpu_live || need_gpu_direct) && root->tex_res_id && root->owner_ctx == ctx) {
                if (eff_lv >= root->tex_levels || eff_lv >= 16u) eff_lv = 0u;
                {
                    uint32_t mw = (root->tex_w >> eff_lv) ? (root->tex_w >> eff_lv) : 1u;
                    uint32_t mh = (root->tex_h >> eff_lv) ? (root->tex_h >> eff_lv) : 1u;
                    if (dx + sw > (int32_t)mw) sw = (int32_t)mw - dx;
                    if (dy + sh > (int32_t)mh) sh = (int32_t)mh - dy;
                    if (sw > 0 && sh > 0) {
                        const uint8_t *sbase = (const uint8_t *)(uintptr_t)sm[slv].fp;
                        /* Explicit (sx,sy) -> (dx,dy) GPU upload (NEVER double-offsets via tex_upload_subbox!) */
                        if (root->tex_is_dxt) {
                            uint32_t bsz = root->tex_elem_sz ? (uint32_t)root->tex_elem_sz : bc_block_bytes(src->ddpf.dwFourCC);
                            uint32_t sbw = ((uint32_t)sm[slv].w + 3u) >> 2;
                            uint32_t bsx = (uint32_t)sx >> 2, bsy = (uint32_t)sy >> 2;
                            uint32_t bdx = (uint32_t)dx >> 2, bdy = (uint32_t)dy >> 2;
                            uint32_t bsw = (((uint32_t)(sx + sw) + 3u) >> 2) - bsx;
                            uint32_t bsh = (((uint32_t)(sy + sh) + 3u) >> 2) - bsy;
                            uint32_t dst_stride = bsw * bsz, by;
                            uint32_t ux = bdx * 4u, uy = bdy * 4u;
                            uint32_t uw = bsw * 4u, uh = bsh * 4u;
                            if (sbw == 0u) sbw = 1u;
                            if (ux + uw > mw) uw = mw - ux;
                            if (uy + uh > mh) uh = mh - uy;
                            if (bsw > 0u && bsh > 0u && dst_stride <= INLINE_WRITE_MAX) {
                                uint32_t strip_b = INLINE_WRITE_MAX / dst_stride;
                                if (strip_b == 0u) strip_b = 1u;
                                for (by = 0u; by < bsh; by += strip_b) {
                                    uint32_t cb = bsh - by, r, cur_b, ndw, cur_uh;
                                    uint8_t *outp;
                                    if (cb > strip_b) cb = strip_b;
                                    cur_b  = cb * dst_stride;
                                    ndw    = (cur_b + 3u) >> 2;
                                    cur_uh = cb * 4u;
                                    if (uy + by * 4u + cur_uh > mh) cur_uh = mh - (uy + by * 4u);
                                    cb_ensure(ctx, 12u + ndw);
                                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                                    cb_push(ctx, root->tex_res_id); cb_push(ctx, eff_lv); cb_push(ctx, 0u);
                                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                                    cb_push(ctx, ux); cb_push(ctx, uy + by * 4u); cb_push(ctx, layer);
                                    cb_push(ctx, uw); cb_push(ctx, cur_uh); cb_push(ctx, 1u);
                                    ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
                                    outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
                                    for (r = 0u; r < cb; r++) {
                                        d3d_memcpy(outp + r * dst_stride,
                                                   sbase + ((bsy + by + r) * sbw + bsx) * bsz,
                                                   dst_stride);
                                    }
                                    ctx->cb_dwords += ndw;
                                }
                            }
                        } else if (root->tex_is_native &&
                                   !(root->tex_pipe_fmt == PIPE_FORMAT_R16G16B16A16_SNORM &&
                                     !((root->ddpf.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) &&
                                       root->ddpf.dwFourCC == MY_D3DFMT_Q16W16V16U16))) {
                            uint32_t bpp = root->tex_elem_sz ? (uint32_t)root->tex_elem_sz : ddpf_bytes_per_pixel(&src->ddpf);
                            uint32_t dst_stride = (uint32_t)sw * bpp, ry;
                            if (bpp > 0u && dst_stride <= INLINE_WRITE_MAX) {
                                uint32_t strip_h = INLINE_WRITE_MAX / dst_stride;
                                if (strip_h == 0u) strip_h = 1u;
                                for (ry = 0u; ry < (uint32_t)sh; ry += strip_h) {
                                    uint32_t ch = (uint32_t)sh - ry, r, cur_b, ndw;
                                    uint8_t *outp;
                                    if (ch > strip_h) ch = strip_h;
                                    cur_b = ch * dst_stride;
                                    ndw   = (cur_b + 3u) >> 2;
                                    cb_ensure(ctx, 12u + ndw);
                                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                                    cb_push(ctx, root->tex_res_id); cb_push(ctx, eff_lv); cb_push(ctx, 0u);
                                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                                    cb_push(ctx, (uint32_t)dx); cb_push(ctx, (uint32_t)dy + ry); cb_push(ctx, layer);
                                    cb_push(ctx, (uint32_t)sw); cb_push(ctx, ch); cb_push(ctx, 1u);
                                    ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
                                    outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
                                    for (r = 0u; r < ch; r++) {
                                        d3d_memcpy(outp + r * dst_stride,
                                                   sbase + ((uint32_t)sy + ry + r) * sm[slv].pitch + (uint32_t)sx * bpp,
                                                   dst_stride);
                                    }
                                    ctx->cb_dwords += ndw;
                                }
                            } else if (bpp > 0u && root->tex_backing && dst_stride * (uint32_t)sh <= root->tex_backing_sz) {
                                uint8_t *dp = (uint8_t *)root->tex_backing;
                                cb_flush(ctx);
                                for (ry = 0u; ry < (uint32_t)sh; ry++) {
                                    d3d_memcpy(dp + ry * dst_stride,
                                               sbase + ((uint32_t)sy + ry) * sm[slv].pitch + (uint32_t)sx * bpp,
                                               dst_stride);
                                }
                                gpu_xfer_to_3d_box(ctx, root->tex_res_id, eff_lv, (uint32_t)dx, (uint32_t)dy, layer,
                                                   (uint32_t)sw, (uint32_t)sh, 1u, dst_stride, dst_stride * (uint32_t)sh, 0u);
                            }
                        } else {
                            uint32_t src_bpp = ddpf_bytes_per_pixel(&src->ddpf);
                            uint32_t dst_stride = (uint32_t)sw * 4u, ry;
                            if (src_bpp > 0u && dst_stride <= INLINE_WRITE_MAX) {
                                uint32_t strip_h = INLINE_WRITE_MAX / dst_stride;
                                if (strip_h == 0u) strip_h = 1u;
                                for (ry = 0u; ry < (uint32_t)sh; ry += strip_h) {
                                    uint32_t ch = (uint32_t)sh - ry, cur_b, ndw;
                                    uint32_t *outp;
                                    if (ch > strip_h) ch = strip_h;
                                    cur_b = ch * dst_stride;
                                    ndw   = (cur_b + 3u) >> 2;
                                    cb_ensure(ctx, 12u + ndw);
                                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                                    cb_push(ctx, root->tex_res_id); cb_push(ctx, eff_lv); cb_push(ctx, 0u);
                                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                                    cb_push(ctx, (uint32_t)dx); cb_push(ctx, (uint32_t)dy + ry); cb_push(ctx, layer);
                                    cb_push(ctx, (uint32_t)sw); cb_push(ctx, ch); cb_push(ctx, 1u);
                                    outp = &ctx->cb[ctx->cb_dwords];
                                    convert_ddpf_to_bgra8(&src->ddpf, NULL, NULL, 0,
                                                          sbase + ((uint32_t)sy + ry) * sm[slv].pitch + (uint32_t)sx * src_bpp,
                                                          sm[slv].pitch, outp, (uint32_t)sw, ch, 0);
                                    ctx->cb_dwords += ndw;
                                }
                            }
                        }
                        if (need_gpu_direct) {
                            root->gpu_dirty         = 1u;
                            root->tex_dirty         = 0;
                            root->tex_uploaded_once = 1u;
                            if (root->is_cubemap && layer < 6u) {
                                root->cube_gpu_dirty  |= (uint8_t)(1u << layer);
                                root->cube_dirty_mask &= (uint8_t)~(1u << layer);
                            }
                            if (eff_lv == 0u && (root->dx9_flags & D3D_SURF_DX9_AUTOGEN) && root->tex_levels > 1u) {
                                viogpu_dx9_generate_mips(ctx, root, D3DTFG_LINEAR);
                            }
                        }
                        viogpu_d3d_bump_tex_mod_gen();
                        ctx->dirty |= CTX_DIRTY_TEX;
                    }
                }
                continue;
            }
        }

        /* Standard CPU copy into destination vidmem mip backing + mark dirty */
        if (dn == 0u || !dm[dlv].fp) continue;
        if (dx + sw > (int32_t)dm[dlv].w) sw = (int32_t)dm[dlv].w - dx;
        if (dy + sh > (int32_t)dm[dlv].h) sh = (int32_t)dm[dlv].h - dy;
        if (sw <= 0 || sh <= 0) continue;

        if ((dst->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(dst->ddpf.dwFourCC)) {
            uint32_t bsz = bc_block_bytes(dst->ddpf.dwFourCC);
            uint32_t sbw = ((uint32_t)sm[slv].w + 3u) >> 2, dbw = ((uint32_t)dm[dlv].w + 3u) >> 2;
            uint32_t bsx = (uint32_t)sx >> 2, bsy = (uint32_t)sy >> 2;
            uint32_t bdx = (uint32_t)dx >> 2, bdy = (uint32_t)dy >> 2;
            uint32_t bsw = ((uint32_t)(sx + sw) + 3u) >> 2;
            uint32_t bsh = ((uint32_t)(sy + sh) + 3u) >> 2;
            uint32_t by;
            if (sbw == 0u) sbw = 1u;
            if (dbw == 0u) dbw = 1u;
            bsw = (bsw > bsx) ? (bsw - bsx) : 0u;
            bsh = (bsh > bsy) ? (bsh - bsy) : 0u;
            for (by = 0u; by < bsh; by++) {
                d3d_memmove((uint8_t *)(uintptr_t)dm[dlv].fp + ((bdy + by) * dbw + bdx) * bsz,
                            (const uint8_t *)(uintptr_t)sm[slv].fp + ((bsy + by) * sbw + bsx) * bsz,
                            bsw * bsz);
            }
        } else {
            uint32_t bpp_b = ddpf_bytes_per_pixel(&dst->ddpf);
            uint32_t y;
            if (bpp_b == 0u || bpp_b > 16u) continue;
            if (sm[slv].pitch < ((uint32_t)sx + (uint32_t)sw) * bpp_b) continue;
            if (dm[dlv].pitch < ((uint32_t)dx + (uint32_t)sw) * bpp_b) continue;
            for (y = 0u; y < (uint32_t)sh; y++) {
                d3d_memmove((uint8_t *)(uintptr_t)dm[dlv].fp + ((uint32_t)dy + y) * dm[dlv].pitch + (uint32_t)dx * bpp_b,
                            (const uint8_t *)(uintptr_t)sm[slv].fp + ((uint32_t)sy + y) * sm[slv].pitch + (uint32_t)sx * bpp_b,
                            (uint32_t)sw * bpp_b);
            }
        }
        dst->tex_dirty      = 1;
        dst->cpu_dirty_2d   = 1;
        dst->dirty_has_rect = 0u;
        if (dst == ctx->rt_surf) ctx->rt_needs_upload = 1;
        if (dst->cube_root && dst->cube_root->used && dst->cube_face < 6u) {
            dst->cube_root->cube_dirty_mask |= (uint8_t)(1u << dst->cube_face);
            dst->cube_root->tex_dirty        = 1;
        } else if (dst->mip_root && dst->mip_root->used) {
            dst->mip_root->tex_dirty = 1;
        }
        viogpu_d3d_bump_tex_mod_gen();
        ctx->dirty |= CTX_DIRTY_TEX;
    }
}

static void dx9_exec_colorfill(d3d_ctx_t *ctx, const MY_DP2COLORFILL *cf, WORD cnt) {
    WORD i;
    for (i = 0u; i < cnt; i++) {
        d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, cf[i].dwSurface);
        int32_t x0 = cf[i].rRect.left, y0 = cf[i].rRect.top;
        int32_t x1 = cf[i].rRect.right, y1 = cf[i].rRect.bottom;
        uint32_t res_id = 0u, fmt = 0u, lv = 0u, ly = 0u, surf_h = 0u;
        int full_ow;
        DWORD c = cf[i].Color;
        float r = (float)((c >> 16) & 0xFFu) / 255.0f;
        float g = (float)((c >>  8) & 0xFFu) / 255.0f;
        float b = (float)((c      ) & 0xFFu) / 255.0f;
        float a = (float)((c >> 24) & 0xFFu) / 255.0f;
        if (!dst || dst->width == 0u || dst->height == 0u) continue;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (int32_t)dst->width)  x1 = (int32_t)dst->width;
        if (y1 > (int32_t)dst->height) y1 = (int32_t)dst->height;
        if (x1 <= x0 || y1 <= y0) continue;

        full_ow = (x0 == 0 && y0 == 0 && x1 == (int32_t)dst->width && y1 == (int32_t)dst->height) ? 1 : 0;

        /* Non-renderable offscreenplain CPU fills: P8, DXT1..DXT5/ATI1/ATI2, YUY2/UYVY */
        if ((dst->ddpf.dwFlags & DDPF_PALETTEINDEXED8) ||
            ((dst->ddpf.dwFlags & DDPF_D3DFORMAT) && dst->ddpf.dwFourCC == MY_D3DFMT_P8)) {
            if (dst->fp_vidmem && dst->pitch >= (uint32_t)x1) {
                uint8_t bv = (uint8_t)(c & 0xFFu);
                int32_t y, x;
                for (y = y0; y < y1; y++) {
                    uint8_t *row = (uint8_t *)(uintptr_t)dst->fp_vidmem + (uint32_t)y * dst->pitch;
                    for (x = x0; x < x1; x++) row[x] = bv;
                }
                dst->cpu_dirty_2d = 1;
                dst->tex_dirty    = 1;
                dst->gpu_dirty    = 0u;
            }
            continue;
        }
        if ((dst->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(dst->ddpf.dwFourCC)) {
            if (dst->fp_vidmem) {
                DWORD fcc = dst->ddpf.dwFourCC;
                uint32_t bsz = bc_block_bytes(fcc);
                uint32_t bw  = (dst->width + 3u) >> 2;
                uint32_t bx0 = (uint32_t)x0 >> 2, by0 = (uint32_t)y0 >> 2;
                uint32_t bx1 = ((uint32_t)x1 + 3u) >> 2, by1 = ((uint32_t)y1 + 3u) >> 2;
                uint16_t rgb565 = (uint16_t)((((c >> 16) & 0xF8u) << 8) |
                                             (((c >>  8) & 0xFCu) << 3) |
                                             ((c & 0xFFu) >> 3));
                uint8_t blk[16];
                uint32_t by, bx;
                if (bw == 0u) bw = 1u;
                d3d_zero(blk, sizeof(blk));
                if (fcc == FOURCC_DXT1) {
                    blk[0] = (uint8_t)(rgb565 & 0xFFu); blk[1] = (uint8_t)(rgb565 >> 8);
                    blk[2] = blk[0]; blk[3] = blk[1];
                } else if (fcc == FOURCC_DXT2 || fcc == FOURCC_DXT3 ||
                           fcc == FOURCC_DXT4 || fcc == FOURCC_DXT5) {
                    blk[8]  = (uint8_t)(rgb565 & 0xFFu); blk[9]  = (uint8_t)(rgb565 >> 8);
                    blk[10] = blk[8]; blk[11] = blk[9];
                }
                for (by = by0; by < by1; by++) {
                    for (bx = bx0; bx < bx1; bx++) {
                        d3d_memcpy((uint8_t *)(uintptr_t)dst->fp_vidmem + (by * bw + bx) * bsz, blk, bsz);
                    }
                }
                dst->cpu_dirty_2d = 1;
                dst->tex_dirty    = 1;
                dst->gpu_dirty    = 0u;
            }
            continue;
        }
        /* YUV packed offscreenplain (YUY2/UYVY) -> CPU fill (handles odd x1 safely!) */
        if ((dst->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) &&
            (dst->ddpf.dwFourCC == FOURCC_YUY2 || dst->ddpf.dwFourCC == FOURCC_UYVY)) {
            if (dst->fp_vidmem && dst->pitch >= (uint32_t)x1 * 2u) {
                /* Convert RGB -> BT.601 YUV (D3DCOLOR input) */
                int32_t ri = (int32_t)((c >> 16) & 0xFFu);
                int32_t gi = (int32_t)((c >>  8) & 0xFFu);
                int32_t bi = (int32_t)(c & 0xFFu);
                uint8_t Y = (uint8_t)((( 66 * ri + 129 * gi +  25 * bi + 128) >> 8) + 16);
                uint8_t U = (uint8_t)(((-38 * ri -  74 * gi + 112 * bi + 128) >> 8) + 128);
                uint8_t V = (uint8_t)(((112 * ri -  94 * gi -  18 * bi + 128) >> 8) + 128);
                uint32_t pair = (dst->ddpf.dwFourCC == FOURCC_YUY2)
                                ? ((uint32_t)Y | ((uint32_t)U << 8) | ((uint32_t)Y << 16) | ((uint32_t)V << 24))
                                : ((uint32_t)U | ((uint32_t)Y << 8) | ((uint32_t)V << 16) | ((uint32_t)Y << 24));
                uint16_t half0 = (uint16_t)(pair & 0xFFFFu);
                int32_t y, px;
                int32_t pair_end = x1 >> 1;
                for (y = y0; y < y1; y++) {
                    uint8_t *rowb = (uint8_t *)(uintptr_t)dst->fp_vidmem + (uint32_t)y * dst->pitch;
                    uint32_t *row = (uint32_t *)rowb;
                    for (px = (x0 >> 1); px < pair_end; px++) row[px] = pair;
                    if (x1 & 1) {
                        ((uint16_t *)rowb)[x1 - 1] = half0;
                    }
                }
                dst->cpu_dirty_2d = 1;
                dst->tex_dirty    = 1;
                dst->gpu_dirty    = 0u;
            }
            continue;
        }
        /* Non-renderable offscreenplain CPU fills: L8, A8, A8L8, L16, R8G8B8 */
        if (dst->fp_vidmem) {
            DWORD fcc = (dst->ddpf.dwFlags & DDPF_D3DFORMAT) ? dst->ddpf.dwFourCC : 0u;
            int is_l8   = (fcc == MY_D3DFMT_L8 || ((dst->ddpf.dwFlags & DDPF_LUMINANCE) && !(dst->ddpf.dwFlags & DDPF_ALPHAPIXELS) && dst->ddpf.dwLuminanceBitCount == 8u)) ? 1 : 0;
            int is_a8   = (fcc == MY_D3DFMT_A8 || ((dst->ddpf.dwFlags & DDPF_ALPHA) && dst->ddpf.dwAlphaBitDepth == 8u)) ? 1 : 0;
            int is_a8l8 = (fcc == MY_D3DFMT_A8L8 || ((dst->ddpf.dwFlags & (DDPF_LUMINANCE | DDPF_ALPHAPIXELS)) == (DDPF_LUMINANCE | DDPF_ALPHAPIXELS) && dst->ddpf.dwLuminanceBitCount == 16u)) ? 1 : 0;
            int is_l16  = (fcc == MY_D3DFMT_L16) ? 1 : 0;
            int is_24   = (fcc == MY_D3DFMT_R8G8B8 || ((dst->ddpf.dwFlags & DDPF_RGB) && dst->ddpf.dwRGBBitCount == 24u)) ? 1 : 0;
            if (is_l8 || is_a8) {
                uint8_t v = is_a8 ? (uint8_t)((c >> 24) & 0xFFu) : (uint8_t)((c >> 16) & 0xFFu);
                int32_t y, x;
                if (dst->pitch >= (uint32_t)x1) {
                    for (y = y0; y < y1; y++) {
                        uint8_t *row = (uint8_t *)(uintptr_t)dst->fp_vidmem + (uint32_t)y * dst->pitch;
                        for (x = x0; x < x1; x++) row[x] = v;
                    }
                    dst->cpu_dirty_2d = 1; dst->tex_dirty = 1; dst->gpu_dirty = 0u;
                }
                continue;
            }
            if (is_a8l8 || is_l16) {
                uint16_t v = is_a8l8
                             ? (uint16_t)(((c >> 16) & 0xFFu) | (((c >> 24) & 0xFFu) << 8))
                             : (uint16_t)(((c >> 16) & 0xFFu) * 257u);
                int32_t y, x;
                if (dst->pitch >= (uint32_t)x1 * 2u) {
                    for (y = y0; y < y1; y++) {
                        uint16_t *row = (uint16_t *)((uint8_t *)(uintptr_t)dst->fp_vidmem + (uint32_t)y * dst->pitch);
                        for (x = x0; x < x1; x++) row[x] = v;
                    }
                    dst->cpu_dirty_2d = 1; dst->tex_dirty = 1; dst->gpu_dirty = 0u;
                }
                continue;
            }
            if (is_24) {
                uint8_t b0 = (uint8_t)(c & 0xFFu), g0 = (uint8_t)((c >> 8) & 0xFFu), r0 = (uint8_t)((c >> 16) & 0xFFu);
                int32_t y, x;
                if (dst->pitch >= (uint32_t)x1 * 3u) {
                    for (y = y0; y < y1; y++) {
                        uint8_t *row = (uint8_t *)(uintptr_t)dst->fp_vidmem + (uint32_t)y * dst->pitch;
                        for (x = x0; x < x1; x++) {
                            row[x * 3 + 0] = b0; row[x * 3 + 1] = g0; row[x * 3 + 2] = r0;
                        }
                    }
                    dst->cpu_dirty_2d = 1; dst->tex_dirty = 1; dst->gpu_dirty = 0u;
                }
                continue;
            }
        }

        if (!dx9_ensure_color_gpu(ctx, dst, 0u, 1, full_ow, &res_id, &fmt, &lv, &ly, &surf_h) || !surf_h) {
            continue;
        }

        /* Hardware GPU VIRGL_CCMD_CLEAR_SURFACE (works on ALL renderable formats including FP16/FP32!) */
        {
            uint32_t *p = cb_alloc(ctx, 11u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_CLEAR_SURFACE, 0u, 10u);
            p[1]  = (PIPE_CLEAR_COLOR0 << 1); /* render_condition=0 | buffers=PIPE_CLEAR_COLOR0 */
            p[2]  = surf_h;
            p[3]  = f2u(r);
            p[4]  = f2u(g);
            p[5]  = f2u(b);
            p[6]  = f2u(a);
            p[7]  = (uint32_t)x0;
            p[8]  = (uint32_t)y0;
            p[9]  = (uint32_t)(x1 - x0);
            p[10] = (uint32_t)(y1 - y0);
        }
        dx9_mark_color_gpu_dirty(ctx, dst, lv, full_ow);
    }
}

/* ============================================================================
 * DX9 Hardware Queries (Occlusion / Event / Timestamp / Freq / Disjoint / VCache)
 *
 * VirGLRenderer 1.1.0 requires TWO mutually exclusive buffer types:
 *  1) q_host_res_id (VIRGL_BIND_CUSTOM -> VREND_STORAGE_HOST_SYSTEM_MEMORY) passed
 *     to VIRGL_OBJECT_QUERY (res_handle).
 *  2) qbo_res_id (VIRGL_BIND_QUERY_BUFFER -> GL_QUERY_BUFFER) passed to
 *     VIRGL_CCMD_GET_QUERY_RESULT_QBO.
 * ============================================================================ */
static int dx9_ensure_query_bufs(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    viogpu_res_info_t rinfo;
    if (!dx9) return 0;
    if (!dx9->q_host_res_id) {
        if (!gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                               VIRGL_BIND_CUSTOM, 4096u, 1u, 0u, 4096u, &rinfo)) {
            return 0;
        }
        dx9->q_host_res_id  = rinfo.res_id;
        dx9->q_host_backing = (uint8_t *)(uintptr_t)rinfo.backing_linear;
        if (dx9->q_host_backing) d3d_zero(dx9->q_host_backing, 4096u);
    }
    if (!dx9->qbo_res_id) {
        if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                              VIRGL_BIND_QUERY_BUFFER, 4096u, 1u, 0u, 4096u, &rinfo)) {
            dx9->qbo_res_id  = rinfo.res_id;
            dx9->qbo_backing = (uint8_t *)(uintptr_t)rinfo.backing_linear;
            if (dx9->qbo_backing) d3d_zero(dx9->qbo_backing, 4096u);
        }
    }
    return (dx9->q_host_res_id != 0u) ? 1 : 0;
}

static dx9_query_t *dx9_query_find(d3d_dx9_state_t *dx9, DWORD qid) {
    uint32_t i;
    if (!dx9 || !dx9->queries) return NULL;
    for (i = 0u; i < DX9_MAX_QUERIES; i++) {
        if (dx9->queries[i].used && dx9->queries[i].query_id == qid) return &dx9->queries[i];
    }
    return NULL;
}

static void dx9_query_create(d3d_ctx_t *ctx, DWORD qid, DWORD qtype) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    dx9_query_t *q = NULL;
    uint32_t i, slot_idx = 0u;
    if (!dx9) return;
    if (!dx9->queries) {
        dx9->queries = (dx9_query_t *)VirtualAlloc(NULL, sizeof(dx9_query_t) * DX9_MAX_QUERIES,
                                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->queries) return;
        d3d_zero(dx9->queries, sizeof(dx9_query_t) * DX9_MAX_QUERIES);
    }
    q = dx9_query_find(dx9, qid);
    if (q) {
        if (q->virgl_q_handle) cb_destroy_object(ctx, VIRGL_OBJECT_QUERY, q->virgl_q_handle);
        if (q->response_pending && dx9->pending_resp_count > 0u) dx9->pending_resp_count--;
        d3d_zero(q, sizeof(*q));
        slot_idx = (uint32_t)(q - dx9->queries);
    } else {
        for (i = 0u; i < DX9_MAX_QUERIES; i++) {
            if (!dx9->queries[i].used) { q = &dx9->queries[i]; slot_idx = i; break; }
        }
        if (!q) return;
    }

    q->used       = 1;
    q->query_id   = qid;
    q->query_type = qtype;
    q->qbo_offset = slot_idx * 16u;

    /* D3DQUERYTYPE_EVENT uses synchronous cb_flush_ex(ctx, 1) without needing a timer query;
     * OCCLUSION & TIMESTAMP create real hardware VirGL queries backed by q_host_res_id! */
    if ((qtype == MY_D3DQUERYTYPE_OCCLUSION || qtype == MY_D3DQUERYTYPE_TIMESTAMP) &&
        dx9_ensure_query_bufs(ctx)) {
        uint32_t pipe_qt = (qtype == MY_D3DQUERYTYPE_OCCLUSION)
                           ? PIPE_QUERY_OCCLUSION_COUNTER : PIPE_QUERY_TIMESTAMP;
        uint32_t *p;
        q->virgl_q_handle = ctx->next_handle++;
        p = cb_alloc(ctx, 5u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_QUERY, 4u);
        p[1] = q->virgl_q_handle;
        p[2] = pipe_qt & 0xFFFFu;
        p[3] = q->qbo_offset;
        p[4] = dx9->q_host_res_id;
    }
}

static void dx9_query_delete(d3d_ctx_t *ctx, DWORD qid) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    dx9_query_t *q = dx9_query_find(dx9, qid);
    if (!q) return;
    if (q->virgl_q_handle) {
        cb_destroy_object(ctx, VIRGL_OBJECT_QUERY, q->virgl_q_handle);
        q->virgl_q_handle = 0u;
    }
    if (q->response_pending && dx9->pending_resp_count > 0u) dx9->pending_resp_count--;
    q->used = 0;
}

static void dx9_query_issue(d3d_ctx_t *ctx, DWORD qid, DWORD flags) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    dx9_query_t *q = dx9_query_find(dx9, qid);
    if (!q) return;

    if (flags & MY_D3DISSUE_BEGIN) {
        if (q->query_type == MY_D3DQUERYTYPE_OCCLUSION && q->virgl_q_handle) {
            uint32_t *p = cb_alloc(ctx, 2u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BEGIN_QUERY, 0u, 1u);
            p[1] = q->virgl_q_handle;
        }
        q->state = 1u;
    }
    if (flags & MY_D3DISSUE_END) {
        if (q->virgl_q_handle) {
            if (q->query_type == MY_D3DQUERYTYPE_OCCLUSION && q->state != 1u) {
                /* D3D9 allows END without BEGIN -> issue empty BEGIN/END returning 0 pixels */
                uint32_t *p = cb_alloc(ctx, 4u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_BEGIN_QUERY, 0u, 1u);
                p[1] = q->virgl_q_handle;
                p[2] = VIRGL_CMD0(VIRGL_CCMD_END_QUERY, 0u, 1u);
                p[3] = q->virgl_q_handle;
            } else {
                uint32_t *p = cb_alloc(ctx, 2u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_END_QUERY, 0u, 1u);
                p[1] = q->virgl_q_handle;
            }
            /* Request QBO writeback with wait=1 (or legacy GET_QUERY_RESULT into q_host_res_id) */
            if (dx9->qbo_res_id) {
                uint32_t rtype = (q->query_type == MY_D3DQUERYTYPE_OCCLUSION)
                                 ? PIPE_QUERY_TYPE_U32 : PIPE_QUERY_TYPE_U64;
                uint32_t *p = cb_alloc(ctx, 7u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_GET_QUERY_RESULT_QBO, 0u, 6u);
                p[1] = q->virgl_q_handle;
                p[2] = dx9->qbo_res_id;
                p[3] = 1u; /* wait = 1 */
                p[4] = rtype;
                p[5] = q->qbo_offset;
                p[6] = 0u;
            } else if (dx9->q_host_res_id) {
                uint32_t *p = cb_alloc(ctx, 3u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_GET_QUERY_RESULT, 0u, 2u);
                p[1] = q->virgl_q_handle;
                p[2] = 1u; /* wait = 1 */
            }
        }
        q->state = 2u;
        if (!q->response_pending) {
            q->response_pending = 1u;
            dx9->pending_resp_count++;
        }
    }
}

/* Write D3DHAL_DP2RESPONSE + D3DHAL_DP2RESPONSEQUERY entries into pd->lpDDCommands->lpGbl->fpVidMem! */
DWORD viogpu_dx9_flush_query_responses(d3d_ctx_t *ctx, LPD3DHAL_DRAWPRIMITIVES2DATA pd) {
    d3d_dx9_state_t *dx9;
    uint8_t *out_base;
    uint32_t cap, pos, i, n_written = 0u, need_gpu_read = 0u, need_sync_flush = 0u;
    int overflowed = 0;
    MY_DP2RESPONSE *hdr;

    if (!ctx || !ctx->dx9 || ctx->dx9->pending_resp_count == 0u || !ctx->dx9->queries) return 0u;
    if (!pd || !pd->lpDDCommands || !pd->lpDDCommands->lpGbl || !pd->lpDDCommands->lpGbl->fpVidMem) return 0u;
    dx9 = ctx->dx9;

    out_base = (uint8_t *)(uintptr_t)pd->lpDDCommands->lpGbl->fpVidMem;
    cap      = (uint32_t)pd->lpDDCommands->lpGbl->dwLinearSize;
    if (cap < (uint32_t)(sizeof(MY_DP2RESPONSE) + sizeof(MY_DP2RESPONSEQUERY) + 16u)) return 0u;

    for (i = 0u; i < DX9_MAX_QUERIES; i++) {
        if (dx9->queries[i].used && dx9->queries[i].response_pending) {
            if (dx9->queries[i].virgl_q_handle) need_gpu_read = 1u;
            if (dx9->queries[i].query_type == MY_D3DQUERYTYPE_EVENT) need_sync_flush = 1u;
        }
    }
    if (need_gpu_read || need_sync_flush) {
        cb_flush_ex(ctx, 1);
        if (need_gpu_read) {
            if (dx9->qbo_res_id && dx9->qbo_backing) {
                gpu_xfer_from_3d_box(ctx, dx9->qbo_res_id, 0u, 0u, 0u, 0u, 4096u, 1u, 1u, 4096u, 0u, 0u);
            } else if (dx9->q_host_res_id && dx9->q_host_backing) {
                gpu_xfer_from_3d_box(ctx, dx9->q_host_res_id, 0u, 0u, 0u, 0u, 4096u, 1u, 1u, 4096u, 0u, 0u);
            }
        }
    }

    hdr = (MY_DP2RESPONSE *)out_base;
    pos = (uint32_t)sizeof(MY_DP2RESPONSE);

    for (i = 0u; i < DX9_MAX_QUERIES; i++) {
        dx9_query_t *q = &dx9->queries[i];
        uint32_t data_sz = 0u, reserve_cont;
        uint8_t  tmp[16];
        if (!q->used || !q->response_pending) continue;
        d3d_zero(tmp, sizeof(tmp));

        switch (q->query_type) {
        case MY_D3DQUERYTYPE_OCCLUSION: {
            DWORD val = 0u;
            if (q->virgl_q_handle) {
                if (dx9->qbo_res_id && dx9->qbo_backing) {
                    d3d_memcpy(&val, dx9->qbo_backing + q->qbo_offset, 4u);
                } else if (dx9->q_host_backing) {
                    /* Legacy virgl_host_query_state: {uint32_t query_state, uint32_t pad, uint64_t result} */
                    d3d_memcpy(&val, dx9->q_host_backing + q->qbo_offset + 8u, 4u);
                }
            }
            d3d_memcpy(tmp, &val, 4u);
            data_sz = 4u;
            break;
        }
        case MY_D3DQUERYTYPE_EVENT: {
            BOOL signaled = TRUE;
            d3d_memcpy(tmp, &signaled, 4u);
            data_sz = 4u;
            break;
        }
        case MY_D3DQUERYTYPE_TIMESTAMP: {
            uint64_t ts = 0ULL;
            if (q->virgl_q_handle) {
                if (dx9->qbo_res_id && dx9->qbo_backing) {
                    d3d_memcpy(&ts, dx9->qbo_backing + q->qbo_offset, 8u);
                } else if (dx9->q_host_backing) {
                    d3d_memcpy(&ts, dx9->q_host_backing + q->qbo_offset + 8u, 8u);
                }
            }
            d3d_memcpy(tmp, &ts, 8u);
            data_sz = 8u;
            break;
        }
        case MY_D3DQUERYTYPE_TIMESTAMPDISJOINT: {
            BOOL disj = FALSE;
            d3d_memcpy(tmp, &disj, 4u);
            data_sz = 4u;
            break;
        }
        case MY_D3DQUERYTYPE_TIMESTAMPFREQ: {
            uint64_t freq = 1000000000ULL; /* OpenGL GL_TIMESTAMP is in nanoseconds (1 GHz) */
            d3d_memcpy(tmp, &freq, 8u);
            data_sz = 8u;
            break;
        }
        case MY_D3DQUERYTYPE_VCACHE: {
            MY_D3DDEVINFO_VCACHE vc;
            vc.Pattern     = 0x43414348UL; /* 'CACH' */
            vc.OptMethod   = 1u;
            vc.CacheSize   = 24u;
            vc.MagicNumber = 16u;
            d3d_memcpy(tmp, &vc, 16u);
            data_sz = 16u;
            break;
        }
        default:
            q->response_pending = 0u;
            if (dx9->pending_resp_count > 0u) dx9->pending_resp_count--;
            continue;
        }

        /* Reserve space for a trailing RESPONSECONTINUE if more queries remain pending */
        reserve_cont = (dx9->pending_resp_count > 1u) ? (uint32_t)sizeof(MY_DP2RESPONSE) : 0u;
        if (pos + (uint32_t)sizeof(MY_DP2RESPONSEQUERY) + data_sz + reserve_cont > cap) {
            overflowed = 1;
            break;
        }
        {
            MY_DP2RESPONSEQUERY *rq = (MY_DP2RESPONSEQUERY *)(out_base + pos);
            rq->dwQueryID = q->query_id;
            rq->dwSize    = data_sz;
            pos += (uint32_t)sizeof(MY_DP2RESPONSEQUERY);
            d3d_memcpy(out_base + pos, tmp, data_sz);
            pos += data_sz;
        }
        q->response_pending = 0u;
        q->state            = 3u;
        if (dx9->pending_resp_count > 0u) dx9->pending_resp_count--;
        n_written++;
    }

    if (n_written == 0u) return 0u;
    hdr->bCommand    = (uint8_t)MY_D3DDP2OP_RESPONSEQUERY;
    hdr->bReserved   = 0u;
    hdr->wStateCount = (uint16_t)n_written;
    hdr->dwTotalSize = pos;
    if (overflowed && dx9->pending_resp_count > 0u && pos + (uint32_t)sizeof(MY_DP2RESPONSE) <= cap) {
        MY_DP2RESPONSE *cont = (MY_DP2RESPONSE *)(out_base + pos);
        cont->bCommand    = (uint8_t)MY_D3DDP2OP_RESPONSECONTINUE;
        cont->bReserved   = 0u;
        cont->wStateCount = 0u;
        cont->dwTotalSize = (uint32_t)sizeof(MY_DP2RESPONSE);
        pos += (uint32_t)sizeof(MY_DP2RESPONSE);
    }
    return pos;
}

/* ============================================================================
 * DX9 Extended TSS / Sampler State Handler (Stages >= 8 or TSState >= 29)
 * ============================================================================ */
void viogpu_dx9_handle_tss(d3d_ctx_t *ctx, WORD stage, WORD state, DWORD val) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    if (!dx9) return;

    if (ctx->rec_sb) {
        uint32_t sb_idx = (uint32_t)(ctx->rec_sb - ctx->sbs);
        if (sb_idx < MAX_STATEBLOCKS) {
            if (!dx9->sb_ext) {
                dx9->sb_ext = (dx9_sb_ext_t *)VirtualAlloc(NULL, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS,
                                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
                if (dx9->sb_ext) d3d_zero(dx9->sb_ext, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS);
            }
            if (dx9->sb_ext) {
                dx9_sb_ext_t *se = &dx9->sb_ext[sb_idx];
                if (state == MY_D3DTSS_CONSTANT && stage < MAX_TEX_STAGES) {
                    se->tss_const_mask |= (uint8_t)(1u << stage);
                    se->tss_const[stage] = val;
                } else if (state == MY_D3DTSS_SRGBTEXTURE && stage < 16u) {
                    se->srgb_tex_mask |= (uint16_t)(1u << stage);
                    se->srgb_tex[stage] = val ? 1u : 0u;
                } else if (stage >= 8u && stage < 16u && state < 32u) {
                    se->ext_tss_mask[stage - 8u] |= (1u << state);
                    se->ext_tss[stage - 8u][state] = val;
                } else if (stage >= MY_D3DVERTEXTEXTURESAMPLER0 && stage <= MY_D3DVERTEXTEXTURESAMPLER3) {
                    uint32_t vi = (uint32_t)(stage - MY_D3DVERTEXTEXTURESAMPLER0);
                    if (state == MY_D3DTSS_SRGBTEXTURE) {
                        se->vtx_srgb_mask |= (uint8_t)(1u << vi);
                        se->vtx_srgb[vi]   = val ? 1u : 0u;
                    } else if (state < 32u) {
                        se->vtx_samp_mask[vi] |= (1u << state);
                        se->vtx_samp[vi][state] = val;
                    }
                }
            }
        }
        return;
    }
    if (ctx->rec_sb_failed) return;

    if (state == MY_D3DTSS_CONSTANT && stage < MAX_TEX_STAGES) {
        if (dx9->tss_const[stage] != val) {
            dx9->tss_const[stage] = val;
            dx9->tss_const_dirty  = 1u;
            ctx->dirty           |= CTX_DIRTY_FFP_FS;
        }
        return;
    }
    if (state == MY_D3DTSS_SRGBTEXTURE && stage < 16u) {
        uint8_t b = val ? 1u : 0u;
        if (dx9->srgb_tex[stage] != b) {
            dx9->srgb_tex[stage] = b;
            ctx->tex_dirty_mask |= (uint16_t)(1u << stage);
        }
        return;
    }
    if (stage >= 8u && stage < 16u && state < 32u) {
        if (dx9->ext_tss[stage - 8u][state] != val) {
            dx9->ext_tss[stage - 8u][state] = val;
            if (state == D3DTSS_TEXTUREMAP) {
                ctx->tex_dirty_mask |= (uint16_t)(1u << stage);
            } else {
                dx9->ext_samp_dirty_mask |= (uint8_t)(1u << (stage - 8u));
            }
        }
        return;
    }
    if (stage >= MY_D3DVERTEXTEXTURESAMPLER0 && stage <= MY_D3DVERTEXTEXTURESAMPLER3) {
        uint32_t vi = (uint32_t)(stage - MY_D3DVERTEXTEXTURESAMPLER0);
        if (state == MY_D3DTSS_SRGBTEXTURE) {
            uint8_t b = val ? 1u : 0u;
            if (dx9->vtx_srgb[vi] != b) {
                dx9->vtx_srgb[vi] = b;
                dx9->vtx_tex_dirty = 1u;
            }
        } else if (state < 32u) {
            if (dx9->vtx_samp[vi][state] != val) {
                dx9->vtx_samp[vi][state] = val;
                if (state == D3DTSS_TEXTUREMAP) {
                    dx9->vtx_tex_dirty = 1u;
                } else {
                    dx9->vtx_samp_dirty_mask |= (uint8_t)(1u << vi);
                }
            }
        }
    }
}

/* ============================================================================
 * DX9 DP2 Command Executor (Opcodes 71..96)
 * ============================================================================ */
static dx9_sb_ext_t *dx9_ensure_sb_ext(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    if (!dx9 || !ctx->sbs || !ctx->rec_sb) return NULL;
    if (!dx9->sb_ext) {
        dx9->sb_ext = (dx9_sb_ext_t *)VirtualAlloc(NULL, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS,
                                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->sb_ext) return NULL;
        d3d_zero(dx9->sb_ext, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS);
    }
    {
        uint32_t idx = (uint32_t)(ctx->rec_sb - ctx->sbs);
        return (idx < MAX_STATEBLOCKS) ? &dx9->sb_ext[idx] : NULL;
    }
}

HRESULT viogpu_dx9_exec_dp2_op(d3d_ctx_t *ctx,
                               const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                               uint8_t op, uint16_t cnt,
                               const uint8_t *body, uint32_t avail,
                               uint32_t *out_consumed) {
    d3d_dx9_state_t *dx9 = viogpu_dx9_ensure_ctx(ctx);
    (void)pd;
    *out_consumed = 0u;
    if (!dx9) return DDERR_OUTOFMEMORY;

    switch (op) {
    case MY_D3DDP2OP_CREATEVERTEXSHADERDECL: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2CREATEVERTEXSHADERDECL *hdr;
            uint32_t el_bytes;
            HRESULT hr;
            if ((uint32_t)sizeof(*hdr) > avail - pos) return DDERR_INVALIDPARAMS;
            hdr = (const MY_DP2CREATEVERTEXSHADERDECL *)(body + pos);
            pos += (uint32_t)sizeof(*hdr);
            if (hdr->dwNumVertexElements > 64u) return DDERR_INVALIDPARAMS;
            el_bytes = hdr->dwNumVertexElements * (uint32_t)sizeof(MY_D3DVERTEXELEMENT9);
            if (el_bytes > avail - pos) return DDERR_INVALIDPARAMS;
            hr = dx9_vdecl_create(ctx, hdr->dwHandle,
                                  (const MY_D3DVERTEXELEMENT9 *)(body + pos),
                                  hdr->dwNumVertexElements);
            pos += el_bytes;
            if (hr != D3D_OK) { *out_consumed = pos; return hr; }
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_DELETEVERTEXSHADERDECL: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADERDECL);
        const MY_DP2VERTEXSHADERDECL *d = (const MY_DP2VERTEXSHADERDECL *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) dx9_vdecl_delete(ctx, d[i].dwHandle);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETVERTEXSHADERDECL: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADERDECL);
        const MY_DP2VERTEXSHADERDECL *d = (const MY_DP2VERTEXSHADERDECL *)body;
        if (need > avail) return DDERR_INVALIDPARAMS;
        if (cnt > 0u) {
            DWORD h = d[cnt - 1u].dwHandle;
            if (ctx->rec_sb) {
                dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                if (se) { se->has_vdecl = 1; se->vdecl_hdl = h; }
            } else if (!ctx->rec_sb_failed) {
                if (dx9->cur_vdecl_hdl != h) {
                    dx9->cur_vdecl_hdl = h;
                    dx9->cur_vdecl_obj = (h & 1u) ? dx9_vdecl_find(dx9, h) : NULL;
                    if (h & 1u) {
                        ctx->cur_vs_hdl = 0u;
                        ctx->cur_vs_obj = NULL;
                    } else if (!dx9->cur_vsfunc_obj) {
                        ctx->cur_vs_hdl = h;
                        ctx->cur_vs_obj = NULL;
                    }
                    ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS;
                }
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_CREATEVERTEXSHADERFUNC: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2CREATEVERTEXSHADERFUNC *hdr;
            HRESULT hr;
            if ((uint32_t)sizeof(*hdr) > avail - pos) return DDERR_INVALIDPARAMS;
            hdr = (const MY_DP2CREATEVERTEXSHADERFUNC *)(body + pos);
            pos += (uint32_t)sizeof(*hdr);
            if (hdr->dwSize > avail - pos) return DDERR_INVALIDPARAMS;
            hr = dx9_vsfunc_create(ctx, hdr->dwHandle, (const uint32_t *)(body + pos), hdr->dwSize);
            pos += hdr->dwSize;
            if (hr != D3D_OK) { *out_consumed = pos; return hr; }
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_DELETEVERTEXSHADERFUNC: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADERFUNC);
        const MY_DP2VERTEXSHADERFUNC *d = (const MY_DP2VERTEXSHADERFUNC *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) dx9_vsfunc_delete(ctx, d[i].dwHandle);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETVERTEXSHADERFUNC: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADERFUNC);
        const MY_DP2VERTEXSHADERFUNC *d = (const MY_DP2VERTEXSHADERFUNC *)body;
        if (need > avail) return DDERR_INVALIDPARAMS;
        if (cnt > 0u) {
            DWORD h = d[cnt - 1u].dwHandle;
            if (ctx->rec_sb) {
                dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                if (se) { se->has_vsfunc = 1; se->vsfunc_hdl = h; }
            } else if (!ctx->rec_sb_failed) {
                if (dx9->cur_vsfunc_hdl != h) {
                    dx9_vsfunc_t *old_vf = dx9->cur_vsfunc_obj;
                    dx9_vsfunc_t *new_vf = h ? dx9_vsfunc_find(dx9, h) : NULL;
                    int old_sm3 = (old_vf && old_vf->is_vs9 && old_vf->info9.is_sm3) ? 1 : 0;
                    int new_sm3 = (new_vf && new_vf->is_vs9 && new_vf->info9.is_sm3) ? 1 : 0;
                    dx9->cur_vsfunc_hdl = h;
                    dx9->cur_vsfunc_obj = new_vf;
                    if (!h && !(dx9->cur_vdecl_hdl & 1u)) {
                        ctx->cur_vs_hdl = dx9->cur_vdecl_hdl;
                        ctx->cur_vs_obj = NULL;
                    }
                    ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS;
                    if (old_sm3 != new_sm3 || (old_vf == NULL) != (new_vf == NULL)) {
                        ctx->dirty |= CTX_DIRTY_RS;
                    }
                }
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETVERTEXSHADERCONSTI: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2SETVERTEXSHADERCONSTI *sc;
            uint32_t bytes, lim, k;
            if ((uint32_t)sizeof(*sc) > avail - pos) return DDERR_INVALIDPARAMS;
            sc = (const MY_DP2SETVERTEXSHADERCONSTI *)(body + pos);
            pos += (uint32_t)sizeof(*sc);
            if (sc->dwCount > 0x0FFFFFFFu) return DDERR_INVALIDPARAMS;
            bytes = sc->dwCount * 16u;
            if (bytes > avail - pos) return DDERR_INVALIDPARAMS;
            if (sc->dwRegister < DX9_MAX_CONSTI) {
                lim = sc->dwCount;
                if (lim > DX9_MAX_CONSTI - sc->dwRegister) lim = DX9_MAX_CONSTI - sc->dwRegister;
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    if (se && lim > 0u) {
                        d3d_memcpy(se->vs_consti[sc->dwRegister], body + pos, lim * 16u);
                        for (k = 0u; k < lim; k++) {
                            se->vs_consti_mask |= (uint16_t)(1u << (sc->dwRegister + k));
                        }
                    }
                } else if (!ctx->rec_sb_failed && lim > 0u) {
                    if (!dx9_memeq_dw(dx9->vs_consti[sc->dwRegister], body + pos, lim * 4u)) {
                        d3d_memcpy(dx9->vs_consti[sc->dwRegister], body + pos, lim * 16u);
                        dx9->vs_constib_dirty |= 1u;
                        ctx->dirty            |= CTX_DIRTY_VS_PROG_CONST;
                    }
                }
            }
            pos += bytes;
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETVERTEXSHADERCONSTB: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2SETVERTEXSHADERCONSTB *sc;
            uint32_t bytes, lim, k;
            if ((uint32_t)sizeof(*sc) > avail - pos) return DDERR_INVALIDPARAMS;
            sc = (const MY_DP2SETVERTEXSHADERCONSTB *)(body + pos);
            pos += (uint32_t)sizeof(*sc);
            if (sc->dwCount > 0x3FFFFFFFu) return DDERR_INVALIDPARAMS;
            bytes = sc->dwCount * 4u;
            if (bytes > avail - pos) return DDERR_INVALIDPARAMS;
            if (sc->dwRegister < DX9_MAX_CONSTB) {
                const DWORD *vals = (const DWORD *)(body + pos);
                lim = sc->dwCount;
                if (lim > DX9_MAX_CONSTB - sc->dwRegister) lim = DX9_MAX_CONSTB - sc->dwRegister;
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    if (se) {
                        for (k = 0u; k < lim; k++) {
                            uint32_t r = sc->dwRegister + k;
                            se->vs_constb_mask |= (uint16_t)(1u << r);
                            se->vs_constb[r]    = vals[k] ? 1u : 0u;
                        }
                    }
                } else if (!ctx->rec_sb_failed && lim > 0u) {
                    int chg = 0;
                    for (k = 0u; k < lim; k++) {
                        DWORD nv = vals[k] ? 1u : 0u;
                        if (dx9->vs_constb[sc->dwRegister + k] != nv) {
                            dx9->vs_constb[sc->dwRegister + k] = nv;
                            chg = 1;
                        }
                    }
                    if (chg) {
                        dx9->vs_constib_dirty |= 2u;
                        ctx->dirty            |= CTX_DIRTY_VS_PROG_CONST;
                    }
                }
            }
            pos += bytes;
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETPIXELSHADERCONSTI: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2SETPIXELSHADERCONSTI *sc;
            uint32_t bytes, lim, k;
            if ((uint32_t)sizeof(*sc) > avail - pos) return DDERR_INVALIDPARAMS;
            sc = (const MY_DP2SETPIXELSHADERCONSTI *)(body + pos);
            pos += (uint32_t)sizeof(*sc);
            if (sc->dwCount > 0x0FFFFFFFu) return DDERR_INVALIDPARAMS;
            bytes = sc->dwCount * 16u;
            if (bytes > avail - pos) return DDERR_INVALIDPARAMS;
            if (sc->dwRegister < DX9_MAX_CONSTI) {
                lim = sc->dwCount;
                if (lim > DX9_MAX_CONSTI - sc->dwRegister) lim = DX9_MAX_CONSTI - sc->dwRegister;
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    if (se && lim > 0u) {
                        d3d_memcpy(se->ps_consti[sc->dwRegister], body + pos, lim * 16u);
                        for (k = 0u; k < lim; k++) {
                            se->ps_consti_mask |= (uint16_t)(1u << (sc->dwRegister + k));
                        }
                    }
                } else if (!ctx->rec_sb_failed && lim > 0u) {
                    if (!dx9_memeq_dw(dx9->ps_consti[sc->dwRegister], body + pos, lim * 4u)) {
                        d3d_memcpy(dx9->ps_consti[sc->dwRegister], body + pos, lim * 16u);
                        dx9->ps_constib_dirty |= 1u;
                        ctx->dirty            |= CTX_DIRTY_PS_PROG;
                    }
                }
            }
            pos += bytes;
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETPIXELSHADERCONSTB: {
        uint32_t pos = 0u;
        WORD i;
        for (i = 0u; i < cnt; i++) {
            const MY_DP2SETPIXELSHADERCONSTB *sc;
            uint32_t bytes, lim, k;
            if ((uint32_t)sizeof(*sc) > avail - pos) return DDERR_INVALIDPARAMS;
            sc = (const MY_DP2SETPIXELSHADERCONSTB *)(body + pos);
            pos += (uint32_t)sizeof(*sc);
            if (sc->dwCount > 0x3FFFFFFFu) return DDERR_INVALIDPARAMS;
            bytes = sc->dwCount * 4u;
            if (bytes > avail - pos) return DDERR_INVALIDPARAMS;
            if (sc->dwRegister < DX9_MAX_CONSTB) {
                const DWORD *vals = (const DWORD *)(body + pos);
                lim = sc->dwCount;
                if (lim > DX9_MAX_CONSTB - sc->dwRegister) lim = DX9_MAX_CONSTB - sc->dwRegister;
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    if (se) {
                        for (k = 0u; k < lim; k++) {
                            uint32_t r = sc->dwRegister + k;
                            se->ps_constb_mask |= (uint16_t)(1u << r);
                            se->ps_constb[r]    = vals[k] ? 1u : 0u;
                        }
                    }
                } else if (!ctx->rec_sb_failed && lim > 0u) {
                    int chg = 0;
                    for (k = 0u; k < lim; k++) {
                        DWORD nv = vals[k] ? 1u : 0u;
                        if (dx9->ps_constb[sc->dwRegister + k] != nv) {
                            dx9->ps_constb[sc->dwRegister + k] = nv;
                            chg = 1;
                        }
                    }
                    if (chg) {
                        dx9->ps_constib_dirty |= 2u;
                        ctx->dirty            |= CTX_DIRTY_PS_PROG;
                    }
                }
            }
            pos += bytes;
        }
        *out_consumed = pos;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETSCISSORRECT: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETSCISSORRECT);
        const MY_DP2SETSCISSORRECT *sr = (const MY_DP2SETSCISSORRECT *)body;
        if (need > avail) return DDERR_INVALIDPARAMS;
        if (cnt > 0u) {
            const RECTL *r = &sr[cnt - 1u].r;
            if (ctx->rec_sb) {
                dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                if (se) { se->has_scissor = 1; se->scissor_set = 1u; se->scissor_rect = *r; }
            } else if (!ctx->rec_sb_failed) {
                if (!dx9->scissor_set ||
                    dx9->scissor_rect.left != r->left || dx9->scissor_rect.top != r->top ||
                    dx9->scissor_rect.right != r->right || dx9->scissor_rect.bottom != r->bottom) {
                    dx9->scissor_rect = *r;
                    dx9->scissor_set  = 1u;
                    if (ctx->rs[MY_D3DRS_SCISSORTESTENABLE]) ctx->vp_dirty = 1;
                }
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETSTREAMSOURCE2: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETSTREAMSOURCE2);
        const MY_DP2SETSTREAMSOURCE2 *ss = (const MY_DP2SETSTREAMSOURCE2 *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) {
            DWORD s = ss[i].dwStream;
            if (s < VS8_MAX_STREAMS) {
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    ctx->rec_sb->stream_mask     |= (uint16_t)(1u << s);
                    ctx->rec_sb->stream_vb_hdl[s] = ss[i].dwVBHandle;
                    ctx->rec_sb->stream_stride[s] = ss[i].dwStride;
                    if (se) {
                        se->stream_off_mask |= (uint16_t)(1u << s);
                        se->stream_offset[s] = ss[i].dwOffset;
                    }
                } else if (!ctx->rec_sb_failed) {
                    ctx->streams[s].vb_hdl = ss[i].dwVBHandle;
                    ctx->streams[s].stride = ss[i].dwStride;
                    ctx->streams[s].is_um  = 0;
                    dx9->stream_offset[s]  = ss[i].dwOffset;
                    if (ss[i].dwOffset != 0u) dx9->stream_off_nonzero_mask |=  (uint16_t)(1u << s);
                    else                      dx9->stream_off_nonzero_mask &= (uint16_t)~(1u << s);
                }
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETSTREAMSOURCEFREQ: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETSTREAMSOURCEFREQ);
        const MY_DP2SETSTREAMSOURCEFREQ *sf = (const MY_DP2SETSTREAMSOURCEFREQ *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) {
            DWORD s = sf[i].dwStream;
            if (s < VS8_MAX_STREAMS) {
                if (ctx->rec_sb) {
                    dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
                    if (se) {
                        se->stream_freq_mask |= (uint16_t)(1u << s);
                        se->stream_freq[s]    = sf[i].dwDivider;
                    }
                } else if (!ctx->rec_sb_failed) {
                    DWORD div = sf[i].dwDivider;
                    if (dx9->stream_freq[s] == div) continue;
                    dx9->stream_freq[s] = div;
                    if (s == 0u) {
                        dx9->indexed_instance_count = (div & MY_D3DSTREAMSOURCE_INDEXEDDATA)
                                                      ? (div & MY_D3DSTREAMSOURCE_COUNTMASK) : 0u;
                    } else {
                        if (div & MY_D3DSTREAMSOURCE_INSTANCEDATA)
                            dx9->instanced_stream_mask |= (uint16_t)(1u << s);
                        else
                            dx9->instanced_stream_mask &= (uint16_t)~(1u << s);
                    }
                    ctx->dirty |= CTX_DIRTY_VE;
                }
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_BLT: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2BLT);
        if (need > avail) return DDERR_INVALIDPARAMS;
        dx9_exec_blt(ctx, (const MY_DP2BLT *)body, cnt);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SURFACEBLT: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2BLT);
        if (need > avail) return DDERR_INVALIDPARAMS;
        dx9_exec_surface_blt(ctx, (const MY_DP2BLT *)body, cnt);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_COLORFILL: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2COLORFILL);
        if (need > avail) return DDERR_INVALIDPARAMS;
        dx9_exec_colorfill(ctx, (const MY_DP2COLORFILL *)body, cnt);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETRENDERTARGET2: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETRENDERTARGET2);
        const MY_DP2SETRENDERTARGET2 *rt2 = (const MY_DP2SETRENDERTARGET2 *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) {
            DWORD rti = rt2[i].RTIndex;
            DWORD hdl = rt2[i].hRenderTarget;
            if (rti >= DX9_MAX_MRTS) continue;
            if (rti == 0u) {
                d3d_surf_t *new_rt = hdl ? find_surf_by_handle(ctx->dd_lcl, hdl) : NULL;
                int is_null_rt = (new_rt &&
                                  ((new_rt->dx9_flags & D3D_SURF_DX9_NULL_RT) ||
                                   ((new_rt->ddpf.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) &&
                                    new_rt->ddpf.dwFourCC == MY_D3DFMT_NULL))) ? 1 : 0;
                if (is_null_rt) {
                    new_rt->dx9_flags |= D3D_SURF_DX9_NULL_RT;
                    dx9->mrt_surf[0]    = new_rt;
                    dx9->mrt_res_id[0]  = 0u;
                    dx9->mrt_surf_h[0]  = 0u;
                    dx9->mrt_is_null[0] = 1u;
                    dx9->mrt_bound_mask &= (uint8_t)~1u;
                    ctx->rt_surf          = new_rt;
                    ctx->rt_is_rtt        = 1;
                    ctx->active_rt_res_id = 0u;
                    ctx->active_rt_surf_h = 0u;
                    ctx->rt_w           = new_rt->width  ? new_rt->width  : ctx->rt_w;
                    ctx->rt_h           = new_rt->height ? new_rt->height : ctx->rt_h;
                    ctx->vp_x = 0u; ctx->vp_y = 0u;
                    ctx->vp_w = ctx->rt_w; ctx->vp_h = ctx->rt_h;
                    dx9->scissor_rect.left   = 0;
                    dx9->scissor_rect.top    = 0;
                    dx9->scissor_rect.right  = (LONG)ctx->rt_w;
                    dx9->scissor_rect.bottom = (LONG)ctx->rt_h;
                    dx9->scissor_set         = 0u;
                    ctx->fb_dirty = 1;
                    ctx->vp_dirty = 1;
                    ctx->dirty   |= CTX_DIRTY_BLEND | CTX_DIRTY_RS | CTX_DIRTY_TEX | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
                    dx9->vtx_tex_dirty = 1u;
                } else {
                    dx9->mrt_is_null[0] = 0u;
                    if (new_rt) {
                        /* Preserve currently bound Z-buffer (DX9 SetRenderTarget2 does NOT touch Z!) */
                        ctx_set_render_target(ctx, new_rt, ctx->zs_surf);
                        /* DX9 spec: SetRenderTarget(0, ...) resets viewport & scissor to full RT! */
                        ctx->vp_x = 0u; ctx->vp_y = 0u;
                        ctx->vp_w = ctx->rt_w; ctx->vp_h = ctx->rt_h;
                        dx9->scissor_rect.left   = 0;
                        dx9->scissor_rect.top    = 0;
                        dx9->scissor_rect.right  = (LONG)ctx->rt_w;
                        dx9->scissor_rect.bottom = (LONG)ctx->rt_h;
                        dx9->scissor_set         = 0u;
                        ctx->vp_dirty = 1;
                        ctx->dirty   |= CTX_DIRTY_BLEND | CTX_DIRTY_RS;
                    }
                }
            } else {
                /* MRT slots 1..3 */
                d3d_surf_t *mrt = hdl ? find_surf_by_handle(ctx->dd_lcl, hdl) : NULL;
                if (!mrt) {
                    dx9->mrt_surf[rti]    = NULL;
                    dx9->mrt_res_id[rti]  = 0u;
                    dx9->mrt_surf_h[rti]  = 0u;
                    dx9->mrt_is_null[rti] = 0u;
                    dx9->mrt_bound_mask        &= (uint8_t)~(1u << rti);
                    dx9->mrt_needs_upload_mask &= (uint8_t)~(1u << rti);
                } else {
                    uint32_t mres = 0u, mfmt = 0u, mlv = 0u, mly = 0u;
                    uint32_t msh = dx9_ensure_rt_surface(ctx, mrt, 0, &mres, &mfmt, &mlv, &mly);
                    if (msh) {
                        d3d_surf_t *owner = (mrt->cube_root && mrt->cube_root->used) ? mrt->cube_root
                                            : ((mrt->mip_root && mrt->mip_root->used) ? mrt->mip_root : mrt);
                        ctx_unbind_rtt_from_samplers(ctx, owner);
                        dx9->mrt_surf[rti]     = mrt;
                        dx9->mrt_res_id[rti]   = mres;
                        dx9->mrt_surf_h[rti]   = msh;
                        dx9->mrt_pipe_fmt[rti] = mfmt;
                        dx9->mrt_is_null[rti]  = 0u;
                        dx9->mrt_bound_mask   |= (uint8_t)(1u << rti);
                        if (mrt->cpu_dirty_2d || (owner->tex_dirty && !owner->gpu_dirty && !mrt->gpu_dirty)) {
                            dx9->mrt_needs_upload_mask |= (uint8_t)(1u << rti);
                        } else {
                            dx9->mrt_needs_upload_mask &= (uint8_t)~(1u << rti);
                        }
                    }
                }
                ctx->fb_dirty = 1;
                ctx->dirty   |= CTX_DIRTY_BLEND | CTX_DIRTY_RS | CTX_DIRTY_TEX;
                dx9->vtx_tex_dirty = 1u;
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_SETDEPTHSTENCIL: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETDEPTHSTENCIL);
        const MY_DP2SETDEPTHSTENCIL *ds = (const MY_DP2SETDEPTHSTENCIL *)body;
        if (need > avail) return DDERR_INVALIDPARAMS;
        if (cnt > 0u) {
            DWORD hdl = ds[cnt - 1u].hZBuffer;
            d3d_surf_t *new_zs = hdl ? find_surf_by_handle(ctx->dd_lcl, hdl) : NULL;
            if (new_zs != ctx->zs_surf) {
                uint32_t zs_h = 0u;
                if (new_zs) {
                    if (!ctx->rt_is_rtt && ctx->bb_zs_surf_h &&
                        (!ctx->bb_zs_surf || ctx->bb_zs_surf == new_zs) &&
                        !new_zs->is_zs_res &&
                        (!new_zs->width || (new_zs->width == ctx->bb_w && new_zs->height == ctx->bb_h))) {
                        ctx->bb_zs_surf = new_zs;
                        zs_h            = ctx->bb_zs_surf_h;
                    } else if (ctx->rt_is_rtt && ctx->bb_zs_surf && new_zs == ctx->bb_zs_surf &&
                               !new_zs->is_zs_res && ctx->bb_zs_surf_h &&
                               ctx->rt_w <= ctx->bb_w && ctx->rt_h <= ctx->bb_h) {
                        zs_h = ctx->bb_zs_surf_h;
                    } else {
                        /* Supports Z-buffer larger than RT! */
                        uint32_t zw = (new_zs->width  > ctx->rt_w) ? new_zs->width  : ctx->rt_w;
                        uint32_t zh = (new_zs->height > ctx->rt_h) ? new_zs->height : ctx->rt_h;
                        zs_h = surf_ensure_zs_gpu(ctx, new_zs, zw, zh);
                    }
                }
                ctx->zs_surf          = new_zs;
                ctx->active_zs_surf_h = zs_h;
                ctx->last_zs_lcl      = (new_zs && !new_zs->is_dx8_snap) ? new_zs->surf_lcl : NULL;
                ctx->last_zs_hdl      = new_zs ? new_zs->handle : 0u;
                ctx->cur_zs_smask     = (uint8_t)viogpu_d3d_zs_stencil_mask(ctx);
                ctx->zs_needs_upload  = (new_zs && new_zs->cpu_dirty_2d) ? 1 : 0;
                ctx->fb_dirty         = 1;
                ctx->dirty           |= CTX_DIRTY_DSA;
            }
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_GENERATEMIPSUBLEVELS: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2GENERATEMIPSUBLEVELS);
        const MY_DP2GENERATEMIPSUBLEVELS *gm = (const MY_DP2GENERATEMIPSUBLEVELS *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) {
            d3d_surf_t *s = find_surf_by_handle(ctx->dd_lcl, gm[i].hSurface);
            if (s) viogpu_dx9_generate_mips(ctx, s, gm[i].Filter);
        }
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_CREATEQUERY: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2CREATEQUERY);
        const MY_DP2CREATEQUERY *cq = (const MY_DP2CREATEQUERY *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) dx9_query_create(ctx, cq[i].dwQueryID, cq[i].QueryType);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_DELETEQUERY: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2DELETEQUERY);
        const MY_DP2DELETEQUERY *dq = (const MY_DP2DELETEQUERY *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) dx9_query_delete(ctx, dq[i].dwQueryID);
        *out_consumed = need;
        return D3D_OK;
    }

    case MY_D3DDP2OP_ISSUEQUERY: {
        uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2ISSUEQUERY);
        const MY_DP2ISSUEQUERY *iq = (const MY_DP2ISSUEQUERY *)body;
        WORD i;
        if (need > avail) return DDERR_INVALIDPARAMS;
        for (i = 0u; i < cnt; i++) dx9_query_issue(ctx, iq[i].dwQueryID, iq[i].dwFlags);
        *out_consumed = need;
        return D3D_OK;
    }

    default:
        return D3DERR_COMMAND_UNPARSED;
    }
}

/* ============================================================================
 * DX9 Decoupled Decl + VS Func Pairing, Stream Offsets & Instancing Draw Paths
 * ============================================================================ */
int viogpu_dx9_has_active_decl_or_func(const d3d_ctx_t *ctx) {
    if (!ctx || !ctx->dx9) return 0;
    return (ctx->dx9->cur_vdecl_obj != NULL || ctx->dx9->cur_vsfunc_obj != NULL ||
            ctx->dx9->instanced_stream_mask != 0u || ctx->dx9->indexed_instance_count != 0u ||
            ctx->dx9->stream_off_nonzero_mask != 0u) ? 1 : 0;
}

static uint32_t dx9_ensure_dummy_vbo(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    viogpu_res_info_t rinfo;
    float z4[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    if (dx9->dummy_vbo_res) return dx9->dummy_vbo_res;
    if (!gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                           VIRGL_BIND_VERTEX_BUFFER, 16u, 1u, 0u, 0u, &rinfo)) {
        return 0u;
    }
    dx9->dummy_vbo_res = rinfo.res_id;
    cb_inline_write_tex_box(ctx, dx9->dummy_vbo_res, 0u, 0u, 0u, 0u, 16u, 1u, 1u, 16u, 0u, z4, 16u);
    return dx9->dummy_vbo_res;
}

/* Convert a legacy FVF into temporary MY_D3DVERTEXELEMENT9 array for pairing with DX9 vs_1_1 */
static uint32_t dx9_fvf_to_elems(DWORD fvf, int indexed_en,
                                 MY_D3DVERTEXELEMENT9 out_el[VS8_MAX_ELEMS],
                                 uint32_t out_pfmt[VS8_MAX_ELEMS]) {
    fvf_layout_t L;
    uint32_t n = 0u, t;
    parse_fvf_layout(fvf, indexed_en, &L);

#define ADD_FVF_EL(off, pfmt, typ, usg, uidx) do { \
    if (n < VS8_MAX_ELEMS) { \
        out_el[n].Stream = 0u; out_el[n].Offset = (uint16_t)(off); \
        out_el[n].Type = (uint8_t)(typ); out_el[n].Method = 0u; \
        out_el[n].Usage = (uint8_t)(usg); out_el[n].UsageIndex = (uint8_t)(uidx); \
        out_pfmt[n] = (pfmt); n++; \
    } \
} while (0)

    if (L.n_elems > 0u) {
        ADD_FVF_EL(L.elem_off[L.pos_in], L.elem_fmt[L.pos_in],
                   L.is_rhw ? MY_D3DDECLTYPE_FLOAT4 : MY_D3DDECLTYPE_FLOAT3,
                   L.is_rhw ? MY_D3DDECLUSAGE_POSITIONT : MY_D3DDECLUSAGE_POSITION, 0u);
    }
    if (L.has_beta) {
        ADD_FVF_EL(L.elem_off[L.beta_in], L.elem_fmt[L.beta_in],
                   L.beta_cnt - 1u, MY_D3DDECLUSAGE_BLENDWEIGHT, 0u);
    }
    if (L.has_blend_idx) {
        ADD_FVF_EL(L.elem_off[L.blend_idx_in], L.elem_fmt[L.blend_idx_in],
                   L.blend_idx_is_d3dcolor ? MY_D3DDECLTYPE_D3DCOLOR : MY_D3DDECLTYPE_UBYTE4,
                   MY_D3DDECLUSAGE_BLENDINDICES, 0u);
    }
    if (L.has_normal) {
        ADD_FVF_EL(L.elem_off[L.norm_in], L.elem_fmt[L.norm_in],
                   MY_D3DDECLTYPE_FLOAT3, MY_D3DDECLUSAGE_NORMAL, 0u);
    }
    if (L.has_psize) {
        ADD_FVF_EL(L.elem_off[L.psize_in], L.elem_fmt[L.psize_in],
                   MY_D3DDECLTYPE_FLOAT1, MY_D3DDECLUSAGE_PSIZE, 0u);
    }
    if (L.has_diff) {
        ADD_FVF_EL(L.elem_off[L.diff_in], L.elem_fmt[L.diff_in],
                   MY_D3DDECLTYPE_D3DCOLOR, MY_D3DDECLUSAGE_COLOR, 0u);
    }
    if (L.has_spec) {
        ADD_FVF_EL(L.elem_off[L.spec_in], L.elem_fmt[L.spec_in],
                   MY_D3DDECLTYPE_D3DCOLOR, MY_D3DDECLUSAGE_COLOR, 1u);
    }
    for (t = 0u; t < L.ntex && t < 8u; t++) {
        if (L.uv_nf[t] > 0u) {
            ADD_FVF_EL(L.elem_off[L.uv_in[t]], L.elem_fmt[L.uv_in[t]],
                       L.uv_nf[t] - 1u, MY_D3DDECLUSAGE_TEXCOORD, t);
        }
    }
#undef ADD_FVF_EL
    return n;
}

static __attribute__((noinline)) dx9_ve_pair_t *dx9_create_paired_ve_slow(
    d3d_ctx_t *ctx, DWORD key_decl, DWORD func_hdl, uint32_t inst_sig,
    const MY_D3DVERTEXELEMENT9 *elems, const uint32_t *el_pfmt, uint32_t n_elems,
    dx9_vsfunc_t *func, int instancing_active) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    uint32_t i, best = 0u, best_age = 0u;
    dx9_ve_pair_t *slot;
    uint32_t ve_off[VS8_MAX_ELEMS], ve_div[VS8_MAX_ELEMS], ve_vbi[VS8_MAX_ELEMS], ve_fmt[VS8_MAX_ELEMS];
    uint8_t  ve_src_stream[VS8_MAX_ELEMS];
    uint32_t out_n = 0u;
    int use_1to1 = instancing_active ? 1 : 0;
    int has_missing = 0;
    uint16_t used_st_mask = 0u;

    {
        int found_unb = 0;
        for (i = 0u; i < DX9_VE_PAIR_CACHE_SIZE; i++) {
            if (!dx9->ve_pairs[i].used) { best = i; break; }
            if (dx9->ve_pairs[i].ve_handle != ctx->bound_ve) {
                uint32_t age = dx9->ve_pair_seq - dx9->ve_pairs[i].last_use;
                if (!found_unb || age > best_age) { found_unb = 1; best = i; best_age = age; }
            } else if (!found_unb && i == 0u) {
                best = i;
            }
        }
    }
    slot = &dx9->ve_pairs[best];
    if (dx9->last_ve_pair == slot) dx9->last_ve_pair = NULL;
    if (slot->used) {
        dx9_ve_pair_ht_remove(dx9, best, slot->decl_hdl, slot->func_hdl, slot->inst_sig);
        if (slot->ve_handle) {
            if (ctx->bound_ve == slot->ve_handle) ctx->bound_ve = 0u;
            cb_destroy_object(ctx, VIRGL_OBJECT_VERTEX_ELEMENTS, slot->ve_handle);
        }
    }

    /* Compute stream mask across ALL elements of the declaration so compact dummy_slot never collides! */
    for (i = 0u; i < n_elems; i++) {
        if (elems[i].Stream < VS8_MAX_STREAMS) used_st_mask |= (uint16_t)(1u << elems[i].Stream);
    }
    {
        uint32_t dslot = (used_st_mask == 0u) ? 0u : (32u - (uint32_t)__builtin_clz((uint32_t)used_st_mask));
        if (func) {
            /* Match each shader DCL input k -> matching (Usage, UsageIndex) in vertex declaration */
            out_n = func->num_dcls;
            for (i = 0u; i < out_n; i++) {
                uint8_t want_u = func->dcl_usage[i];
                uint8_t want_i = func->dcl_uindex[i];
                uint32_t j;
                int found = -1;
                for (j = 0u; j < n_elems; j++) {
                    if (elems[j].Usage == want_u && elems[j].UsageIndex == want_i) {
                        found = (int)j;
                        break;
                    }
                }
                /* DX9 compatibility: POSITIONT(9,0) can satisfy POSITION(0,0) */
                if (found < 0 && want_u == MY_D3DDECLUSAGE_POSITION && want_i == 0u) {
                    for (j = 0u; j < n_elems; j++) {
                        if (elems[j].Usage == MY_D3DDECLUSAGE_POSITIONT && elems[j].UsageIndex == 0u) {
                            found = (int)j;
                            break;
                        }
                    }
                }
                if (found >= 0) {
                    uint32_t st = elems[found].Stream;
                    uint32_t div = 0u;
                    if (instancing_active && st > 0u && st < VS8_MAX_STREAMS &&
                        (dx9->stream_freq[st] & MY_D3DSTREAMSOURCE_INSTANCEDATA)) {
                        div = dx9->stream_freq[st] & MY_D3DSTREAMSOURCE_COUNTMASK;
                        if (div == 0u) div = 1u;
                    }
                    ve_off[i]        = elems[found].Offset;
                    ve_div[i]        = div;
                    ve_vbi[i]        = st;
                    ve_fmt[i]        = el_pfmt[found];
                    ve_src_stream[i] = (uint8_t)st;
                } else {
                    /* Missing attribute: read from 16-byte dummy {0,0,0,1} VBO (stride=0) at compact dslot */
                    ve_off[i]        = 0u;
                    ve_div[i]        = 0u;
                    ve_vbi[i]        = (dslot < VS8_MAX_STREAMS) ? dslot : (VS8_MAX_STREAMS - 1u);
                    ve_fmt[i]        = PIPE_FORMAT_R32G32B32A32_FLOAT;
                    ve_src_stream[i] = 0xFFu;
                    has_missing      = 1;
                }
            }
            /* Only fall back to 1:1 VBO binding if stream 15 is occupied and missing attr needs dummy VBO */
            if (has_missing && dslot >= VS8_MAX_STREAMS) {
                use_1to1 = 1;
            }
            if (use_1to1) {
                for (i = 0u; i < out_n; i++) ve_vbi[i] = i;
            }
        } else {
            /* FFP with D3DVERTEXELEMENT9 + instancing */
            out_n = n_elems;
            for (i = 0u; i < out_n; i++) {
                uint32_t st = elems[i].Stream;
                uint32_t div = 0u;
                if (instancing_active && st > 0u && st < VS8_MAX_STREAMS &&
                    (dx9->stream_freq[st] & MY_D3DSTREAMSOURCE_INSTANCEDATA)) {
                    div = dx9->stream_freq[st] & MY_D3DSTREAMSOURCE_COUNTMASK;
                    if (div == 0u) div = 1u;
                }
                ve_off[i]        = elems[i].Offset;
                ve_div[i]        = div;
                ve_vbi[i]        = use_1to1 ? i : st;
                ve_fmt[i]        = el_pfmt[i];
                ve_src_stream[i] = (uint8_t)st;
            }
        }

        slot->used           = 1u;
        slot->decl_hdl       = key_decl;
        slot->func_hdl       = func_hdl;
        slot->inst_sig       = inst_sig;
        slot->num_ve_elems   = (uint8_t)out_n;
        slot->one_to_one_vbo = (uint8_t)(use_1to1 ? 1u : 0u);
        slot->has_missing    = (uint8_t)(has_missing ? 1u : 0u);
        slot->dummy_slot     = (uint8_t)((dslot < VS8_MAX_STREAMS) ? dslot : (VS8_MAX_STREAMS - 1u));
        slot->last_use       = dx9->ve_pair_seq;
        for (i = 0u; i < out_n; i++) slot->elem_stream[i] = ve_src_stream[i];
    }

    slot->ve_handle = ctx->next_handle++;
    cb_ensure(ctx, 2u + out_n * 4u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + out_n * 4u));
    cb_push(ctx, slot->ve_handle);
    for (i = 0u; i < out_n; i++) {
        cb_push(ctx, ve_off[i]);
        cb_push(ctx, ve_div[i]);
        cb_push(ctx, ve_vbi[i]);
        cb_push(ctx, ve_fmt[i]);
    }
    dx9_ve_pair_ht_insert(dx9, best);
    dx9->last_ve_pair = slot;
    return slot;
}

/* Build or fetch cached VirGL VE pairing (vdecl or FVF) x (vsfunc or FFP) x (instancing dividers).
 * O(1) MRU + O(1) 512-entry Knuth-R hash table eliminates 256-slot scans on shader/decl switches! */
static inline dx9_ve_pair_t *dx9_get_paired_ve(d3d_ctx_t *ctx, DWORD decl_hdl,
                                               const MY_D3DVERTEXELEMENT9 *elems,
                                               const uint32_t *el_pfmt, uint32_t n_elems,
                                               dx9_vsfunc_t *func, int instancing_active) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    DWORD key_decl = (!(decl_hdl & 1u) && ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE])
                     ? (decl_hdl | MY_D3DFVF_LASTBETA_UBYTE4) : decl_hdl;
    DWORD func_hdl = func ? func->handle : 0u;
    uint32_t inst_sig = 0u, b, mask = DX9_VE_PAIR_HT_SIZE - 1u;
    dx9_ve_pair_t *mru;

    if (__builtin_expect(instancing_active, 0)) {
        uint32_t divs[VS8_MAX_STREAMS - 1u], i;
        for (i = 1u; i < VS8_MAX_STREAMS; i++) {
            DWORD f = dx9->stream_freq[i];
            if (f & MY_D3DSTREAMSOURCE_INSTANCEDATA) {
                uint32_t d = f & MY_D3DSTREAMSOURCE_COUNTMASK;
                divs[i - 1u] = d ? d : 1u;
            } else {
                divs[i - 1u] = 0u;
            }
        }
        inst_sig = hash_dwords(divs, VS8_MAX_STREAMS - 1u) | 1u;
    }

    mru = dx9->last_ve_pair;
    if (__builtin_expect(mru != NULL && mru->used &&
                         mru->decl_hdl == key_decl && mru->func_hdl == func_hdl &&
                         mru->inst_sig == inst_sig, 1)) {
#ifdef VIOGPU_PROF
        g_dx9_prof.ve_hit++;
#endif
        mru->last_use = ++dx9->ve_pair_seq;
        return mru;
    }

    dx9->ve_pair_seq++;
    b = dx9_ve_pair_hash(key_decl, func_hdl, inst_sig) & mask;
    while (dx9->ve_pair_ht[b] != 0u) {
        dx9_ve_pair_t *p = &dx9->ve_pairs[(uint32_t)dx9->ve_pair_ht[b] - 1u];
        if (p->used && p->decl_hdl == key_decl && p->func_hdl == func_hdl && p->inst_sig == inst_sig) {
#ifdef VIOGPU_PROF
            g_dx9_prof.ve_hit++;
#endif
            p->last_use = dx9->ve_pair_seq;
            dx9->last_ve_pair = p;
            return p;
        }
        b = (b + 1u) & mask;
    }
#ifdef VIOGPU_PROF
    g_dx9_prof.ve_miss++;
#endif
    return dx9_create_paired_ve_slow(ctx, key_decl, func_hdl, inst_sig, elems, el_pfmt, n_elems, func, instancing_active);
}

static void dx9_bind_vbos_for_ve(d3d_ctx_t *ctx, const dx9_ve_pair_t *ve, uint32_t num_slots,
                                 const uint32_t *s_res, const uint32_t *s_stride, const uint32_t *s_off) {
    uint32_t dummy_res = 0u, i;
    if (__builtin_expect(!ve || (!ve->one_to_one_vbo && !ve->has_missing), 1)) {
#ifdef VIOGPU_PROF
        if (num_slots == 1u) g_dx9_prof.vbo_1++; else g_dx9_prof.vbo_m++;
#endif
        if (num_slots == 1u) viogpu_d3d_set_vertex_buffer1(ctx, s_res[0], s_stride[0], s_off[0]);
        else                 ctx_set_vertex_buffers(ctx, num_slots, s_res, s_stride, s_off);
        return;
    }
    if (ve->one_to_one_vbo) {
        /* 1:1 VBO binding matching attrib index i (VirGL 1.1.0 glVertexBindingDivisor workaround!) */
        uint32_t r[VS8_MAX_ELEMS], st[VS8_MAX_ELEMS], of[VS8_MAX_ELEMS];
        uint32_t n = ve->num_ve_elems;
        for (i = 0u; i < n; i++) {
            uint8_t src_s = ve->elem_stream[i];
            if (src_s < VS8_MAX_STREAMS && s_res[src_s] != 0u) {
                r[i]  = s_res[src_s];
                st[i] = s_stride[src_s];
                of[i] = s_off[src_s];
            } else {
                if (!dummy_res) dummy_res = dx9_ensure_dummy_vbo(ctx);
                r[i]  = dummy_res;
                st[i] = 0u;
                of[i] = 0u;
            }
        }
        ctx_set_vertex_buffers(ctx, n, r, st, of);
        return;
    }
    /* Missing attribute -> bind dummy VBO at compact ve->dummy_slot (e.g. slot 1 = 7 DW instead of 49 DW!) */
    {
        uint32_t dslot  = (uint32_t)ve->dummy_slot;
        uint32_t bind_n = (dslot + 1u > num_slots) ? (dslot + 1u) : num_slots;
        uint32_t r[VS8_MAX_STREAMS], st[VS8_MAX_STREAMS], of[VS8_MAX_STREAMS];
#ifdef VIOGPU_PROF
        g_dx9_prof.vbo_miss++;
#endif
        dummy_res = dx9_ensure_dummy_vbo(ctx);
        for (i = 0u; i < bind_n; i++) {
            r[i]  = (i < num_slots) ? s_res[i]    : 0u;
            st[i] = (i < num_slots) ? s_stride[i] : 0u;
            of[i] = (i < num_slots) ? s_off[i]    : 0u;
        }
        r[dslot]  = dummy_res;
        st[dslot] = 0u;
        of[dslot] = 0u;
        ctx_set_vertex_buffers(ctx, bind_n, r, st, of);
    }
}

static dx9_ve_pair_t *dx9_bind_draw_pipeline(d3d_ctx_t *ctx,
                                             const MY_D3DVERTEXELEMENT9 *elems,
                                             const uint32_t *el_pfmt, uint32_t n_elems,
                                             const fvf_layout_t *ff_layout, DWORD decl_hdl,
                                             uint32_t ff_ve_h, dx9_vsfunc_t *func,
                                             uint32_t pipe_prim, int instancing) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    dx9_ve_pair_t *ve_pair = NULL;
    if (func || instancing) {
        ve_pair = dx9_get_paired_ve(ctx, decl_hdl, elems, el_pfmt, n_elems, func, instancing);
    }
    if (func) {
        uint32_t vh = ve_pair ? ve_pair->ve_handle : 0u;
        func->vs8_bridge.ve_handle = vh;
        if (vh) {
            if (ctx->bound_ve != vh) {
                uint32_t *p = cb_alloc(ctx, 2u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u);
                p[1] = vh;
                ctx->bound_ve = vh;
            }
            ctx->dirty &= ~CTX_DIRTY_VE;
        }
        viogpu_d3d_bind_pipeline_ext(ctx, 0u, ff_layout, pipe_prim, &func->vs8_bridge, NULL);
    } else {
        uint32_t vh = (ve_pair && ve_pair->ve_handle) ? ve_pair->ve_handle : ff_ve_h;
        if (!vh && (decl_hdl & 1u)) {
            ve_pair = dx9_get_paired_ve(ctx, decl_hdl, elems, el_pfmt, n_elems, NULL, instancing);
            vh = ve_pair ? ve_pair->ve_handle : 0u;
        }
        if (vh != 0u) {
            dx8_vs_t *fake_decl = &dx9->ff_decl_bridge;
            fake_decl->handle    = decl_hdl;
            fake_decl->ve_handle = vh;
            if (ctx->bound_ve != vh) {
                uint32_t *p = cb_alloc(ctx, 2u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u);
                p[1] = vh;
                ctx->bound_ve = vh;
            }
            ctx->dirty &= ~CTX_DIRTY_VE;
            viogpu_d3d_bind_pipeline_ext(ctx, (decl_hdl & 1u) ? 0u : decl_hdl,
                                         ff_layout, pipe_prim, NULL, fake_decl);
        } else {
            viogpu_d3d_bind_pipeline_ext(ctx, (decl_hdl & 1u) ? 0u : decl_hdl,
                                         ff_layout, pipe_prim, NULL, NULL);
        }
    }
    return ve_pair;
}

static void dx9_draw_one_nonindexed(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                    const MY_D3DVERTEXELEMENT9 *elems, const uint32_t *el_pfmt,
                                    uint32_t n_elems, uint16_t stream_mask,
                                    const uint16_t stream_min_stride[VS8_MAX_STREAMS],
                                    const fvf_layout_t *ff_layout, DWORD decl_hdl,
                                    uint32_t ff_ve_h, dx9_vsfunc_t *func,
                                    uint32_t pipe_prim, uint32_t vstart, uint32_t vcount) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    const uint8_t **s_base = ctx->ds_base;
    uint32_t *s_stride = ctx->ds_stride, *s_bufsz = ctx->ds_bufsz;
    uint32_t *s_res = ctx->ds_res, *s_off = ctx->ds_off;
    uint32_t *s_svb_res = ctx->ds_svb_res, *s_svb_sz = ctx->ds_svb_sz;
    uint32_t *s_blo = ctx->ds_blo, *s_vbytes = ctx->ds_vbytes;
    uint32_t *s_fp = ctx->ds_fp, *s_tgen = ctx->ds_tgen;
    uint32_t s, num_slots, start_vtx = 0u;
    uint64_t dyn_all_need64 = 0ULL, dyn_miss_need64 = 0ULL;
    uint16_t mask, dyn_hit_mask = 0u;
    int all_static_strided = 1;
    dx9_ve_pair_t *ve_pair;

    if (!vcount || !ctx->vb_res_id[ctx->vb_buf_idx]) return;
    if (!ctx->active_rt_res_id && !ctx->active_zs_surf_h && !(dx9->mrt_bound_mask & 0x0Eu)) return;
    if (__builtin_expect(pipe_prim == PIPE_PRIM_POINTS, 0) &&
        ctx_should_skip_point_draw(ctx, pipe_prim, ff_layout, func ? &func->vs8_bridge : NULL)) return;

    if (stream_mask == 0u) stream_mask = 1u;
    mask = stream_mask;
    if (mask == 0u) return;
    num_slots = (mask == 1u) ? 1u : (32u - (uint32_t)__builtin_clz((uint32_t)mask));

    {
        int any_bound = 0;
        uint32_t vb_gen_before = ctx->vb_gen;
        for (s = 0u; s < num_slots; s++) {
            s_base[s] = NULL; s_stride[s] = 0u; s_bufsz[s] = 0u;
            s_res[s] = 0u; s_off[s] = 0u; s_svb_res[s] = 0u; s_svb_sz[s] = 0u;
            s_blo[s] = 0u; s_vbytes[s] = 0u; s_fp[s] = 0u; s_tgen[s] = 0u;
            if (mask & (1u << s)) {
                uint32_t min_b = stream_min_stride[s] ? (uint32_t)stream_min_stride[s] : 16u;
                uint64_t base_off = ctx->streams[s].is_um ? 0ULL : (uint64_t)dx9->stream_offset[s];
                uint64_t boff, vb64, end_b;
                if ((ctx->streams[0].is_um && s > 0u) ||
                    !dx8_resolve_stream(ctx, pd, s, min_b, &s_base[s], &s_stride[s], &s_bufsz[s],
                                        &s_svb_res[s], &s_svb_sz[s], &s_fp[s], &s_tgen[s])) {
                    /* Unbound secondary stream -> bind zero-stride dummy VBO {0,0,0,1} (DX9 spec!) */
                    s_res[s]    = dx9_ensure_dummy_vbo(ctx);
                    s_stride[s] = 0u;
                    s_off[s]    = 0u;
                    continue;
                }
                any_bound = 1;
                if (s_stride[s] == 0u) {
                    boff = base_off;
                    vb64 = (uint64_t)min_b;
                    all_static_strided = 0;
                } else {
                    boff = base_off + (uint64_t)vstart * (uint64_t)s_stride[s];
                    vb64 = (uint64_t)vcount * (uint64_t)s_stride[s];
                }
                end_b = boff + vb64;
                if (end_b > 0x7FFFFFFFULL) return;
                if (s_bufsz[s] > 0u && end_b > (uint64_t)s_bufsz[s]) return;
                s_blo[s]    = (uint32_t)boff;
                s_vbytes[s] = (uint32_t)vb64;
                if (s_svb_res[s] != 0u && end_b <= (uint64_t)s_svb_sz[s]) {
                    s_res[s] = s_svb_res[s];
                    s_off[s] = (uint32_t)boff;
                } else {
                    uint64_t slack = (s_stride[s] > 64u) ? (uint64_t)s_stride[s] : 64ULL;
                    all_static_strided = 0;
                    dyn_all_need64 += vb64 + slack;
                    if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                        uint32_t cached_off = 0u;
                        if (ctx_dyn_vb_cache_find(ctx, s_fp[s], s_tgen[s], s_stride[s],
                                                  s_blo[s], (uint32_t)end_b, &cached_off)) {
                            s_res[s] = ctx->vb_res_id[ctx->vb_buf_idx];
                            s_off[s] = cached_off;
                            dyn_hit_mask |= (uint16_t)(1u << s);
                        }
                    }
                    if (s_res[s] == 0u) dyn_miss_need64 += vb64 + slack;
                }
            }
        }
        if (!any_bound) return;
        if (dyn_hit_mask != 0u && ctx->vb_gen != vb_gen_before) {
            for (s = 0u; s < num_slots; s++) {
                if (dyn_hit_mask & (1u << s)) s_res[s] = 0u;
            }
            dyn_hit_mask    = 0u;
            dyn_miss_need64 = dyn_all_need64;
        }
    }
    if (dyn_all_need64 > (uint64_t)DYN_VB_BYTES) return;
    if (dyn_miss_need64 > 0ULL && ctx->vb_cursor + (uint32_t)dyn_miss_need64 > DYN_VB_BYTES) {
        gpu_drain_and_reset_vb(ctx);
        if (dyn_hit_mask != 0u) {
            for (s = 0u; s < num_slots; s++) {
                if (dyn_hit_mask & (1u << s)) s_res[s] = 0u;
            }
        }
    }
    for (s = 0u; s < num_slots; s++) {
        if ((mask & (1u << s)) && s_res[s] == 0u) {
            uint32_t cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            uint32_t vb_off = (num_slots == 1u && s_stride[s] > 0u)
                              ? d3d_align_up_stride(ctx->vb_cursor, s_stride[s])
                              : ((ctx->vb_cursor + 15u) & ~15u);
            if (s_vbytes[s] > 0u) {
                viogpu_d3d_dyn_vb_write(ctx, vb_off, s_base[s] + s_blo[s], s_vbytes[s]);
                if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    ctx_dyn_vb_cache_put(ctx, s_fp[s], s_tgen[s], s_stride[s],
                                         s_blo[s], s_blo[s] + s_vbytes[s], vb_off);
                }
            }
            s_res[s] = cur_vb;
            s_off[s] = vb_off;
        }
    }

    if (all_static_strided) {
        start_vtx = vstart;
        for (s = 0u; s < num_slots; s++) {
            if ((mask & (1u << s)) && s_base[s] != NULL) {
                s_off[s] = ctx->streams[s].is_um ? 0u : dx9->stream_offset[s];
            }
        }
    } else if (num_slots == 1u && s_stride[0] > 0u && d3d_stride_div_exact(s_off[0], s_stride[0], &start_vtx)) {
        s_off[0] = 0u;
    }

    ve_pair = dx9_bind_draw_pipeline(ctx, elems, el_pfmt, n_elems, ff_layout, decl_hdl, ff_ve_h, func, pipe_prim, 0);
    dx9_bind_vbos_for_ve(ctx, ve_pair, num_slots, s_res, s_stride, s_off);
    {
        uint32_t *p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = start_vtx; p[2] = vcount; p[3] = pipe_prim;
        p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
        p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vcount - 1u; p[12] = 0u;
    }
    viogpu_d3d_record_draw_stats(ctx, pipe_prim, vcount);
#ifdef VIOGPU_PROF
    g_dx9_prof.ni++;
#endif
}

static void dx9_draw_one_indexed(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                 const MY_D3DVERTEXELEMENT9 *elems, const uint32_t *el_pfmt,
                                 uint32_t n_elems, uint16_t stream_mask,
                                 const uint16_t stream_min_stride[VS8_MAX_STREAMS],
                                 const fvf_layout_t *ff_layout, DWORD decl_hdl,
                                 uint32_t ff_ve_h, dx9_vsfunc_t *func,
                                 uint32_t pipe_prim, INT base_vtx,
                                 uint32_t min_idx_hint, uint32_t num_verts_hint,
                                 uint32_t start_idx_bytes, uint32_t icount) {
    d3d_dx9_state_t *dx9 = ctx->dx9;
    d3d_surf_t *ibs;
    uint32_t ib_stride, ib_bytes, min_i = 0xFFFFFFFFu, max_i = 0u, span_i, out_idx_sz, out_ibytes, ib_off, ndw = 0u, k;
    uint32_t sib_res = 0u, sib_sz = 0u, sib_ug = 0u;
    int is_inline = 0, all_static = 1, all_static_strided = 1;
    const uint8_t *ib_base, *ib_ptr;
    void *ib_dst;
    const uint8_t **s_base = ctx->ds_base;
    uint32_t *s_stride = ctx->ds_stride, *s_bufsz = ctx->ds_bufsz;
    uint32_t *s_res = ctx->ds_res, *s_off = ctx->ds_off;
    uint32_t *s_svb_res = ctx->ds_svb_res, *s_svb_sz = ctx->ds_svb_sz;
    uint32_t *s_blo = ctx->ds_blo, *s_vbytes = ctx->ds_vbytes;
    uint32_t *s_fp = ctx->ds_fp, *s_tgen = ctx->ds_tgen;
    uint32_t s, num_slots, dyn_all_need = 0u, dyn_miss_need = 0u;
    uint16_t mask, dyn_hit_mask = 0u;
    uint32_t inst_count = dx9->indexed_instance_count;
    int instancing = (inst_count > 0u && (dx9->instanced_stream_mask != 0u || inst_count > 1u)) ? 1 : 0;
    dx9_ve_pair_t *ve_pair = NULL;

    if (!icount || !ctx->ib_hdl || !ctx->ib_res_id[ctx->ib_buf_idx] || !ctx->vb_res_id[ctx->vb_buf_idx]) return;
    if (!ctx->active_rt_res_id && !ctx->active_zs_surf_h && !(dx9->mrt_bound_mask & 0x0Eu)) return;
    if (__builtin_expect(pipe_prim == PIPE_PRIM_POINTS, 0) &&
        ctx_should_skip_point_draw(ctx, pipe_prim, ff_layout, func ? &func->vs8_bridge : NULL)) return;
    ib_stride = ctx->ib_stride;
    if (ib_stride != 2u && ib_stride != 4u) return;
    ibs = viogpu_d3d_get_ib_surf(ctx, ctx->ib_hdl);
    if (!ibs || !ibs->fp_vidmem) return;
    ib_bytes = ibs->linear_size ? ibs->linear_size : (ibs->pitch ? ibs->pitch : ibs->width);
    if (ib_bytes == 0u || (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride > (uint64_t)ib_bytes) return;

    if (stream_mask == 0u) stream_mask = 1u;
    mask = stream_mask;
    if (mask == 0u) return;
    num_slots = (mask == 1u) ? 1u : (32u - (uint32_t)__builtin_clz((uint32_t)mask));

    ib_base = (const uint8_t *)(uintptr_t)ibs->fp_vidmem;
    ib_ptr  = ib_base + start_idx_bytes;
    ctx_try_get_static_buf_by_fp_cached(ctx, ibs->fp_vidmem, NULL, ib_base, 1,
                                        &ctx->ib_vb_cache, &sib_res, &sib_sz, NULL, &sib_ug);

    /* Resolve streams FIRST so Static VB(s) + Promoted Static IB can skip CPU index scanning & IB copying! */
    {
        int any_bound = 0;
        for (s = 0u; s < num_slots; s++) {
            s_base[s] = NULL; s_stride[s] = 0u; s_bufsz[s] = 0u;
            s_res[s] = 0u; s_off[s] = 0u; s_svb_res[s] = 0u; s_svb_sz[s] = 0u;
            s_blo[s] = 0u; s_vbytes[s] = 0u; s_fp[s] = 0u; s_tgen[s] = 0u;
            if (mask & (1u << s)) {
                uint32_t min_b = stream_min_stride[s] ? (uint32_t)stream_min_stride[s] : 16u;
                if ((ctx->streams[0].is_um && s > 0u) ||
                    !dx8_resolve_stream(ctx, pd, s, min_b, &s_base[s], &s_stride[s], &s_bufsz[s],
                                        &s_svb_res[s], &s_svb_sz[s], &s_fp[s], &s_tgen[s])) {
                    s_res[s]    = dx9_ensure_dummy_vbo(ctx);
                    s_stride[s] = 0u;
                    s_off[s]    = 0u;
                    continue;
                }
                any_bound = 1;
                if (s_svb_res[s] == 0u || (s_bufsz[s] > 0u && s_svb_sz[s] < s_bufsz[s])) {
                    all_static = 0;
                    all_static_strided = 0;
                } else if (s_stride[s] == 0u) {
                    all_static_strided = 0;
                }
            }
        }
        if (!any_bound) return;
    }

    /* [Tier 1] ZERO-SCAN FAST PATH: Static VB(s) + Promoted Static IB + Native DRAW_VBO index_bias!
     * Eliminates CPU index scanning, IB ring copies, mid-frame IB sync flushes, & per-draw SET_VERTEX_BUFFERS! */
    if (__builtin_expect(
            all_static && sib_res != 0u && num_verts_hint > 0u &&
            (base_vtx >= 0 || (int64_t)base_vtx + (int64_t)min_idx_hint >= 0) &&
            (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz, 1)) {
        int bounds_ok = 1;
        int64_t lo_v = (int64_t)base_vtx + (int64_t)min_idx_hint;
        int64_t hi_v = lo_v + (int64_t)num_verts_hint;
        if (lo_v < 0 || hi_v <= lo_v || hi_v > 0x7FFFFFFFLL) {
            bounds_ok = 0;
        } else {
            for (s = 0u; s < num_slots; s++) {
                if ((mask & (1u << s)) && s_base[s] != NULL) {
                    uint32_t min_b = stream_min_stride[s] ? (uint32_t)stream_min_stride[s] : 16u;
                    uint64_t base_off = ctx->streams[s].is_um ? 0ULL : (uint64_t)dx9->stream_offset[s];
                    int is_inst_s = (instancing && s > 0u && (dx9->instanced_stream_mask & (1u << s))) ? 1 : 0;
                    uint64_t hi_b;
                    if (is_inst_s) {
                        uint32_t div = dx9->stream_freq[s] & MY_D3DSTREAMSOURCE_COUNTMASK;
                        uint32_t n_inst_el;
                        if (div == 0u) div = 1u;
                        n_inst_el = (inst_count + div - 1u) / div;
                        hi_b = base_off + (s_stride[s] ? ((uint64_t)n_inst_el * (uint64_t)s_stride[s]) : (uint64_t)min_b);
                    } else if (s_stride[s] == 0u) {
                        hi_b = base_off + (uint64_t)min_b;
                    } else {
                        hi_b = base_off + (uint64_t)hi_v * (uint64_t)s_stride[s];
                    }
                    if (hi_b > (uint64_t)s_svb_sz[s]) { bounds_ok = 0; break; }
                }
            }
        }
        if (bounds_ok) {
            uint32_t *p;
            for (s = 0u; s < num_slots; s++) {
                if ((mask & (1u << s)) && s_base[s] != NULL) {
                    s_res[s] = s_svb_res[s];
                    s_off[s] = ctx->streams[s].is_um ? 0u : dx9->stream_offset[s];
                }
            }
            ve_pair = dx9_bind_draw_pipeline(ctx, elems, el_pfmt, n_elems, ff_layout, decl_hdl,
                                             ff_ve_h, func, pipe_prim, instancing);
            if (__builtin_expect(num_slots == 1u && (!ve_pair || (!ve_pair->one_to_one_vbo && !ve_pair->has_missing)), 1)) {
#ifdef VIOGPU_PROF
                g_dx9_prof.vbo_1++;
#endif
                ctx_set_vertex_buffer1_static(ctx, s_res[0], s_stride[0], s_off[0]);
            } else {
                dx9_bind_vbos_for_ve(ctx, ve_pair, num_slots, s_res, s_stride, s_off);
            }
            ctx_set_index_buffer_static(ctx, sib_res, ib_stride, start_idx_bytes);
            p = cb_alloc(ctx, 13u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
            p[1]  = 0u;
            p[2]  = icount;
            p[3]  = pipe_prim;
            p[4]  = 1u;
            p[5]  = instancing ? inst_count : 0u;
            p[6]  = (uint32_t)(int32_t)base_vtx;
            p[7]  = 0u; p[8] = 0u; p[9] = 0u;
            p[10] = 0u; p[11] = 0xFFFFFFFFu; p[12] = 0u;
            viogpu_d3d_record_draw_stats(ctx, pipe_prim, icount);
#ifdef VIOGPU_PROF
            g_dx9_prof.t1++;
#endif
            return;
        }
    }
#ifdef VIOGPU_PROF
    if (!all_static) g_dx9_prof.m_svb++;
    else if (!sib_res) g_dx9_prof.m_sib++;
    else g_dx9_prof.m_bnd++;
#endif

    viogpu_d3d_scan_ib_minmax(ctx, sib_res, sib_ug, start_idx_bytes, ib_ptr, icount, ib_stride, &min_i, &max_i);
    span_i     = max_i - min_i;
    out_idx_sz = (span_i <= 0xFFFFu) ? 2u : 4u;

    for (s = 0u; s < num_slots; s++) {
        if ((mask & (1u << s)) && s_base[s] != NULL) {
            uint32_t min_b = stream_min_stride[s] ? (uint32_t)stream_min_stride[s] : 16u;
            int64_t base_off = ctx->streams[s].is_um ? 0 : (int64_t)dx9->stream_offset[s];
            int64_t byte_lo, byte_hi;
            int is_inst_s = (instancing && s > 0u && (dx9->instanced_stream_mask & (1u << s))) ? 1 : 0;
            if (is_inst_s) {
                uint32_t div = dx9->stream_freq[s] & MY_D3DSTREAMSOURCE_COUNTMASK;
                uint32_t n_inst_el;
                if (div == 0u) div = 1u;
                n_inst_el = (inst_count + div - 1u) / div;
                byte_lo   = base_off;
                byte_hi   = base_off + (s_stride[s] ? ((int64_t)n_inst_el * (int64_t)s_stride[s]) : (int64_t)min_b);
            } else if (s_stride[s] == 0u) {
                byte_lo = base_off;
                byte_hi = base_off + (int64_t)min_b;
            } else {
                int64_t bv = (int64_t)base_vtx * (int64_t)s_stride[s];
                byte_lo = base_off + bv + (int64_t)min_i * (int64_t)s_stride[s];
                byte_hi = base_off + bv + ((int64_t)max_i + 1) * (int64_t)s_stride[s];
            }
            if (byte_lo < 0 || byte_hi <= byte_lo || byte_hi > 0x7FFFFFFFLL) return;
            if (s_bufsz[s] > 0u && byte_hi > (int64_t)s_bufsz[s]) return;
            s_blo[s]    = (uint32_t)byte_lo;
            s_vbytes[s] = (uint32_t)(byte_hi - byte_lo);
            if (s_svb_res[s] != 0u && byte_hi <= (int64_t)s_svb_sz[s]) {
                s_res[s] = s_svb_res[s];
                s_off[s] = s_blo[s];
            } else {
                uint32_t slack = (s_stride[s] > 64u) ? s_stride[s] : 64u;
                uint32_t need_s;
                if (s_vbytes[s] + slack > DYN_VB_BYTES) return;
                need_s = s_vbytes[s] + slack;
                if (dyn_all_need + need_s > DYN_VB_BYTES) return;
                dyn_all_need += need_s;
                if (!is_inst_s && s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    uint32_t cached_off = 0u;
                    if (ctx_dyn_vb_cache_find(ctx, s_fp[s], s_tgen[s], s_stride[s],
                                              s_blo[s], (uint32_t)byte_hi, &cached_off)) {
                        s_res[s] = ctx->vb_res_id[ctx->vb_buf_idx];
                        s_off[s] = cached_off;
                        dyn_hit_mask |= (uint16_t)(1u << s);
                    }
                }
                if (s_res[s] == 0u) dyn_miss_need += need_s;
            }
        }
    }

    if (dyn_miss_need > 0u && ctx->vb_cursor + dyn_miss_need > DYN_VB_BYTES) {
        gpu_drain_and_reset_vb(ctx);
        if (dyn_hit_mask != 0u) {
            for (s = 0u; s < num_slots; s++) {
                if (dyn_hit_mask & (1u << s)) s_res[s] = 0u;
            }
        }
    }
    for (s = 0u; s < num_slots; s++) {
        if ((mask & (1u << s)) && s_res[s] == 0u) {
            uint32_t cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            uint32_t vb_off = (num_slots == 1u && s_stride[s] > 0u)
                              ? d3d_align_up_stride(ctx->vb_cursor, s_stride[s])
                              : ((ctx->vb_cursor + 15u) & ~15u);
            if (s_vbytes[s] > 0u) {
                viogpu_d3d_dyn_vb_write(ctx, vb_off, s_base[s] + s_blo[s], s_vbytes[s]);
                if (!instancing && s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    ctx_dyn_vb_cache_put(ctx, s_fp[s], s_tgen[s], s_stride[s],
                                         s_blo[s], s_blo[s] + s_vbytes[s], vb_off);
                }
            }
            s_res[s] = cur_vb;
            s_off[s] = vb_off;
        }
    }

    /* [Tier 2 & Tier 3] Single-stream Dynamic VB + Static IB (or Zero-Rebase DynIB) via signed index_bias! */
    if (!instancing && num_slots == 1u && s_stride[0] > 0u && min_i <= 0x7FFFFFFFu) {
        uint32_t s0_vtx = 0u;
        if (d3d_stride_div_exact(s_off[0], s_stride[0], &s0_vtx)) {
            int32_t eff_bias = (int32_t)s0_vtx - (int32_t)min_i;
            if (sib_res != 0u &&
                (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz) {
                uint32_t *p;
                s_off[0] = 0u;
                ve_pair = dx9_bind_draw_pipeline(ctx, elems, el_pfmt, n_elems, ff_layout, decl_hdl,
                                                 ff_ve_h, func, pipe_prim, 0);
                dx9_bind_vbos_for_ve(ctx, ve_pair, 1u, s_res, s_stride, s_off);
                viogpu_d3d_set_index_buffer(ctx, sib_res, ib_stride, start_idx_bytes);
                p = cb_alloc(ctx, 13u);
                p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
                p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
                p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)eff_bias;
                p[7]  = 0u; p[8] = 0u; p[9] = 0u;
                p[10] = min_i; p[11] = max_i; p[12] = 0u;
                viogpu_d3d_record_draw_stats(ctx, pipe_prim, icount);
#ifdef VIOGPU_PROF
                g_dx9_prof.t2++;
#endif
                return;
            }
            if (ib_stride == out_idx_sz) {
                uint32_t *p;
                if ((uint64_t)icount * (uint64_t)ib_stride > (uint64_t)DYN_IB_BYTES) return;
                out_ibytes = icount * ib_stride;
                if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);
                ib_off = ctx->ib_cursor;
                ib_dst = begin_ib_write(ctx, ib_off, out_ibytes, &is_inline, &ndw);
                d3d_memcpy(ib_dst, ib_ptr, out_ibytes);
                end_ib_write(ctx, ib_off, out_ibytes, is_inline, ndw);
                s_off[0] = 0u;
                ve_pair = dx9_bind_draw_pipeline(ctx, elems, el_pfmt, n_elems, ff_layout, decl_hdl,
                                                 ff_ve_h, func, pipe_prim, 0);
                dx9_bind_vbos_for_ve(ctx, ve_pair, 1u, s_res, s_stride, s_off);
                viogpu_d3d_set_index_buffer(ctx, ctx->ib_res_id[ctx->ib_buf_idx], ib_stride, ib_off);
                p = cb_alloc(ctx, 13u);
                p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
                p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
                p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)eff_bias;
                p[7]  = 0u; p[8] = 0u; p[9] = 0u;
                p[10] = min_i; p[11] = max_i; p[12] = 0u;
                viogpu_d3d_record_draw_stats(ctx, pipe_prim, icount);
#ifdef VIOGPU_PROF
                g_dx9_prof.t3++;
#endif
                return;
            }
        }
    }

    if ((uint64_t)icount * (uint64_t)out_idx_sz > (uint64_t)DYN_IB_BYTES) return;
    out_ibytes = icount * out_idx_sz;
    if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);
    ib_off = ctx->ib_cursor;
    ib_dst = begin_ib_write(ctx, ib_off, out_ibytes, &is_inline, &ndw);
    if (out_idx_sz == 2u) {
        uint16_t *dst16 = (uint16_t *)ib_dst;
        if (ib_stride == 2u) {
            const uint16_t *p16 = (const uint16_t *)ib_ptr;
            if (min_i == 0u) d3d_memcpy(dst16, p16, out_ibytes);
            else for (k = 0u; k < icount; k++) dst16[k] = (uint16_t)((uint32_t)p16[k] - min_i);
        } else {
            const uint32_t *p32 = (const uint32_t *)ib_ptr;
            for (k = 0u; k < icount; k++) dst16[k] = (uint16_t)(p32[k] - min_i);
        }
    } else {
        uint32_t *dst32 = (uint32_t *)ib_dst;
        const uint32_t *p32 = (const uint32_t *)ib_ptr;
        if (min_i == 0u) d3d_memcpy(dst32, p32, out_ibytes);
        else for (k = 0u; k < icount; k++) dst32[k] = p32[k] - min_i;
    }
    end_ib_write(ctx, ib_off, out_ibytes, is_inline, ndw);

    {
        int32_t eff_bias = 0;
        uint32_t q = 0u;
        uint32_t *p;
        if (!instancing) {
            if (num_slots == 1u && s_stride[0] > 0u && d3d_stride_div_exact(s_off[0], s_stride[0], &q)) {
                eff_bias = (int32_t)q;
                s_off[0] = 0u;
            } else if (all_static_strided) {
                int64_t bias64 = (int64_t)base_vtx + (int64_t)min_i;
                if (bias64 >= 0 && bias64 <= 0x7FFFFFFFLL) {
                    eff_bias = (int32_t)bias64;
                    for (s = 0u; s < num_slots; s++) {
                        if ((mask & (1u << s)) && s_base[s] != NULL) {
                            s_off[s] = ctx->streams[s].is_um ? 0u : dx9->stream_offset[s];
                        }
                    }
                }
            }
        }
        ve_pair = dx9_bind_draw_pipeline(ctx, elems, el_pfmt, n_elems, ff_layout, decl_hdl,
                                         ff_ve_h, func, pipe_prim, instancing);
        dx9_bind_vbos_for_ve(ctx, ve_pair, num_slots, s_res, s_stride, s_off);
        viogpu_d3d_set_index_buffer(ctx, ctx->ib_res_id[ctx->ib_buf_idx], out_idx_sz, ib_off);
        p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = 0u;
        p[2]  = icount;
        p[3]  = pipe_prim;
        p[4]  = 1u; /* indexed */
        p[5]  = instancing ? inst_count : 0u; /* instance_count (0 -> 1 in VirGL) */
        p[6]  = (uint32_t)eff_bias;
        p[7]  = 0u; p[8] = 0u; p[9] = 0u;
        p[10] = 0u; p[11] = span_i; p[12] = 0u;
        viogpu_d3d_record_draw_stats(ctx, pipe_prim, icount);
#ifdef VIOGPU_PROF
        g_dx9_prof.t4++;
#endif
    }
}

static inline void dx9_ensure_cached_fvf(d3d_dx9_state_t *dx9, DWORD fvf, uint8_t idx_en) {
    if (__builtin_expect(!dx9->cached_fvf_valid || dx9->cached_fvf != fvf ||
                         dx9->cached_fvf_idx_en != idx_en, 0)) {
        dx9->cached_fvf_n_elems = dx9_fvf_to_elems(fvf, (int)idx_en,
                                                   dx9->cached_fvf_elems, dx9->cached_fvf_pfmt);
        parse_fvf_layout(fvf, (int)idx_en, &dx9->cached_fvf_L);
        dx9->cached_fvf_stride  = (uint16_t)fvf_stride(fvf);
        dx9->cached_fvf         = fvf;
        dx9->cached_fvf_idx_en  = idx_en;
        dx9->cached_fvf_valid   = 1u;
    }
}

int viogpu_dx9_try_draw_primitive(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                  const MY_DP2DRAWPRIMITIVE *dp, WORD cnt) {
    d3d_dx9_state_t *dx9;
    dx9_vdecl_t *vd;
    dx9_vsfunc_t *vf;
    uint16_t fvf_min_st[VS8_MAX_STREAMS];
    const MY_D3DVERTEXELEMENT9 *elems;
    const uint32_t *el_pfmt;
    const uint16_t *min_st;
    const fvf_layout_t *L;
    uint32_t n_elems, ff_ve_h = 0u;
    uint16_t smask;
    DWORD decl_hdl;
    WORD i;

    if (!ctx || !ctx->dx9 || !viogpu_dx9_has_active_decl_or_func(ctx)) return 0;
    dx9 = ctx->dx9;
    vd  = dx9->cur_vdecl_obj;
    vf  = dx9->cur_vsfunc_obj;

    if (vd) {
        elems    = vd->elems;
        el_pfmt  = vd->elem_pipe_fmt;
        n_elems  = vd->num_elems;
        smask    = vd->stream_used_mask;
        min_st   = vd->stream_min_stride;
        L        = &vd->ff_layout;
        decl_hdl = vd->handle;
        ff_ve_h  = vd->ff_ve_handle;
    } else {
        DWORD fvf = (dx9->cur_vdecl_hdl && !(dx9->cur_vdecl_hdl & 1u)) ? dx9->cur_vdecl_hdl
                    : ((ctx->cur_vs_hdl && !(ctx->cur_vs_hdl & 1u)) ? ctx->cur_vs_hdl : pd->dwVertexType);
        if (!fvf) return 0;
        dx9_ensure_cached_fvf(dx9, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1u : 0u);
        fvf_min_st[0] = dx9->cached_fvf_stride;
        elems    = dx9->cached_fvf_elems;
        el_pfmt  = dx9->cached_fvf_pfmt;
        n_elems  = dx9->cached_fvf_n_elems;
        smask    = 1u;
        min_st   = fvf_min_st;
        L        = &dx9->cached_fvf_L;
        decl_hdl = fvf;
    }

    if (L->is_rhw) vf = NULL;
    for (i = 0u; i < cnt; i++) {
        uint32_t pipe_prim = 0u, vcount = 0u;
        if (!dx8_prim_to_pipe_vcount_ext(dp[i].primType, dp[i].PrimitiveCount, &pipe_prim, &vcount)) continue;
        dx9_draw_one_nonindexed(ctx, pd, elems, el_pfmt, n_elems, smask, min_st, L,
                                decl_hdl, ff_ve_h, vf, pipe_prim, dp[i].VStart, vcount);
    }
    return 1;
}

int viogpu_dx9_try_draw_indexed_primitive(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                          const MY_DP2DRAWINDEXEDPRIMITIVE *dip, WORD cnt) {
    d3d_dx9_state_t *dx9;
    dx9_vdecl_t *vd;
    dx9_vsfunc_t *vf;
    uint16_t fvf_min_st[VS8_MAX_STREAMS];
    const MY_D3DVERTEXELEMENT9 *elems;
    const uint32_t *el_pfmt;
    const uint16_t *min_st;
    const fvf_layout_t *L;
    uint32_t n_elems, ff_ve_h = 0u;
    uint16_t smask;
    DWORD decl_hdl;
    WORD i;

    if (!ctx || !ctx->dx9 || !viogpu_dx9_has_active_decl_or_func(ctx)) return 0;
    dx9 = ctx->dx9;
    vd  = dx9->cur_vdecl_obj;
    vf  = dx9->cur_vsfunc_obj;

    if (vd) {
        elems    = vd->elems;
        el_pfmt  = vd->elem_pipe_fmt;
        n_elems  = vd->num_elems;
        smask    = vd->stream_used_mask;
        min_st   = vd->stream_min_stride;
        L        = &vd->ff_layout;
        decl_hdl = vd->handle;
        ff_ve_h  = vd->ff_ve_handle;
    } else {
        DWORD fvf = (dx9->cur_vdecl_hdl && !(dx9->cur_vdecl_hdl & 1u)) ? dx9->cur_vdecl_hdl
                    : ((ctx->cur_vs_hdl && !(ctx->cur_vs_hdl & 1u)) ? ctx->cur_vs_hdl : pd->dwVertexType);
        if (!fvf) return 0;
        dx9_ensure_cached_fvf(dx9, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1u : 0u);
        fvf_min_st[0] = dx9->cached_fvf_stride;
        elems    = dx9->cached_fvf_elems;
        el_pfmt  = dx9->cached_fvf_pfmt;
        n_elems  = dx9->cached_fvf_n_elems;
        smask    = 1u;
        min_st   = fvf_min_st;
        L        = &dx9->cached_fvf_L;
        decl_hdl = fvf;
    }

    if (L->is_rhw) vf = NULL;
    for (i = 0u; i < cnt; i++) {
        uint32_t pipe_prim = 0u, icount = 0u;
        uint64_t sib64;
        if (!dx8_prim_to_pipe_vcount_ext(dip[i].primType, dip[i].PrimitiveCount, &pipe_prim, &icount)) continue;
        sib64 = (uint64_t)dip[i].StartIndex * (uint64_t)ctx->ib_stride;
        if (sib64 > 0xFFFFFFFFULL) continue;
        dx9_draw_one_indexed(ctx, pd, elems, el_pfmt, n_elems, smask, min_st, L,
                             decl_hdl, ff_ve_h, vf, pipe_prim, dip[i].BaseVertexIndex,
                             dip[i].MinIndex, dip[i].NumVertices,
                             (uint32_t)sib64, icount);
    }
    return 1;
}

/* ============================================================================
 * DX9 StateBlock Extension Hooks
 * ============================================================================ */
static dx9_sb_ext_t *dx9_get_sb_ext(d3d_ctx_t *ctx, uint32_t sb_idx, int alloc) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    if (!dx9 || sb_idx >= MAX_STATEBLOCKS) return NULL;
    if (!dx9->sb_ext) {
        if (!alloc) return NULL;
        dx9->sb_ext = (dx9_sb_ext_t *)VirtualAlloc(NULL, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS,
                                                   MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!dx9->sb_ext) return NULL;
        d3d_zero(dx9->sb_ext, sizeof(dx9_sb_ext_t) * MAX_STATEBLOCKS);
    }
    return &dx9->sb_ext[sb_idx];
}

void viogpu_dx9_sb_init(d3d_ctx_t *ctx, uint32_t sb_idx) {
    dx9_sb_ext_t *se = dx9_get_sb_ext(ctx, sb_idx, 0);
    if (se) d3d_zero(se, sizeof(*se));
}

void viogpu_dx9_sb_create_typed(d3d_ctx_t *ctx, uint32_t sb_idx, D3DSTATEBLOCKTYPE sbType) {
    dx9_sb_ext_t *se = dx9_get_sb_ext(ctx, sb_idx, 1);
    uint32_t i;
    if (!se) return;
    d3d_zero(se, sizeof(*se));
    if (sbType == D3DSBT_ALL) {
        se->has_vdecl        = 1;
        se->has_vsfunc       = 1;
        se->has_scissor      = 1;
        se->tss_const_mask   = 0xFFu;
        se->srgb_tex_mask    = 0xFFFFu;
        se->vs_consti_mask   = 0xFFFFu;
        se->vs_constb_mask   = 0xFFFFu;
        se->ps_consti_mask   = 0xFFFFu;
        se->ps_constb_mask   = 0xFFFFu;
        se->stream_off_mask  = 0u;
        se->stream_freq_mask = 0xFFFFu;
        for (i = 0u; i < 8u; i++) se->vs_constf_mask[i] = 0xFFFFFFFFu;
        for (i = 0u; i < 7u; i++) se->ps_constf_mask[i] = 0xFFFFFFFFu;
        for (i = 0u; i < 8u; i++) se->ext_tss_mask[i]   = 0x1FFFEFFEu;
        for (i = 0u; i < 4u; i++) se->vtx_samp_mask[i]  = 0x1FFFEFFEu;
        se->vtx_srgb_mask = 0x0Fu;
    } else if (sbType == D3DSBT_PIXELSTATE) {
        se->tss_const_mask  = 0xFFu;
        se->srgb_tex_mask   = 0xFFFFu;
        se->ps_consti_mask  = 0xFFFFu;
        se->ps_constb_mask  = 0xFFFFu;
        for (i = 0u; i < 7u; i++) se->ps_constf_mask[i] = 0xFFFFFFFFu;
        for (i = 0u; i < 8u; i++) se->ext_tss_mask[i]   = 0x1FFFEFFEu;
    } else if (sbType == D3DSBT_VERTEXSTATE) {
        se->has_vdecl        = 1;
        se->has_vsfunc       = 1;
        se->vs_consti_mask   = 0xFFFFu;
        se->vs_constb_mask   = 0xFFFFu;
        se->stream_freq_mask = 0xFFFFu;
        for (i = 0u; i < 8u; i++) se->vs_constf_mask[i] = 0xFFFFFFFFu;
        for (i = 0u; i < 4u; i++) se->vtx_samp_mask[i]  = 0x1FFFEFFEu;
        se->vtx_srgb_mask = 0x0Fu;
    }
    viogpu_dx9_sb_capture(ctx, sb_idx);
}

void viogpu_dx9_sb_capture(d3d_ctx_t *ctx, uint32_t sb_idx) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    dx9_sb_ext_t *se = dx9_get_sb_ext(ctx, sb_idx, 0);
    uint32_t i, st;
    if (!dx9 || !se) return;

    if (se->has_vdecl)   se->vdecl_hdl    = dx9->cur_vdecl_hdl;
    if (se->has_vsfunc)  se->vsfunc_hdl   = dx9->cur_vsfunc_hdl;
    if (se->has_scissor) {
        se->scissor_rect = dx9->scissor_rect;
        se->scissor_set  = dx9->scissor_set;
    }
    for (i = 0u; i < VS8_MAX_STREAMS; i++) {
        if (se->stream_off_mask  & (1u << i)) se->stream_offset[i] = dx9->stream_offset[i];
        if (se->stream_freq_mask & (1u << i)) se->stream_freq[i]   = dx9->stream_freq[i];
    }
    for (i = 0u; i < MAX_TEX_STAGES; i++) {
        if (se->tss_const_mask & (1u << i)) se->tss_const[i] = dx9->tss_const[i];
    }
    for (i = 0u; i < 16u; i++) {
        if (se->srgb_tex_mask & (1u << i)) se->srgb_tex[i] = dx9->srgb_tex[i];
    }
    for (i = 0u; i < DX9_MAX_CONSTI; i++) {
        if (se->vs_consti_mask & (1u << i)) d3d_memcpy(se->vs_consti[i], dx9->vs_consti[i], 16u);
        if (se->ps_consti_mask & (1u << i)) d3d_memcpy(se->ps_consti[i], dx9->ps_consti[i], 16u);
    }
    for (i = 0u; i < DX9_MAX_CONSTB; i++) {
        if (se->vs_constb_mask & (1u << i)) se->vs_constb[i] = dx9->vs_constb[i];
        if (se->ps_constb_mask & (1u << i)) se->ps_constb[i] = dx9->ps_constb[i];
    }
    for (i = 0u; i < DX9_MAX_VS_CONSTF; i++) {
        if (se->vs_constf_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(se->vs_constf[i], dx9->vs_constf[i], 16u);
        }
    }
    for (i = 0u; i < DX9_MAX_PS_CONSTF; i++) {
        if (se->ps_constf_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(se->ps_constf[i], dx9->ps_constf[i], 16u);
        }
    }
    for (i = 0u; i < 8u; i++) {
        uint32_t m = se->ext_tss_mask[i];
        if (!m) continue;
        for (st = 0u; st < 32u; st++) {
            if (m & (1u << st)) se->ext_tss[i][st] = dx9->ext_tss[i][st];
        }
    }
    for (i = 0u; i < 4u; i++) {
        uint32_t m = se->vtx_samp_mask[i];
        if (se->vtx_srgb_mask & (1u << i)) se->vtx_srgb[i] = dx9->vtx_srgb[i];
        if (!m) continue;
        for (st = 0u; st < 32u; st++) {
            if (m & (1u << st)) se->vtx_samp[i][st] = dx9->vtx_samp[i][st];
        }
    }
}

void viogpu_dx9_sb_execute(d3d_ctx_t *ctx, uint32_t sb_idx) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    dx9_sb_ext_t *se = dx9_get_sb_ext(ctx, sb_idx, 0);
    uint32_t i, st;
    if (!dx9 || !se) return;

    if (se->has_vdecl) {
        dx9->cur_vdecl_hdl = se->vdecl_hdl;
        dx9->cur_vdecl_obj = (se->vdecl_hdl & 1u) ? dx9_vdecl_find(dx9, se->vdecl_hdl) : NULL;
        if (se->vdecl_hdl & 1u) {
            ctx->cur_vs_hdl = 0u;
            ctx->cur_vs_obj = NULL;
        }
        ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
    }
    if (se->has_vsfunc) {
        dx9->cur_vsfunc_hdl = se->vsfunc_hdl;
        dx9->cur_vsfunc_obj = se->vsfunc_hdl ? dx9_vsfunc_find(dx9, se->vsfunc_hdl) : NULL;
        ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG | CTX_DIRTY_RS;
    }
    if ((se->has_vdecl || se->has_vsfunc) && !(dx9->cur_vdecl_hdl & 1u) && !dx9->cur_vsfunc_obj) {
        ctx->cur_vs_hdl = dx9->cur_vdecl_hdl;
        ctx->cur_vs_obj = NULL;
    }
    if (se->has_scissor) {
        dx9->scissor_rect = se->scissor_rect;
        dx9->scissor_set  = se->scissor_set;
        ctx->vp_dirty     = 1;
    }
    for (i = 0u; i < VS8_MAX_STREAMS; i++) {
        if (se->stream_off_mask & (1u << i)) {
            dx9->stream_offset[i] = se->stream_offset[i];
            if (se->stream_offset[i] != 0u) dx9->stream_off_nonzero_mask |=  (uint16_t)(1u << i);
            else                            dx9->stream_off_nonzero_mask &= (uint16_t)~(1u << i);
        }
        if (se->stream_freq_mask & (1u << i)) {
            DWORD div = se->stream_freq[i];
            dx9->stream_freq[i] = div;
            if (i == 0u) {
                dx9->indexed_instance_count = (div & MY_D3DSTREAMSOURCE_INDEXEDDATA)
                                              ? (div & MY_D3DSTREAMSOURCE_COUNTMASK) : 0u;
            } else {
                if (div & MY_D3DSTREAMSOURCE_INSTANCEDATA) dx9->instanced_stream_mask |= (uint16_t)(1u << i);
                else                                       dx9->instanced_stream_mask &= (uint16_t)~(1u << i);
            }
            ctx->dirty |= CTX_DIRTY_VE;
        }
    }
    for (i = 0u; i < MAX_TEX_STAGES; i++) {
        if (se->tss_const_mask & (1u << i)) {
            dx9->tss_const[i]    = se->tss_const[i];
            dx9->tss_const_dirty = 1u;
            ctx->dirty          |= CTX_DIRTY_FFP_FS;
        }
    }
    for (i = 0u; i < 16u; i++) {
        if (se->srgb_tex_mask & (1u << i)) {
            dx9->srgb_tex[i] = se->srgb_tex[i];
            ctx->dirty      |= CTX_DIRTY_TEX;
        }
    }
    for (i = 0u; i < DX9_MAX_CONSTI; i++) {
        if (se->vs_consti_mask & (1u << i)) {
            d3d_memcpy(dx9->vs_consti[i], se->vs_consti[i], 16u);
            dx9->vs_constib_dirty |= 1u;
            ctx->dirty            |= CTX_DIRTY_VS_PROG_CONST;
        }
        if (se->ps_consti_mask & (1u << i)) {
            d3d_memcpy(dx9->ps_consti[i], se->ps_consti[i], 16u);
            dx9->ps_constib_dirty |= 1u;
            ctx->dirty            |= CTX_DIRTY_PS_PROG;
        }
    }
    for (i = 0u; i < DX9_MAX_CONSTB; i++) {
        if (se->vs_constb_mask & (1u << i)) {
            dx9->vs_constb[i]      = se->vs_constb[i];
            dx9->vs_constib_dirty |= 2u;
            ctx->dirty            |= CTX_DIRTY_VS_PROG_CONST;
        }
        if (se->ps_constb_mask & (1u << i)) {
            dx9->ps_constb[i]      = se->ps_constb[i];
            dx9->ps_constib_dirty |= 2u;
            ctx->dirty            |= CTX_DIRTY_PS_PROG;
        }
    }
    for (i = 0u; i < DX9_MAX_VS_CONSTF; i++) {
        if (se->vs_constf_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(dx9->vs_constf[i], se->vs_constf[i], 16u);
            if (i < VS8_MAX_CONSTS) {
                d3d_memcpy(ctx->vs8_consts[i], se->vs_constf[i], 16u);
                ctx->vs8_consts_dirty = 1;
                if (i < (uint32_t)ctx->vs8_dirty_min) ctx->vs8_dirty_min = (uint16_t)i;
            }
            dx9->vs_constf_dirty = 1u;
            if (i < (uint32_t)dx9->vs_constf_dirty_min) dx9->vs_constf_dirty_min = (uint16_t)i;
            ctx->dirty          |= CTX_DIRTY_VS_PROG_CONST;
        }
    }
    for (i = 0u; i < DX9_MAX_PS_CONSTF; i++) {
        if (se->ps_constf_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(dx9->ps_constf[i], se->ps_constf[i], 16u);
            if (i < 8u) {
                d3d_memcpy(ctx->ps8_consts[i], se->ps_constf[i], 16u);
                ctx->ps8_consts_dirty = 1;
            }
            dx9->ps_constf_dirty = 1u;
            if (i < (uint32_t)dx9->ps_constf_dirty_min) dx9->ps_constf_dirty_min = (uint16_t)i;
            ctx->dirty          |= CTX_DIRTY_PS_PROG;
        }
    }
    for (i = 0u; i < 8u; i++) {
        uint32_t m = se->ext_tss_mask[i];
        if (!m) continue;
        for (st = 0u; st < 32u; st++) {
            if (m & (1u << st)) {
                dx9->ext_tss[i][st] = se->ext_tss[i][st];
                if (st == D3DTSS_TEXTUREMAP) ctx->dirty |= CTX_DIRTY_TEX;
                else {
                    dx9->ext_samp_dirty_mask |= (uint8_t)(1u << i);
                    ctx->dirty |= CTX_DIRTY_SAMP;
                }
            }
        }
    }
    for (i = 0u; i < 4u; i++) {
        uint32_t m = se->vtx_samp_mask[i];
        if (se->vtx_srgb_mask & (1u << i)) {
            dx9->vtx_srgb[i]   = se->vtx_srgb[i];
            dx9->vtx_tex_dirty = 1u;
        }
        if (!m) continue;
        for (st = 0u; st < 32u; st++) {
            if (m & (1u << st)) {
                dx9->vtx_samp[i][st] = se->vtx_samp[i][st];
                if (st == D3DTSS_TEXTUREMAP) dx9->vtx_tex_dirty = 1u;
                else dx9->vtx_samp_dirty_mask |= (uint8_t)(1u << i);
            }
        }
    }
}

void viogpu_dx9_sb_record_stream_off0(d3d_ctx_t *ctx, uint32_t stream) {
    dx9_sb_ext_t *se;
    if (!ctx || !ctx->dx9 || !ctx->rec_sb || stream >= VS8_MAX_STREAMS) return;
    se = dx9_ensure_sb_ext(ctx);
    if (se) {
        se->stream_off_mask |= (uint16_t)(1u << stream);
        se->stream_offset[stream] = 0u;
    }
}

/* ============================================================================
 * DX9 Shader Model 2.0 / 3.0 Runtime Constant Sync & Pixel Shader Binding
 * ============================================================================ */
void viogpu_dx9_set_vs_constf(d3d_ctx_t *ctx, uint32_t reg, uint32_t count, const float *vals) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t ncpy, k;
    if (!dx9 || !vals || count == 0u || reg >= DX9_MAX_VS_CONSTF) return;
    ncpy = count;
    if (ncpy > DX9_MAX_VS_CONSTF - reg) ncpy = DX9_MAX_VS_CONSTF - reg;

    if (ctx->rec_sb) {
        dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
        if (se) {
            d3d_memcpy(se->vs_constf[reg], vals, ncpy * 16u);
            for (k = 0u; k < ncpy; k++) {
                uint32_t r = reg + k;
                se->vs_constf_mask[r >> 5] |= (1u << (r & 31u));
            }
        }
        return;
    }
    if (ctx->rec_sb_failed) return;
    {
        uint32_t diff_i = d3d_memdiff_vec4(dx9->vs_constf[reg], vals, ncpy);
        if (diff_i < ncpy) {
            uint32_t dst_r = reg + diff_i;
            uint32_t rem_c = ncpy - diff_i;
            const float *src_v = vals + (diff_i << 2);
            d3d_memcpy(dx9->vs_constf[dst_r], src_v, rem_c * 16u);
            dx9->vs_constf_dirty = 1u;
            if (dst_r < (uint32_t)dx9->vs_constf_dirty_min) dx9->vs_constf_dirty_min = (uint16_t)dst_r;
            if (dst_r < VS8_MAX_CONSTS) {
                uint32_t n8 = (dst_r + rem_c > VS8_MAX_CONSTS) ? (VS8_MAX_CONSTS - dst_r) : rem_c;
                d3d_memcpy(ctx->vs8_consts[dst_r], src_v, n8 * 16u);
                ctx->vs8_consts_dirty = 1;
                if (dst_r < (uint32_t)ctx->vs8_dirty_min) ctx->vs8_dirty_min = (uint16_t)dst_r;
            }
            ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
        }
    }
}

void viogpu_dx9_set_ps_constf(d3d_ctx_t *ctx, uint32_t reg, uint32_t count, const float *vals) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t ncpy, k;
    if (!dx9 || !vals || count == 0u || reg >= DX9_MAX_PS_CONSTF) return;
    ncpy = count;
    if (ncpy > DX9_MAX_PS_CONSTF - reg) ncpy = DX9_MAX_PS_CONSTF - reg;

    if (ctx->rec_sb) {
        dx9_sb_ext_t *se = dx9_ensure_sb_ext(ctx);
        if (se) {
            d3d_memcpy(se->ps_constf[reg], vals, ncpy * 16u);
            for (k = 0u; k < ncpy; k++) {
                uint32_t r = reg + k;
                se->ps_constf_mask[r >> 5] |= (1u << (r & 31u));
            }
        }
        return;
    }
    if (ctx->rec_sb_failed) return;
    {
        uint32_t diff_i = d3d_memdiff_vec4(dx9->ps_constf[reg], vals, ncpy);
        if (diff_i < ncpy) {
            uint32_t dst_r = reg + diff_i;
            uint32_t rem_c = ncpy - diff_i;
            const float *src_v = vals + (diff_i << 2);
            d3d_memcpy(dx9->ps_constf[dst_r], src_v, rem_c * 16u);
            dx9->ps_constf_dirty = 1u;
            if (dst_r < (uint32_t)dx9->ps_constf_dirty_min) dx9->ps_constf_dirty_min = (uint16_t)dst_r;
            if (dst_r < 8u) {
                uint32_t n8 = (dst_r + rem_c > 8u) ? (8u - dst_r) : rem_c;
                d3d_memcpy(ctx->ps8_consts[dst_r], src_v, n8 * 16u);
                ctx->ps8_consts_dirty = 1;
                ctx->dirty           |= CTX_DIRTY_PS_PROG_CONST;
            } else if (ctx->cur_ps_obj && ctx->cur_ps_obj->is_sm2) {
                ctx->dirty           |= CTX_DIRTY_PS_PROG_CONST;
            }
        }
    }
}

static void dx9_stream_ubo(d3d_ctx_t *ctx, uint32_t shader_type,
                           const void *src, uint32_t need_bytes,
                           const vs9_def_consts_t *vs_defs, uint32_t max_c,
                           uint32_t *out_res, uint32_t *out_off) {
    uint8_t idx = ctx->ubo_buf_idx;
    uint32_t cur_ubo = ctx->ubo_res_id[idx];
    uint32_t ubo_off;
    uint32_t *p;
    if (!cur_ubo || need_bytes == 0u) { *out_res = 0u; *out_off = 0u; return; }

    ubo_off = (ctx->ubo_cursor + 255u) & ~255u;
    if (ubo_off + need_bytes > DYN_UBO_BYTES) {
        gpu_drain_and_reset_ubo(ctx);
        idx     = ctx->ubo_buf_idx;
        cur_ubo = ctx->ubo_res_id[idx];
        ubo_off = 0u;
    }
    if (__builtin_expect(ctx->ubo_backing[idx] != NULL, 1)) {
        uint8_t *dst = ctx->ubo_backing[idx] + ubo_off;
        d3d_memcpy(dst, src, need_bytes);
        if (vs_defs) {
            uint32_t r;
            for (r = 0u; r < max_c; r++) {
                if (vs_defs->f_mask[r >> 5] & (1u << (r & 31u))) {
                    d3d_memcpy(dst + r * 16u, vs_defs->f_vals[r], 16u);
                }
            }
        }
        ctx->ubo_cursor          = ubo_off + need_bytes;
        ctx->ubo_slot_epoch[idx] = ctx->pres_epoch;
    } else {
        uint32_t ndw = need_bytes >> 2;
        uint32_t *iw = cb_alloc(ctx, 12u + ndw);
        uint8_t *dst = (uint8_t *)(iw + 12u);
        iw[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw);
        iw[1]  = cur_ubo; iw[2] = 0u; iw[3] = 0u;
        iw[4]  = need_bytes; iw[5] = 0u;
        iw[6]  = ubo_off; iw[7] = 0u; iw[8] = 0u;
        iw[9]  = need_bytes; iw[10] = 1u; iw[11] = 1u;
        d3d_memcpy(dst, src, need_bytes);
        if (vs_defs) {
            uint32_t r;
            for (r = 0u; r < max_c; r++) {
                if (vs_defs->f_mask[r >> 5] & (1u << (r & 31u))) {
                    d3d_memcpy(dst + r * 16u, vs_defs->f_vals[r], 16u);
                }
            }
        }
        ctx->ubo_cursor          = ubo_off + need_bytes;
        ctx->ubo_slot_epoch[idx] = ctx->pres_epoch;
    }

    p = cb_alloc(ctx, 6u);
    p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_UNIFORM_BUFFER, 0u, 5u);
    p[1] = shader_type;
    p[2] = 1u;
    p[3] = ubo_off;
    p[4] = need_bytes;
    p[5] = cur_ubo;
#ifdef VIOGPU_PROF
    if (shader_type == PIPE_SHADER_VERTEX) g_dx9_prof.ubo_vs++;
    else g_dx9_prof.ubo_ps++;
#endif
    *out_res = cur_ubo;
    *out_off = ubo_off;
}

void viogpu_dx9_sync_ps9_consts(d3d_ctx_t *ctx) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t max_c;
    if (!dx9) return;
    max_c = (uint32_t)dx9->last_ps9_max_constf;
    if (max_c > DX9_MAX_PS_CONSTF) max_c = DX9_MAX_PS_CONSTF;
    if (max_c > 0u) {
        uint32_t need_bytes = max_c * 16u;
        int dirty_in_range = (dx9->ps_constf_dirty && (uint32_t)dx9->ps_constf_dirty_min < max_c) ? 1 : 0;
        if (dirty_in_range || !dx9->bound_ps_ubo_res ||
            need_bytes > dx9->bound_ps_ubo_len) {
            uint32_t ures = 0u, uoff = 0u;
            dx9_stream_ubo(ctx, PIPE_SHADER_FRAGMENT, dx9->ps_constf, need_bytes,
                           NULL, 0u, &ures, &uoff);
            if (ures) {
                dx9->bound_ps_ubo_res    = ures;
                dx9->bound_ps_ubo_off    = uoff;
                dx9->bound_ps_ubo_len    = need_bytes;
                dx9->ps_constf_dirty     = 0u;
                dx9->ps_constf_dirty_min = 0xFFFFu;
            }
        }
    }
}

void viogpu_dx9_sync_vs9_consts(d3d_ctx_t *ctx, dx9_vsfunc_t *vf, int force_const0,
                                uint32_t pmin_u, uint32_t pmax_u) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t vw, vh, n0, max_c, need_bytes;
    uint8_t c0_flags;
    int need_c0, cur_has_defs;
    if (!dx9 || !vf || !vf->is_vs9) return;

    vw       = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
    vh       = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
    n0       = vf->info9.const0_vec4_count ? (uint32_t)vf->info9.const0_vec4_count : 1u;
    c0_flags = (uint8_t)((vf->info9.uses_int_consts ? 1u : 0u) |
                         (vf->info9.uses_bool_consts ? 2u : 0u));

    need_c0 = (force_const0 || ctx->vs_const_mode != 101 ||
               dx9->last_vs9_const0_n < (uint8_t)n0 ||
               dx9->last_vs9_c0_flags != c0_flags ||
               vw != ctx->last_vs8_vw || vh != ctx->last_vs8_vh ||
               pmin_u != ctx->last_vs8_pmin || pmax_u != ctx->last_vs8_pmax ||
               ((dx9->vs_constib_dirty & c0_flags) != 0u)) ? 1 : 0;

    if (need_c0) {
        uint32_t ndw = n0 * 4u, r;
        cb_ensure(ctx, 3u + ndw);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + ndw));
        cb_push(ctx, PIPE_SHADER_VERTEX);
        cb_push(ctx, 0u);
        /* Slot 0: { +1/vw, -1/vh, pt_min, pt_max } */
        cb_push(ctx, f2u(ctx->vp_inv_w));
        cb_push(ctx, f2u(ctx->vp_neg_inv_h));
        cb_push(ctx, pmin_u);
        cb_push(ctx, pmax_u);
        if (vf->info9.uses_int_consts) {
            for (r = 0u; r < DX9_MAX_CONSTI; r++) {
                cb_push(ctx, f2u((float)dx9->vs_consti[r][0]));
                cb_push(ctx, f2u((float)dx9->vs_consti[r][1]));
                cb_push(ctx, f2u((float)dx9->vs_consti[r][2]));
                cb_push(ctx, f2u((float)dx9->vs_consti[r][3]));
            }
            dx9->vs_constib_dirty &= (uint8_t)~1u;
        }
        if (vf->info9.uses_bool_consts) {
            for (r = 0u; r < DX9_MAX_CONSTB; r += 4u) {
                cb_push(ctx, dx9->vs_constb[r + 0u] ? f2u(1.0f) : 0u);
                cb_push(ctx, dx9->vs_constb[r + 1u] ? f2u(1.0f) : 0u);
                cb_push(ctx, dx9->vs_constb[r + 2u] ? f2u(1.0f) : 0u);
                cb_push(ctx, dx9->vs_constb[r + 3u] ? f2u(1.0f) : 0u);
            }
            dx9->vs_constib_dirty &= (uint8_t)~2u;
        }
        ctx->vs_const_mode       = 101;
        ctx->vs_const_uploaded_n = n0;
        dx9->last_vs9_const0_n   = (uint8_t)n0;
        dx9->last_vs9_c0_flags   = c0_flags;
        ctx->last_vs8_vw         = vw;
        ctx->last_vs8_vh         = vh;
        ctx->last_vs8_pmin       = pmin_u;
        ctx->last_vs8_pmax       = pmax_u;
        ctx->last_vs8_aux_slot   = 0u;
    }

    max_c = (uint32_t)vf->info9.max_constf_used;
    if (max_c == 0u) return;
    if (max_c > DX9_MAX_VS_CONSTF) max_c = DX9_MAX_VS_CONSTF;
    need_bytes   = max_c * 16u;
    cur_has_defs = (vf->def_consts9 != NULL) ? 1 : 0;

    {
        int dirty_in_range = (dx9->vs_constf_dirty && (uint32_t)dx9->vs_constf_dirty_min < max_c) ? 1 : 0;
        if (dirty_in_range || !ctx->bound_ubo_res ||
            ctx->bound_ubo_owner != 3u ||
            need_bytes > ctx->bound_ubo_len ||
            (cur_has_defs && dx9->last_vs9_def_obj != vf) ||
            (!cur_has_defs && dx9->last_vs9_had_defs)) {
            uint32_t ures = 0u, uoff = 0u;
            dx9_stream_ubo(ctx, PIPE_SHADER_VERTEX, dx9->vs_constf, need_bytes,
                           vf->def_consts9, max_c, &ures, &uoff);
            if (ures) {
                ctx->bound_ubo_res       = ures;
                ctx->bound_ubo_off       = uoff;
                ctx->bound_ubo_len       = need_bytes;
                ctx->bound_ubo_owner     = 3u;
                dx9->vs_constf_dirty     = 0u;
                dx9->vs_constf_dirty_min = 0xFFFFu;
                dx9->last_vs9_had_defs   = (uint8_t)cur_has_defs;
                dx9->last_vs9_def_obj    = cur_has_defs ? vf : NULL;
            }
        }
    }
}

/* SM 3.0 Vertex Texture Fetch (VTF) runtime sync: binds VERT sampler views & states 0..3
 * and returns the target-matched VirGL VERT shader handle! */
uint32_t viogpu_dx9_sync_vtf(d3d_ctx_t *ctx, dx9_vsfunc_t *vf) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    uint32_t sv[4], sh[4], tk[4];
    uint8_t rt[4];
    uint8_t mask;
    uint32_t k, fb_vsv;
    int sv_chg = 0, sh_chg = 0, any_sysmem = 0, need_var = 0;

    if (!dx9 || !vf) return vf ? vf->virgl_vs_handle : 0u;
    mask = vf->info9.vtf_samp_mask & 0x0Fu;
    if (mask == 0u) return vf->virgl_vs_handle;

    fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
    for (k = 0u; k < 4u; k++) {
        if (mask & (1u << k)) {
            int sysm = 0;
            tk[k] = viogpu_d3d_sync_tex_stage(ctx, 16 + (int)k, &sv[k], &sysm);
            if (tk[k] == 0u && fb_vsv) sv[k] = fb_vsv;
            if (sysm) any_sysmem = 1;
            if (dx9->last_vtx_tex_kind[k] != (uint8_t)tk[k]) {
                dx9->last_vtx_tex_kind[k] = (uint8_t)tk[k];
                dx9->vtx_samp_dirty_mask |= (uint8_t)(1u << k);
            }
            rt[k] = (tk[k] == 2u) ? 1u : ((tk[k] == 3u) ? 2u : 0u);
            if (rt[k] != vf->info9.vtf_tex_types[k]) need_var = 1;
        } else {
            tk[k] = (uint32_t)dx9->last_vtx_tex_kind[k];
            sv[k] = dx9->bound_vtx_sview[k] ? dx9->bound_vtx_sview[k] : fb_vsv;
            rt[k] = vf->info9.vtf_tex_types[k];
        }
        if (dx9->bound_vtx_sview[k] != sv[k]) sv_chg = 1;
    }
    dx9->any_bound_sysmem_vtx_tex = (uint8_t)any_sysmem;

    if (!dx9->vtx_sview_active || sv_chg) {
        uint32_t *p = cb_alloc(ctx, 7u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 6u);
        p[1] = PIPE_SHADER_VERTEX;
        p[2] = 0u;
        for (k = 0u; k < 4u; k++) {
            p[3u + k] = sv[k];
            dx9->bound_vtx_sview[k] = sv[k];
        }
        dx9->vtx_sview_active = 1u;
    }

    for (k = 0u; k < 4u; k++) {
        if (((mask & (1u << k)) && (dx9->vtx_samp_dirty_mask & (1u << k))) || dx9->bound_vtx_samp[k] == 0u) {
            sh[k] = viogpu_d3d_get_sampler_handle(ctx, 16 + (int)k, tk[k], sh, k);
        } else {
            sh[k] = dx9->bound_vtx_samp[k];
        }
        if (dx9->bound_vtx_samp[k] != sh[k]) sh_chg = 1;
    }
    if (sh_chg) {
        uint32_t *p = cb_alloc(ctx, 7u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 6u);
        p[1] = PIPE_SHADER_VERTEX;
        p[2] = 0u;
        for (k = 0u; k < 4u; k++) {
            p[3u + k] = sh[k];
            dx9->bound_vtx_samp[k] = sh[k];
        }
    }
    dx9->vtx_tex_dirty = 0u;
    dx9->vtx_samp_dirty_mask &= (uint8_t)~mask;

    if (!need_var) return vf->virgl_vs_handle;

    /* Look up or compile runtime target-matched VTF variant (e.g. unbound 2D black_sview on dcl_cube) */
    {
        uint32_t vkey = 0x100u | (uint32_t)rt[0] | ((uint32_t)rt[1] << 2) |
                        ((uint32_t)rt[2] << 4) | ((uint32_t)rt[3] << 6);
        int slot = -1;
        for (k = 0u; k < 4u; k++) {
            if (vf->vtf_vars[k].used && vf->vtf_vars[k].key == vkey) {
                return vf->vtf_vars[k].virgl_vs_handle ? vf->vtf_vars[k].virgl_vs_handle : vf->virgl_vs_handle;
            }
            if (slot < 0 && !vf->vtf_vars[k].used) slot = (int)k;
        }
        if (slot < 0) {
            for (k = 0u; k < 4u; k++) {
                if (vf->vtf_vars[k].virgl_vs_handle != ctx->bound_vs) { slot = (int)k; break; }
            }
            if (slot < 0) slot = 0;
            if (vf->vtf_vars[slot].virgl_vs_handle) {
                if (ctx->bound_vs == vf->vtf_vars[slot].virgl_vs_handle) ctx->bound_vs = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, vf->vtf_vars[slot].virgl_vs_handle);
            }
            vf->vtf_vars[slot].used            = 0u;
            vf->vtf_vars[slot].key             = 0u;
            vf->vtf_vars[slot].virgl_vs_handle = 0u;
        }
        if (vf->code && dx9_ensure_shader_bufs(dx9)) {
            vs9_compile_opts_t opts;
            vs9_info_t vinfo;
            int rc;
            d3d_zero(&opts, sizeof(opts));
            opts.allow_sm3       = 1u;
            opts.has_vtf_targets = 1u;
            for (k = 0u; k < 4u; k++) opts.vtf_targets[k] = rt[k];
            rc = viogpu_vs9_compile(vf->code, vf->code_dwords, &opts,
                                    dx9->tgsi_buf, DX9_TGSI_BUF_BYTES,
                                    &vinfo, dx9->shader_scratch, VS9_SCRATCH_BYTES);
            if (rc == VS9_OK) {
                uint32_t h = ctx->next_handle++;
                cb_create_shader(ctx, h, PIPE_SHADER_VERTEX, dx9->tgsi_buf);
                vf->vtf_vars[slot].used            = 1u;
                vf->vtf_vars[slot].key             = vkey;
                vf->vtf_vars[slot].virgl_vs_handle = h;
                return h;
            }
        }
    }
    return vf->virgl_vs_handle;
}

int viogpu_dx9_bind_ps9(d3d_ctx_t *ctx, dx8_ps_t *ps, const uint32_t tex_kind[16],
                        uint32_t fs_fog_mode, uint32_t fs_fog_use_z, int is_pts,
                        const dx9_vsfunc_t *active_vf) {
    d3d_dx9_state_t *dx9 = ctx ? ctx->dx9 : NULL;
    ps9_compile_opts_t opts;
    uint32_t ps_fog_mode = PS9_FOG_NONE, ps_fog_z = 0u, s;
    uint16_t used_mask;
    uint64_t vkey = 0ULL, vkey2 = 0ULL;
    dx8_ps_var_t *var = NULL;
    int i;

    if (!dx9 || !ps || !ps->is_sm2) return 0;

    used_mask = ps->tex_used_mask_16;
    {
        uint8_t tt_arr[PS9_MAX_SAMPS];
        uint8_t sm3_g[PS9_MAX_INS];
        for (s = 0u; s < PS9_MAX_SAMPS; s++) {
            uint8_t tt;
            if (used_mask & (1u << s)) {
                if (tex_kind[s] == 2u)      tt = PS9_TEX_CUBE;
                else if (tex_kind[s] == 3u) tt = PS9_TEX_3D;
                else                        tt = PS9_TEX_2D; /* 2D texture OR unbound 2D black_sview */
            } else {
                tt = PS9_TEX_2D;
            }
            tt_arr[s] = tt;
            vkey |= ((uint64_t)(tt & 3u) << (s * 2u));
        }

        if (ps->info9.is_sm3) {
            int sprite_en = (is_pts && ctx->rs[MY_D3DRS_POINTSPRITEENABLE]) ? 1 : 0;
            int vs_is_sm3 = (active_vf && active_vf->is_vs9 && active_vf->info9.is_sm3) ? 1 : 0;
            for (s = 0u; s < PS9_MAX_INS; s++) {
                uint8_t g = 0xFFu;
                uint32_t enc;
                if (ps->info9.sm3_ins[s].declared) {
                    uint8_t u  = ps->info9.sm3_ins[s].usage;
                    uint8_t ui = ps->info9.sm3_ins[s].uindex;
                    if (sprite_en && u == MY_D3DDECLUSAGE_TEXCOORD && ui < 8u) {
                        /* Hardware point sprites inject coords into GENERIC[1..8] via sprite_mask 0x1FE */
                        g = (uint8_t)(1u + ui);
                    } else if (vs_is_sm3) {
                        uint32_t j;
                        for (j = 0u; j < VS9_MAX_OUTS; j++) {
                            const vs9_out_decl_t *od = &active_vf->info9.sm3_outs[j];
                            if (od->declared && od->usage == u && od->uindex == ui) {
                                if (od->tgsi_sem == 2u)      g = 0x80u;
                                else if (od->tgsi_sem == 3u) g = 0x81u;
                                else if (od->tgsi_sem == 4u) g = od->tgsi_idx;
                                break;
                            }
                        }
                    } else {
                        /* Pairing ps_3_0 with FFP VS, RHW POSITIONT, vs_1_1, or vs_2_0 */
                        if (u == MY_D3DDECLUSAGE_COLOR && ui == 0u)      g = 0x80u;
                        else if (u == MY_D3DDECLUSAGE_COLOR && ui == 1u) g = 0x81u;
                        else if (u == MY_D3DDECLUSAGE_TEXCOORD && ui < 8u) g = (uint8_t)(1u + ui);
                        else if (u == MY_D3DDECLUSAGE_FOG && ui == 0u)   g = 0u;
                    }
                }
                sm3_g[s] = g;
                enc = (g < 32u) ? (uint32_t)g : ((g == 0x80u) ? 32u : ((g == 0x81u) ? 33u : 63u));
                vkey2 |= ((uint64_t)(enc & 63u) << (s * 6u));
            }
        }

        if (!ps->info9.is_sm3 && ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
            if (fs_fog_mode >= 1u && fs_fog_mode <= 3u) {
                ps_fog_mode = fs_fog_mode;
                ps_fog_z    = fs_fog_use_z & 3u;
            } else {
                ps_fog_mode = PS9_FOG_VERTEX;
            }
        }
        vkey |= ((uint64_t)(ps_fog_mode & 7u) << 32) | ((uint64_t)(ps_fog_z & 3u) << 35);

        for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
            if (ps->vars[i].used && ps->vars[i].key == vkey && ps->vars[i].key2 == vkey2) {
                ps->vars[i].last_frame = ctx->frame_seq;
                var = &ps->vars[i];
                break;
            }
        }
        if (!var) {
            ps9_info_t info;
            int rc;
            if (!dx9_ensure_shader_bufs(dx9)) return 0;
            d3d_zero(&opts, sizeof(opts));
            opts.allow_sm3           = 1u;
            opts.has_runtime_targets = 1u;
            for (s = 0u; s < PS9_MAX_SAMPS; s++) opts.tex_targets[s] = tt_arr[s];
            if (ps->info9.is_sm3) {
                opts.has_sm3_link = 1u;
                for (s = 0u; s < PS9_MAX_INS; s++) opts.sm3_in_generic[s] = sm3_g[s];
            }
            opts.fog_mode  = ps_fog_mode;
            opts.fog_use_z = ps_fog_z;
            rc = viogpu_ps9_compile(ps->code, ps->code_dwords, &opts,
                                    dx9->tgsi_buf, DX9_TGSI_BUF_BYTES,
                                    &info, dx9->shader_scratch, PS9_SCRATCH_BYTES);
        if (rc != PS9_OK) {
            d3d_dbg_event("DX9_PS2_COMP_FAIL", ps->handle, (uint32_t)rc, ps->version);
            for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
                if (!ps->vars[i].used) { var = &ps->vars[i]; break; }
            }
            if (var) {
                d3d_zero(var, sizeof(*var));
                var->used = 1;
                var->key  = vkey;
                var->key2 = vkey2;
                var->virgl_ps_handle = 0u;
            }
            return 0;
        }
        for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
            if (!ps->vars[i].used) { var = &ps->vars[i]; break; }
        }
        if (!var) {
            int ev = -1;
            uint32_t best_age = 0u, now_f = ctx->frame_seq;
            for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
                if (ps->vars[i].virgl_ps_handle != ctx->bound_fs) {
                    uint32_t age = now_f - ps->vars[i].last_frame;
                    if (ev < 0 || age > best_age) { ev = i; best_age = age; }
                }
            }
            if (ev < 0) ev = 0;
            if (ps->vars[ev].virgl_ps_handle) {
                cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, ps->vars[ev].virgl_ps_handle);
            }
            var = &ps->vars[ev];
        }
        d3d_zero(var, sizeof(*var));
        var->used            = 1;
        var->key             = vkey;
        var->key2            = vkey2;
        var->last_frame      = ctx->frame_seq;
        var->ps9_max_constf  = info.max_constf_used;
        var->ps9_uses_int    = info.uses_int_consts;
        var->ps9_uses_bool   = info.uses_bool_consts;
        var->ps9_bool_base   = info.bool_const_base;
        var->ps9_fog_base    = info.fog_const_base;
        var->ps9_const0_n    = info.const0_vec4_count;
        var->ps9_has_fog     = (!info.is_sm3 && ps_fog_mode != PS9_FOG_NONE) ? 1u : 0u;
        var->virgl_ps_handle = ctx->next_handle++;
        cb_create_shader(ctx, var->virgl_ps_handle, PIPE_SHADER_FRAGMENT, dx9->tgsi_buf);
        }
    }

    if (!var->virgl_ps_handle) return 0;

    if (ctx->bound_fs != var->virgl_ps_handle) {
        cb_ensure(ctx, 3u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(ctx, var->virgl_ps_handle);
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        ctx->bound_fs = var->virgl_ps_handle;
    }

    /* Upload CONST[0] (i#, packed b#, post-PS fog) if needed */
    {
        uint32_t n0 = (uint32_t)var->ps9_const0_n;
        uint8_t c0_flags = (uint8_t)((var->ps9_uses_int ? 1u : 0u) |
                                     (var->ps9_uses_bool ? 2u : 0u) |
                                     (var->ps9_has_fog ? 4u : 0u));
        DWORD fc = ctx->rs[D3DRENDERSTATE_FOGCOLOR];
        if (n0 > 0u) {
            int need_c0 = (ctx->fs_const_valid != 4 ||
                           dx9->last_ps9_const0_n < (uint8_t)n0 ||
                           dx9->last_ps9_c0_flags != c0_flags ||
                           ((dx9->ps_constib_dirty & (c0_flags & 3u)) != 0u) ||
                           (var->ps9_has_fog && (ctx->fs_fog_dirty || fc != ctx->last_fog_color))) ? 1 : 0;
            if (need_c0) {
                uint32_t ndw = n0 * 4u, r;
                cb_ensure(ctx, 3u + ndw);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + ndw));
                cb_push(ctx, PIPE_SHADER_FRAGMENT);
                cb_push(ctx, 0u);
                if (var->ps9_uses_int) {
                    for (r = 0u; r < DX9_MAX_CONSTI; r++) {
                        cb_push(ctx, f2u((float)dx9->ps_consti[r][0]));
                        cb_push(ctx, f2u((float)dx9->ps_consti[r][1]));
                        cb_push(ctx, f2u((float)dx9->ps_consti[r][2]));
                        cb_push(ctx, f2u((float)dx9->ps_consti[r][3]));
                    }
                    dx9->ps_constib_dirty &= (uint8_t)~1u;
                }
                if (var->ps9_uses_bool) {
                    for (r = 0u; r < DX9_MAX_CONSTB; r += 4u) {
                        cb_push(ctx, dx9->ps_constb[r + 0u] ? f2u(1.0f) : 0u);
                        cb_push(ctx, dx9->ps_constb[r + 1u] ? f2u(1.0f) : 0u);
                        cb_push(ctx, dx9->ps_constb[r + 2u] ? f2u(1.0f) : 0u);
                        cb_push(ctx, dx9->ps_constb[r + 3u] ? f2u(1.0f) : 0u);
                    }
                    dx9->ps_constib_dirty &= (uint8_t)~2u;
                }
                if (var->ps9_has_fog) {
                    float fs = u2f(ctx->rs[D3DRENDERSTATE_FOGSTART]);
                    float fe = u2f(ctx->rs[D3DRENDERSTATE_FOGEND]);
                    float fd = u2f(ctx->rs[D3DRENDERSTATE_FOGDENSITY]);
                    float span = fe - fs;
                    float inv_s = (span > 1e-5f || span < -1e-5f) ? (1.0f / span) : 1.0e6f;
                    cb_push(ctx, f2u((float)((fc >> 16) & 0xFFu) / 255.0f));
                    cb_push(ctx, f2u((float)((fc >>  8) & 0xFFu) / 255.0f));
                    cb_push(ctx, f2u((float)((fc      ) & 0xFFu) / 255.0f));
                    cb_push(ctx, f2u(1.0f));
                    cb_push(ctx, f2u(fe));
                    cb_push(ctx, f2u(inv_s));
                    cb_push(ctx, f2u(fd));
                    cb_push(ctx, 0u);
                    ctx->last_fog_color = fc;
                    ctx->fs_fog_dirty   = 0;
                }
                dx9->last_ps9_const0_n   = (uint8_t)n0;
                dx9->last_ps9_c0_flags   = c0_flags;
                ctx->fs_const_uploaded_n = n0;
            }
        } else {
            dx9->last_ps9_const0_n   = 0u;
            dx9->last_ps9_c0_flags   = 0u;
            ctx->fs_const_uploaded_n = 0u;
        }
        ctx->fs_const_valid   = 4;
        ctx->last_fs_has_bump = 0u;
        ctx->last_fs_has_fog  = var->ps9_has_fog;
        dx9->last_ps9_had_fog = var->ps9_has_fog;
    }

    /* Stream unclamped CONST[1][0..max_c-1] float constants via 256B-aligned UBO ring */
    {
        uint32_t max_c = (uint32_t)var->ps9_max_constf;
        if (max_c > DX9_MAX_PS_CONSTF) max_c = DX9_MAX_PS_CONSTF;
        dx9->last_ps9_max_constf = (uint16_t)max_c;
        viogpu_dx9_sync_ps9_consts(ctx);
    }
    return 1;
}
