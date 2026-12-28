/*
 * viogpud3d.c - Complete Windows 98 SE Direct3D 1-7 Hardware HAL Driver (DX7 DDI)
 *               Backed by Real Host GPU Hardware via VirGL 3D (\\.\VIOGPU9)
 *
 * Compiled into viogpudd.dll (zero-CRT, shared arena 0xB0100000).
 * Complete DX1-DX7 Feature Set & Performance Fast-Paths:
 *   - DX7 HAL & Hardware T&L Device (IID_IDirect3DHALDevice + IID_IDirect3DTnLHalDevice)
 *   - 2-Stage Multi-Texturing (Stages 0 & 1, 2 UV sets, full DX7 COLOROP/ALPHAOP combiners,
 *     COMPLEMENT/ALPHAREPLICATE modifiers, legacy DX5/DX6 TEXTUREMAPBLEND mapping)
 *   - Hardware Mipmaps (full mip chains, point/linear/trilinear filtering)
 *   - 8 Texture Formats: ARGB8888, XRGB8888, RGB565, ARGB1555, ARGB4444, DXT1, DXT3, DXT5
 *   - Hardware Z24S8 Depth + Full Stencil Operations (KEEP/ZERO/REPLACE/INCR/DECR/INVERT)
 *   - Hardware Alpha Blending, Alpha Test, Color-Keyed Textures, Specular Add, Fog, ZBias
 *   - 16-bpp (RGB565) & 32-bpp (BGRA8) Render Targets
 *   - Performance Fast-Paths:
 *       * Lazy readback on SceneCapture(END) (async GPU/CPU overlap, multi-pass safe)
 *       * Zero-Readback Fullscreen 3D Scanout (IOCTL_VIOGPU_PRESENT_3D -> SET_SCANOUT+FLUSH)
 *       * 64-byte cache-aligned hardware vertices, 2 MB streaming VB, rep movsd memcpy
 *       * Cached VS/FS constant buffers, stencil ref, and VirGL pipeline CSOs
 *       * Multi-process-safe shared-arena g_ctx_pids[] tracking
 */

#include "viogpu_d3d_int.h"
#include "viogpu_dx9.h"

/* GUID definitions (inline so zero -luuid dependency!) */
static const GUID MY_GUID_MiscellaneousCallbacks =
    { 0xEFD60CC0, 0x49E7, 0x11D0, { 0x88, 0x9D, 0x00, 0xAA, 0x00, 0xBB, 0xB7, 0x6A } };
static const GUID MY_GUID_Miscellaneous2Callbacks =
    { 0x406B2F00, 0x3E5A, 0x11D1, { 0xB6, 0x40, 0x00, 0xAA, 0x00, 0xA1, 0xF9, 0x6A } };
static const GUID MY_GUID_D3DCallbacks2 =
    { 0x0BA584E1, 0x70B6, 0x11D0, { 0x88, 0x9D, 0x00, 0xAA, 0x00, 0xBB, 0xB7, 0x6A } };
static const GUID MY_GUID_D3DCallbacks3 =
    { 0xDDF41230, 0xEC0A, 0x11D0, { 0xA9, 0xB6, 0x00, 0xAA, 0x00, 0xC0, 0x99, 0x3E } };
static const GUID MY_GUID_D3DExtendedCaps =
    { 0x7DE41F80, 0x9D93, 0x11D0, { 0x89, 0xAB, 0x00, 0xA0, 0xC9, 0x05, 0x41, 0x29 } };
static const GUID MY_GUID_ZPixelFormats =
    { 0x93869880, 0x36CF, 0x11D1, { 0x9B, 0x1B, 0x00, 0xAA, 0x00, 0xBB, 0xB8, 0xAE } };
static const GUID MY_GUID_DDMoreSurfaceCaps =
    { 0x3B8A0466, 0xF269, 0x11D1, { 0x88, 0x0B, 0x00, 0xC0, 0x4F, 0xD9, 0x30, 0xC5 } };
static const GUID MY_GUID_D3DParseUnknownCommandCallback =
    { 0x2E04FFA0, 0x98E4, 0x11D1, { 0x8C, 0xE1, 0x00, 0xA0, 0xC9, 0x06, 0x29, 0xA8 } };
static const GUID MY_GUID_GetDriverInfo2 =
    { 0xF828169C, 0xA8E8, 0x11D2, { 0xA1, 0xF2, 0x00, 0xA0, 0xC9, 0x83, 0xEA, 0xF6 } };

/* ============================================================================
 * Fast Zero-CRT Memory, String & Math Helpers (SSE2-Accelerated, Win98-Safe)
 * ============================================================================ */
void d3d_zero(void *p, uint32_t n) {
    uint8_t *b = (uint8_t *)p;
#ifdef __SSE2__
    if (n >= 16u) {
        __m128i z = _mm_setzero_si128();
        while (n >= 64u) {
            _mm_storeu_si128((__m128i *)(b +  0u), z);
            _mm_storeu_si128((__m128i *)(b + 16u), z);
            _mm_storeu_si128((__m128i *)(b + 32u), z);
            _mm_storeu_si128((__m128i *)(b + 48u), z);
            b += 64u;
            n -= 64u;
        }
        while (n >= 16u) {
            _mm_storeu_si128((__m128i *)b, z);
            b += 16u;
            n -= 16u;
        }
    }
#endif
    while (n >= 4u) {
        *(uint32_t *)b = 0u;
        b += 4u;
        n -= 4u;
    }
    while (n--) *b++ = 0;
}

void d3d_memcpy(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
#ifdef __SSE2__
    if (n >= 16u) {
        while (n >= 64u) {
            __m128i v0 = _mm_loadu_si128((const __m128i *)(s +  0u));
            __m128i v1 = _mm_loadu_si128((const __m128i *)(s + 16u));
            __m128i v2 = _mm_loadu_si128((const __m128i *)(s + 32u));
            __m128i v3 = _mm_loadu_si128((const __m128i *)(s + 48u));
            _mm_storeu_si128((__m128i *)(d +  0u), v0);
            _mm_storeu_si128((__m128i *)(d + 16u), v1);
            _mm_storeu_si128((__m128i *)(d + 32u), v2);
            _mm_storeu_si128((__m128i *)(d + 48u), v3);
            s += 64u;
            d += 64u;
            n -= 64u;
        }
        while (n >= 16u) {
            _mm_storeu_si128((__m128i *)d, _mm_loadu_si128((const __m128i *)s));
            s += 16u;
            d += 16u;
            n -= 16u;
        }
    }
#endif
    while (n >= 4u) {
        *(uint32_t *)d = *(const uint32_t *)s;
        s += 4u;
        d += 4u;
        n -= 4u;
    }
    while (n--) *d++ = *s++;
}

static inline void d3d_copy16(void *dst, const void *src) {
#ifdef __SSE2__
    _mm_storeu_si128((__m128i *)dst, _mm_loadu_si128((const __m128i *)src));
#else
    uint32_t *d = (uint32_t *)dst;
    const uint32_t *s = (const uint32_t *)src;
    d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
#endif
}

static inline void d3d_copy64(void *dst, const void *src) {
#ifdef __SSE2__
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    __m128i v0 = _mm_loadu_si128((const __m128i *)(s +  0u));
    __m128i v1 = _mm_loadu_si128((const __m128i *)(s + 16u));
    __m128i v2 = _mm_loadu_si128((const __m128i *)(s + 32u));
    __m128i v3 = _mm_loadu_si128((const __m128i *)(s + 48u));
    _mm_storeu_si128((__m128i *)(d +  0u), v0);
    _mm_storeu_si128((__m128i *)(d + 16u), v1);
    _mm_storeu_si128((__m128i *)(d + 32u), v2);
    _mm_storeu_si128((__m128i *)(d + 48u), v3);
#else
    d3d_memcpy(dst, src, 64u);
#endif
}

static inline int d3d_memeq16_dw(const void *a, const void *b) {
#ifdef __SSE2__
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    __m128i x0 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(pa +  0u)),
                               _mm_loadu_si128((const __m128i *)(pb +  0u)));
    __m128i x1 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(pa + 16u)),
                               _mm_loadu_si128((const __m128i *)(pb + 16u)));
    __m128i x2 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(pa + 32u)),
                               _mm_loadu_si128((const __m128i *)(pb + 32u)));
    __m128i x3 = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(pa + 48u)),
                               _mm_loadu_si128((const __m128i *)(pb + 48u)));
    __m128i o  = _mm_or_si128(_mm_or_si128(x0, x1), _mm_or_si128(x2, x3));
    return _mm_movemask_epi8(_mm_cmpeq_epi8(o, _mm_setzero_si128())) == 0xFFFF;
#else
    const uint32_t *pa = (const uint32_t *)a;
    const uint32_t *pb = (const uint32_t *)b;
    uint32_t i;
    for (i = 0u; i < 16u; i++) if (pa[i] != pb[i]) return 0;
    return 1;
#endif
}

static inline int d3d_memeq4_dw(const void *a, const void *b) {
#ifdef __SSE2__
    __m128i x = _mm_xor_si128(_mm_loadu_si128((const __m128i *)a),
                              _mm_loadu_si128((const __m128i *)b));
    return _mm_movemask_epi8(_mm_cmpeq_epi8(x, _mm_setzero_si128())) == 0xFFFF;
#else
    const uint32_t *pa = (const uint32_t *)a;
    const uint32_t *pb = (const uint32_t *)b;
    return (pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2] && pa[3] == pb[3]);
#endif
}

/* Exact IEEE-754 (float)i / 255.0f LUT in .rdata (eliminates per-draw fdiv!) */
static const float g_u8_to_f32[256] = {
      0.0f/255.0f,   1.0f/255.0f,   2.0f/255.0f,   3.0f/255.0f,   4.0f/255.0f,   5.0f/255.0f,   6.0f/255.0f,   7.0f/255.0f,
      8.0f/255.0f,   9.0f/255.0f,  10.0f/255.0f,  11.0f/255.0f,  12.0f/255.0f,  13.0f/255.0f,  14.0f/255.0f,  15.0f/255.0f,
     16.0f/255.0f,  17.0f/255.0f,  18.0f/255.0f,  19.0f/255.0f,  20.0f/255.0f,  21.0f/255.0f,  22.0f/255.0f,  23.0f/255.0f,
     24.0f/255.0f,  25.0f/255.0f,  26.0f/255.0f,  27.0f/255.0f,  28.0f/255.0f,  29.0f/255.0f,  30.0f/255.0f,  31.0f/255.0f,
     32.0f/255.0f,  33.0f/255.0f,  34.0f/255.0f,  35.0f/255.0f,  36.0f/255.0f,  37.0f/255.0f,  38.0f/255.0f,  39.0f/255.0f,
     40.0f/255.0f,  41.0f/255.0f,  42.0f/255.0f,  43.0f/255.0f,  44.0f/255.0f,  45.0f/255.0f,  46.0f/255.0f,  47.0f/255.0f,
     48.0f/255.0f,  49.0f/255.0f,  50.0f/255.0f,  51.0f/255.0f,  52.0f/255.0f,  53.0f/255.0f,  54.0f/255.0f,  55.0f/255.0f,
     56.0f/255.0f,  57.0f/255.0f,  58.0f/255.0f,  59.0f/255.0f,  60.0f/255.0f,  61.0f/255.0f,  62.0f/255.0f,  63.0f/255.0f,
     64.0f/255.0f,  65.0f/255.0f,  66.0f/255.0f,  67.0f/255.0f,  68.0f/255.0f,  69.0f/255.0f,  70.0f/255.0f,  71.0f/255.0f,
     72.0f/255.0f,  73.0f/255.0f,  74.0f/255.0f,  75.0f/255.0f,  76.0f/255.0f,  77.0f/255.0f,  78.0f/255.0f,  79.0f/255.0f,
     80.0f/255.0f,  81.0f/255.0f,  82.0f/255.0f,  83.0f/255.0f,  84.0f/255.0f,  85.0f/255.0f,  86.0f/255.0f,  87.0f/255.0f,
     88.0f/255.0f,  89.0f/255.0f,  90.0f/255.0f,  91.0f/255.0f,  92.0f/255.0f,  93.0f/255.0f,  94.0f/255.0f,  95.0f/255.0f,
     96.0f/255.0f,  97.0f/255.0f,  98.0f/255.0f,  99.0f/255.0f, 100.0f/255.0f, 101.0f/255.0f, 102.0f/255.0f, 103.0f/255.0f,
    104.0f/255.0f, 105.0f/255.0f, 106.0f/255.0f, 107.0f/255.0f, 108.0f/255.0f, 109.0f/255.0f, 110.0f/255.0f, 111.0f/255.0f,
    112.0f/255.0f, 113.0f/255.0f, 114.0f/255.0f, 115.0f/255.0f, 116.0f/255.0f, 117.0f/255.0f, 118.0f/255.0f, 119.0f/255.0f,
    120.0f/255.0f, 121.0f/255.0f, 122.0f/255.0f, 123.0f/255.0f, 124.0f/255.0f, 125.0f/255.0f, 126.0f/255.0f, 127.0f/255.0f,
    128.0f/255.0f, 129.0f/255.0f, 130.0f/255.0f, 131.0f/255.0f, 132.0f/255.0f, 133.0f/255.0f, 134.0f/255.0f, 135.0f/255.0f,
    136.0f/255.0f, 137.0f/255.0f, 138.0f/255.0f, 139.0f/255.0f, 140.0f/255.0f, 141.0f/255.0f, 142.0f/255.0f, 143.0f/255.0f,
    144.0f/255.0f, 145.0f/255.0f, 146.0f/255.0f, 147.0f/255.0f, 148.0f/255.0f, 149.0f/255.0f, 150.0f/255.0f, 151.0f/255.0f,
    152.0f/255.0f, 153.0f/255.0f, 154.0f/255.0f, 155.0f/255.0f, 156.0f/255.0f, 157.0f/255.0f, 158.0f/255.0f, 159.0f/255.0f,
    160.0f/255.0f, 161.0f/255.0f, 162.0f/255.0f, 163.0f/255.0f, 164.0f/255.0f, 165.0f/255.0f, 166.0f/255.0f, 167.0f/255.0f,
    168.0f/255.0f, 169.0f/255.0f, 170.0f/255.0f, 171.0f/255.0f, 172.0f/255.0f, 173.0f/255.0f, 174.0f/255.0f, 175.0f/255.0f,
    176.0f/255.0f, 177.0f/255.0f, 178.0f/255.0f, 179.0f/255.0f, 180.0f/255.0f, 181.0f/255.0f, 182.0f/255.0f, 183.0f/255.0f,
    184.0f/255.0f, 185.0f/255.0f, 186.0f/255.0f, 187.0f/255.0f, 188.0f/255.0f, 189.0f/255.0f, 190.0f/255.0f, 191.0f/255.0f,
    192.0f/255.0f, 193.0f/255.0f, 194.0f/255.0f, 195.0f/255.0f, 196.0f/255.0f, 197.0f/255.0f, 198.0f/255.0f, 199.0f/255.0f,
    200.0f/255.0f, 201.0f/255.0f, 202.0f/255.0f, 203.0f/255.0f, 204.0f/255.0f, 205.0f/255.0f, 206.0f/255.0f, 207.0f/255.0f,
    208.0f/255.0f, 209.0f/255.0f, 210.0f/255.0f, 211.0f/255.0f, 212.0f/255.0f, 213.0f/255.0f, 214.0f/255.0f, 215.0f/255.0f,
    216.0f/255.0f, 217.0f/255.0f, 218.0f/255.0f, 219.0f/255.0f, 220.0f/255.0f, 221.0f/255.0f, 222.0f/255.0f, 223.0f/255.0f,
    224.0f/255.0f, 225.0f/255.0f, 226.0f/255.0f, 227.0f/255.0f, 228.0f/255.0f, 229.0f/255.0f, 230.0f/255.0f, 231.0f/255.0f,
    232.0f/255.0f, 233.0f/255.0f, 234.0f/255.0f, 235.0f/255.0f, 236.0f/255.0f, 237.0f/255.0f, 238.0f/255.0f, 239.0f/255.0f,
    240.0f/255.0f, 241.0f/255.0f, 242.0f/255.0f, 243.0f/255.0f, 244.0f/255.0f, 245.0f/255.0f, 246.0f/255.0f, 247.0f/255.0f,
    248.0f/255.0f, 249.0f/255.0f, 250.0f/255.0f, 251.0f/255.0f, 252.0f/255.0f, 253.0f/255.0f, 254.0f/255.0f, 255.0f/255.0f
};

void d3d_memmove(void *dst, const void *src, uint32_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0u) return;
    if (d < s || d >= s + n) {
        d3d_memcpy(d, s, n);
    } else {
        d += n;
        s += n;
        while (n--) *--d = *--s;
    }
}

static inline int d3d_memeq_dw(const void *a, const void *b, uint32_t ndw) {
    const uint32_t *pa = (const uint32_t *)a;
    const uint32_t *pb = (const uint32_t *)b;
    uint32_t i;
    for (i = 0u; i < ndw; i++) {
        if (pa[i] != pb[i]) return 0;
    }
    return 1;
}

static uint32_t d3d_strlen(const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void d3d_strcat(char *dst, uint32_t maxn, const char *src) {
    uint32_t n = d3d_strlen(dst);
    while (*src && n + 1u < maxn) dst[n++] = *src++;
    dst[n] = '\0';
}

typedef struct {
    char    *buf;
    uint32_t len;
    uint32_t cap;
    int      overflow;
} tgsi_buf_t;

static void tb_init(tgsi_buf_t *tb, char *buf, uint32_t cap) {
    tb->buf = buf;
    tb->len = 0;
    tb->cap = cap;
    tb->overflow = 0;
    if (cap > 0) buf[0] = '\0';
}

static void tb_puts(tgsi_buf_t *tb, const char *s) {
    while (*s && tb->len + 1u < tb->cap) {
        tb->buf[tb->len++] = *s++;
    }
    if (*s) tb->overflow = 1;
    if (tb->cap > 0) tb->buf[tb->len] = '\0';
}

static void tb_putu(tgsi_buf_t *tb, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0) {
        tb_puts(tb, "0");
        return;
    }
    while (v > 0 && n < 11) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0 && tb->len + 1u < tb->cap) {
        tb->buf[tb->len++] = tmp[--n];
    }
    if (n > 0) tb->overflow = 1;
    if (tb->cap > 0) tb->buf[tb->len] = '\0';
}

static void tb_reg(tgsi_buf_t *tb, const char *pfx, uint32_t idx, const char *sfx) {
    tb_puts(tb, pfx);
    tb_putu(tb, idx);
    tb_puts(tb, sfx);
}

static int guid_eq(const GUID *a, const GUID *b) {
    const uint32_t *pa = (const uint32_t *)a;
    const uint32_t *pb = (const uint32_t *)b;
    return (pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2] && pa[3] == pb[3]);
}

static inline float d3d_sqrtf(float x) {
    if (x <= 0.0f) return 0.0f;
#ifdef __SSE2__
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#else
    {
        float r;
        __asm__ __volatile__ ("fsqrt" : "=t"(r) : "0"(x));
        return r;
    }
#endif
}

static float d3d_cosf(float x) {
    float r;
    __asm__ __volatile__ ("fcos" : "=t"(r) : "0"(x));
    return r;
}

static inline float d3d_fabsf(float x) {
    return u2f(f2u(x) & 0x7FFFFFFFu);
}

/* Core constants, caches, d3d_surf_t, d3d_stateblock_t & d3d_ctx_t imported from viogpu_d3d_int.h */

static inline uint32_t ctx_zs_stencil_mask(const d3d_ctx_t *ctx) {
    if (ctx && ctx->zs_surf && (ctx->zs_surf->ddpf.dwFlags & DDPF_STENCILBUFFER)) {
        DWORD sbits = ctx->zs_surf->ddpf.dwStencilBitDepth;
        if (sbits == 0u && ctx->zs_surf->ddpf.dwStencilBitMask != 0u) {
            DWORD m = ctx->zs_surf->ddpf.dwStencilBitMask;
            while (m) { sbits += (m & 1u); m >>= 1; }
        }
        if (sbits == 1u) return 0x01u;
        if (sbits == 4u) return 0x0Fu;
        if (sbits > 0u && sbits < 8u) return (1u << sbits) - 1u;
    }
    return 0xFFu;
}

/* Global shared tables inside viogpudd.dll (0xB010xxxx, ALL sections IMAGE_SCN_MEM_SHARED!) */
static volatile LONG            g_surf_lock = 0;
static volatile uint32_t        g_surf_gen = 1u;
static volatile uint32_t        g_tex_mod_gen = 1u;
static volatile uint32_t        g_d3d_frame_seq = 0u;
static volatile uint32_t        g_vb_struct_gen = 2u; /* even=stable, odd=g_vb_tracks structural mutation */
static d3d_surf_t               g_surfs[MAX_D3D_SURFS];
static uint16_t                 g_ht_hdl[SURF_HT_SIZE];
static uint16_t                 g_ht_lcl[SURF_HT_SIZE];
static uint16_t                 g_ht_fp[SURF_HT_SIZE];
static uint16_t                 g_surf_free[MAX_D3D_SURFS];
static int                      g_surf_free_top = 0;
static int                      g_surf_hi = 0;

static d3d_ctx_t               *g_ctxs[MAX_D3D_CTXS];
static volatile LONG            g_ctx_pids[MAX_D3D_CTXS];
static LPDDRAWI_DIRECTDRAW_LCL  g_ctx_ddlcls[MAX_D3D_CTXS];
static d3d_parse_pid_t          g_parse_tbl[MAX_PARSE_PIDS];

static d3d_vb_track_t           g_vb_tracks[MAX_VB_TRACKS];
static uint16_t                 g_vb_ht[VB_HT_SIZE];
static uint16_t                 g_vb_fp_ht[VB_HT_SIZE];
static uint16_t                 g_vb_free[MAX_VB_TRACKS];
static int                      g_vb_free_top = 0;
static int                      g_vb_hi = 0;
static uint32_t                 g_vb_next_gen = 1u;

static d3d_pal_gen_t            g_pal_gens[MAX_PAL_GENS];
static uint16_t                 g_ht_pal[PAL_HT_SIZE];
static uint16_t                 g_pal_free[MAX_PAL_GENS];
static int                      g_pal_free_top = 0;
static int                      g_pal_hi = 0;

static D3DHAL_GLOBALDRIVERDATA  g_d3d_global;
static D3DHAL_CALLBACKS         g_d3d_callbacks;
static DDSURFACEDESC            g_tex_formats[20];

/* Shared-arena x86 spinlock & atomic helpers (NEVER hold g_surf_lock across IOCTLs/VirtualFree!) */
static inline void surf_lock(void) {
    uint32_t spins = 0;
    for (;;) {
        LONG prev = 1;
        __asm__ __volatile__ (
            "lock xchgl %0, %1"
            : "+r"(prev), "+m"(g_surf_lock)
            :
            : "memory"
        );
        if (prev == 0) return;
        if (++spins >= 64u) {
            spins = 0;
            Sleep(0);
        } else {
            __asm__ __volatile__ ("pause" ::: "memory");
        }
    }
}

static inline void surf_unlock(void) {
    __asm__ __volatile__ ("" ::: "memory");
    g_surf_lock = 0;
}

static inline LONG atomic_cmpxchg(volatile LONG *dst, LONG cmp, LONG val) {
    LONG prev = cmp;
    __asm__ __volatile__ (
        "lock cmpxchgl %2, %1"
        : "+a"(prev), "+m"(*dst)
        : "r"(val)
        : "memory"
    );
    return prev;
}

static inline void atomic_inc_u32(volatile uint32_t *p) {
    __asm__ __volatile__ ("lock incl %0" : "+m"(*p) :: "memory");
}

static inline void bump_surf_gen(void)    { atomic_inc_u32(&g_surf_gen); }
static inline void bump_tex_mod_gen(void) { atomic_inc_u32(&g_tex_mod_gen); }
void viogpu_d3d_bump_tex_mod_gen(void) { atomic_inc_u32(&g_tex_mod_gen); }
static inline void bump_frame_seq(void)   { atomic_inc_u32(&g_d3d_frame_seq); }

static inline uint32_t hash_u32_pair(uint32_t a, uint32_t b, uint32_t mask) {
    uint32_t h = (a * 2654435761u) ^ (b * 2246822519u);
    h ^= h >> 16;
    h *= 2246822519u;
    h ^= h >> 13;
    return h & mask;
}

/* ============================================================================
 * 4x4 Matrix Helpers for DX7 Hardware T&L
 * ============================================================================ */
static void mat4_ident(float m[16]) {
    d3d_zero(m, 64u);
    m[0] = 1.0f; m[5] = 1.0f; m[10] = 1.0f; m[15] = 1.0f;
}

static inline void vb_struct_begin_locked(void) {
    g_vb_struct_gen++;
    __asm__ __volatile__ ("" ::: "memory");
}
static inline void vb_struct_end_locked(void) {
    __asm__ __volatile__ ("" ::: "memory");
    g_vb_struct_gen++;
}

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
#ifdef __SSE2__
    __m128 b0 = _mm_loadu_ps(b +  0);
    __m128 b1 = _mm_loadu_ps(b +  4);
    __m128 b2 = _mm_loadu_ps(b +  8);
    __m128 b3 = _mm_loadu_ps(b + 12);
    __m128 r0 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[ 0]), b0), _mm_mul_ps(_mm_set1_ps(a[ 1]), b1)),
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[ 2]), b2), _mm_mul_ps(_mm_set1_ps(a[ 3]), b3)));
    __m128 r1 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[ 4]), b0), _mm_mul_ps(_mm_set1_ps(a[ 5]), b1)),
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[ 6]), b2), _mm_mul_ps(_mm_set1_ps(a[ 7]), b3)));
    __m128 r2 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[ 8]), b0), _mm_mul_ps(_mm_set1_ps(a[ 9]), b1)),
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[10]), b2), _mm_mul_ps(_mm_set1_ps(a[11]), b3)));
    __m128 r3 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[12]), b0), _mm_mul_ps(_mm_set1_ps(a[13]), b1)),
        _mm_add_ps(_mm_mul_ps(_mm_set1_ps(a[14]), b2), _mm_mul_ps(_mm_set1_ps(a[15]), b3)));
    _mm_storeu_ps(out +  0, r0);
    _mm_storeu_ps(out +  4, r1);
    _mm_storeu_ps(out +  8, r2);
    _mm_storeu_ps(out + 12, r3);
#else
    float r[16];
    int i, j, k;
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            float s = 0.0f;
            for (k = 0; k < 4; k++) s += a[i * 4 + k] * b[k * 4 + j];
            r[i * 4 + j] = s;
        }
    }
    d3d_copy64(out, r);
#endif
}

/* Compute 3x3 inverse of upper-left 3x3 of row-major 4x4 matrix m.
 * Returns 1 on success, 0 if singular (|det| < 1e-12). */
static int mat3_inv_from_mat4(float inv[9], const float m[16]) {
    float a00 = m[0], a01 = m[1], a02 = m[2];
    float a10 = m[4], a11 = m[5], a12 = m[6];
    float a20 = m[8], a21 = m[9], a22 = m[10];
    float c00 = a11 * a22 - a12 * a21;
    float c01 = a12 * a20 - a10 * a22;
    float c02 = a10 * a21 - a11 * a20;
    float det = a00 * c00 + a01 * c01 + a02 * c02;
    float idet;
    if (d3d_fabsf(det) < 1e-12f) return 0;
    idet = 1.0f / det;
    inv[0] = c00 * idet;
    inv[1] = (a02 * a21 - a01 * a22) * idet;
    inv[2] = (a01 * a12 - a02 * a11) * idet;
    inv[3] = c01 * idet;
    inv[4] = (a00 * a22 - a02 * a20) * idet;
    inv[5] = (a02 * a10 - a00 * a12) * idet;
    inv[6] = c02 * idet;
    inv[7] = (a01 * a20 - a00 * a21) * idet;
    inv[8] = (a00 * a11 - a01 * a10) * idet;
    return 1;
}

/* Compute full 4x4 inverse of row-major matrix m via 2x2 sub-determinants (cofactors).
 * Returns 1 on success, 0 if singular (|det| < 1e-12). */
static int mat4_inv(float inv[16], const float m[16]) {
    float s0 = m[0] * m[5]  - m[1] * m[4];
    float s1 = m[0] * m[6]  - m[2] * m[4];
    float s2 = m[0] * m[7]  - m[3] * m[4];
    float s3 = m[1] * m[6]  - m[2] * m[5];
    float s4 = m[1] * m[7]  - m[3] * m[5];
    float s5 = m[2] * m[7]  - m[3] * m[6];

    float c5 = m[10] * m[15] - m[11] * m[14];
    float c4 = m[9]  * m[15] - m[11] * m[13];
    float c3 = m[9]  * m[14] - m[10] * m[13];
    float c2 = m[8]  * m[15] - m[11] * m[12];
    float c1 = m[8]  * m[14] - m[10] * m[12];
    float c0 = m[8]  * m[13] - m[9]  * m[12];

    float det = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;
    float idet;
    if (d3d_fabsf(det) < 1e-12f) return 0;
    idet = 1.0f / det;

    inv[0]  = ( m[5] * c5 - m[6] * c4 + m[7] * c3) * idet;
    inv[1]  = (-m[1] * c5 + m[2] * c4 - m[3] * c3) * idet;
    inv[2]  = ( m[13] * s5 - m[14] * s4 + m[15] * s3) * idet;
    inv[3]  = (-m[9]  * s5 + m[10] * s4 - m[11] * s3) * idet;

    inv[4]  = (-m[4] * c5 + m[6] * c2 - m[7] * c1) * idet;
    inv[5]  = ( m[0] * c5 - m[2] * c2 + m[3] * c1) * idet;
    inv[6]  = (-m[12] * s5 + m[14] * s2 - m[15] * s1) * idet;
    inv[7]  = ( m[8]  * s5 - m[10] * s2 + m[11] * s1) * idet;

    inv[8]  = ( m[4] * c4 - m[5] * c2 + m[7] * c0) * idet;
    inv[9]  = (-m[0] * c4 + m[1] * c2 - m[3] * c0) * idet;
    inv[10] = ( m[12] * s4 - m[13] * s2 + m[15] * s0) * idet;
    inv[11] = (-m[8]  * s4 + m[9]  * s2 - m[11] * s0) * idet;

    inv[12] = (-m[4] * c3 + m[5] * c1 - m[6] * c0) * idet;
    inv[13] = ( m[0] * c3 - m[1] * c1 + m[2] * c0) * idet;
    inv[14] = (-m[12] * s3 + m[13] * s1 - m[14] * s0) * idet;
    inv[15] = ( m[8]  * s3 - m[9]  * s1 + m[10] * s0) * idet;
    return 1;
}

/* Pack 3 columns of inverse-transpose of m into dst_u32[base_vec..base_vec+2].
 * Fast affine path: when m[3]==m[7]==m[11]==0 && m[15]!=0 (99.99% of World/View matrices),
 * upper-left 3x3 of M^{-1} is algebraically identical to A^{-1} (~6x faster than 4x4 cofactor!).
 * Non-affine/projective matrices fall through to full 4x4 mat4_inv() for 100% D3D7/D3D8 conformance. */
static void pack_mat3_it_cols(uint32_t *dst_u32, uint32_t base_vec, const float m[16]) {
    uint32_t *o0 = dst_u32 + (base_vec + 0u) * 4u;
    uint32_t *o1 = dst_u32 + (base_vec + 1u) * 4u;
    uint32_t *o2 = dst_u32 + (base_vec + 2u) * 4u;
    float inv3[9];
    if ((((f2u(m[3]) | f2u(m[7]) | f2u(m[11])) & 0x7FFFFFFFu) == 0u) &&
        ((f2u(m[15]) & 0x7FFFFFFFu) != 0u)) {
        if (mat3_inv_from_mat4(inv3, m)) {
            o0[0] = f2u(inv3[0]); o0[1] = f2u(inv3[1]); o0[2] = f2u(inv3[2]); o0[3] = 0u;
            o1[0] = f2u(inv3[3]); o1[1] = f2u(inv3[4]); o1[2] = f2u(inv3[5]); o1[3] = 0u;
            o2[0] = f2u(inv3[6]); o2[1] = f2u(inv3[7]); o2[2] = f2u(inv3[8]); o2[3] = 0u;
            return;
        }
    } else {
        float inv4[16];
        if (mat4_inv(inv4, m)) {
            o0[0] = f2u(inv4[0]); o0[1] = f2u(inv4[1]); o0[2] = f2u(inv4[2]);  o0[3] = 0u;
            o1[0] = f2u(inv4[4]); o1[1] = f2u(inv4[5]); o1[2] = f2u(inv4[6]);  o1[3] = 0u;
            o2[0] = f2u(inv4[8]); o2[1] = f2u(inv4[9]); o2[2] = f2u(inv4[10]); o2[3] = 0u;
            return;
        }
        if (mat3_inv_from_mat4(inv3, m)) {
            o0[0] = f2u(inv3[0]); o0[1] = f2u(inv3[1]); o0[2] = f2u(inv3[2]); o0[3] = 0u;
            o1[0] = f2u(inv3[3]); o1[1] = f2u(inv3[4]); o1[2] = f2u(inv3[5]); o1[3] = 0u;
            o2[0] = f2u(inv3[6]); o2[1] = f2u(inv3[7]); o2[2] = f2u(inv3[8]); o2[3] = 0u;
            return;
        }
    }
    o0[0] = f2u(m[0]); o0[1] = f2u(m[4]); o0[2] = f2u(m[8]);  o0[3] = 0u;
    o1[0] = f2u(m[1]); o1[1] = f2u(m[5]); o1[2] = f2u(m[9]);  o1[3] = 0u;
    o2[0] = f2u(m[2]); o2[1] = f2u(m[6]); o2[2] = f2u(m[10]); o2[3] = 0u;
}

static void ctx_update_matrices(d3d_ctx_t *ctx) {
    if (!ctx->mat_world0_dirty && !ctx->mat_vp_dirty && !ctx->mat_view_dirty) return;
    if (ctx->mat_view_dirty) {
        const float *v = ctx->m_view;
        float vinv[9];
        float vlen;
        if (mat3_inv_from_mat4(vinv, v)) {
            ctx->eye_w[0] = -(v[12] * vinv[0] + v[13] * vinv[3] + v[14] * vinv[6]);
            ctx->eye_w[1] = -(v[12] * vinv[1] + v[13] * vinv[4] + v[14] * vinv[7]);
            ctx->eye_w[2] = -(v[12] * vinv[2] + v[13] * vinv[5] + v[14] * vinv[8]);
            ctx->view_dir_w[0] = -vinv[6];
            ctx->view_dir_w[1] = -vinv[7];
            ctx->view_dir_w[2] = -vinv[8];
        } else {
            ctx->eye_w[0] = -(v[12] * v[0] + v[13] * v[1] + v[14] * v[2]);
            ctx->eye_w[1] = -(v[12] * v[4] + v[13] * v[5] + v[14] * v[6]);
            ctx->eye_w[2] = -(v[12] * v[8] + v[13] * v[9] + v[14] * v[10]);
            ctx->view_dir_w[0] = -v[2];
            ctx->view_dir_w[1] = -v[6];
            ctx->view_dir_w[2] = -v[10];
        }
        vlen = d3d_sqrtf(ctx->view_dir_w[0] * ctx->view_dir_w[0] +
                         ctx->view_dir_w[1] * ctx->view_dir_w[1] +
                         ctx->view_dir_w[2] * ctx->view_dir_w[2]);
        if (vlen > 1e-6f) {
            float inv = 1.0f / vlen;
            ctx->view_dir_w[0] *= inv;
            ctx->view_dir_w[1] *= inv;
            ctx->view_dir_w[2] *= inv;
        } else {
            ctx->view_dir_w[0] = 0.0f; ctx->view_dir_w[1] = 0.0f; ctx->view_dir_w[2] = -1.0f;
        }
        ctx->mat_view_dirty = 0;
        ctx->mat_vp_dirty   = 1;
        ctx->vs_dirty_mask |= VS_DIRTY_VIEW | VS_DIRTY_VIEW_IT | VS_DIRTY_MAT;
    }
    if (ctx->mat_vp_dirty) {
        mat4_mul(ctx->m_vp, ctx->m_view, ctx->m_proj);
        ctx->mat_vp_dirty     = 0;
        ctx->mat_world0_dirty = 1;
        ctx->vs_dirty_mask   |= VS_DIRTY_WVP;
    }
    if (ctx->mat_world0_dirty) {
        mat4_mul(ctx->m_wvp, ctx->m_world[0], ctx->m_vp);
        ctx->mat_world0_dirty = 0;
        ctx->vs_dirty_mask   |= VS_DIRTY_WVP | VS_DIRTY_WORLD0 | VS_DIRTY_WORLD0_IT;
    }
    ctx->vs_const_dirty = 1;
}

static int ctx_find_light_slot(d3d_ctx_t *ctx, DWORD idx, int create) {
    uint32_t start = idx & (MAX_LIGHT_SLOTS - 1u);
    uint32_t i;
    int free_s = -1, evict_s = -1;
    if (ctx->lights[start].used && ctx->lights[start].idx == idx) return (int)start;
    for (i = 0u; i < MAX_LIGHT_SLOTS; i++) {
        uint32_t s = (start + i) & (MAX_LIGHT_SLOTS - 1u);
        if (ctx->lights[s].used) {
            if (ctx->lights[s].idx == idx) return (int)s;
            if (evict_s < 0 && !ctx->lights[s].enabled) evict_s = (int)s;
        } else if (free_s < 0) {
            free_s = (int)s;
        }
    }
    if (!create) return -1;
    if (free_s < 0) free_s = (evict_s >= 0) ? evict_s : (int)start;
    d3d_zero(&ctx->lights[free_s], sizeof(d3d_light_slot_t));
    ctx->lights[free_s].used = 1u;
    ctx->lights[free_s].idx  = idx;
    return free_s;
}

static inline uint32_t light_type_rank(DWORD lt) {
    if (lt == D3DLIGHT_DIRECTIONAL) return 0u;
    if (lt == D3DLIGHT_POINT)       return 1u;
    return 2u; /* D3DLIGHT_SPOT */
}

static void ctx_rebuild_active_lights(d3d_ctx_t *ctx) {
    int i, j, n = 0, eff_n;
    uint32_t sig = 0u;
    for (i = 0; i < MAX_LIGHT_SLOTS; i++) {
        if (ctx->lights[i].used && ctx->lights[i].enabled && ctx->lights[i].defined) {
            ctx->active_lights[n++] = (uint16_t)i;
        }
    }
    /* Canonical sort by light type (DIR -> POINT -> SPOT, tie-break by D3D light index)
     * so toggling dynamic lights in any order produces identical FFP VS cache keys! */
    for (i = 1; i < n; i++) {
        uint16_t cur = ctx->active_lights[i];
        uint32_t cur_r = light_type_rank(ctx->lights[cur].data.dltType);
        DWORD    cur_id = ctx->lights[cur].idx;
        j = i - 1;
        while (j >= 0) {
            uint16_t prev = ctx->active_lights[j];
            uint32_t prev_r = light_type_rank(ctx->lights[prev].data.dltType);
            if (prev_r < cur_r || (prev_r == cur_r && ctx->lights[prev].idx <= cur_id)) break;
            ctx->active_lights[j + 1] = prev;
            j--;
        }
        ctx->active_lights[j + 1] = cur;
    }
    eff_n = (n > MAX_LIGHTS) ? MAX_LIGHTS : n;
    for (i = 0; i < eff_n; i++) {
        DWORD lt = ctx->lights[ctx->active_lights[i]].data.dltType;
        uint32_t tc = (lt == D3DLIGHT_POINT) ? 1u : ((lt == D3DLIGHT_SPOT) ? 2u : 0u);
        sig |= (tc << ((uint32_t)i * 2u));
    }
    ctx->num_active_lights = n;
    ctx->lights_list_dirty = 0u;
    ctx->vs_const_dirty    = 1;
    ctx->vs_dirty_mask    |= VS_DIRTY_LIGHTS;
    if (eff_n != ctx->prev_active_light_n || sig != ctx->prev_active_light_sig) {
        ctx->prev_active_light_n   = eff_n;
        ctx->prev_active_light_sig = sig;
        ctx->dirty                |= CTX_DIRTY_FFP_VS;
    } else {
        ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
    }
}

static void ctx_set_light_data(d3d_ctx_t *ctx, DWORD idx, const D3DLIGHT7 *src) {
    int slot = ctx_find_light_slot(ctx, idx, 1);
    d3d_light_slot_t *ls;
    DWORD prev_type;
    if (slot < 0) return;
    ls = &ctx->lights[slot];
    if (ls->defined && d3d_memeq_dw(&ls->data, src, (uint32_t)(sizeof(D3DLIGHT7) >> 2))) {
        return;
    }
    prev_type = ls->defined ? ls->data.dltType : 0xFFFFFFFFu;
    ls->data = *src;
    ls->defined = 1;
    if (src->dltType != D3DLIGHT_POINT) {
        float dx = src->dvDirection.x;
        float dy = src->dvDirection.y;
        float dz = src->dvDirection.z;
        float len = d3d_sqrtf(dx * dx + dy * dy + dz * dz);
        if (len > 1e-6f) {
            float inv = 1.0f / len;
            ls->dir_x = dx * inv;
            ls->dir_y = dy * inv;
            ls->dir_z = dz * inv;
        } else {
            ls->dir_x = 0.0f; ls->dir_y = 0.0f; ls->dir_z = 1.0f;
        }
    } else {
        ls->dir_x = 0.0f; ls->dir_y = 0.0f; ls->dir_z = 1.0f;
    }
    if (src->dltType == D3DLIGHT_SPOT) {
        ls->cos_half_phi   = d3d_cosf(src->dvPhi * 0.5f);
        ls->cos_half_theta = d3d_cosf(src->dvTheta * 0.5f);
    } else {
        ls->cos_half_phi   = -1.0f;
        ls->cos_half_theta = -1.0f;
    }
    if (!ls->enabled) return;
    ctx->vs_const_dirty = 1;
    ctx->vs_dirty_mask |= VS_DIRTY_LIGHTS;
    if (prev_type != src->dltType) {
        ctx->lights_list_dirty = 1u;
    } else {
        ctx->dirty |= CTX_DIRTY_FFP_VS_CONST;
    }
}

static void ctx_set_light_enable(d3d_ctx_t *ctx, DWORD idx, int en) {
    uint8_t new_en = en ? 1u : 0u;
    int slot = ctx_find_light_slot(ctx, idx, en ? 1 : 0);
    if (slot < 0) return;
    if (ctx->lights[slot].defined && ctx->lights[slot].enabled == new_en) {
        return;
    }
    if (new_en && !ctx->lights[slot].defined) {
        /* Per DX8 spec: enabling an undefined light materializes a default directional light
         * with Diffuse=(1,1,1,0), Direction=(0,0,1), all other fields zero. */
        D3DLIGHT7 def_l;
        d3d_zero(&def_l, sizeof(def_l));
        def_l.dltType       = D3DLIGHT_DIRECTIONAL;
        def_l.dcvDiffuse.r  = 1.0f;
        def_l.dcvDiffuse.g  = 1.0f;
        def_l.dcvDiffuse.b  = 1.0f;
        def_l.dcvDiffuse.a  = 0.0f;
        def_l.dvDirection.z = 1.0f;
        ctx_set_light_data(ctx, idx, &def_l);
    }
    ctx->lights[slot].enabled = new_en;
    ctx->lights_list_dirty    = 1u;
    ctx->vs_const_dirty       = 1;
    ctx->vs_dirty_mask       |= VS_DIRTY_LIGHTS;
}

/* ============================================================================
 * VirGL 3D Submission & Resource Helpers
 * ============================================================================ */
static inline int slot_epoch_busy(uint32_t slot_ep, uint32_t done_ep) {
    return slot_ep != 0u && (int32_t)(slot_ep - done_ep) > 0;
}

static inline void ctx_mark_all_slots_idle(d3d_ctx_t *ctx) {
    uint32_t i;
    for (i = 0u; i < DYN_RING_SLOTS; i++) {
        ctx->vb_slot_epoch[i]  = 0u;
        ctx->ib_slot_epoch[i]  = 0u;
        ctx->ubo_slot_epoch[i] = 0u;
        if (ctx->cb_dwords == 0u) {
            ctx->vb_pend_start[i]  = 0u; ctx->vb_pend_end[i]  = 0u;
            ctx->ib_pend_start[i]  = 0u; ctx->ib_pend_end[i]  = 0u;
            ctx->ubo_pend_start[i] = 0u; ctx->ubo_pend_end[i] = 0u;
        }
    }
}

static inline uint32_t cb_write_transfer3d(uint32_t *p, uint32_t res_id,
                                           uint32_t off, uint32_t bytes) {
    /* Use VIRGL_CCMD_COPY_TRANSFER3D + SYNCHRONIZED (self-copy from attached PR_SHARED backing):
     * Paired with monotonic ring sub-allocation across Presents, drops GL_MAP_UNSYNCHRONIZED_BIT
     * so host GL preserves strict GPU FIFO ordering & smooth bounded GPU backpressure across ALL
     * CPU/GPU ratios (prevents unbounded headless pushbuffer freezes & fast-CPU/slow-GPU races). */
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_COPY_TRANSFER3D, 0u, 14u);
    p[1]  = res_id; /* dst_handle */
    p[2]  = 0u;     /* level */
    p[3]  = 0u;     /* usage */
    p[4]  = bytes;  /* stride */
    p[5]  = 0u;     /* layer_stride */
    p[6]  = off;    /* box.x */
    p[7]  = 0u;     /* box.y */
    p[8]  = 0u;     /* box.z */
    p[9]  = bytes;  /* box.w */
    p[10] = 1u;     /* box.h */
    p[11] = 1u;     /* box.d */
    p[12] = res_id; /* src_res_handle (same resource's guest PR_SHARED backing iovec) */
    p[13] = off;    /* src_res_offset */
    p[14] = VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED;
    return 15u;
}

/* Prepend coalesced VIRGL_CCMD_COPY_TRANSFER3D commands for all pending + active ring slots right before ctx->cb (0 memmove!) */
static uint32_t cb_build_transfer_prefix(d3d_ctx_t *ctx, uint8_t *out_vb_mask,
                                         uint8_t *out_ib_mask, uint8_t *out_ubo_mask,
                                         uint32_t *out_vb_bytes, uint32_t *out_ib_bytes,
                                         uint32_t *out_ubo_bytes) {
    uint8_t vbi  = ctx->vb_buf_idx;
    uint8_t ibi  = ctx->ib_buf_idx;
    uint8_t uboi = ctx->ubo_buf_idx;
    uint8_t vb_m = 0u, ib_m = 0u, ubo_m = 0u;
    uint32_t vb_b = 0u, ib_b = 0u, ubo_b = 0u;
    uint32_t n_xfers = 0u, s, prefix_dw;
    uint32_t *p;

    for (s = 0u; s < DYN_RING_SLOTS; s++) {
        uint32_t lo = (s == vbi) ? ctx->vb_batch_start : ctx->vb_pend_start[s];
        uint32_t hi = (s == vbi) ? ctx->vb_cursor      : ctx->vb_pend_end[s];
        if (ctx->vb_backing[s] != NULL && hi > lo) {
            vb_m |= (uint8_t)(1u << s);
            vb_b += hi - lo;
            n_xfers++;
        }
        lo = (s == ibi) ? ctx->ib_batch_start : ctx->ib_pend_start[s];
        hi = (s == ibi) ? ctx->ib_cursor      : ctx->ib_pend_end[s];
        if (ctx->ib_backing[s] != NULL && hi > lo) {
            ib_m |= (uint8_t)(1u << s);
            ib_b += hi - lo;
            n_xfers++;
        }
        lo = (s == uboi) ? ctx->ubo_batch_start : ctx->ubo_pend_start[s];
        hi = (s == uboi) ? ctx->ubo_cursor      : ctx->ubo_pend_end[s];
        if (ctx->ubo_backing[s] != NULL && hi > lo) {
            ubo_m |= (uint8_t)(1u << s);
            ubo_b += hi - lo;
            n_xfers++;
        }
    }
    prefix_dw = n_xfers * 15u;
    p = ctx->cb - prefix_dw;
    for (s = 0u; s < DYN_RING_SLOTS; s++) {
        if (vb_m & (1u << s)) {
            uint32_t lo = (s == vbi) ? ctx->vb_batch_start : ctx->vb_pend_start[s];
            uint32_t hi = (s == vbi) ? ctx->vb_cursor      : ctx->vb_pend_end[s];
            p += cb_write_transfer3d(p, ctx->vb_res_id[s], lo, hi - lo);
        }
        if (ib_m & (1u << s)) {
            uint32_t lo = (s == ibi) ? ctx->ib_batch_start : ctx->ib_pend_start[s];
            uint32_t hi = (s == ibi) ? ctx->ib_cursor      : ctx->ib_pend_end[s];
            p += cb_write_transfer3d(p, ctx->ib_res_id[s], lo, hi - lo);
        }
        if (ubo_m & (1u << s)) {
            uint32_t lo = (s == uboi) ? ctx->ubo_batch_start : ctx->ubo_pend_start[s];
            uint32_t hi = (s == uboi) ? ctx->ubo_cursor      : ctx->ubo_pend_end[s];
            p += cb_write_transfer3d(p, ctx->ubo_res_id[s], lo, hi - lo);
        }
    }
    *out_vb_mask  = vb_m;
    *out_ib_mask  = ib_m;
    *out_ubo_mask = ubo_m;
    if (out_vb_bytes)  *out_vb_bytes  = vb_b;
    if (out_ib_bytes)  *out_ib_bytes  = ib_b;
    if (out_ubo_bytes) *out_ubo_bytes = ubo_b;
    return prefix_dw;
}

static inline void cb_commit_transfer_masks(d3d_ctx_t *ctx, uint8_t vb_m, uint8_t ib_m, uint8_t ubo_m) {
    uint32_t s;
    for (s = 0u; s < DYN_RING_SLOTS; s++) {
        if (vb_m & (1u << s)) {
            if (s == ctx->vb_buf_idx) ctx->vb_batch_start = ctx->vb_cursor;
            else { ctx->vb_pend_start[s] = 0u; ctx->vb_pend_end[s] = 0u; }
            ctx->vb_slot_epoch[s] = ctx->pres_epoch;
        }
        if (ib_m & (1u << s)) {
            if (s == ctx->ib_buf_idx) ctx->ib_batch_start = ctx->ib_cursor;
            else { ctx->ib_pend_start[s] = 0u; ctx->ib_pend_end[s] = 0u; }
            ctx->ib_slot_epoch[s] = ctx->pres_epoch;
        }
        if (ubo_m & (1u << s)) {
            if (s == ctx->ubo_buf_idx) ctx->ubo_batch_start = ctx->ubo_cursor;
            else { ctx->ubo_pend_start[s] = 0u; ctx->ubo_pend_end[s] = 0u; }
            ctx->ubo_slot_epoch[s] = ctx->pres_epoch;
        }
    }
}

/* cb_flush_ex declared in viogpu_d3d_int.h */

#ifdef VIOGPU_PROF
typedef struct {
    uint64_t win_start_tsc;
    uint64_t last_pres_tsc;
    uint64_t frame_cyc;
    uint64_t dp2_cyc;
    uint64_t bind_slow_cyc;
    uint64_t tex_cyc;
    uint64_t ffp_vs_cyc;
    uint64_t ffp_vsc_cyc;
    uint64_t ffp_fs_cyc;
    uint64_t draw_idx_cyc;
    uint64_t draw_non_cyc;
    uint64_t vb_lock_cyc;
    uint64_t cb_flush_cyc;
    uint64_t pres_cyc;
    uint32_t frames;
    uint32_t dp2_calls;
    uint32_t draws_idx, draws_nonidx, draws_prim2, draws_vs_prog;
    uint32_t bind_fast, bind_slow;
    uint32_t ffp_vs_full, ffp_vs_const, ffp_fs, vs_prog_bind, vs_ubo, ps_prog;
    uint32_t tex_bind, samp_bind, blend_bind, dsa_bind, rast_bind;
    uint32_t vb_locks, vb_disc, vb_noov, vb_append;
    uint32_t dyn_vb_bytes, dyn_ib_bytes, ubo_bytes, cb_dwords;
    uint32_t cb_flushes, cb_sync_flushes;
    uint32_t op_rs, op_tss, op_xform, op_light, op_mat, op_vsc, op_stream, op_ib;
} d3d_prof_t;

static d3d_prof_t g_prof;
dx9_prof_t g_dx9_prof;

static inline uint64_t prof_rdtsc(void) {
    uint64_t t;
    __asm__ volatile ("rdtsc" : "=A"(t));
    return t;
}

static void prof_cat_u32(char *dst, uint32_t maxn, uint32_t v) {
    char tmp[12];
    int i = 0, j;
    if (v == 0u) { d3d_strcat(dst, maxn, "0"); return; }
    while (v > 0u && i < 11) { tmp[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (j = 0; j < i / 2; j++) { char c = tmp[j]; tmp[j] = tmp[i - 1 - j]; tmp[i - 1 - j] = c; }
    tmp[i] = '\0';
    d3d_strcat(dst, maxn, tmp);
}

static uint32_t prof_pct(uint64_t part, uint64_t tot) {
    if (tot == 0u) return 0u;
    /* shift down so 32-bit div avoids libgcc udivdi3 bloat */
    while (tot > 0x00FFFFFFULL) { part >>= 4; tot >>= 4; }
    if (tot == 0u) return 0u;
    return (uint32_t)((part * 100u) / tot);
}

static __attribute__((noinline)) void prof_emit_line(HANDLE hGpu, const char *s) {
    DWORD br = 0;
    uint32_t n = d3d_strlen(s) + 1u;
    if (n > 256u) n = 256u;
    DeviceIoControl(hGpu, IOCTL_VIOGPU_DBG_LOG, (LPVOID)s, n, NULL, 0, &br, NULL);
}

static __attribute__((noinline)) void prof_maybe_dump(HANDLE hGpu, uint64_t now_tsc) {
    uint64_t dt;
    uint32_t f;
    if (g_prof.win_start_tsc == 0u) {
        g_prof.win_start_tsc = now_tsc;
        return;
    }
    dt = now_tsc - g_prof.win_start_tsc;
    f  = g_prof.frames;
    if (f < 40u || (dt < 7000000000ULL && f < 1500u)) return;
    {
        char line[248];
        uint64_t fc = g_prof.frame_cyc ? g_prof.frame_cyc : dt;
        uint32_t cyc_per_f_k = (uint32_t)((fc >> 10) / f);
        uint32_t fps_est = cyc_per_f_k ? (uint32_t)(3418000u / cyc_per_f_k) : 0u;
        uint64_t drv = g_prof.dp2_cyc + g_prof.vb_lock_cyc + g_prof.pres_cyc;
        uint64_t app = (fc > drv) ? (fc - drv) : 0u;

        line[0] = '\0';
        d3d_strcat(line, sizeof(line), "[PROF1] f="); prof_cat_u32(line, sizeof(line), f);
        d3d_strcat(line, sizeof(line), " fps~"); prof_cat_u32(line, sizeof(line), fps_est);
        d3d_strcat(line, sizeof(line), " kcyc/f="); prof_cat_u32(line, sizeof(line), cyc_per_f_k);
        d3d_strcat(line, sizeof(line), " | dp2="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.dp2_cyc, fc));
        d3d_strcat(line, sizeof(line), "%(bs="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.bind_slow_cyc, fc));
        d3d_strcat(line, sizeof(line), "% tx="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.tex_cyc, fc));
        d3d_strcat(line, sizeof(line), "% vs="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.ffp_vs_cyc, fc));
        d3d_strcat(line, sizeof(line), "% vc="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.ffp_vsc_cyc, fc));
        d3d_strcat(line, sizeof(line), "% fs="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.ffp_fs_cyc, fc));
        d3d_strcat(line, sizeof(line), "% di="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.draw_idx_cyc, fc));
        d3d_strcat(line, sizeof(line), "% dn="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.draw_non_cyc, fc));
        d3d_strcat(line, sizeof(line), "%) vbl="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.vb_lock_cyc, fc));
        d3d_strcat(line, sizeof(line), "% fl="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.cb_flush_cyc, fc));
        d3d_strcat(line, sizeof(line), "% pr="); prof_cat_u32(line, sizeof(line), prof_pct(g_prof.pres_cyc, fc));
        d3d_strcat(line, sizeof(line), "% app="); prof_cat_u32(line, sizeof(line), prof_pct(app, fc));
        d3d_strcat(line, sizeof(line), "%\r\n");
        prof_emit_line(hGpu, line);

        line[0] = '\0';
        d3d_strcat(line, sizeof(line), "[PROF2] /f: dp2="); prof_cat_u32(line, sizeof(line), g_prof.dp2_calls / f);
        d3d_strcat(line, sizeof(line), " idx="); prof_cat_u32(line, sizeof(line), g_prof.draws_idx / f);
        d3d_strcat(line, sizeof(line), " non="); prof_cat_u32(line, sizeof(line), g_prof.draws_nonidx / f);
        d3d_strcat(line, sizeof(line), " p2="); prof_cat_u32(line, sizeof(line), g_prof.draws_prim2 / f);
        d3d_strcat(line, sizeof(line), " vsp="); prof_cat_u32(line, sizeof(line), g_prof.draws_vs_prog / f);
        d3d_strcat(line, sizeof(line), " bf="); prof_cat_u32(line, sizeof(line), g_prof.bind_fast / f);
        d3d_strcat(line, sizeof(line), " bs="); prof_cat_u32(line, sizeof(line), g_prof.bind_slow / f);
        d3d_strcat(line, sizeof(line), " fvf="); prof_cat_u32(line, sizeof(line), g_prof.ffp_vs_full / f);
        d3d_strcat(line, sizeof(line), " fvc="); prof_cat_u32(line, sizeof(line), g_prof.ffp_vs_const / f);
        d3d_strcat(line, sizeof(line), " ffs="); prof_cat_u32(line, sizeof(line), g_prof.ffp_fs / f);
        d3d_strcat(line, sizeof(line), " vpb="); prof_cat_u32(line, sizeof(line), g_prof.vs_prog_bind / f);
        d3d_strcat(line, sizeof(line), " ubo="); prof_cat_u32(line, sizeof(line), g_prof.vs_ubo / f);
        d3d_strcat(line, sizeof(line), " ps="); prof_cat_u32(line, sizeof(line), g_prof.ps_prog / f);
        d3d_strcat(line, sizeof(line), " tx="); prof_cat_u32(line, sizeof(line), g_prof.tex_bind / f);
        d3d_strcat(line, sizeof(line), " sm="); prof_cat_u32(line, sizeof(line), g_prof.samp_bind / f);
        d3d_strcat(line, sizeof(line), " bl="); prof_cat_u32(line, sizeof(line), g_prof.blend_bind / f);
        d3d_strcat(line, sizeof(line), " ds="); prof_cat_u32(line, sizeof(line), g_prof.dsa_bind / f);
        d3d_strcat(line, sizeof(line), " rs="); prof_cat_u32(line, sizeof(line), g_prof.rast_bind / f);
        d3d_strcat(line, sizeof(line), "\r\n");
        prof_emit_line(hGpu, line);

        line[0] = '\0';
        d3d_strcat(line, sizeof(line), "[PROF3] /f: vbl="); prof_cat_u32(line, sizeof(line), g_prof.vb_locks / f);
        d3d_strcat(line, sizeof(line), "(d="); prof_cat_u32(line, sizeof(line), g_prof.vb_disc / f);
        d3d_strcat(line, sizeof(line), " n="); prof_cat_u32(line, sizeof(line), g_prof.vb_noov / f);
        d3d_strcat(line, sizeof(line), " a="); prof_cat_u32(line, sizeof(line), g_prof.vb_append / f);
        d3d_strcat(line, sizeof(line), ") dvb="); prof_cat_u32(line, sizeof(line), (g_prof.dyn_vb_bytes / f) >> 10);
        d3d_strcat(line, sizeof(line), "K dib="); prof_cat_u32(line, sizeof(line), (g_prof.dyn_ib_bytes / f) >> 10);
        d3d_strcat(line, sizeof(line), "K ubo="); prof_cat_u32(line, sizeof(line), (g_prof.ubo_bytes / f) >> 10);
        d3d_strcat(line, sizeof(line), "K cb="); prof_cat_u32(line, sizeof(line), g_prof.cb_dwords / f);
        d3d_strcat(line, sizeof(line), "dw fl="); prof_cat_u32(line, sizeof(line), g_prof.cb_flushes);
        d3d_strcat(line, sizeof(line), "(s="); prof_cat_u32(line, sizeof(line), g_prof.cb_sync_flushes);
        d3d_strcat(line, sizeof(line), ") ops:rs="); prof_cat_u32(line, sizeof(line), g_prof.op_rs / f);
        d3d_strcat(line, sizeof(line), " tss="); prof_cat_u32(line, sizeof(line), g_prof.op_tss / f);
        d3d_strcat(line, sizeof(line), " xf="); prof_cat_u32(line, sizeof(line), g_prof.op_xform / f);
        d3d_strcat(line, sizeof(line), " lt="); prof_cat_u32(line, sizeof(line), g_prof.op_light / f);
        d3d_strcat(line, sizeof(line), " mt="); prof_cat_u32(line, sizeof(line), g_prof.op_mat / f);
        d3d_strcat(line, sizeof(line), " vsc="); prof_cat_u32(line, sizeof(line), g_prof.op_vsc / f);
        d3d_strcat(line, sizeof(line), " st="); prof_cat_u32(line, sizeof(line), g_prof.op_stream / f);
        d3d_strcat(line, sizeof(line), " ib="); prof_cat_u32(line, sizeof(line), g_prof.op_ib / f);
        d3d_strcat(line, sizeof(line), "\r\n");
        prof_emit_line(hGpu, line);

        line[0] = '\0';
        d3d_strcat(line, sizeof(line), "[PROF4] /f: t1="); prof_cat_u32(line, sizeof(line), g_dx9_prof.t1 / f);
        d3d_strcat(line, sizeof(line), " t2="); prof_cat_u32(line, sizeof(line), g_dx9_prof.t2 / f);
        d3d_strcat(line, sizeof(line), " t3="); prof_cat_u32(line, sizeof(line), g_dx9_prof.t3 / f);
        d3d_strcat(line, sizeof(line), " t4="); prof_cat_u32(line, sizeof(line), g_dx9_prof.t4 / f);
        d3d_strcat(line, sizeof(line), " ni="); prof_cat_u32(line, sizeof(line), g_dx9_prof.ni / f);
        d3d_strcat(line, sizeof(line), " miss(svb="); prof_cat_u32(line, sizeof(line), g_dx9_prof.m_svb / f);
        d3d_strcat(line, sizeof(line), " sib="); prof_cat_u32(line, sizeof(line), g_dx9_prof.m_sib / f);
        d3d_strcat(line, sizeof(line), " bnd="); prof_cat_u32(line, sizeof(line), g_dx9_prof.m_bnd / f);
        d3d_strcat(line, sizeof(line), ") ve="); prof_cat_u32(line, sizeof(line), g_dx9_prof.ve_hit / f);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.ve_miss / f);
        d3d_strcat(line, sizeof(line), " vbo="); prof_cat_u32(line, sizeof(line), g_dx9_prof.vbo_1 / f);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.vbo_m / f);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.vbo_miss / f);
        d3d_strcat(line, sizeof(line), " ubo="); prof_cat_u32(line, sizeof(line), g_dx9_prof.ubo_vs / f);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.ubo_ps / f);
        d3d_strcat(line, sizeof(line), " dr="); prof_cat_u32(line, sizeof(line), g_dx9_prof.vb_drain);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.ib_drain);
        d3d_strcat(line, sizeof(line), "/"); prof_cat_u32(line, sizeof(line), g_dx9_prof.ubo_drain);
        d3d_strcat(line, sizeof(line), "\r\n");
        prof_emit_line(hGpu, line);
    }
    d3d_zero(&g_prof, sizeof(g_prof));
    d3d_zero(&g_dx9_prof, sizeof(g_dx9_prof));
    g_prof.win_start_tsc = now_tsc;
    g_prof.last_pres_tsc = now_tsc;
}
#endif /* VIOGPU_PROF */

void cb_flush_ex(d3d_ctx_t *ctx, int sync_drain) {
    viogpu_submit_3d_t *hdr;
    DWORD br = 0;
    uint32_t prefix_dw = 0u, total_dw, vb_b = 0u, ib_b = 0u, ubo_b = 0u;
    uint8_t vb_m = 0u, ib_m = 0u, ubo_m = 0u;
#ifdef VIOGPU_PROF
    uint64_t t0 = prof_rdtsc();
#endif
    if (!ctx || ctx->hGpu == INVALID_HANDLE_VALUE) return;
    if (ctx->cb_dwords == 0u) {
        if (!sync_drain) return;
        hdr = (viogpu_submit_3d_t *)ctx->submit_buf;
        hdr->ctx_id = ctx->ctx_id | VIOGPU_SUBMIT_F_SYNC;
        hdr->size   = 0u;
        DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_SUBMIT_3D,
                        hdr, (DWORD)sizeof(*hdr), NULL, 0, &br, NULL);
        ctx_mark_all_slots_idle(ctx);
#ifdef VIOGPU_PROF
        g_prof.cb_flushes++;
        g_prof.cb_sync_flushes++;
        g_prof.cb_flush_cyc += prof_rdtsc() - t0;
#endif
        return;
    }
    prefix_dw = cb_build_transfer_prefix(ctx, &vb_m, &ib_m, &ubo_m, &vb_b, &ib_b, &ubo_b);
    total_dw  = prefix_dw + ctx->cb_dwords;
#ifdef VIOGPU_PROF
    g_prof.dyn_vb_bytes += vb_b;
    g_prof.dyn_ib_bytes += ib_b;
    g_prof.ubo_bytes    += ubo_b;
    g_prof.cb_dwords    += total_dw;
    g_prof.cb_flushes++;
    if (sync_drain) g_prof.cb_sync_flushes++;
#endif
    hdr = (viogpu_submit_3d_t *)((uint8_t *)(ctx->cb - prefix_dw) - sizeof(*hdr));
    hdr->ctx_id = ctx->ctx_id | (sync_drain ? VIOGPU_SUBMIT_F_SYNC : 0u);
    hdr->size   = total_dw * 4u;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_SUBMIT_3D,
                    hdr, (DWORD)(sizeof(*hdr) + hdr->size),
                    NULL, 0, &br, NULL);
    cb_commit_transfer_masks(ctx, vb_m, ib_m, ubo_m);
    ctx->cb_dwords = 0u;
    if (sync_drain) {
        ctx_mark_all_slots_idle(ctx);
    }
#ifdef VIOGPU_PROF
    g_prof.cb_flush_cyc += prof_rdtsc() - t0;
#endif
}

void cb_flush(d3d_ctx_t *ctx) {
    cb_flush_ex(ctx, 0);
}

/* Fused SUBMIT_3D + PRESENT_3D (1 DeviceIoControl + 1 KVM doorbell kick per fullscreen frame!) */
static int cb_submit_and_present(d3d_ctx_t *ctx, uint32_t scanout_id, uint32_t res_id,
                                 uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    viogpu_submit_present_3d_t *hdr;
    DWORD br = 0;
    uint32_t prefix_dw = 0u, total_dw = 0u, vb_b = 0u, ib_b = 0u, ubo_b = 0u;
    uint8_t vb_m = 0u, ib_m = 0u, ubo_m = 0u;
#ifdef VIOGPU_PROF
    uint64_t t0 = prof_rdtsc();
#endif
    if (!ctx || ctx->hGpu == INVALID_HANDLE_VALUE) return 0;
    if (ctx->cb_dwords > 0u) {
        prefix_dw = cb_build_transfer_prefix(ctx, &vb_m, &ib_m, &ubo_m, &vb_b, &ib_b, &ubo_b);
        total_dw  = prefix_dw + ctx->cb_dwords;
#ifdef VIOGPU_PROF
        g_prof.dyn_vb_bytes += vb_b;
        g_prof.dyn_ib_bytes += ib_b;
        g_prof.ubo_bytes    += ubo_b;
        g_prof.cb_dwords    += total_dw;
#endif
    }
    hdr = (viogpu_submit_present_3d_t *)((uint8_t *)(ctx->cb - prefix_dw) - sizeof(*hdr));
    hdr->ctx_id     = ctx->ctx_id;
    hdr->size       = total_dw * 4u;
    hdr->scanout_id = scanout_id;
    hdr->res_id     = res_id;
    hdr->x          = x;
    hdr->y          = y;
    hdr->width      = w;
    hdr->height     = h;
    if (DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_SUBMIT_AND_PRESENT_3D,
                        hdr, (DWORD)(sizeof(*hdr) + hdr->size),
                        NULL, 0, &br, NULL)) {
        cb_commit_transfer_masks(ctx, vb_m, ib_m, ubo_m);
        ctx->cb_dwords = 0u;
#ifdef VIOGPU_PROF
        {
            uint64_t t1 = prof_rdtsc();
            g_prof.pres_cyc += (t1 - t0);
            if (g_prof.last_pres_tsc != 0u && (t1 - g_prof.last_pres_tsc) < 1000000000ULL) {
                g_prof.frame_cyc += (t1 - g_prof.last_pres_tsc);
                g_prof.frames++;
            } else {
                d3d_zero(&g_prof, sizeof(g_prof));
                d3d_zero(&g_dx9_prof, sizeof(g_dx9_prof));
                g_prof.win_start_tsc = t1;
            }
            g_prof.last_pres_tsc = t1;
            prof_maybe_dump(ctx->hGpu, t1);
        }
#endif
        return 1;
    }
    /* Graceful fallback if an older VIOGPU9.VXD without IOCTL 0x2E is loaded */
    {
        viogpu_scanout_req_t preq;
        cb_flush(ctx);
        preq.scanout_id = scanout_id;
        preq.res_id     = res_id;
        preq.x          = x;
        preq.y          = y;
        preq.width      = w;
        preq.height     = h;
        return DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_PRESENT_3D,
                               &preq, sizeof(preq), NULL, 0, &br, NULL) ? 1 : 0;
    }
}

void cb_create_shader(d3d_ctx_t *ctx, uint32_t handle, uint32_t type, const char *tgsi) {
    uint32_t slen = d3d_strlen(tgsi) + 1u;
    uint32_t td = (slen + 3u) >> 2;
    uint32_t ntok = (slen >> 1) + 512u;
    if (ntok > 16384u) ntok = 16384u;
    cb_ensure(ctx, 6u + td);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SHADER, 5u + td));
    cb_push(ctx, handle);
    cb_push(ctx, type);
    cb_push(ctx, slen);
    cb_push(ctx, ntok);
    cb_push(ctx, 0u);
    if (td > 0u) {
        ctx->cb[ctx->cb_dwords + td - 1u] = 0u;
        d3d_memcpy(&ctx->cb[ctx->cb_dwords], tgsi, slen);
        ctx->cb_dwords += td;
    }
}

int gpu_create_res_3d(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                             uint32_t w, uint32_t h, uint32_t d, uint32_t array_size, uint32_t last_level,
                             uint32_t backing_sz, viogpu_res_info_t *out) {
    viogpu_res_create_3d_t req;
    viogpu_ctx_res_t att;
    DWORD br = 0;
    d3d_zero(&req, sizeof(req));
    req.target       = target;
    req.format       = fmt;
    req.bind         = bind;
    req.width        = w;
    req.height       = h;
    req.depth        = d ? d : 1u;
    req.array_size   = array_size ? array_size : 1u;
    req.last_level   = last_level;
    req.backing_size = backing_sz;
    d3d_zero(out, sizeof(*out));
    if (!DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_RES_CREATE_3D,
                         &req, sizeof(req), out, sizeof(*out), &br, NULL) || out->res_id == 0) {
        return 0;
    }
    att.ctx_id = ctx->ctx_id;
    att.res_id = out->res_id;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);
    return 1;
}

int gpu_create_res_arr(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                              uint32_t w, uint32_t h, uint32_t array_size, uint32_t last_level,
                              uint32_t backing_sz, viogpu_res_info_t *out) {
    return gpu_create_res_3d(ctx, target, fmt, bind, w, h, 1u, array_size, last_level, backing_sz, out);
}

int gpu_create_res_ex(d3d_ctx_t *ctx, uint32_t target, uint32_t fmt, uint32_t bind,
                             uint32_t w, uint32_t h, uint32_t last_level,
                             uint32_t backing_sz, viogpu_res_info_t *out) {
    return gpu_create_res_arr(ctx, target, fmt, bind, w, h, 1u, last_level, backing_sz, out);
}

void gpu_destroy_res(d3d_ctx_t *ctx, uint32_t res_id) {
    viogpu_ctx_res_t det;
    DWORD br = 0;
    if (!ctx || !res_id || ctx->hGpu == INVALID_HANDLE_VALUE) return;
    det.ctx_id = ctx->ctx_id;
    det.res_id = res_id;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_CTX_DETACH, &det, sizeof(det), NULL, 0, &br, NULL);
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_RES_UNREF, &res_id, 4u, NULL, 0, &br, NULL);
}

/* [Wave 2] Deferred zombie resource destruction: avoids mid-frame cb_flush + sync CTX_DETACH/RES_UNREF stalls! */
static void ctx_drain_zombies(d3d_ctx_t *ctx, int force_all) {
    uint32_t i, keep = 0u, keep_bytes = 0u;
    if (!ctx || ctx->zombie_n == 0u) return;
    if (force_all) {
        cb_flush_ex(ctx, 1);
        for (i = 0u; i < ctx->zombie_n; i++) {
            gpu_destroy_res(ctx, ctx->zombie_res[i]);
        }
        ctx->zombie_n     = 0u;
        ctx->zombie_bytes = 0u;
        return;
    }
    for (i = 0u; i < ctx->zombie_n; i++) {
        if (!slot_epoch_busy(ctx->zombie_epoch[i], ctx->pres_done_epoch)) {
            gpu_destroy_res(ctx, ctx->zombie_res[i]);
        } else {
            if (keep != i) {
                ctx->zombie_res[keep]     = ctx->zombie_res[i];
                ctx->zombie_epoch[keep]   = ctx->zombie_epoch[i];
                ctx->zombie_backing[keep] = ctx->zombie_backing[i];
            }
            keep_bytes += ctx->zombie_backing[keep];
            keep++;
        }
    }
    ctx->zombie_n     = keep;
    ctx->zombie_bytes = keep_bytes;
}

void ctx_defer_destroy_res(d3d_ctx_t *ctx, uint32_t res_id, uint32_t backing_bytes) {
    if (!ctx || !res_id) return;
    if (ctx->zombie_n >= MAX_ZOMBIE_RES || ctx->zombie_bytes + backing_bytes > ZOMBIE_BYTES_LIMIT) {
        ctx_drain_zombies(ctx, 0);
        if (ctx->zombie_n >= MAX_ZOMBIE_RES || ctx->zombie_bytes + backing_bytes > ZOMBIE_BYTES_LIMIT) {
            ctx_drain_zombies(ctx, 1);
        }
    }
    ctx->zombie_res[ctx->zombie_n]     = res_id;
    ctx->zombie_epoch[ctx->zombie_n]   = ctx->pres_epoch;
    ctx->zombie_backing[ctx->zombie_n] = backing_bytes;
    ctx->zombie_n++;
    ctx->zombie_bytes += backing_bytes;
}

void gpu_xfer_to_3d_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                        uint32_t x, uint32_t y, uint32_t z,
                        uint32_t w, uint32_t h, uint32_t d,
                        uint32_t stride, uint32_t layer_stride, uint32_t off) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    d3d_zero(&xfer, sizeof(xfer));
    xfer.ctx_id       = ctx->ctx_id;
    xfer.res_id       = res_id;
    xfer.level        = level;
    xfer.x            = x;
    xfer.y            = y;
    xfer.z            = z;
    xfer.w            = w;
    xfer.h            = h;
    xfer.d            = d ? d : 1u;
    xfer.stride       = stride;
    xfer.layer_stride = layer_stride;
    xfer.offset_lo    = off;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_TRANSFER_TO_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
}

static void gpu_xfer_to_3d_layer(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                                 uint32_t x, uint32_t y, uint32_t z,
                                 uint32_t w, uint32_t h,
                                 uint32_t stride, uint32_t off) {
    gpu_xfer_to_3d_box(ctx, res_id, level, x, y, z, w, h, 1u, stride, 0u, off);
}

static void gpu_xfer_to_3d_lvl(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                               uint32_t stride, uint32_t off) {
    gpu_xfer_to_3d_box(ctx, res_id, level, x, y, 0u, w, h, 1u, stride, 0u, off);
}

void gpu_xfer_from_3d_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                          uint32_t x, uint32_t y, uint32_t z,
                          uint32_t w, uint32_t h, uint32_t d,
                          uint32_t stride, uint32_t layer_stride, uint32_t off) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    d3d_zero(&xfer, sizeof(xfer));
    xfer.ctx_id       = ctx->ctx_id;
    xfer.res_id       = res_id;
    xfer.level        = level;
    xfer.x            = x;
    xfer.y            = y;
    xfer.z            = z;
    xfer.w            = w;
    xfer.h            = h;
    xfer.d            = d ? d : 1u;
    xfer.stride       = stride;
    xfer.layer_stride = layer_stride;
    xfer.offset_lo    = off;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
}

void cb_inline_write_tex_box(d3d_ctx_t *ctx, uint32_t res_id, uint32_t level,
                                    uint32_t x, uint32_t y, uint32_t z,
                                    uint32_t w, uint32_t h, uint32_t d,
                                    uint32_t stride, uint32_t layer_stride,
                                    const void *src, uint32_t bytes) {
    uint32_t ndw = (bytes + 3u) >> 2;
    if (!bytes) return;
    cb_ensure(ctx, 12u + ndw);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
    cb_push(ctx, res_id);
    cb_push(ctx, level);
    cb_push(ctx, 0u);
    cb_push(ctx, stride);
    cb_push(ctx, layer_stride);
    cb_push(ctx, x);
    cb_push(ctx, y);
    cb_push(ctx, z);
    cb_push(ctx, w);
    cb_push(ctx, h);
    cb_push(ctx, d ? d : 1u);
    ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
    d3d_memcpy(&ctx->cb[ctx->cb_dwords], src, bytes);
    ctx->cb_dwords += ndw;
}

static void cb_copy_buffer_region(d3d_ctx_t *ctx, uint32_t dst_res, uint32_t dst_off,
                                  uint32_t src_res, uint32_t src_off, uint32_t len) {
    uint32_t *p;
    if (!len || !dst_res || !src_res) return;
    p = cb_alloc(ctx, 14u);
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u);
    p[1]  = dst_res; p[2] = 0u; p[3] = dst_off; p[4] = 0u; p[5] = 0u;
    p[6]  = src_res; p[7] = 0u; p[8] = src_off; p[9] = 0u; p[10] = 0u;
    p[11] = len;     p[12] = 1u; p[13] = 1u;
}

static inline void ctx_invalidate_dyn_vb_cache(d3d_ctx_t *ctx) {
    if (ctx->dyn_vb_cache_any) {
        uint32_t i;
        for (i = 0u; i < VS8_MAX_STREAMS; i++) ctx->dyn_vb_cache[i].valid = 0u;
        ctx->dyn_vb_cache_any = 0u;
    }
}

static inline uint32_t align_up_stride(uint32_t cursor, uint32_t stride) {
    if (stride == 0u) return (cursor + 15u) & ~15u;
    if (__builtin_expect((stride & (stride - 1u)) == 0u, 1)) {
        return (cursor + stride - 1u) & ~(stride - 1u);
    }
    {
        uint32_t rem = cursor % stride;
        return rem ? (cursor + (stride - rem)) : cursor;
    }
}

static inline int stride_div_exact(uint32_t off, uint32_t stride, uint32_t *out_q) {
    if (off == 0u) { *out_q = 0u; return 1; }
    if (__builtin_expect((stride & (stride - 1u)) == 0u, 1)) {
        if (off & (stride - 1u)) return 0;
        *out_q = off >> (uint32_t)__builtin_ctz(stride);
        return 1;
    }
    if ((off % stride) != 0u) return 0;
    *out_q = off / stride;
    return 1;
}

static inline uint32_t u32_div_stride(uint32_t n, uint32_t stride) {
    if (__builtin_expect((stride & (stride - 1u)) == 0u, 1)) {
        return n >> (uint32_t)__builtin_ctz(stride);
    }
    return n / stride;
}

void ctx_set_vertex_buffers(d3d_ctx_t *ctx, uint32_t n,
                                   const uint32_t *res_ids,
                                   const uint32_t *strides,
                                   const uint32_t *offsets) {
    uint32_t i;
    uint32_t *p;
    if (n > VS8_MAX_STREAMS) n = VS8_MAX_STREAMS;
    for (i = 0u; i < n; i++) {
        uint32_t r = res_ids[i];
        if (r != 0u) {
            uint32_t s;
            for (s = 0u; s < ctx->vb_num_slots; s++) {
                if (r == ctx->vb_res_id[s]) { ctx->vb_slot_epoch[s] = ctx->pres_epoch; break; }
            }
        }
    }
    if (ctx->bound_vb_n == n) {
        int same = 1;
        for (i = 0u; i < n; i++) {
            if (ctx->bound_vb[i].res_id != res_ids[i] ||
                ctx->bound_vb[i].stride != strides[i] ||
                ctx->bound_vb[i].offset != offsets[i]) {
                same = 0;
                break;
            }
        }
        if (same) return;
    }
    p = cb_alloc(ctx, 1u + n * 3u);
    *p++ = VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, n * 3u);
    for (i = 0u; i < n; i++) {
        p[0] = strides[i];
        p[1] = offsets[i];
        p[2] = res_ids[i];
        p += 3;
        ctx->bound_vb[i].res_id = res_ids[i];
        ctx->bound_vb[i].stride = strides[i];
        ctx->bound_vb[i].offset = offsets[i];
    }
    ctx->bound_vb_n = n;
}

static inline void ctx_set_vertex_buffer1(d3d_ctx_t *ctx, uint32_t res_id,
                                          uint32_t stride, uint32_t offset) {
    if (res_id != 0u) {
        if (res_id == ctx->vb_res_id[ctx->vb_buf_idx]) {
            ctx->vb_slot_epoch[ctx->vb_buf_idx] = ctx->pres_epoch;
        } else {
            uint32_t s;
            for (s = 0u; s < ctx->vb_num_slots; s++) {
                if (res_id == ctx->vb_res_id[s]) { ctx->vb_slot_epoch[s] = ctx->pres_epoch; break; }
            }
        }
    }
    if (__builtin_expect(ctx->bound_vb_n == 1u &&
                         ctx->bound_vb[0].res_id == res_id &&
                         ctx->bound_vb[0].stride == stride &&
                         ctx->bound_vb[0].offset == offset, 1)) {
        return;
    }
    {
        uint32_t *p = cb_alloc(ctx, 4u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u);
        p[1] = stride;
        p[2] = offset;
        p[3] = res_id;
        ctx->bound_vb[0].res_id = res_id;
        ctx->bound_vb[0].stride = stride;
        ctx->bound_vb[0].offset = offset;
        ctx->bound_vb_n = 1u;
    }
}

static inline void ctx_set_index_buffer(d3d_ctx_t *ctx, uint32_t res_id,
                                        uint32_t stride, uint32_t offset) {
    if (res_id != 0u) {
        if (res_id == ctx->ib_res_id[ctx->ib_buf_idx]) {
            ctx->ib_slot_epoch[ctx->ib_buf_idx] = ctx->pres_epoch;
        } else {
            uint32_t s;
            for (s = 0u; s < ctx->ib_num_slots; s++) {
                if (res_id == ctx->ib_res_id[s]) { ctx->ib_slot_epoch[s] = ctx->pres_epoch; break; }
            }
        }
    }
    if (__builtin_expect(ctx->bound_ib_res == res_id &&
                         ctx->bound_ib_stride == stride &&
                         ctx->bound_ib_off == offset, 1)) {
        return;
    }
    {
        uint32_t *p = cb_alloc(ctx, 4u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_INDEX_BUFFER, 0u, 3u);
        p[1] = res_id;
        p[2] = stride;
        p[3] = offset;
        ctx->bound_ib_res    = res_id;
        ctx->bound_ib_stride = stride;
        ctx->bound_ib_off    = offset;
    }
}

/* [Wave C + Batch 2 + Wave 2] Triple-buffered ring VB/IB/UBO reset with exact present-epoch tracking:
 * Rotating across 3 slots lets a mid-frame wrap land on epoch N-2 <= pres_done_epoch with ZERO sync stalls! */
static inline uint8_t ring_next_slot(uint8_t cur, uint8_t nslots) {
    if (nslots <= 1u) return 0u;
    cur++;
    return (cur >= nslots) ? 0u : cur;
}

void gpu_drain_and_reset_vb(d3d_ctx_t *ctx) {
    uint8_t cur  = ctx->vb_buf_idx;
    uint8_t next = ring_next_slot(cur, ctx->vb_num_slots);
    int need_sync = (ctx->vb_backing[next] != NULL &&
                     (next == cur ||
                      slot_epoch_busy(ctx->vb_slot_epoch[next], ctx->pres_done_epoch))) ? 1 : 0;
#ifdef VIOGPU_PROF
    g_dx9_prof.vb_drain++;
#endif
    if (!need_sync && next != cur && ctx->vb_backing[next] != NULL && ctx->vb_pend_end[next] == 0u) {
        if (ctx->vb_cursor > ctx->vb_batch_start) {
            ctx->vb_pend_start[cur] = ctx->vb_batch_start;
            ctx->vb_pend_end[cur]   = ctx->vb_cursor;
            ctx->vb_slot_epoch[cur] = ctx->pres_epoch;
        }
    } else {
        cb_flush_ex(ctx, need_sync);
    }
    ctx->vb_buf_idx     = next;
    ctx->vb_cursor      = 0u;
    ctx->vb_batch_start = 0u;
    ctx->bound_vb_n     = 0u;
    ctx_invalidate_dyn_vb_cache(ctx);
    ctx->vb_gen++;
}

void gpu_drain_and_reset_ib(d3d_ctx_t *ctx) {
    uint8_t cur  = ctx->ib_buf_idx;
    uint8_t next = ring_next_slot(cur, ctx->ib_num_slots);
    int need_sync = (ctx->ib_backing[next] != NULL &&
                     (next == cur ||
                      slot_epoch_busy(ctx->ib_slot_epoch[next], ctx->pres_done_epoch))) ? 1 : 0;
#ifdef VIOGPU_PROF
    g_dx9_prof.ib_drain++;
#endif
    if (!need_sync && next != cur && ctx->ib_backing[next] != NULL && ctx->ib_pend_end[next] == 0u) {
        if (ctx->ib_cursor > ctx->ib_batch_start) {
            ctx->ib_pend_start[cur] = ctx->ib_batch_start;
            ctx->ib_pend_end[cur]   = ctx->ib_cursor;
            ctx->ib_slot_epoch[cur] = ctx->pres_epoch;
        }
    } else {
        cb_flush_ex(ctx, need_sync);
    }
    ctx->ib_buf_idx     = next;
    ctx->ib_cursor      = 0u;
    ctx->ib_batch_start = 0u;
    ctx->bound_ib_res   = 0u;
}

void gpu_drain_and_reset_ubo(d3d_ctx_t *ctx) {
    uint8_t cur  = ctx->ubo_buf_idx;
    uint8_t next = ring_next_slot(cur, ctx->ubo_num_slots);
    int need_sync = (ctx->ubo_backing[next] != NULL &&
                     (next == cur ||
                      slot_epoch_busy(ctx->ubo_slot_epoch[next], ctx->pres_done_epoch))) ? 1 : 0;
#ifdef VIOGPU_PROF
    g_dx9_prof.ubo_drain++;
#endif
    if (!need_sync && next != cur && ctx->ubo_backing[next] != NULL && ctx->ubo_pend_end[next] == 0u) {
        if (ctx->ubo_cursor > ctx->ubo_batch_start) {
            ctx->ubo_pend_start[cur] = ctx->ubo_batch_start;
            ctx->ubo_pend_end[cur]   = ctx->ubo_cursor;
            ctx->ubo_slot_epoch[cur] = ctx->pres_epoch;
        }
    } else {
        cb_flush_ex(ctx, need_sync);
    }
    ctx->ubo_buf_idx     = next;
    ctx->ubo_cursor      = 0u;
    ctx->ubo_batch_start = 0u;
    ctx->bound_ubo_res   = 0u;
    ctx->bound_ubo_off   = 0u;
    ctx->bound_ubo_len   = 0u;
    ctx->bound_ubo_owner = 0u;
    if (ctx->dx9) {
        ctx->dx9->bound_ps_ubo_res = 0u;
        ctx->dx9->bound_ps_ubo_off = 0u;
        ctx->dx9->bound_ps_ubo_len = 0u;
    }
}

void cb_destroy_object(d3d_ctx_t *ctx, uint32_t obj_type, uint32_t handle) {
    if (!handle) return;
    cb_ensure(ctx, 2u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_DESTROY_OBJECT, obj_type, 1u));
    cb_push(ctx, handle);
}

static void cb_inline_write_buf(d3d_ctx_t *ctx, uint32_t res_id, uint32_t off,
                                const void *src, uint32_t bytes) {
    uint32_t ndw = (bytes + 3u) >> 2;
    uint32_t *p;
    if (!bytes) return;
    if (res_id == ctx->vb_res_id[ctx->vb_buf_idx])      ctx->vb_slot_epoch[ctx->vb_buf_idx] = ctx->pres_epoch;
    else if (res_id == ctx->ib_res_id[ctx->ib_buf_idx]) ctx->ib_slot_epoch[ctx->ib_buf_idx] = ctx->pres_epoch;
    p = cb_alloc(ctx, 12u + ndw);
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw);
    p[1]  = res_id;
    p[2]  = 0u;     /* level */
    p[3]  = 0u;     /* usage */
    p[4]  = bytes;  /* stride */
    p[5]  = 0u;     /* layer_stride */
    p[6]  = off;    /* box.x */
    p[7]  = 0u;     /* box.y */
    p[8]  = 0u;     /* box.z */
    p[9]  = bytes;  /* box.w */
    p[10] = 1u;     /* box.h */
    p[11] = 1u;     /* box.d */
    p[12u + ndw - 1u] = 0u;
    d3d_memcpy(p + 12u, src, bytes);
}

static void cb_inline_write_buf_chunked(d3d_ctx_t *ctx, uint32_t res_id, uint32_t off,
                                        const void *src, uint32_t bytes) {
    const uint8_t *p = (const uint8_t *)src;
    while (bytes > 0) {
        uint32_t chunk = (bytes > INLINE_WRITE_MAX) ? INLINE_WRITE_MAX : bytes;
        cb_inline_write_buf(ctx, res_id, off, p, chunk);
        off   += chunk;
        p     += chunk;
        bytes -= chunk;
    }
}

/* [Batch 2] Zero-copy dynamic ring VB write: copies straight into PR_SHARED vb_backing[idx];
 * cb_flush() emits ONE coalesced VIRGL_CCMD_TRANSFER3D per flush (0 cb[] bloat, 0 Ring-0 copy)! */
static inline void ctx_dyn_vb_write(d3d_ctx_t *ctx, uint32_t vb_off,
                                    const void *src, uint32_t bytes) {
    uint8_t idx = ctx->vb_buf_idx;
    uint8_t *backing = ctx->vb_backing[idx];
    if (__builtin_expect(backing != NULL, 1)) {
        if (src != (const void *)(backing + vb_off)) {
            d3d_memcpy(backing + vb_off, src, bytes);
        }
        ctx->vb_cursor = vb_off + bytes;
        ctx->vb_slot_epoch[idx] = ctx->pres_epoch;
    } else {
        cb_inline_write_buf_chunked(ctx, ctx->vb_res_id[idx], vb_off, src, bytes);
        ctx->vb_cursor = vb_off + bytes;
    }
}

/* [Wave C] GPU-ordered in-place update of a previously drawn static VB/IB:
 * Stages data into fresh space of the active dynamic ring VB and copies via RESOURCE_COPY_REGION
 * (glCopyBufferSubData) in strict GPU command-stream order — NEVER races with prior draws! */
static void ctx_stage_update_static_buf(d3d_ctx_t *ctx, uint32_t dst_res_id,
                                        uint32_t dst_off, const uint8_t *src, uint32_t bytes) {
    while (bytes > 0u) {
        uint32_t cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
        uint32_t chunk = bytes;
        uint32_t ring_off;
        if (!cur_vb) return;
        if (chunk > DYN_VB_BYTES) chunk = DYN_VB_BYTES;
        ring_off = (ctx->vb_cursor + 15u) & ~15u;
        if (ring_off + chunk > DYN_VB_BYTES) {
            gpu_drain_and_reset_vb(ctx);
            cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            ring_off = 0u;
        }
        ctx_dyn_vb_write(ctx, ring_off, src, chunk);
        cb_copy_buffer_region(ctx, dst_res_id, dst_off, cur_vb, ring_off, chunk);
        dst_off += chunk;
        src     += chunk;
        bytes   -= chunk;
    }
}

/* ============================================================================
 * Lightweight Anomaly Diagnostic Logger (Ring-3 -> VIOGPU9.VXD -> port 0xE9)
 * ============================================================================ */
static int g_dbg_budget = 64;

static void d3d_dbg_str(const char *s) {
    HANDLE h;
    DWORD br = 0;
    uint32_t n;
    if (g_dbg_budget <= 0 || !s) return;
    h = viogpu_dd_get_vxd();
    if (h == INVALID_HANDLE_VALUE) return;
    n = d3d_strlen(s) + 1u;
    if (n > 256u) n = 256u;
    DeviceIoControl(h, IOCTL_VIOGPU_DBG_LOG, (LPVOID)s, n, NULL, 0, &br, NULL);
}

static void d3d_cat_hex(char *dst, uint32_t maxn, uint32_t v) {
    static const char hx[] = "0123456789ABCDEF";
    char buf[12];
    int i;
    buf[0] = '0'; buf[1] = 'x';
    for (i = 0; i < 8; i++) buf[2 + i] = hx[(v >> (28 - i * 4)) & 0xFu];
    buf[10] = '\0';
    d3d_strcat(dst, maxn, buf);
}

void d3d_dbg_event(const char *tag, uint32_t a, uint32_t b, uint32_t c) {
    char line[160];
    if (g_dbg_budget <= 0) return;
    g_dbg_budget--;
    line[0] = '\0';
    d3d_strcat(line, sizeof(line), "[viogpud3d] ");
    d3d_strcat(line, sizeof(line), tag);
    d3d_strcat(line, sizeof(line), " a="); d3d_cat_hex(line, sizeof(line), a);
    d3d_strcat(line, sizeof(line), " b="); d3d_cat_hex(line, sizeof(line), b);
    d3d_strcat(line, sizeof(line), " c="); d3d_cat_hex(line, sizeof(line), c);
    d3d_strcat(line, sizeof(line), "\r\n");
    d3d_dbg_str(line);
}

/* ============================================================================
 * [P0-11] Per-PID ParseUnknownCommand & DX Version Table (Shared-Arena Safe)
 * ============================================================================ */
static void parse_tbl_set(DWORD pid, PFN_D3DPARSEUNKNOWNCOMMAND pfn) {
    int i, free_i = -1;
    surf_lock();
    for (i = 0; i < MAX_PARSE_PIDS; i++) {
        if (g_parse_tbl[i].pid == pid) {
            g_parse_tbl[i].pfn = pfn;
            surf_unlock();
            return;
        }
        if (free_i < 0 && g_parse_tbl[i].pid == 0) free_i = i;
    }
    if (free_i < 0) free_i = (int)(pid % MAX_PARSE_PIDS);
    g_parse_tbl[free_i].pid        = pid;
    g_parse_tbl[free_i].pfn        = pfn;
    g_parse_tbl[free_i].dx_version = 0u;
    surf_unlock();
}

static PFN_D3DPARSEUNKNOWNCOMMAND parse_tbl_get(DWORD pid) {
    PFN_D3DPARSEUNKNOWNCOMMAND pfn = NULL;
    int i;
    surf_lock();
    for (i = 0; i < MAX_PARSE_PIDS; i++) {
        if (g_parse_tbl[i].pid == pid) {
            pfn = g_parse_tbl[i].pfn;
            break;
        }
    }
    surf_unlock();
    return pfn;
}

void dxver_tbl_set(DWORD pid, DWORD ver) {
    int i, free_i = -1;
    surf_lock();
    for (i = 0; i < MAX_PARSE_PIDS; i++) {
        if (g_parse_tbl[i].pid == pid) {
            g_parse_tbl[i].dx_version = ver;
            surf_unlock();
            return;
        }
        if (free_i < 0 && g_parse_tbl[i].pid == 0) free_i = i;
    }
    if (free_i < 0) free_i = (int)(pid % MAX_PARSE_PIDS);
    g_parse_tbl[free_i].pid        = pid;
    g_parse_tbl[free_i].pfn        = NULL;
    g_parse_tbl[free_i].dx_version = ver;
    surf_unlock();
}

static DWORD dxver_tbl_get_locked(DWORD pid) {
    int i;
    for (i = 0; i < MAX_PARSE_PIDS; i++) {
        if (g_parse_tbl[i].pid == pid) return g_parse_tbl[i].dx_version;
    }
    return 0u;
}

DWORD dxver_tbl_get(DWORD pid) {
    DWORD ver;
    surf_lock();
    ver = dxver_tbl_get_locked(pid);
    surf_unlock();
    return ver;
}

static void parse_tbl_clear_pid_locked(DWORD pid) {
    int i;
    for (i = 0; i < MAX_PARSE_PIDS; i++) {
        if (g_parse_tbl[i].pid == pid) {
            g_parse_tbl[i].pid        = 0;
            g_parse_tbl[i].pfn        = NULL;
            g_parse_tbl[i].dx_version = 0u;
        }
    }
}

/* ============================================================================
 * [1.4] O(1) Surface Hash Tables (Zero-Tombstone Knuth R Backward-Shift Delete)
 * ============================================================================ */
typedef struct {
    d3d_ctx_t *owner_ctx;
    uint32_t   tex_res_id;
    uint32_t   tex_backing_sz;
    uint32_t   tex_sview;
    uint32_t   tex_sview_lvl0;
    uint32_t   rtt_surf_h;
    uint32_t   rtt_cube_surf[6];
} surf_gpu_trash_t;

/* ctx_bind_fb declared in viogpu_d3d_int.h */

static int is_ctx_alive(d3d_ctx_t *ctx) {
    DWORD pid = GetCurrentProcessId();
    int c;
    if (!ctx) return 0;
    for (c = 0; c < MAX_D3D_CTXS; c++) {
        if (g_ctx_pids[c] == (LONG)pid && g_ctxs[c] == ctx && ctx->used) return 1;
    }
    return 0;
}

static void surf_detach_gpu_fields(d3d_surf_t *s, surf_gpu_trash_t *trash) {
    int i;
    if (trash) {
        trash->owner_ctx      = s->owner_ctx;
        trash->tex_res_id     = s->tex_res_id;
        trash->tex_backing_sz = s->tex_backing ? s->tex_backing_sz : 0u;
        trash->tex_sview      = s->tex_sview;
        trash->tex_sview_lvl0 = s->tex_sview_lvl0;
        trash->rtt_surf_h     = s->rtt_surf_h;
        for (i = 0; i < 6; i++) trash->rtt_cube_surf[i] = s->rtt_cube_surf[i];
    }
    s->tex_res_id         = 0u;
    s->tex_backing        = NULL;
    s->tex_backing_sz     = 0u;
    s->tex_w              = 0u;
    s->tex_h              = 0u;
    s->tex_levels         = 0u;
    s->tex_sview          = 0u;
    s->tex_sview_lvl0     = 0u;
    s->rtt_surf_h         = 0u;
    s->rtt_surf_res_id    = 0u;
    for (i = 0; i < 6; i++) s->rtt_cube_surf[i] = 0u;
    s->tex_bind_rt        = 0u;
    s->gpu_dirty          = 0u;
    s->rtt_mip0_only      = 0u;
    s->is_zs_res          = 0u;
    s->cube_gpu_dirty     = 0u;
    s->owner_ctx          = NULL;
    s->ck_applied         = 0;
    s->has_stamp          = 0;
    s->uploaded_pal_gbl   = NULL;
    s->uploaded_pal_hdl   = 0u;
    s->uploaded_pal_gen   = 0u;
    s->uploaded_pal_stamp = 0u;
    s->uploaded_pal_flags = 0u;
    s->dirty_has_rect     = 0u;
    s->tex_pipe_fmt       = 0u;
    s->tex_swizzle        = 0u;
    s->tex_is_native      = 0u;
    s->tex_is_dxt         = 0u;
    s->tex_is_snorm       = 0u;
    s->tex_elem_sz        = 0u;
    s->tex_uploaded_once  = 0u;
    s->tex_d              = 0u;
    s->tex_is_vol         = 0u;
    if (s->is_cubemap) s->cube_dirty_mask = 0x3Fu;
}

static void surf_release_gpu_trash(const surf_gpu_trash_t *tr) {
    int i, any_obj = 0, need_unbind_sv = 0, need_unbind_vtx_sv = 0, need_rebind_fb = 0;
    d3d_ctx_t *ctx;
    uint32_t s;
    if (!tr) return;
    for (i = 0; i < 6; i++) {
        if (tr->rtt_cube_surf[i]) { any_obj = 1; break; }
    }
    if (!tr->tex_res_id && !tr->tex_sview && !tr->tex_sview_lvl0 &&
        !tr->rtt_surf_h && !any_obj) {
        return;
    }
    if (!is_ctx_alive(tr->owner_ctx)) return;
    ctx = tr->owner_ctx;

    /* Unbind any soon-to-be-destroyed sampler views (both full-mip and level-0) */
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if ((tr->tex_sview && ctx->bound_sview[s] == tr->tex_sview) ||
            (tr->tex_sview_lvl0 && ctx->bound_sview[s] == tr->tex_sview_lvl0)) {
            ctx->bound_sview[s] = ctx->white_sview;
            need_unbind_sv = 1;
        }
    }
    if (ctx->dx9 && ctx->dx9->ext_sview_active) {
        for (s = 0u; s < 8u; s++) {
            if ((tr->tex_sview && ctx->dx9->bound_ext_sview[s] == tr->tex_sview) ||
                (tr->tex_sview_lvl0 && ctx->dx9->bound_ext_sview[s] == tr->tex_sview_lvl0)) {
                need_unbind_sv = 1;
                break;
            }
        }
    }
    if (ctx->dx9 && ctx->dx9->vtx_sview_active) {
        uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
        for (s = 0u; s < 4u; s++) {
            if ((tr->tex_sview && ctx->dx9->bound_vtx_sview[s] == tr->tex_sview) ||
                (tr->tex_sview_lvl0 && ctx->dx9->bound_vtx_sview[s] == tr->tex_sview_lvl0)) {
                ctx->dx9->bound_vtx_sview[s] = fb_vsv;
                need_unbind_vtx_sv = 1;
            }
        }
    }
    if (need_unbind_sv && ctx->white_sview) {
        cb_ensure(ctx, 3u + MAX_TEX_STAGES);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + MAX_TEX_STAGES));
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        cb_push(ctx, 0u);
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            uint32_t v = ctx->bound_sview[s] ? ctx->bound_sview[s] : ctx->white_sview;
            cb_push(ctx, v);
            ctx->bound_sview[s] = v;
        }
        if (ctx->dx9 && ctx->dx9->ext_sview_active) {
            for (s = 0u; s < 8u; s++) ctx->dx9->bound_ext_sview[s] = 0u;
            ctx->dx9->ext_sview_active = 0u;
        }
        ctx->dirty |= CTX_DIRTY_TEX;
    }
    if (need_unbind_vtx_sv && (ctx->black_sview || ctx->white_sview)) {
        uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 6u));
        cb_push(ctx, PIPE_SHADER_VERTEX);
        cb_push(ctx, 0u);
        for (s = 0u; s < 4u; s++) {
            uint32_t v = ctx->dx9->bound_vtx_sview[s] ? ctx->dx9->bound_vtx_sview[s] : fb_vsv;
            cb_push(ctx, v);
            ctx->dx9->bound_vtx_sview[s] = v;
        }
        ctx->dx9->vtx_tex_dirty = 1u;
    }

    /* Detach FBO from any soon-to-be-destroyed RTT color or per-Z surface BEFORE destroying! */
    if (tr->tex_res_id && ctx->active_rt_res_id == tr->tex_res_id) {
        ctx->rt_is_rtt        = 0;
        ctx->active_rt_res_id = ctx->bb_res_id;
        ctx->active_rt_surf_h = ctx->bb_surf_h;
        ctx->rt_w             = ctx->bb_w;
        ctx->rt_h             = ctx->bb_h;
        ctx->fb_dirty         = 1;
        ctx->vp_dirty         = 1;
        ctx->vs_const_dirty   = 1;
        need_rebind_fb        = 1;
    }
    if (tr->rtt_surf_h) {
        if (ctx->active_rt_surf_h == tr->rtt_surf_h) {
            ctx->rt_is_rtt        = 0;
            ctx->active_rt_res_id = ctx->bb_res_id;
            ctx->active_rt_surf_h = ctx->bb_surf_h;
            ctx->rt_w             = ctx->bb_w;
            ctx->rt_h             = ctx->bb_h;
            ctx->fb_dirty         = 1;
            ctx->vp_dirty         = 1;
            ctx->vs_const_dirty   = 1;
            need_rebind_fb        = 1;
        }
        if (ctx->active_zs_surf_h == tr->rtt_surf_h) {
            ctx->active_zs_surf_h = 0u;
            ctx->fb_dirty         = 1;
            ctx->dirty           |= CTX_DIRTY_DSA;
            need_rebind_fb        = 1;
        }
    }
    for (i = 0; i < 6; i++) {
        if (tr->rtt_cube_surf[i] && ctx->active_rt_surf_h == tr->rtt_cube_surf[i]) {
            ctx->rt_is_rtt        = 0;
            ctx->active_rt_res_id = ctx->bb_res_id;
            ctx->active_rt_surf_h = ctx->bb_surf_h;
            ctx->rt_w             = ctx->bb_w;
            ctx->rt_h             = ctx->bb_h;
            ctx->fb_dirty         = 1;
            ctx->vp_dirty         = 1;
            ctx->vs_const_dirty   = 1;
            need_rebind_fb        = 1;
        }
    }
    if (ctx->dx9 && tr->tex_res_id) {
        /* Detach DX9 MRTs, unbind/destroy sRGB auxiliary views & RT surfaces BEFORE FBO/object teardown */
        viogpu_dx9_on_surf_release(ctx, NULL, tr->tex_res_id);
    }
    if (need_rebind_fb || ctx->fb_dirty) {
        if (ctx->active_rt_surf_h || ctx->active_zs_surf_h ||
            (ctx->dx9 && (ctx->dx9->mrt_bound_mask & 0x0Fu))) {
            ctx_bind_fb(ctx);
        } else {
            cb_ensure(ctx, 3u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
            cb_push(ctx, 0u);
            cb_push(ctx, 0u);
            ctx->fb_dirty = 0;
        }
    }

    if (tr->tex_sview)      { cb_destroy_object(ctx, VIRGL_OBJECT_SAMPLER_VIEW, tr->tex_sview);      any_obj = 1; }
    if (tr->tex_sview_lvl0) { cb_destroy_object(ctx, VIRGL_OBJECT_SAMPLER_VIEW, tr->tex_sview_lvl0); any_obj = 1; }
    if (tr->rtt_surf_h)     { cb_destroy_object(ctx, VIRGL_OBJECT_SURFACE,      tr->rtt_surf_h);     any_obj = 1; }
    for (i = 0; i < 6; i++) {
        if (tr->rtt_cube_surf[i]) {
            cb_destroy_object(ctx, VIRGL_OBJECT_SURFACE, tr->rtt_cube_surf[i]);
            any_obj = 1;
        }
    }
    (void)any_obj;
    (void)need_unbind_sv;
    /* Defer actual VirGL CTX_DETACH + RES_UNREF until after pres_done_epoch passes (0 mid-frame sync stalls!) */
    if (tr->tex_res_id) {
        ctx_defer_destroy_res(ctx, tr->tex_res_id, tr->tex_backing_sz);
    }
}

void surf_release_gpu_tex(d3d_surf_t *s) {
    surf_gpu_trash_t tr;
    int i, any = 0;
    if (!s) return;
    for (i = 0; i < 6; i++) if (s->rtt_cube_surf[i]) { any = 1; break; }
    if (!s->tex_res_id && !s->tex_sview && !s->tex_sview_lvl0 && !s->rtt_surf_h && !any) return;
    surf_detach_gpu_fields(s, &tr);
    surf_release_gpu_trash(&tr);
}

static void surf_detach_from_ctxs(d3d_surf_t *s) {
    DWORD pid = GetCurrentProcessId();
    int c;
    for (c = 0; c < MAX_D3D_CTXS; c++) {
        d3d_ctx_t *ctx;
        if (g_ctx_pids[c] != (LONG)pid || !g_ctxs[c] || !g_ctxs[c]->used) continue;
        ctx = g_ctxs[c];
        if (ctx->bb_surf == s) ctx->bb_surf = NULL;
        if (ctx->bb_zs_surf == s) ctx->bb_zs_surf = NULL;
        if (ctx->rt_surf == s ||
            (ctx->rt_surf && (ctx->rt_surf->cube_root == s || ctx->rt_surf->mip_root == s))) {
            ctx->rt_surf = NULL;
            if (ctx->rt_is_rtt) {
                ctx->rt_is_rtt        = 0;
                ctx->active_rt_res_id = ctx->bb_res_id;
                ctx->active_rt_surf_h = ctx->bb_surf_h;
                ctx->rt_w             = ctx->bb_w;
                ctx->rt_h             = ctx->bb_h;
                ctx->fb_dirty         = 1;
                ctx->vp_dirty         = 1;
                ctx->vs_const_dirty   = 1;
                ctx->dirty           |= CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
            }
        }
        if (ctx->zs_surf == s) {
            ctx->zs_surf          = NULL;
            ctx->active_zs_surf_h = 0u;
            ctx->cur_zs_smask     = 0xFFu;
            ctx->fb_dirty         = 1;
            ctx->dirty           |= CTX_DIRTY_DSA;
        }
        if (s->fp_vidmem != 0u && s->fp_vidmem == ctx->last_pres_fp) {
            ctx->last_pres_valid = 0;
            ctx->last_pres_fp    = 0u;
        }
        if (ctx->dx9) viogpu_dx9_on_surf_release(ctx, s, 0u);
    }
}

static void ht_surf_hdl_insert_locked(int slot) {
    uint32_t h = g_surfs[slot].handle;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!h) return;
    i = hash_u32_pair(g_surfs[slot].pid, h, SURF_HT_MASK);
    while (g_ht_hdl[i] != 0u) {
        if (g_ht_hdl[i] == val) return;
        i = (i + 1u) & SURF_HT_MASK;
    }
    g_ht_hdl[i] = val;
}

static void ht_surf_hdl_remove_locked(int slot) {
    uint32_t h = g_surfs[slot].handle;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!h) return;
    i = hash_u32_pair(g_surfs[slot].pid, h, SURF_HT_MASK);
    while (g_ht_hdl[i] != 0u) {
        if (g_ht_hdl[i] == val) break;
        i = (i + 1u) & SURF_HT_MASK;
    }
    if (g_ht_hdl[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & SURF_HT_MASK;
        if (g_ht_hdl[j] == 0u) { g_ht_hdl[i] = 0u; return; }
        sidx = (uint32_t)g_ht_hdl[j] - 1u;
        r = hash_u32_pair(g_surfs[sidx].pid, g_surfs[sidx].handle, SURF_HT_MASK);
        if (((i - r) & SURF_HT_MASK) < ((j - r) & SURF_HT_MASK)) {
            g_ht_hdl[i] = g_ht_hdl[j];
            i = j;
        }
    }
}

static void ht_surf_lcl_insert_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_surfs[slot].surf_lcl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!k) return;
    i = hash_u32_pair(g_surfs[slot].pid, k, SURF_HT_MASK);
    while (g_ht_lcl[i] != 0u) {
        if (g_ht_lcl[i] == val) return;
        i = (i + 1u) & SURF_HT_MASK;
    }
    g_ht_lcl[i] = val;
}

static void ht_surf_lcl_remove_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_surfs[slot].surf_lcl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!k) return;
    i = hash_u32_pair(g_surfs[slot].pid, k, SURF_HT_MASK);
    while (g_ht_lcl[i] != 0u) {
        if (g_ht_lcl[i] == val) break;
        i = (i + 1u) & SURF_HT_MASK;
    }
    if (g_ht_lcl[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & SURF_HT_MASK;
        if (g_ht_lcl[j] == 0u) { g_ht_lcl[i] = 0u; return; }
        sidx = (uint32_t)g_ht_lcl[j] - 1u;
        r = hash_u32_pair(g_surfs[sidx].pid, (uint32_t)(uintptr_t)g_surfs[sidx].surf_lcl, SURF_HT_MASK);
        if (((i - r) & SURF_HT_MASK) < ((j - r) & SURF_HT_MASK)) {
            g_ht_lcl[i] = g_ht_lcl[j];
            i = j;
        }
    }
}

static void ht_surf_fp_insert_locked(int slot) {
    uint32_t fp = g_surfs[slot].fp_vidmem;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!fp) return;
    i = hash_u32_pair(g_surfs[slot].pid, fp, SURF_HT_MASK);
    while (g_ht_fp[i] != 0u) {
        if (g_ht_fp[i] == val) return;
        i = (i + 1u) & SURF_HT_MASK;
    }
    g_ht_fp[i] = val;
}

static void ht_surf_fp_remove_locked(int slot) {
    uint32_t fp = g_surfs[slot].fp_vidmem;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!fp) return;
    i = hash_u32_pair(g_surfs[slot].pid, fp, SURF_HT_MASK);
    while (g_ht_fp[i] != 0u) {
        if (g_ht_fp[i] == val) break;
        i = (i + 1u) & SURF_HT_MASK;
    }
    if (g_ht_fp[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & SURF_HT_MASK;
        if (g_ht_fp[j] == 0u) { g_ht_fp[i] = 0u; return; }
        sidx = (uint32_t)g_ht_fp[j] - 1u;
        r = hash_u32_pair(g_surfs[sidx].pid, g_surfs[sidx].fp_vidmem, SURF_HT_MASK);
        if (((i - r) & SURF_HT_MASK) < ((j - r) & SURF_HT_MASK)) {
            g_ht_fp[i] = g_ht_fp[j];
            i = j;
        }
    }
}

static int surf_alloc_slot_locked(void) {
    if (g_surf_free_top > 0) {
        return (int)g_surf_free[--g_surf_free_top];
    }
    if (g_surf_hi < MAX_D3D_SURFS) {
        return g_surf_hi++;
    }
    return -1;
}

static int ht_surf_lcl_find_locked(DWORD pid, LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    uint32_t i;
    if (!lcl) return -1;
    i = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
    while (g_ht_lcl[i] != 0u) {
        int slot = (int)g_ht_lcl[i] - 1;
        if (g_surfs[slot].used && g_surfs[slot].pid == pid && g_surfs[slot].surf_lcl == lcl) {
            return slot;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    return -1;
}

static int ht_surf_hdl_find_locked(DWORD pid, LPDDRAWI_DIRECTDRAW_LCL dd_lcl, DWORD handle) {
    uint32_t i;
    if (!handle) return -1;
    i = hash_u32_pair(pid, handle, SURF_HT_MASK);
    while (g_ht_hdl[i] != 0u) {
        int slot = (int)g_ht_hdl[i] - 1;
        if (g_surfs[slot].used && g_surfs[slot].pid == pid && g_surfs[slot].handle == handle &&
            (!dd_lcl || g_surfs[slot].dd_lcl == dd_lcl)) {
            return slot;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    return -1;
}

static void surf_unlink_cube_locked(d3d_surf_t *s) {
    if (s->cube_root && s->cube_root != s && s->cube_root->used && s->cube_root->is_cubemap) {
        if (s->cube_face < 6u &&
            (s->cube_root->cube_face_surfs[s->cube_face] == s ||
             (s->surf_lcl && s->cube_root->cube_faces[s->cube_face] == s->surf_lcl))) {
            s->cube_root->cube_faces[s->cube_face]      = NULL;
            s->cube_root->cube_face_surfs[s->cube_face] = NULL;
            s->cube_root->cube_face_caps[s->cube_face]  = 0u;
            s->cube_root->cube_face_mask &= (uint8_t)~(1u << s->cube_face);
        }
    }
    if (s->is_cubemap) {
        int f;
        for (f = 0; f < 6; f++) {
            d3d_surf_t *fs = s->cube_face_surfs[f];
            if (fs && fs != s && fs->used && fs->cube_root == s) {
                fs->cube_root = NULL;
            } else {
                LPDDRAWI_DDRAWSURFACE_LCL fl = s->cube_faces[f];
                if (fl && fl != s->surf_lcl) {
                    int fslot = ht_surf_lcl_find_locked(s->pid, fl);
                    if (fslot >= 0 && g_surfs[fslot].cube_root == s) {
                        g_surfs[fslot].cube_root = NULL;
                    }
                }
            }
            s->cube_faces[f]      = NULL;
            s->cube_face_surfs[f] = NULL;
            s->cube_face_caps[f]  = 0u;
        }
        if ((s->caps & DDSCAPS_3DDEVICE) && (s->caps & DDSCAPS_MIPMAP)) {
            int j, hi = g_surf_hi;
            for (j = 0; j < hi; j++) {
                if (g_surfs[j].used && g_surfs[j].cube_root == s) {
                    g_surfs[j].cube_root = NULL;
                }
            }
        }
    }
    if (s->mip_level == 0u && (s->caps & DDSCAPS_3DDEVICE) && (s->caps & DDSCAPS_MIPMAP)) {
        int j, hi = g_surf_hi;
        for (j = 0; j < hi; j++) {
            if (g_surfs[j].used && g_surfs[j].mip_root == s) {
                g_surfs[j].mip_root = NULL;
            }
        }
    }
    s->is_cubemap      = 0u;
    s->cube_face       = 0u;
    s->cube_face_mask  = 0u;
    s->cube_dirty_mask = 0u;
    s->cube_gpu_dirty  = 0u;
    s->cube_root       = NULL;
    s->mip_root        = NULL;
}

static void surf_evict_slot_locked(int slot, surf_gpu_trash_t *trash) {
    d3d_surf_t *s = &g_surfs[slot];
    if (!s->used) {
        if (trash) d3d_zero(trash, sizeof(*trash));
        return;
    }
    surf_detach_gpu_fields(s, trash);
    surf_unlink_cube_locked(s);
    ht_surf_hdl_remove_locked(slot);
    ht_surf_lcl_remove_locked(slot);
    ht_surf_fp_remove_locked(slot);
    d3d_zero(s, sizeof(*s));
    if (g_surf_free_top < MAX_D3D_SURFS) {
        g_surf_free[g_surf_free_top++] = (uint16_t)slot;
    }
    bump_surf_gen();
}

static void surf_update_fp(d3d_surf_t *s, uint32_t new_fp) {
    int slot;
    if (!s || s->fp_vidmem == new_fp) return;
    slot = (int)(s - g_surfs);
    if (slot < 0 || slot >= MAX_D3D_SURFS) return;
    surf_lock();
    if (g_surfs[slot].used && g_surfs[slot].fp_vidmem != new_fp) {
        ht_surf_fp_remove_locked(slot);
        g_surfs[slot].fp_vidmem = new_fp;
        ht_surf_fp_insert_locked(slot);
        bump_surf_gen();
    }
    surf_unlock();
}

/* [P0-10] Exact pointer-only lookup in g_ht_lcl: NEVER dereferences lcl or lcl->lpGbl! */
static d3d_surf_t *find_surf_by_lcl_exact_ptr(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD pid = GetCurrentProcessId();
    uint32_t i;
    d3d_surf_t *res = NULL;
    if (!lcl) return NULL;
    surf_lock();
    i = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
    while (g_ht_lcl[i] != 0u) {
        d3d_surf_t *s = &g_surfs[g_ht_lcl[i] - 1u];
        if (s->used && s->pid == pid && s->surf_lcl == lcl) {
            res = s;
            break;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    surf_unlock();
    return res;
}

static d3d_surf_t *find_surf_by_lcl(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD pid = GetCurrentProcessId();
    uint32_t i, fp = 0u;
    d3d_surf_t *res = NULL;
    if (!lcl) return NULL;
    if (lcl->lpGbl && lcl->lpGbl->fpVidMem != 0) {
        fp = (uint32_t)lcl->lpGbl->fpVidMem;
    }

    surf_lock();
    i = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
    while (g_ht_lcl[i] != 0u) {
        d3d_surf_t *s = &g_surfs[g_ht_lcl[i] - 1u];
        if (s->used && s->pid == pid && s->surf_lcl == lcl &&
            (!s->is_dx8_snap || fp == 0u || s->fp_vidmem == fp)) {
            res = s;
            break;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    if (!res && fp != 0u) {
        i = hash_u32_pair(pid, fp, SURF_HT_MASK);
        while (g_ht_fp[i] != 0u) {
            d3d_surf_t *s = &g_surfs[g_ht_fp[i] - 1u];
            if (s->used && s->pid == pid && s->fp_vidmem == fp) {
                res = s;
                break;
            }
            i = (i + 1u) & SURF_HT_MASK;
        }
    }
    surf_unlock();
    return res;
}

static d3d_surf_t *find_surf_by_fp(uint32_t fp) {
    DWORD pid = GetCurrentProcessId();
    uint32_t i;
    d3d_surf_t *res = NULL;
    if (!fp) return NULL;
    surf_lock();
    i = hash_u32_pair(pid, fp, SURF_HT_MASK);
    while (g_ht_fp[i] != 0u) {
        d3d_surf_t *s = &g_surfs[g_ht_fp[i] - 1u];
        if (s->used && s->pid == pid && s->fp_vidmem == fp) {
            res = s;
            break;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    surf_unlock();
    return res;
}

static d3d_surf_t *find_surf_by_handle_pid(DWORD pid, LPDDRAWI_DIRECTDRAW_LCL dd_lcl, DWORD handle) {
    uint32_t i;
    d3d_surf_t *null_dd_fallback = NULL;
    if (!handle) return NULL;
    surf_lock();
    i = hash_u32_pair(pid, handle, SURF_HT_MASK);
    while (g_ht_hdl[i] != 0u) {
        d3d_surf_t *s = &g_surfs[g_ht_hdl[i] - 1u];
        if (s->used && s->pid == pid && s->handle == handle) {
            if (!dd_lcl || s->dd_lcl == dd_lcl) {
                surf_unlock();
                return s;
            }
            /* Only accept legacy untagged slots; NEVER cross-match two live dd_lcls! */
            if (!s->dd_lcl && !null_dd_fallback) null_dd_fallback = s;
        }
        i = (i + 1u) & SURF_HT_MASK;
    }
    surf_unlock();
    return null_dd_fallback;
}

d3d_surf_t *find_surf_by_handle(LPDDRAWI_DIRECTDRAW_LCL dd_lcl, DWORD handle) {
    return find_surf_by_handle_pid(GetCurrentProcessId(), dd_lcl, handle);
}

static inline void ctx_check_surf_gen(d3d_ctx_t *ctx) {
    uint32_t g = g_surf_gen;
    if (__builtin_expect(ctx->cached_surf_gen != g, 0)) {
        uint32_t i;
        ctx->cached_surf_gen = g;
        for (i = 0u; i < MAX_TEX_STAGES; i++) {
            ctx->tex_surf_hdl[i] = 0u;
            ctx->tex_surf_ptr[i] = NULL;
        }
        for (i = 0u; i < VS8_MAX_STREAMS; i++) {
            ctx->stream_surf_hdl[i] = 0u;
            ctx->stream_surf_ptr[i] = NULL;
        }
        ctx->ib_surf_hdl = 0u;
        ctx->ib_surf_ptr = NULL;
        d3d_zero(ctx->surf_hdl_cache_h, sizeof(ctx->surf_hdl_cache_h));
        ctx->dirty |= CTX_DIRTY_TEX;
    }
}

static inline d3d_surf_t *ctx_lookup_surf_cached(d3d_ctx_t *ctx, DWORD handle) {
    uint32_t slot = ((handle * 2654435761u) >> 24) & SURF_HDL_CACHE_MASK;
    if (__builtin_expect(ctx->surf_hdl_cache_h[slot] == handle, 1)) {
        return ctx->surf_hdl_cache_p[slot];
    }
    {
        DWORD pid = ctx->cur_pid ? ctx->cur_pid : ctx->pid;
        d3d_surf_t *s = find_surf_by_handle_pid(pid, ctx->dd_lcl, handle);
        ctx->surf_hdl_cache_h[slot] = handle;
        ctx->surf_hdl_cache_p[slot] = s;
        return s;
    }
}

static inline d3d_surf_t *ctx_get_tex_surf(d3d_ctx_t *ctx, uint32_t st, DWORD handle) {
    if (!handle) {
        ctx->tex_surf_hdl[st] = 0u;
        ctx->tex_surf_ptr[st] = NULL;
        return NULL;
    }
    ctx_check_surf_gen(ctx);
    if (ctx->tex_surf_hdl[st] == handle) {
        return ctx->tex_surf_ptr[st];
    }
    {
        d3d_surf_t *s = ctx_lookup_surf_cached(ctx, handle);
        ctx->tex_surf_hdl[st] = handle;
        ctx->tex_surf_ptr[st] = s;
        return s;
    }
}

static inline d3d_surf_t *ctx_get_stream_surf(d3d_ctx_t *ctx, uint32_t st, DWORD handle) {
    if (!handle) {
        ctx->stream_surf_hdl[st] = 0u;
        ctx->stream_surf_ptr[st] = NULL;
        return NULL;
    }
    ctx_check_surf_gen(ctx);
    if (ctx->stream_surf_hdl[st] == handle) {
        return ctx->stream_surf_ptr[st];
    }
    {
        d3d_surf_t *s = ctx_lookup_surf_cached(ctx, handle);
        ctx->stream_surf_hdl[st] = handle;
        ctx->stream_surf_ptr[st] = s;
        return s;
    }
}

static inline d3d_surf_t *ctx_get_ib_surf(d3d_ctx_t *ctx, DWORD handle) {
    if (!handle) {
        ctx->ib_surf_hdl = 0u;
        ctx->ib_surf_ptr = NULL;
        return NULL;
    }
    ctx_check_surf_gen(ctx);
    if (ctx->ib_surf_hdl == handle) {
        return ctx->ib_surf_ptr;
    }
    {
        d3d_surf_t *s = ctx_lookup_surf_cached(ctx, handle);
        ctx->ib_surf_hdl = handle;
        ctx->ib_surf_ptr = s;
        return s;
    }
}

/* Synchronize DirectDraw 7 flip-chain handle/fpVidMem rotations atomically across
 * all attached DDSCAPS_FLIP buffers in the ring so Flip() never orphans or evicts peers! */
static void sync_flip_chain_handles_locked(DWORD pid, LPDDRAWI_DIRECTDRAW_LCL eff_dd,
                                           LPDDRAWI_DDRAWSURFACE_LCL seed) {
    LPDDRAWI_DDRAWSURFACE_LCL chain[8];
    int slots[8];
    int nchain = 0, head = 0, k;

    if (!seed || !seed->lpGbl || !(seed->ddsCaps.dwCaps & DDSCAPS_FLIP)) return;
    chain[nchain++] = seed;
    while (head < nchain && nchain < 8) {
        LPDDRAWI_DDRAWSURFACE_LCL cur = chain[head++];
        LPATTACHLIST att;
        for (att = cur->lpAttachList; att && nchain < 8; att = att->lpLink) {
            LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
            if (p && p->lpGbl && (p->ddsCaps.dwCaps & DDSCAPS_FLIP)) {
                int dup = 0;
                for (k = 0; k < nchain; k++) if (chain[k] == p) { dup = 1; break; }
                if (!dup) chain[nchain++] = p;
            }
        }
        for (att = cur->lpAttachListFrom; att && nchain < 8; att = att->lpLink) {
            LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
            if (p && p->lpGbl && (p->ddsCaps.dwCaps & DDSCAPS_FLIP)) {
                int dup = 0;
                for (k = 0; k < nchain; k++) if (chain[k] == p) { dup = 1; break; }
                if (!dup) chain[nchain++] = p;
            }
        }
    }

    for (k = 0; k < nchain; k++) {
        uint32_t idx = hash_u32_pair(pid, (uint32_t)(uintptr_t)chain[k], SURF_HT_MASK);
        slots[k] = -1;
        while (g_ht_lcl[idx] != 0u) {
            int sl = (int)g_ht_lcl[idx] - 1;
            if (g_surfs[sl].used && g_surfs[sl].pid == pid && g_surfs[sl].surf_lcl == chain[k]) {
                slots[k] = sl;
                break;
            }
            idx = (idx + 1u) & SURF_HT_MASK;
        }
    }

    /* Pass 1: remove stale (handle, fp) keys for every registered buffer in the ring */
    for (k = 0; k < nchain; k++) {
        if (slots[k] >= 0) {
            ht_surf_hdl_remove_locked(slots[k]);
            ht_surf_fp_remove_locked(slots[k]);
        }
    }

    /* Pass 2: refresh each buffer's current handle, fpVidMem, caps & re-insert */
    for (k = 0; k < nchain; k++) {
        if (slots[k] >= 0) {
            d3d_surf_t *s = &g_surfs[slots[k]];
            DWORD cur_h = chain[k]->lpSurfMore ? chain[k]->lpSurfMore->dwSurfaceHandle : 0u;
            uint32_t cur_fp = (uint32_t)chain[k]->lpGbl->fpVidMem;
            if (cur_h != 0u)  s->handle    = cur_h;
            if (cur_fp != 0u) s->fp_vidmem = cur_fp;
            s->caps = chain[k]->ddsCaps.dwCaps;
            if (eff_dd) s->dd_lcl = eff_dd;
            ht_surf_hdl_insert_locked(slots[k]);
            ht_surf_fp_insert_locked(slots[k]);
        }
    }
    bump_surf_gen();
}

static void sync_flip_chain_handles(LPDDRAWI_DIRECTDRAW_LCL eff_dd, LPDDRAWI_DDRAWSURFACE_LCL seed) {
    DWORD pid = GetCurrentProcessId();
    if (!seed || !(seed->ddsCaps.dwCaps & DDSCAPS_FLIP)) return;
    surf_lock();
    sync_flip_chain_handles_locked(pid, eff_dd, seed);
    surf_unlock();
}

/* ============================================================================
 * [1.5] Global Static Vertex Buffer Tracker (O(1) Hash Table, Knuth R Delete)
 * ============================================================================ */
static void ht_vb_insert_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_vb_tracks[slot].lcl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!k) return;
    i = hash_u32_pair(g_vb_tracks[slot].pid, k, VB_HT_MASK);
    while (g_vb_ht[i] != 0u) {
        if (g_vb_ht[i] == val) return;
        i = (i + 1u) & VB_HT_MASK;
    }
    g_vb_ht[i] = val;
}

static void ht_vb_remove_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_vb_tracks[slot].lcl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!k) return;
    i = hash_u32_pair(g_vb_tracks[slot].pid, k, VB_HT_MASK);
    while (g_vb_ht[i] != 0u) {
        if (g_vb_ht[i] == val) break;
        i = (i + 1u) & VB_HT_MASK;
    }
    if (g_vb_ht[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & VB_HT_MASK;
        if (g_vb_ht[j] == 0u) { g_vb_ht[i] = 0u; return; }
        sidx = (uint32_t)g_vb_ht[j] - 1u;
        r = hash_u32_pair(g_vb_tracks[sidx].pid, (uint32_t)(uintptr_t)g_vb_tracks[sidx].lcl, VB_HT_MASK);
        if (((i - r) & VB_HT_MASK) < ((j - r) & VB_HT_MASK)) {
            g_vb_ht[i] = g_vb_ht[j];
            i = j;
        }
    }
}

static int ht_vb_find_locked(DWORD pid, LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    uint32_t i;
    if (!lcl) return -1;
    i = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, VB_HT_MASK);
    while (g_vb_ht[i] != 0u) {
        int slot = (int)g_vb_ht[i] - 1;
        if (g_vb_tracks[slot].used && g_vb_tracks[slot].pid == pid && g_vb_tracks[slot].lcl == lcl) {
            return slot;
        }
        i = (i + 1u) & VB_HT_MASK;
    }
    return -1;
}

static void ht_vb_fp_insert_locked(int slot) {
    uint32_t fp = g_vb_tracks[slot].fp_vidmem;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!fp) return;
    i = hash_u32_pair(g_vb_tracks[slot].pid, fp, VB_HT_MASK);
    while (g_vb_fp_ht[i] != 0u) {
        if (g_vb_fp_ht[i] == val) return;
        i = (i + 1u) & VB_HT_MASK;
    }
    g_vb_fp_ht[i] = val;
}

static void ht_vb_fp_remove_locked(int slot) {
    uint32_t fp = g_vb_tracks[slot].fp_vidmem;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!fp) return;
    i = hash_u32_pair(g_vb_tracks[slot].pid, fp, VB_HT_MASK);
    while (g_vb_fp_ht[i] != 0u) {
        if (g_vb_fp_ht[i] == val) break;
        i = (i + 1u) & VB_HT_MASK;
    }
    if (g_vb_fp_ht[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & VB_HT_MASK;
        if (g_vb_fp_ht[j] == 0u) { g_vb_fp_ht[i] = 0u; return; }
        sidx = (uint32_t)g_vb_fp_ht[j] - 1u;
        r = hash_u32_pair(g_vb_tracks[sidx].pid, g_vb_tracks[sidx].fp_vidmem, VB_HT_MASK);
        if (((i - r) & VB_HT_MASK) < ((j - r) & VB_HT_MASK)) {
            g_vb_fp_ht[i] = g_vb_fp_ht[j];
            i = j;
        }
    }
}

static int ht_vb_fp_find_locked(DWORD pid, uint32_t fp) {
    uint32_t i;
    if (!fp) return -1;
    i = hash_u32_pair(pid, fp, VB_HT_MASK);
    while (g_vb_fp_ht[i] != 0u) {
        int slot = (int)g_vb_fp_ht[i] - 1;
        if (g_vb_tracks[slot].used && g_vb_tracks[slot].pid == pid && g_vb_tracks[slot].fp_vidmem == fp) {
            return slot;
        }
        i = (i + 1u) & VB_HT_MASK;
    }
    return -1;
}

static void vb_evict_slot_locked(int slot) {
    if (!g_vb_tracks[slot].used) return;
    vb_struct_begin_locked();
    ht_vb_remove_locked(slot);
    ht_vb_fp_remove_locked(slot);
    d3d_zero(&g_vb_tracks[slot], sizeof(g_vb_tracks[slot]));
    if (g_vb_free_top < MAX_VB_TRACKS) {
        g_vb_free[g_vb_free_top++] = (uint16_t)slot;
    }
    vb_struct_end_locked();
}

static inline uint32_t vb_next_gen_locked(void) {
    if (++g_vb_next_gen == 0u) g_vb_next_gen = 1u;
    return g_vb_next_gen;
}

static void vb_bump_gen_by_fp(DWORD pid, uint32_t fp, uint32_t off, uint32_t end) {
    int slot;
    if (!fp) return;
    surf_lock();
    slot = ht_vb_fp_find_locked(pid, fp);
    if (slot >= 0) {
        d3d_vb_track_t *t = &g_vb_tracks[slot];
        if (end == 0u || end > t->size) end = t->size;
        if (off >= end) { off = 0u; end = t->size; }
        if (t->dirty_hi <= t->dirty_lo) {
            t->dirty_lo = off;
            t->dirty_hi = end;
        } else {
            if (off < t->dirty_lo) t->dirty_lo = off;
            if (end > t->dirty_hi) t->dirty_hi = end;
        }
        t->gen              = vb_next_gen_locked();
        t->draw_count       = 0u;
        t->last_write_frame = g_d3d_frame_seq;
        if (t->promoted) {
            uint32_t cur_f = g_d3d_frame_seq;
            if (t->promo_write_cnt == 0u || (cur_f - t->promo_write_frame) >= 8u) {
                t->promo_write_frame = cur_f;
                t->promo_write_cnt   = 1u;
            } else {
                t->promo_write_cnt++;
                if (t->promo_write_cnt >= 2u) {
                    t->is_dynamic = 1;
                    t->promoted   = 0;
                }
            }
        }
    }
    surf_unlock();
}

void viogpu_d3d_on_create_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl, uint32_t size, DWORD caps2) {
    DWORD pid = GetCurrentProcessId();
    uint32_t fp;
    int slot_fp = -1, slot_lcl = -1, slot = -1;
    if (!lcl || size == 0) return;
    fp = lcl->lpGbl ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
    surf_lock();
    if (fp != 0u) slot_fp = ht_vb_fp_find_locked(pid, fp);
    slot_lcl = ht_vb_find_locked(pid, lcl);
    if (slot_fp >= 0) {
        slot = slot_fp;
        if (slot_lcl >= 0 && slot_lcl != slot_fp) {
            ht_vb_remove_locked(slot_lcl);
            g_vb_tracks[slot_lcl].lcl = NULL;
        }
        if (g_vb_tracks[slot].lcl != lcl) {
            ht_vb_remove_locked(slot);
            g_vb_tracks[slot].lcl = lcl;
            ht_vb_insert_locked(slot);
        }
    } else if (slot_lcl >= 0 && g_vb_tracks[slot_lcl].fp_vidmem != 0u &&
               fp != 0u && g_vb_tracks[slot_lcl].fp_vidmem != fp) {
        /* Recycled DX8 throwaway LCL for a distinct VB allocation: detach old slot's LCL! */
        ht_vb_remove_locked(slot_lcl);
        g_vb_tracks[slot_lcl].lcl = NULL;
        slot = -1;
    } else if (slot_lcl >= 0) {
        slot = slot_lcl;
        if (g_vb_tracks[slot].fp_vidmem != fp) {
            vb_struct_begin_locked();
            ht_vb_fp_remove_locked(slot);
            g_vb_tracks[slot].fp_vidmem = fp;
            ht_vb_fp_insert_locked(slot);
            vb_struct_end_locked();
        }
    }
    if (slot < 0) {
        if (g_vb_free_top > 0) slot = (int)g_vb_free[--g_vb_free_top];
        else if (g_vb_hi < MAX_VB_TRACKS) slot = g_vb_hi++;
        if (slot < 0) { surf_unlock(); return; }
        vb_struct_begin_locked();
        d3d_zero(&g_vb_tracks[slot], sizeof(g_vb_tracks[slot]));
        g_vb_tracks[slot].used      = 1;
        g_vb_tracks[slot].pid       = pid;
        g_vb_tracks[slot].lcl       = lcl;
        g_vb_tracks[slot].fp_vidmem = fp;
        ht_vb_insert_locked(slot);
        ht_vb_fp_insert_locked(slot);
        vb_struct_end_locked();
    }
    g_vb_tracks[slot].dd_lcl            = lcl->lpSurfMore ? lcl->lpSurfMore->lpDD_lcl : NULL;
    g_vb_tracks[slot].size              = size;
    g_vb_tracks[slot].caps2             = caps2;
    g_vb_tracks[slot].gen               = vb_next_gen_locked();
    g_vb_tracks[slot].draw_count        = 0u;
    g_vb_tracks[slot].last_draw_gen     = 0u;
    g_vb_tracks[slot].dirty_lo          = 0u;
    g_vb_tracks[slot].dirty_hi          = size;
    g_vb_tracks[slot].write_lock_depth      = 0;
    g_vb_tracks[slot].is_dynamic            = (caps2 & DDSCAPS2_HINTDYNAMIC) ? 1 : 0;
    g_vb_tracks[slot].promoted              = 0;
    g_vb_tracks[slot].lock_nooverwrite_only = 0u;
    g_vb_tracks[slot].promo_write_frame     = 0u;
    g_vb_tracks[slot].promo_write_cnt       = 0u;
    g_vb_tracks[slot].last_write_frame      = g_d3d_frame_seq;
    surf_unlock();
}

void viogpu_d3d_on_lock_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl, DWORD dwFlags, uint32_t off, uint32_t end) {
    DWORD pid = GetCurrentProcessId();
    uint32_t fp;
    int slot = -1;
#ifdef VIOGPU_PROF
    uint64_t pt0 = prof_rdtsc();
#endif
    if (!lcl || (dwFlags & DDLOCK_READONLY)) return;
    fp = lcl->lpGbl ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
    surf_lock();
    if (fp != 0u) slot = ht_vb_fp_find_locked(pid, fp);
    if (slot < 0) {
        slot = ht_vb_find_locked(pid, lcl);
        if (slot >= 0 && fp != 0u && g_vb_tracks[slot].fp_vidmem != 0u &&
            g_vb_tracks[slot].fp_vidmem != fp) {
            slot = -1;
        }
    }
    if (slot >= 0) {
        d3d_vb_track_t *t = &g_vb_tracks[slot];
        int strict_append = 0;
        if (dwFlags & (DDLOCK_DISCARDCONTENTS | DDLOCK_NOOVERWRITE)) {
            t->is_dynamic      = 1;
            t->promoted        = 0;
            t->promo_write_cnt = 0u;
        }
        if (end == 0u || end > t->size) end = t->size;
        if (off >= end) { off = 0u; end = t->size; }
        /* Strict forward NOOVERWRITE append on an already-dynamic non-promoted VB leaves [0..off)
         * untouched, so keeping t->gen preserves ctx->dyn_vb_cache hits on earlier geometry! */
        if (t->write_lock_depth == 0 && t->is_dynamic && !t->promoted &&
            (dwFlags & DDLOCK_NOOVERWRITE) && !(dwFlags & DDLOCK_DISCARDCONTENTS) &&
            off > 0u && t->dirty_hi > 0u && off >= t->dirty_hi) {
            strict_append = 1;
            t->lock_nooverwrite_only = 1u;
        } else {
            t->lock_nooverwrite_only = 0u;
        }
#ifdef VIOGPU_PROF
        g_prof.vb_locks++;
        if (dwFlags & DDLOCK_DISCARDCONTENTS) g_prof.vb_disc++;
        if (dwFlags & DDLOCK_NOOVERWRITE) g_prof.vb_noov++;
        if (strict_append) g_prof.vb_append++;
#endif
        t->write_lock_depth++;
        t->last_write_frame = g_d3d_frame_seq;
        if (dwFlags & DDLOCK_DISCARDCONTENTS) {
            t->dirty_lo = off;
            t->dirty_hi = end;
        } else if (t->dirty_hi <= t->dirty_lo) {
            t->dirty_lo = off;
            t->dirty_hi = end;
        } else {
            if (off < t->dirty_lo) t->dirty_lo = off;
            if (end > t->dirty_hi) t->dirty_hi = end;
        }
        if (!strict_append) {
            t->gen = vb_next_gen_locked();
        }
    }
    surf_unlock();
#ifdef VIOGPU_PROF
    g_prof.vb_lock_cyc += prof_rdtsc() - pt0;
#endif
}

void viogpu_d3d_on_unlock_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD pid = GetCurrentProcessId();
    uint32_t fp;
    int slot = -1;
#ifdef VIOGPU_PROF
    uint64_t pt0 = prof_rdtsc();
#endif
    if (!lcl) return;
    fp = lcl->lpGbl ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
    surf_lock();
    if (fp != 0u) slot = ht_vb_fp_find_locked(pid, fp);
    if (slot < 0) {
        slot = ht_vb_find_locked(pid, lcl);
        if (slot >= 0 && fp != 0u && g_vb_tracks[slot].fp_vidmem != 0u &&
            g_vb_tracks[slot].fp_vidmem != fp) {
            slot = -1;
        }
    }
    if (slot >= 0) {
        d3d_vb_track_t *t = &g_vb_tracks[slot];
        if (t->write_lock_depth > 0) {
            t->write_lock_depth--;
            if (t->write_lock_depth == 0) {
                uint8_t was_append = t->lock_nooverwrite_only;
                t->lock_nooverwrite_only = 0u;
                t->last_write_frame      = g_d3d_frame_seq;
                if (!was_append) {
                    t->gen        = vb_next_gen_locked();
                    t->draw_count = 0u;
                }
                if (t->promoted) {
                    uint32_t cur_f = g_d3d_frame_seq;
                    if (t->promo_write_cnt == 0u || (cur_f - t->promo_write_frame) >= 8u) {
                        t->promo_write_frame = cur_f;
                        t->promo_write_cnt   = 1u;
                    } else {
                        t->promo_write_cnt++;
                        if (t->promo_write_cnt >= 2u) {
                            t->is_dynamic = 1;
                            t->promoted   = 0;
                        }
                    }
                }
            }
        }
    }
    surf_unlock();
#ifdef VIOGPU_PROF
    g_prof.vb_lock_cyc += prof_rdtsc() - pt0;
#endif
}

/* [1.5] Per-Context O(1) Static VB Hash Table Helpers (Zero-Tombstone Knuth R Delete, keyed by vb_fp) */
static int svb_ht_find(const d3d_ctx_t *ctx, uint32_t vb_fp) {
    uint32_t i;
    if (!ctx || !vb_fp) return -1;
    i = hash_u32_pair(ctx->pid, vb_fp, STATIC_VB_HT_MASK);
    while (ctx->static_vb_ht[i] != 0u) {
        int slot = (int)ctx->static_vb_ht[i] - 1;
        if (ctx->static_vbs[slot].used && ctx->static_vbs[slot].vb_fp == vb_fp) {
            return slot;
        }
        i = (i + 1u) & STATIC_VB_HT_MASK;
    }
    return -1;
}

static void svb_ht_insert(d3d_ctx_t *ctx, int slot) {
    uint32_t k = ctx->static_vbs[slot].vb_fp;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!k) return;
    i = hash_u32_pair(ctx->pid, k, STATIC_VB_HT_MASK);
    while (ctx->static_vb_ht[i] != 0u) {
        if (ctx->static_vb_ht[i] == val) return;
        i = (i + 1u) & STATIC_VB_HT_MASK;
    }
    ctx->static_vb_ht[i] = val;
}

static void svb_ht_remove(d3d_ctx_t *ctx, int slot) {
    uint32_t k = ctx->static_vbs[slot].vb_fp;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!k) return;
    i = hash_u32_pair(ctx->pid, k, STATIC_VB_HT_MASK);
    while (ctx->static_vb_ht[i] != 0u) {
        if (ctx->static_vb_ht[i] == val) break;
        i = (i + 1u) & STATIC_VB_HT_MASK;
    }
    if (ctx->static_vb_ht[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & STATIC_VB_HT_MASK;
        if (ctx->static_vb_ht[j] == 0u) { ctx->static_vb_ht[i] = 0u; return; }
        sidx = (uint32_t)ctx->static_vb_ht[j] - 1u;
        r = hash_u32_pair(ctx->pid, ctx->static_vbs[sidx].vb_fp, STATIC_VB_HT_MASK);
        if (((i - r) & STATIC_VB_HT_MASK) < ((j - r) & STATIC_VB_HT_MASK)) {
            ctx->static_vb_ht[i] = ctx->static_vb_ht[j];
            i = j;
        }
    }
}

static void svb_evict_slot(d3d_ctx_t *ctx, int slot) {
    d3d_static_vb_t *svb;
    uint32_t i;
    if (!ctx || slot < 0 || slot >= MAX_STATIC_VBS) return;
    svb = &ctx->static_vbs[slot];
    if (!svb->used) return;
    svb_ht_remove(ctx, slot);
    if (svb->res_id) {
        if (svb->is_ib) {
            if (ctx->bound_ib_res == svb->res_id) ctx->bound_ib_res = 0u;
            for (i = 0u; i < IB_RANGE_CACHE_SIZE; i++) {
                if (ctx->ib_range_cache[i].sib_res == svb->res_id) {
                    ctx->ib_range_cache[i].sib_res = 0u;
                }
            }
        } else {
            for (i = 0u; i < ctx->bound_vb_n; i++) {
                if (ctx->bound_vb[i].res_id == svb->res_id) {
                    ctx->bound_vb_n = 0u;
                    break;
                }
            }
        }
    }
    for (i = 0u; i < VS8_MAX_STREAMS; i++) {
        if (ctx->stream_vb_cache[i].svb_slot == (int16_t)slot) {
            ctx->stream_vb_cache[i].svb_slot = -1;
        }
    }
    if (ctx->ib_vb_cache.svb_slot == (int16_t)slot) {
        ctx->ib_vb_cache.svb_slot = -1;
    }
    for (i = 0u; i < VB_FP_CACHE_SIZE; i++) {
        if (ctx->vb_fp_cache[i].svb_slot == (int16_t)slot) {
            ctx->vb_fp_cache[i].svb_slot = -1;
        }
    }
    if (svb->res_id) ctx_defer_destroy_res(ctx, svb->res_id, 0u);
    if (svb->is_ib) {
        if (ctx->static_ib_bytes >= svb->size) ctx->static_ib_bytes -= svb->size;
        else ctx->static_ib_bytes = 0u;
    } else {
        if (ctx->static_vb_bytes >= svb->size) ctx->static_vb_bytes -= svb->size;
        else ctx->static_vb_bytes = 0u;
    }
    d3d_zero(svb, sizeof(*svb));
    if (ctx->static_vb_free_top < MAX_STATIC_VBS) {
        ctx->static_vb_free[ctx->static_vb_free_top++] = (uint16_t)slot;
    }
}

int viogpu_d3d_on_destroy_vb(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD cur_pid = GetCurrentProcessId();
    DWORD target_pid;
    uint32_t fp, track_fp = 0u;
    int slot = -1, found = 0, c, k;
    if (!lcl) return 0;
    target_pid = lcl->dwProcessId ? lcl->dwProcessId : cur_pid;
    fp = lcl->lpGbl ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
    surf_lock();
    if (fp != 0u) slot = ht_vb_fp_find_locked(target_pid, fp);
    if (slot < 0) {
        slot = ht_vb_find_locked(target_pid, lcl);
        if (slot >= 0 && fp != 0u && g_vb_tracks[slot].fp_vidmem != 0u &&
            g_vb_tracks[slot].fp_vidmem != fp) {
            slot = -1;
        }
    }
    if (slot >= 0) {
        track_fp = g_vb_tracks[slot].fp_vidmem;
        vb_evict_slot_locked(slot);
        found = 1;
    }
    surf_unlock();

    if (target_pid == cur_pid && (track_fp != 0u || fp != 0u)) {
        uint32_t ev_fp = track_fp ? track_fp : fp;
        for (c = 0; c < MAX_D3D_CTXS; c++) {
            d3d_ctx_t *ctx;
            uint32_t si;
            if (g_ctx_pids[c] != (LONG)cur_pid || !g_ctxs[c]) continue;
            ctx = g_ctxs[c];
            if (!ctx->used) continue;
            k = svb_ht_find(ctx, ev_fp);
            if (k >= 0) {
                svb_evict_slot(ctx, k);
            }
            if (ctx->dyn_vb_cache_any) {
                for (si = 0u; si < VS8_MAX_STREAMS; si++) {
                    if (ctx->dyn_vb_cache[si].valid && ctx->dyn_vb_cache[si].fp == ev_fp) {
                        ctx->dyn_vb_cache[si].valid = 0u;
                    }
                }
            }
        }
    }
    return found;
}

/* ============================================================================
 * [2.1] DirectDraw Palette Generation Hash Table (O(1) Dirty Detection)
 * ============================================================================ */
static void ht_pal_insert_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_pal_gens[slot].pal_gbl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i;
    if (!k) return;
    i = hash_u32_pair(g_pal_gens[slot].pid, k, PAL_HT_MASK);
    while (g_ht_pal[i] != 0u) {
        if (g_ht_pal[i] == val) return;
        i = (i + 1u) & PAL_HT_MASK;
    }
    g_ht_pal[i] = val;
}

static void ht_pal_remove_locked(int slot) {
    uint32_t k = (uint32_t)(uintptr_t)g_pal_gens[slot].pal_gbl;
    uint16_t val = (uint16_t)(slot + 1);
    uint32_t i, j;
    if (!k) return;
    i = hash_u32_pair(g_pal_gens[slot].pid, k, PAL_HT_MASK);
    while (g_ht_pal[i] != 0u) {
        if (g_ht_pal[i] == val) break;
        i = (i + 1u) & PAL_HT_MASK;
    }
    if (g_ht_pal[i] != val) return;
    j = i;
    for (;;) {
        uint32_t sidx, r;
        j = (j + 1u) & PAL_HT_MASK;
        if (g_ht_pal[j] == 0u) { g_ht_pal[i] = 0u; return; }
        sidx = (uint32_t)g_ht_pal[j] - 1u;
        r = hash_u32_pair(g_pal_gens[sidx].pid, (uint32_t)(uintptr_t)g_pal_gens[sidx].pal_gbl, PAL_HT_MASK);
        if (((i - r) & PAL_HT_MASK) < ((j - r) & PAL_HT_MASK)) {
            g_ht_pal[i] = g_ht_pal[j];
            i = j;
        }
    }
}

static int ht_pal_find_locked(DWORD pid, LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    uint32_t i;
    if (!pal_gbl) return -1;
    i = hash_u32_pair(pid, (uint32_t)(uintptr_t)pal_gbl, PAL_HT_MASK);
    while (g_ht_pal[i] != 0u) {
        int slot = (int)g_ht_pal[i] - 1;
        if (g_pal_gens[slot].used && g_pal_gens[slot].pid == pid && g_pal_gens[slot].pal_gbl == pal_gbl) {
            return slot;
        }
        i = (i + 1u) & PAL_HT_MASK;
    }
    return -1;
}

static void pal_evict_slot_locked(int slot) {
    if (!g_pal_gens[slot].used) return;
    ht_pal_remove_locked(slot);
    d3d_zero(&g_pal_gens[slot], sizeof(g_pal_gens[slot]));
    if (g_pal_free_top < MAX_PAL_GENS) {
        g_pal_free[g_pal_free_top++] = (uint16_t)slot;
    }
}

static uint32_t pal_get_gen(DWORD pid, LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    uint32_t gen = 0u;
    int slot;
    if (!pal_gbl) return 0u;
    surf_lock();
    slot = ht_pal_find_locked(pid, pal_gbl);
    if (slot >= 0) gen = g_pal_gens[slot].gen;
    surf_unlock();
    return gen;
}

void viogpu_d3d_on_create_palette(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    DWORD pid = GetCurrentProcessId();
    int slot;
    if (!pal_gbl) return;
    surf_lock();
    slot = ht_pal_find_locked(pid, pal_gbl);
    if (slot < 0) {
        if (g_pal_free_top > 0) slot = (int)g_pal_free[--g_pal_free_top];
        else if (g_pal_hi < MAX_PAL_GENS) slot = g_pal_hi++;
        if (slot >= 0) {
            g_pal_gens[slot].used    = 1;
            g_pal_gens[slot].pid     = pid;
            g_pal_gens[slot].pal_gbl = pal_gbl;
            g_pal_gens[slot].gen     = 1u;
            ht_pal_insert_locked(slot);
        }
    } else {
        g_pal_gens[slot].gen++;
    }
    surf_unlock();
    bump_tex_mod_gen();
}

void viogpu_d3d_on_set_palette(LPDDRAWI_DDRAWSURFACE_LCL surf_lcl, LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    if (pal_gbl) viogpu_d3d_on_create_palette(pal_gbl);
    if (surf_lcl) viogpu_d3d_on_surface_modified(surf_lcl);
}

void viogpu_d3d_on_palette_entries(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    DWORD pid = GetCurrentProcessId();
    int slot;
    if (!pal_gbl) return;
    surf_lock();
    slot = ht_pal_find_locked(pid, pal_gbl);
    if (slot >= 0) {
        g_pal_gens[slot].gen++;
    } else {
        if (g_pal_free_top > 0) slot = (int)g_pal_free[--g_pal_free_top];
        else if (g_pal_hi < MAX_PAL_GENS) slot = g_pal_hi++;
        if (slot >= 0) {
            g_pal_gens[slot].used    = 1;
            g_pal_gens[slot].pid     = pid;
            g_pal_gens[slot].pal_gbl = pal_gbl;
            g_pal_gens[slot].gen     = 1u;
            ht_pal_insert_locked(slot);
        }
    }
    surf_unlock();
    bump_tex_mod_gen();
}

void viogpu_d3d_on_destroy_palette(LPDDRAWI_DDRAWPALETTE_GBL pal_gbl) {
    DWORD cur_pid = GetCurrentProcessId();
    DWORD target_pid;
    int slot;
    if (!pal_gbl) return;
    target_pid = pal_gbl->dwProcessId ? pal_gbl->dwProcessId : cur_pid;
    surf_lock();
    slot = ht_pal_find_locked(target_pid, pal_gbl);
    if (slot >= 0) pal_evict_slot_locked(slot);
    surf_unlock();
    bump_tex_mod_gen();
}

/* [P0-12] Dead-PID safe reaper (called from DDHELP.EXE when cur_pid != target_pid).
 * NEVER dereferences dead process's private VirtualAlloc d3d_ctx_t or surface pointers!
 * viogpu9.vxd automatically reaps the dead process's VirGL contexts/resources on DIOC_CLOSEHANDLE. */
static void reap_dead_pid_shared(DWORD target_pid, LPDDRAWI_DIRECTDRAW_LCL filter_dd) {
    int i, hi;
    if (!target_pid) return;
    for (i = 0; i < MAX_D3D_CTXS; i++) {
        if (g_ctx_pids[i] == (LONG)target_pid && (!filter_dd || g_ctx_ddlcls[i] == filter_dd)) {
            g_ctxs[i]       = NULL;
            g_ctx_ddlcls[i] = NULL;
            __asm__ __volatile__ ("" ::: "memory");
            g_ctx_pids[i]   = 0;
        }
    }
    surf_lock();
    hi = g_surf_hi;
    for (i = 0; i < hi; i++) {
        if (g_surfs[i].used && g_surfs[i].pid == target_pid &&
            (!filter_dd || g_surfs[i].dd_lcl == filter_dd)) {
            surf_evict_slot_locked(i, NULL);
        }
    }
    hi = g_vb_hi;
    for (i = 0; i < hi; i++) {
        if (g_vb_tracks[i].used && g_vb_tracks[i].pid == target_pid &&
            (!filter_dd || g_vb_tracks[i].dd_lcl == filter_dd)) {
            vb_evict_slot_locked(i);
        }
    }
    if (!filter_dd) {
        hi = g_pal_hi;
        for (i = 0; i < hi; i++) {
            if (g_pal_gens[i].used && g_pal_gens[i].pid == target_pid) {
                pal_evict_slot_locked(i);
            }
        }
        parse_tbl_clear_pid_locked(target_pid);
    }
    surf_unlock();
}

/* ============================================================================
 * Surface Registration, Mipmap Walking, Readback & Zero-Readback 3D Present
 * ============================================================================ */
/* [2.4] Cubemap helpers */
static inline DWORD lcl_caps2(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    return (lcl && lcl->lpSurfMore) ? lcl->lpSurfMore->ddsCapsEx.dwCaps2 : 0u;
}

static int ddcaps2_to_cube_face(DWORD caps2) {
    if (caps2 & DDSCAPS2_CUBEMAP_POSITIVEX) return 0; /* +X */
    if (caps2 & DDSCAPS2_CUBEMAP_NEGATIVEX) return 1; /* -X */
    if (caps2 & DDSCAPS2_CUBEMAP_POSITIVEY) return 2; /* +Y */
    if (caps2 & DDSCAPS2_CUBEMAP_NEGATIVEY) return 3; /* -Y */
    if (caps2 & DDSCAPS2_CUBEMAP_POSITIVEZ) return 4; /* +Z */
    if (caps2 & DDSCAPS2_CUBEMAP_NEGATIVEZ) return 5; /* -Z */
    return -1;
}

static uint32_t collect_mip_chain(LPDDRAWI_DDRAWSURFACE_LCL top, LPDDRAWI_DDRAWSURFACE_LCL out[12]);

static void decode_d3dfmt_to_ddpf(DWORD fmt, DDPIXELFORMAT *out) {
    d3d_zero(out, sizeof(*out));
    out->dwSize = sizeof(DDPIXELFORMAT);
    switch (fmt) {
    case MY_D3DFMT_A8R8G8B8:
        out->dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 32u;
        out->dwRBitMask        = 0x00FF0000u;
        out->dwGBitMask        = 0x0000FF00u;
        out->dwBBitMask        = 0x000000FFu;
        out->dwRGBAlphaBitMask = 0xFF000000u;
        break;
    case MY_D3DFMT_X8R8G8B8:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 32u;
        out->dwRBitMask        = 0x00FF0000u;
        out->dwGBitMask        = 0x0000FF00u;
        out->dwBBitMask        = 0x000000FFu;
        break;
    case MY_D3DFMT_R8G8B8:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 24u;
        out->dwRBitMask        = 0x00FF0000u;
        out->dwGBitMask        = 0x0000FF00u;
        out->dwBBitMask        = 0x000000FFu;
        break;
    case MY_D3DFMT_R5G6B5:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0xF800u;
        out->dwGBitMask        = 0x07E0u;
        out->dwBBitMask        = 0x001Fu;
        break;
    case MY_D3DFMT_X1R5G5B5:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0x7C00u;
        out->dwGBitMask        = 0x03E0u;
        out->dwBBitMask        = 0x001Fu;
        break;
    case MY_D3DFMT_A1R5G5B5:
        out->dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0x7C00u;
        out->dwGBitMask        = 0x03E0u;
        out->dwBBitMask        = 0x001Fu;
        out->dwRGBAlphaBitMask = 0x8000u;
        break;
    case MY_D3DFMT_A4R4G4B4:
        out->dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0x0F00u;
        out->dwGBitMask        = 0x00F0u;
        out->dwBBitMask        = 0x000Fu;
        out->dwRGBAlphaBitMask = 0xF000u;
        break;
    case MY_D3DFMT_X4R4G4B4:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0x0F00u;
        out->dwGBitMask        = 0x00F0u;
        out->dwBBitMask        = 0x000Fu;
        break;
    case MY_D3DFMT_A8:
        out->dwFlags           = DDPF_ALPHA;
        out->dwAlphaBitDepth   = 8u;
        break;
    case MY_D3DFMT_P8:
        out->dwFlags           = DDPF_RGB | DDPF_PALETTEINDEXED8;
        out->dwRGBBitCount     = 8u;
        break;
    case MY_D3DFMT_L8:
        out->dwFlags             = DDPF_LUMINANCE;
        out->dwLuminanceBitCount = 8u;
        out->dwLuminanceBitMask  = 0x000000FFu;
        break;
    case MY_D3DFMT_A8L8:
        out->dwFlags                 = DDPF_LUMINANCE | DDPF_ALPHAPIXELS;
        out->dwLuminanceBitCount     = 16u;
        out->dwLuminanceBitMask      = 0x000000FFu;
        out->dwLuminanceAlphaBitMask = 0x0000FF00u;
        break;
    case MY_D3DFMT_V8U8:
        out->dwFlags           = DDPF_BUMPDUDV;
        out->dwBumpBitCount    = 16u;
        out->dwBumpDuBitMask   = 0x000000FFu;
        out->dwBumpDvBitMask   = 0x0000FF00u;
        break;
    case MY_D3DFMT_L6V5U5:
        out->dwFlags                = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
        out->dwBumpBitCount         = 16u;
        out->dwBumpDuBitMask        = 0x0000001Fu;
        out->dwBumpDvBitMask        = 0x000003E0u;
        out->dwBumpLuminanceBitMask = 0x0000FC00u;
        break;
    case MY_D3DFMT_X8L8V8U8:
        out->dwFlags                = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
        out->dwBumpBitCount         = 32u;
        out->dwBumpDuBitMask        = 0x000000FFu;
        out->dwBumpDvBitMask        = 0x0000FF00u;
        out->dwBumpLuminanceBitMask = 0x00FF0000u;
        break;
    case MY_D3DFMT_Q8W8V8U8:
        out->dwFlags                = DDPF_BUMPDUDV;
        out->dwBumpBitCount         = 32u;
        out->dwBumpDuBitMask        = 0x000000FFu;
        out->dwBumpDvBitMask        = 0x0000FF00u;
        out->dwBumpLuminanceBitMask = 0x00FF0000u;
        out->dwRGBAlphaBitMask      = 0xFF000000u;
        break;
    case MY_D3DFMT_V16U16:
        out->dwFlags                = DDPF_BUMPDUDV;
        out->dwBumpBitCount         = 32u;
        out->dwBumpDuBitMask        = 0x0000FFFFu;
        out->dwBumpDvBitMask        = 0xFFFF0000u;
        break;
    case MY_D3DFMT_W11V11U10:
        out->dwFlags                = DDPF_BUMPDUDV;
        out->dwBumpBitCount         = 32u;
        out->dwBumpDuBitMask        = 0x000003FFu;
        out->dwBumpDvBitMask        = 0x001FFC00u;
        out->dwBumpLuminanceBitMask = 0xFFE00000u;
        break;
    case MY_D3DFMT_DXT1:
    case MY_D3DFMT_DXT2:
    case MY_D3DFMT_DXT3:
    case MY_D3DFMT_DXT4:
    case MY_D3DFMT_DXT5:
        out->dwFlags  = DDPF_FOURCC;
        out->dwFourCC = fmt;
        break;
    case MY_D3DFMT_D16:
    case MY_D3DFMT_D16_LOCKABLE:
        out->dwFlags           = DDPF_ZBUFFER;
        out->dwZBufferBitDepth = 16u;
        out->dwZBitMask        = 0x0000FFFFu;
        break;
    case MY_D3DFMT_D24X8:
        out->dwFlags           = DDPF_ZBUFFER;
        out->dwZBufferBitDepth = 32u;
        out->dwZBitMask        = 0x00FFFFFFu;
        break;
    case MY_D3DFMT_D24S8:
        out->dwFlags            = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
        out->dwZBufferBitDepth  = 32u;
        out->dwStencilBitDepth  = 8u;
        out->dwZBitMask         = 0x00FFFFFFu;
        out->dwStencilBitMask   = 0xFF000000u;
        break;
    case MY_D3DFMT_D32:
        out->dwFlags           = DDPF_ZBUFFER;
        out->dwZBufferBitDepth = 32u;
        out->dwZBitMask        = 0xFFFFFFFFu;
        break;
    case MY_D3DFMT_A4L4:
        out->dwFlags                 = DDPF_LUMINANCE | DDPF_ALPHAPIXELS;
        out->dwLuminanceBitCount     = 8u;
        out->dwLuminanceBitMask      = 0x0000000Fu;
        out->dwLuminanceAlphaBitMask = 0x000000F0u;
        break;
    case MY_D3DFMT_R3G3B2:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 8u;
        out->dwRBitMask        = 0x000000E0u;
        out->dwGBitMask        = 0x0000001Cu;
        out->dwBBitMask        = 0x00000003u;
        break;
    case MY_D3DFMT_A8R3G3B2:
        out->dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 16u;
        out->dwRBitMask        = 0x000000E0u;
        out->dwGBitMask        = 0x0000001Cu;
        out->dwBBitMask        = 0x00000003u;
        out->dwRGBAlphaBitMask = 0x0000FF00u;
        break;
    case MY_D3DFMT_A8P8:
        out->dwFlags           = DDPF_RGB | DDPF_PALETTEINDEXED8 | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 16u;
        out->dwRGBAlphaBitMask = 0x0000FF00u;
        break;
    case MY_D3DFMT_A2B10G10R10:
        out->dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount     = 32u;
        out->dwRBitMask        = 0x000003FFu;
        out->dwGBitMask        = 0x000FFC00u;
        out->dwBBitMask        = 0x3FF00000u;
        out->dwRGBAlphaBitMask = 0xC0000000u;
        break;
    case MY_D3DFMT_G16R16:
        out->dwFlags           = DDPF_RGB;
        out->dwRGBBitCount     = 32u;
        out->dwRBitMask        = 0x0000FFFFu;
        out->dwGBitMask        = 0xFFFF0000u;
        out->dwBBitMask        = 0x00000000u;
        break;
    case MY_D3DFMT_A2W10V10U10:
        out->dwFlags                = DDPF_BUMPDUDV | DDPF_ALPHAPIXELS;
        out->dwBumpBitCount         = 32u;
        out->dwBumpDuBitMask        = 0x000003FFu;
        out->dwBumpDvBitMask        = 0x000FFC00u;
        out->dwBumpLuminanceBitMask = 0x3FF00000u;
        out->dwRGBAlphaBitMask      = 0xC0000000u;
        break;
    case MY_D3DFMT_D24X4S4:
        out->dwFlags            = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
        out->dwZBufferBitDepth  = 32u;
        out->dwStencilBitDepth  = 4u;
        out->dwZBitMask         = 0x00FFFFFFu;
        out->dwStencilBitMask   = 0x0F000000u;
        break;
    case MY_D3DFMT_D15S1:
        out->dwFlags            = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
        out->dwZBufferBitDepth  = 16u;
        out->dwStencilBitDepth  = 1u;
        out->dwZBitMask         = 0x0000FFFEu;
        out->dwStencilBitMask   = 0x00000001u;
        break;
    case MY_D3DFMT_D32F_LOCKABLE:
        out->dwFlags            = DDPF_ZBUFFER;
        out->dwZBufferBitDepth  = 32u;
        out->dwZBitMask         = 0xFFFFFFFFu;
        break;
    case MY_D3DFMT_D24FS8:
    case MY_D3DFMT_INTZ:
        out->dwFlags            = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
        out->dwZBufferBitDepth  = 32u;
        out->dwStencilBitDepth  = 8u;
        out->dwZBitMask         = 0x00FFFFFFu;
        out->dwStencilBitMask   = 0xFF000000u;
        break;
    case MY_D3DFMT_A8B8G8R8:
        out->dwFlags            = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount      = 32u;
        out->dwRBitMask         = 0x000000FFu;
        out->dwGBitMask         = 0x0000FF00u;
        out->dwBBitMask         = 0x00FF0000u;
        out->dwRGBAlphaBitMask  = 0xFF000000u;
        break;
    case MY_D3DFMT_X8B8G8R8:
        out->dwFlags            = DDPF_RGB;
        out->dwRGBBitCount      = 32u;
        out->dwRBitMask         = 0x000000FFu;
        out->dwGBitMask         = 0x0000FF00u;
        out->dwBBitMask         = 0x00FF0000u;
        break;
    case MY_D3DFMT_A2R10G10B10:
        out->dwFlags            = DDPF_RGB | DDPF_ALPHAPIXELS;
        out->dwRGBBitCount      = 32u;
        out->dwRBitMask         = 0x3FF00000u;
        out->dwGBitMask         = 0x000FFC00u;
        out->dwBBitMask         = 0x000003FFu;
        out->dwRGBAlphaBitMask  = 0xC0000000u;
        break;
    case MY_D3DFMT_ATI1:
    case MY_D3DFMT_ATI2:
        out->dwFlags            = DDPF_FOURCC;
        out->dwFourCC           = fmt;
        break;
    default:
        out->dwFlags  = DDPF_D3DFORMAT;
        out->dwFourCC = fmt;
        break;
    }
}

uint32_t ddpf_bytes_per_pixel(const DDPIXELFORMAT *pf) {
    if (!pf) return 0u;
    if (pf->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) {
        switch (pf->dwFourCC) {
        case MY_D3DFMT_L16:
        case MY_D3DFMT_R16F:
        case MY_D3DFMT_CxV8U8:
        case FOURCC_YUY2:
        case FOURCC_UYVY:
            return 2u;
        case MY_D3DFMT_G16R16F:
        case MY_D3DFMT_R32F:
        case MY_D3DFMT_INTZ:
            return 4u;
        case MY_D3DFMT_A16B16G16R16:
        case MY_D3DFMT_Q16W16V16U16:
        case MY_D3DFMT_A16B16G16R16F:
        case MY_D3DFMT_G32R32F:
            return 8u;
        case MY_D3DFMT_A32B32G32R32F:
            return 16u;
        default:
            if (is_bc_fourcc(pf->dwFourCC) || pf->dwFourCC == MY_D3DFMT_NULL) return 0u;
            break;
        }
    }
    if (pf->dwFlags & DDPF_BUMPDUDV) return (pf->dwBumpBitCount + 7u) >> 3;
    if (pf->dwFlags & DDPF_ZBUFFER)  return (pf->dwZBufferBitDepth + 7u) >> 3;
    if (pf->dwFlags & DDPF_LUMINANCE) return (pf->dwLuminanceBitCount + 7u) >> 3;
    if (pf->dwFlags & DDPF_ALPHA)    return (pf->dwAlphaBitDepth + 7u) >> 3;
    if (pf->dwFlags & DDPF_PALETTEINDEXED8) return (pf->dwRGBBitCount > 8u) ? 2u : 1u;
    return (pf->dwRGBBitCount + 7u) >> 3;
}

static inline uint16_t lcl_vol_depth(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    if (lcl && lcl->lpSurfMore && (lcl->lpSurfMore->ddsCapsEx.dwCaps2 & MY_DDSCAPS2_VOLUME)) {
        uint16_t d = (uint16_t)(lcl->lpSurfMore->ddsCapsEx.dwCaps4 & 0xFFFFu);
        return d ? d : 1u;
    }
    return 1u;
}

/* surf_ensure_zs_gpu declared in viogpu_d3d_int.h */

static void ctx_try_reattach_restored_surf(d3d_surf_t *s) {
    DWORD pid = GetCurrentProcessId();
    int c;
    if (!s || !s->used) return;
    for (c = 0; c < MAX_D3D_CTXS; c++) {
        d3d_ctx_t *ctx;
        if (g_ctx_pids[c] != (LONG)pid || !g_ctxs[c] || !g_ctxs[c]->used) continue;
        ctx = g_ctxs[c];
        if (!ctx->bb_surf &&
            ((s->surf_lcl && s->surf_lcl == ctx->last_bb_lcl) ||
             (s->handle && s->handle == ctx->last_bb_hdl && s->dd_lcl == ctx->dd_lcl))) {
            ctx->bb_surf = s;
        }
        if (!ctx->rt_surf &&
            ((s->surf_lcl && s->surf_lcl == ctx->last_rt_lcl) ||
             (s->handle && s->handle == ctx->last_rt_hdl && s->dd_lcl == ctx->dd_lcl))) {
            ctx->rt_surf = s;
        }
        if (!ctx->zs_surf &&
            ((s->surf_lcl && s->surf_lcl == ctx->last_zs_lcl) ||
             (s->handle && s->handle == ctx->last_zs_hdl && s->dd_lcl == ctx->dd_lcl))) {
            ctx->zs_surf = s;
            if (!ctx->rt_is_rtt && ctx->bb_zs_surf_h &&
                (!ctx->bb_zs_surf || ctx->bb_zs_surf == s) &&
                (!s->width || (s->width == ctx->bb_w && s->height == ctx->bb_h))) {
                ctx->bb_zs_surf       = s;
                ctx->active_zs_surf_h = ctx->bb_zs_surf_h;
            } else {
                ctx->active_zs_surf_h = surf_ensure_zs_gpu(ctx, s, ctx->rt_w, ctx->rt_h);
            }
            ctx->cur_zs_smask = (uint8_t)ctx_zs_stencil_mask(ctx);
            ctx->fb_dirty = 1;
            ctx->dirty   |= CTX_DIRTY_DSA;
        }
    }
}

static d3d_surf_t *register_one_surface(LPDDRAWI_DIRECTDRAW_LCL dd_lcl, LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD pid = GetCurrentProcessId();
    DWORD handle = 0;
    LPDDRAWI_DIRECTDRAW_LCL eff_dd;
    uint32_t new_fp, new_w, new_h, new_pitch, new_lin_sz, new_slice_pitch;
    uint16_t new_depth;
    uint8_t new_is_vol;
    DWORD new_caps, new_caps2;
    d3d_surf_t *s = NULL;
    surf_gpu_trash_t trash[8];
    d3d_mip_snap_t local_mips[12];
    uint8_t local_nmips = 0u;
    int ntrash = 0, k;
    int full_err = 0;

    if (!lcl || !lcl->lpGbl) return NULL;
    if (lcl->lpSurfMore) handle = lcl->lpSurfMore->dwSurfaceHandle;
    eff_dd          = dd_lcl ? dd_lcl : (lcl->lpSurfMore ? lcl->lpSurfMore->lpDD_lcl : NULL);
    new_fp          = (uint32_t)lcl->lpGbl->fpVidMem;
    new_w           = (uint32_t)lcl->lpGbl->wWidth;
    new_h           = (uint32_t)lcl->lpGbl->wHeight;
    new_pitch       = (uint32_t)lcl->lpGbl->lPitch;
    new_lin_sz      = lcl->lpGbl->dwLinearSize ? (uint32_t)lcl->lpGbl->dwLinearSize : new_w;
    new_caps        = lcl->ddsCaps.dwCaps;
    new_caps2       = lcl_caps2(lcl);
    new_is_vol      = (new_caps2 & MY_DDSCAPS2_VOLUME) ? 1u : 0u;
    new_depth       = new_is_vol ? lcl_vol_depth(lcl) : 1u;
    new_slice_pitch = new_is_vol ? (uint32_t)lcl->lpGbl->dwBlockSizeY : 0u;
    if (new_is_vol && new_slice_pitch == 0u && new_pitch > 0u && new_h > 0u) {
        new_slice_pitch = new_pitch * new_h;
    }

    /* Per DX7/DX8 DDK D3dCreateSurfaceEx: fpVidMem == 0 with a valid handle signals
     * handle/surface destruction (especially for SYSMEM textures!). Evict cleanly in O(1)! */
    if (new_fp == 0 && handle != 0) {
        int victims[8], nv = 0;
        uint32_t idx;
        DWORD dxver;
        surf_lock();
        dxver = dxver_tbl_get_locked(pid);
        if (dxver >= 0x0800u) {
            /* DX8 reuses throwaway LCLs: evict ONLY the slot matching (pid, handle, eff_dd)! */
            idx = hash_u32_pair(pid, handle, SURF_HT_MASK);
            while (g_ht_hdl[idx] != 0u) {
                int sl = (int)g_ht_hdl[idx] - 1;
                if (g_surfs[sl].used && g_surfs[sl].pid == pid &&
                    g_surfs[sl].handle == handle &&
                    (!eff_dd || g_surfs[sl].dd_lcl == eff_dd) &&
                    (g_surfs[sl].surf_lcl == lcl || !(g_surfs[sl].caps & DDSCAPS_FLIP))) {
                    if (nv < 8) victims[nv++] = sl;
                }
                idx = (idx + 1u) & SURF_HT_MASK;
            }
        } else {
            idx = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
            while (g_ht_lcl[idx] != 0u) {
                int sl = (int)g_ht_lcl[idx] - 1;
                if (g_surfs[sl].used && g_surfs[sl].pid == pid && g_surfs[sl].surf_lcl == lcl) {
                    if (nv < 8) victims[nv++] = sl;
                }
                idx = (idx + 1u) & SURF_HT_MASK;
            }
            if (eff_dd != NULL) {
                idx = hash_u32_pair(pid, handle, SURF_HT_MASK);
                while (g_ht_hdl[idx] != 0u) {
                    int sl = (int)g_ht_hdl[idx] - 1;
                    if (g_surfs[sl].used && g_surfs[sl].pid == pid &&
                        g_surfs[sl].handle == handle && g_surfs[sl].dd_lcl == eff_dd &&
                        (g_surfs[sl].surf_lcl == lcl || !(g_surfs[sl].caps & DDSCAPS_FLIP))) {
                        int dup = 0;
                        for (k = 0; k < nv; k++) if (victims[k] == sl) { dup = 1; break; }
                        if (!dup && nv < 8) victims[nv++] = sl;
                    }
                    idx = (idx + 1u) & SURF_HT_MASK;
                }
            }
        }
        for (k = 0; k < nv; k++) {
            surf_detach_from_ctxs(&g_surfs[victims[k]]);
            surf_evict_slot_locked(victims[k], (ntrash < 8) ? &trash[ntrash++] : NULL);
        }
        surf_unlock();
        for (k = 0; k < ntrash; k++) surf_release_gpu_trash(&trash[k]);
        return NULL;
    }

    /* Snapshot mip chain BEFORE taking surf_lock() (critical for Win98 d3d8.dll throwaway LCLs!) */
    if (new_w > 0u && new_h > 0u && !(new_caps & DDSCAPS_EXECUTEBUFFER)) {
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        uint32_t nm = collect_mip_chain(lcl, mips), mi;
        for (mi = 0u; mi < nm && mi < 12u; mi++) {
            uint32_t sp;
            if (!mips[mi] || !mips[mi]->lpGbl) break;
            local_mips[local_nmips].fp    = (uint32_t)mips[mi]->lpGbl->fpVidMem;
            local_mips[local_nmips].pitch = (uint32_t)mips[mi]->lpGbl->lPitch;
            local_mips[local_nmips].w     = (uint16_t)mips[mi]->lpGbl->wWidth;
            local_mips[local_nmips].h     = (uint16_t)mips[mi]->lpGbl->wHeight;
            local_mips[local_nmips].d     = new_is_vol ? lcl_vol_depth(mips[mi]) : 1u;
            sp = new_is_vol ? (uint32_t)mips[mi]->lpGbl->dwBlockSizeY : 0u;
            if (new_is_vol && sp == 0u && local_mips[local_nmips].pitch > 0u && local_mips[local_nmips].h > 0u) {
                sp = local_mips[local_nmips].pitch * (uint32_t)local_mips[local_nmips].h;
            }
            local_mips[local_nmips].slice_pitch = sp;
            local_nmips++;
        }
    }

    /* Enforce strict 1-to-1 bijectivity across g_surfs[] in O(1): sync flip-chain handle
     * rotations atomically BEFORE deduplicating so Flip() never evicts a live peer! */
    {
        int slot_lcl = -1, slot_hdl = -1, slot = -1;
        uint32_t idx;
        DWORD dxver;
        uint8_t dx8_snap;
        surf_lock();
        dxver = dxver_tbl_get_locked(pid);
        /* [DX8 P0-4] Snapshot EVERY non-flip DX8 surface (including windowed non-flip backbuffers);
         * only DDSCAPS_FLIP chains keep persistent DDRAW LCLs whose fpVidMem rotates on Flip(). */
        dx8_snap = (dxver >= 0x0800u && !(new_caps & DDSCAPS_FLIP)) ? 1u : 0u;
        if (new_caps & DDSCAPS_FLIP) {
            sync_flip_chain_handles_locked(pid, eff_dd, lcl);
        }
        idx = hash_u32_pair(pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
        while (g_ht_lcl[idx] != 0u) {
            int sl = (int)g_ht_lcl[idx] - 1;
            if (g_surfs[sl].used && g_surfs[sl].pid == pid && g_surfs[sl].surf_lcl == lcl) {
                slot_lcl = sl;
                break;
            }
            idx = (idx + 1u) & SURF_HT_MASK;
        }
        if (handle != 0) {
            idx = hash_u32_pair(pid, handle, SURF_HT_MASK);
            while (g_ht_hdl[idx] != 0u) {
                int sl = (int)g_ht_hdl[idx] - 1;
                if (g_surfs[sl].used && g_surfs[sl].pid == pid &&
                    g_surfs[sl].handle == handle && (!eff_dd || g_surfs[sl].dd_lcl == eff_dd)) {
                    slot_hdl = sl;
                    break;
                }
                idx = (idx + 1u) & SURF_HT_MASK;
            }
        }

        /* [DX8 P0-3] Gate throwaway-LCL detach strictly on DX8+ (dxver >= 0x0800u) so DX7
         * reused sysmem LCLs continue evicting cleanly with zero slot/VRAM leaks! */
        if (dxver >= 0x0800u && handle != 0u && !(new_caps & DDSCAPS_FLIP)) {
            if (slot_hdl >= 0) {
                slot = slot_hdl;
                if (slot_lcl >= 0 && slot_lcl != slot_hdl) {
                    if (g_surfs[slot_lcl].is_dx8_snap) {
                        /* Recycled throwaway LCL: detach LCL from other live DX8 slot WITHOUT evicting it! */
                        ht_surf_lcl_remove_locked(slot_lcl);
                        g_surfs[slot_lcl].surf_lcl = NULL;
                    } else if (!(g_surfs[slot_lcl].caps & DDSCAPS_FLIP)) {
                        surf_detach_from_ctxs(&g_surfs[slot_lcl]);
                        surf_evict_slot_locked(slot_lcl, (ntrash < 8) ? &trash[ntrash++] : NULL);
                    }
                }
            } else if (slot_lcl >= 0 && g_surfs[slot_lcl].handle != 0u &&
                       g_surfs[slot_lcl].handle != handle) {
                if (g_surfs[slot_lcl].is_dx8_snap) {
                    /* Recycled throwaway LCL for a brand-new handle: detach old slot's LCL & alloc fresh slot! */
                    ht_surf_lcl_remove_locked(slot_lcl);
                    g_surfs[slot_lcl].surf_lcl = NULL;
                    slot = surf_alloc_slot_locked();
                    if (slot < 0) {
                        full_err = 1;
                        surf_unlock();
                    }
                } else {
                    slot = slot_lcl;
                }
            } else if (slot_lcl >= 0) {
                slot = slot_lcl;
            } else {
                slot = surf_alloc_slot_locked();
                if (slot < 0) {
                    full_err = 1;
                    surf_unlock();
                }
            }
        } else {
            if (slot_lcl >= 0) {
                slot = slot_lcl;
                if (slot_hdl >= 0 && slot_hdl != slot_lcl &&
                    !(g_surfs[slot_hdl].caps & DDSCAPS_FLIP)) {
                    surf_detach_from_ctxs(&g_surfs[slot_hdl]);
                    surf_evict_slot_locked(slot_hdl, (ntrash < 8) ? &trash[ntrash++] : NULL);
                }
            } else if (slot_hdl >= 0) {
                slot = slot_hdl;
            } else {
                slot = surf_alloc_slot_locked();
                if (slot < 0) {
                    full_err = 1;
                    surf_unlock();
                }
            }
        }

        if (!full_err) {
            s = &g_surfs[slot];
            if (!s->used) {
                d3d_zero(s, sizeof(*s));
                s->used      = 1;
                s->pid       = pid;
                s->dd_lcl    = eff_dd;
                s->handle    = handle;
                s->surf_lcl  = lcl;
                s->fp_vidmem = new_fp;
                ht_surf_hdl_insert_locked(slot);
                ht_surf_lcl_insert_locked(slot);
                ht_surf_fp_insert_locked(slot);
            } else {
                int geom_changed = (s->fp_vidmem != new_fp || s->width != new_w || s->height != new_h ||
                                    s->depth != new_depth || s->is_volume != new_is_vol ||
                                    (!dx8_snap && (s->surf_lcl != lcl || (handle != 0 && s->handle != handle)))) ? 1 : 0;
                if (geom_changed) {
                    int has_gpu = (s->tex_res_id || s->tex_sview || s->tex_sview_lvl0 || s->rtt_surf_h) ? 1 : 0;
                    int ci;
                    for (ci = 0; !has_gpu && ci < 6; ci++) {
                        if (s->rtt_cube_surf[ci]) has_gpu = 1;
                    }
                    surf_detach_gpu_fields(s, (has_gpu && ntrash < 8) ? &trash[ntrash++] : NULL);
                }
                s->dd_lcl = eff_dd;
                if (handle && s->handle != handle) {
                    ht_surf_hdl_remove_locked(slot);
                    s->handle = handle;
                    ht_surf_hdl_insert_locked(slot);
                }
                if (s->surf_lcl != lcl) {
                    if (!dx8_snap || geom_changed) {
                        surf_unlink_cube_locked(s);
                    }
                    ht_surf_lcl_remove_locked(slot);
                    s->surf_lcl = lcl;
                    ht_surf_lcl_insert_locked(slot);
                }
                if (s->fp_vidmem != new_fp) {
                    ht_surf_fp_remove_locked(slot);
                    s->fp_vidmem = new_fp;
                    ht_surf_fp_insert_locked(slot);
                }
            }
            s->width       = new_w;
            s->height      = new_h;
            s->pitch       = new_pitch;
            s->linear_size = new_lin_sz;
            s->slice_pitch = new_slice_pitch;
            s->depth       = new_depth;
            s->is_volume   = new_is_vol;
            s->caps        = new_caps;
            s->caps2       = new_caps2;
            s->dx9_flags   = 0u;
            if (lcl->lpSurfMore) {
                DWORD c3 = lcl->lpSurfMore->ddsCapsEx.dwCaps3;
                if (c3 & MY_DDSCAPS3_AUTOGENMIPMAP)     s->dx9_flags |= D3D_SURF_DX9_AUTOGEN;
                if (c3 & MY_DDSCAPS3_LIGHTWEIGHTMIPMAP) s->dx9_flags |= D3D_SURF_DX9_LIGHTMIP;
            }
            s->is_dx8_snap = dx8_snap;
            s->snap_nmips  = local_nmips;
            if (local_nmips > 0u) {
                d3d_memcpy(s->snap_mips, local_mips, (uint32_t)local_nmips * (uint32_t)sizeof(d3d_mip_snap_t));
            }
            if (dx8_snap) {
                if (lcl->dwFlags & DDRAWISURF_HASCKEYSRCBLT) {
                    s->ck_has = 1u;
                    s->ck_lo  = (uint32_t)lcl->ddckCKSrcBlt.dwColorSpaceLowValue;
                    s->ck_hi  = (uint32_t)lcl->ddckCKSrcBlt.dwColorSpaceHighValue;
                } else {
                    s->ck_has = 0u;
                    s->ck_lo  = 0u;
                    s->ck_hi  = 0u;
                }
            }
            if ((lcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) ||
                (lcl->lpGbl->ddpfSurface.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC))) {
                s->ddpf = lcl->lpGbl->ddpfSurface;
                if ((s->ddpf.dwFlags & DDPF_D3DFORMAT) ||
                    ((s->ddpf.dwFlags & DDPF_FOURCC) &&
                     ((s->ddpf.dwFourCC > 0u && s->ddpf.dwFourCC < 256u) ||
                      s->ddpf.dwFourCC == MY_D3DFMT_INTZ))) {
                    decode_d3dfmt_to_ddpf(s->ddpf.dwFourCC, &s->ddpf);
                }
                if ((s->ddpf.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) &&
                    s->ddpf.dwFourCC == MY_D3DFMT_NULL) {
                    s->dx9_flags |= D3D_SURF_DX9_NULL_RT;
                }
            } else {
                viogpu_ddhal_shm_t *shm = viogpu_dd_get_shm();
                uint32_t bpp = (shm && shm->bpp) ? shm->bpp : 32u;
                d3d_zero(&s->ddpf, sizeof(s->ddpf));
                s->ddpf.dwSize        = sizeof(DDPIXELFORMAT);
                s->ddpf.dwRGBBitCount = bpp;
                if (bpp == 8u) {
                    s->ddpf.dwFlags = DDPF_RGB | DDPF_PALETTEINDEXED8;
                } else if (bpp == 16u) {
                    s->ddpf.dwFlags    = DDPF_RGB;
                    s->ddpf.dwRBitMask = 0xF800u;
                    s->ddpf.dwGBitMask = 0x07E0u;
                    s->ddpf.dwBBitMask = 0x001Fu;
                } else {
                    s->ddpf.dwFlags    = DDPF_RGB;
                    s->ddpf.dwRBitMask = 0x00FF0000u;
                    s->ddpf.dwGBitMask = 0x0000FF00u;
                    s->ddpf.dwBBitMask = 0x000000FFu;
                }
            }
            s->tex_dirty      = 1;
            s->dirty_has_rect = 0u;
            s->gpu_dirty      = 0u;
            if (s->is_cubemap) {
                s->cube_dirty_mask = 0x3Fu;
                s->cube_gpu_dirty  = 0u;
            } else if (s->cube_root && s->cube_root->used) {
                if (s->cube_face < 6u) {
                    s->cube_root->cube_dirty_mask |= (uint8_t)(1u << s->cube_face);
                    s->cube_root->cube_gpu_dirty  &= (uint8_t)~(1u << s->cube_face);
                } else {
                    s->cube_root->cube_dirty_mask = 0x3Fu;
                    s->cube_root->cube_gpu_dirty  = 0u;
                }
                s->cube_root->tex_dirty = 1;
            }
            bump_surf_gen();
            bump_tex_mod_gen();
            surf_unlock();
        }
    }

    for (k = 0; k < ntrash; k++) surf_release_gpu_trash(&trash[k]);
    if (full_err) {
        d3d_dbg_event("g_surfs FULL!", handle, new_fp, new_w);
        return NULL;
    }
    if (s) ctx_try_reattach_restored_surf(s);
    return s;
}

static LPDDRAWI_DDRAWSURFACE_LCL find_mipmap_root(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    int depth;
    DWORD orig_c2, orig_face;
    if (!lcl || !lcl->lpGbl) return lcl;
    orig_c2   = lcl_caps2(lcl);
    orig_face = orig_c2 & DDSCAPS2_CUBEMAP_ALLFACES;
    if (!(lcl->ddsCaps.dwCaps & DDSCAPS_MIPMAP) && !(orig_c2 & DDSCAPS2_MIPMAPSUBLEVEL)) return lcl;
    for (depth = 0; depth < 12; depth++) {
        LPATTACHLIST att = lcl->lpAttachListFrom;
        LPDDRAWI_DDRAWSURFACE_LCL parent = NULL;
        while (att) {
            LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
            if (p && p != lcl && p->lpGbl && (p->ddsCaps.dwCaps & DDSCAPS_MIPMAP) &&
                (p->lpGbl->wWidth > lcl->lpGbl->wWidth || p->lpGbl->wHeight > lcl->lpGbl->wHeight ||
                 ((orig_c2 & MY_DDSCAPS2_VOLUME) && lcl_vol_depth(p) > lcl_vol_depth(lcl)))) {
                DWORD pc2 = lcl_caps2(p);
                if (!(orig_c2 & DDSCAPS2_CUBEMAP) || !orig_face ||
                    !(pc2 & DDSCAPS2_CUBEMAP) || ((pc2 & DDSCAPS2_CUBEMAP_ALLFACES) == orig_face)) {
                    parent = p;
                    break;
                }
            }
            att = att->lpLink;
        }
        if (!parent) break;
        lcl = parent;
    }
    return lcl;
}

static int is_mipmap_sublevel(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    LPATTACHLIST att;
    DWORD c2;
    if (!lcl || !lcl->lpGbl) return 0;
    c2 = lcl_caps2(lcl);
    if (c2 & DDSCAPS2_MIPMAPSUBLEVEL) return 1;
    if (!(lcl->ddsCaps.dwCaps & DDSCAPS_MIPMAP)) return 0;
    att = lcl->lpAttachListFrom;
    while (att) {
        LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
        if (p && p != lcl && p->lpGbl && (p->ddsCaps.dwCaps & DDSCAPS_MIPMAP) &&
            (p->lpGbl->wWidth > lcl->lpGbl->wWidth || p->lpGbl->wHeight > lcl->lpGbl->wHeight ||
             ((c2 & MY_DDSCAPS2_VOLUME) && lcl_vol_depth(p) > lcl_vol_depth(lcl)))) {
            DWORD pc2 = lcl_caps2(p);
            if (!(c2 & DDSCAPS2_CUBEMAP) || !(pc2 & DDSCAPS2_CUBEMAP) ||
                ((pc2 & DDSCAPS2_CUBEMAP_ALLFACES) == (c2 & DDSCAPS2_CUBEMAP_ALLFACES))) {
                return 1;
            }
        }
        att = att->lpLink;
    }
    return 0;
}

/* Walk mipmap attachment chain starting from top surface (never cross sibling cubemap faces!) */
static uint32_t collect_mip_chain(LPDDRAWI_DDRAWSURFACE_LCL top, LPDDRAWI_DDRAWSURFACE_LCL out[12]) {
    uint32_t n = 0;
    LPDDRAWI_DDRAWSURFACE_LCL cur = top;
    DWORD top_c2   = lcl_caps2(top);
    DWORD top_face = top_c2 & DDSCAPS2_CUBEMAP_ALLFACES;
    while (cur && n < 12u) {
        LPATTACHLIST att;
        LPDDRAWI_DDRAWSURFACE_LCL next = NULL;
        out[n++] = cur;
        if (!(cur->ddsCaps.dwCaps & DDSCAPS_MIPMAP)) break;
        att = cur->lpAttachList;
        while (att) {
            LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
            if (p && p != cur && (p->ddsCaps.dwCaps & DDSCAPS_MIPMAP) &&
                p->lpGbl && cur->lpGbl &&
                (p->lpGbl->wWidth < cur->lpGbl->wWidth ||
                 p->lpGbl->wHeight < cur->lpGbl->wHeight ||
                 ((top_c2 & MY_DDSCAPS2_VOLUME) && lcl_vol_depth(p) < lcl_vol_depth(cur)))) {
                DWORD pc2 = lcl_caps2(p);
                if (!(top_c2 & DDSCAPS2_CUBEMAP) || !top_face ||
                    !(pc2 & DDSCAPS2_CUBEMAP) ||
                    ((pc2 & DDSCAPS2_CUBEMAP_ALLFACES) == top_face)) {
                    next = p;
                    break;
                }
            }
            att = att->lpLink;
        }
        cur = next;
    }
    return n;
}

static void register_surface_tree(LPDDRAWI_DIRECTDRAW_LCL dd_lcl, LPDDRAWI_DDRAWSURFACE_LCL root, int depth) {
    LPDDRAWI_DDRAWSURFACE_LCL q[64];
    d3d_surf_t *qs[64];
    int head = 0, tail = 0, k;
    DWORD root_c2;
    int allow_mip_sub;
    (void)depth;
    if (!root) return;
    /* [2.3] Keep skipping mip sublevels for non-3DDEVICE textures (fast 64MB texture tests),
     * but register mip sublevels for DDSCAPS_3DDEVICE RTT textures so SetRenderTarget can target them! */
    allow_mip_sub = (root->ddsCaps.dwCaps & DDSCAPS_3DDEVICE) ? 1 : 0;
    if (!allow_mip_sub && is_mipmap_sublevel(root)) return;
    q[tail] = root;
    qs[tail] = NULL;
    tail++;
    while (head < tail) {
        LPDDRAWI_DDRAWSURFACE_LCL cur = q[head];
        LPATTACHLIST att;
        qs[head] = register_one_surface(dd_lcl, cur);
        head++;
        for (att = cur->lpAttachList; att && tail < 64; att = att->lpLink) {
            LPDDRAWI_DDRAWSURFACE_LCL p = att->lpAttached;
            if (!p || p == cur) continue;
            if (!allow_mip_sub &&
                ((p->ddsCaps.dwCaps & DDSCAPS_MIPMAP) || (lcl_caps2(p) & DDSCAPS2_MIPMAPSUBLEVEL)) &&
                is_mipmap_sublevel(p)) continue;
            {
                int seen = 0;
                for (k = 0; k < tail; k++) if (q[k] == p) { seen = 1; break; }
                if (!seen) {
                    q[tail] = p;
                    qs[tail] = NULL;
                    tail++;
                }
            }
        }
    }

    /* [2.4] Wire cubemap root + attached top-level faces (preserving visited BFS & flip-chain sync!) */
    root_c2 = lcl_caps2(root);
    if (root->lpGbl && (root_c2 & DDSCAPS2_CUBEMAP) && !(root_c2 & DDSCAPS2_MIPMAPSUBLEVEL) &&
        !is_mipmap_sublevel(root)) {
        DWORD pid = GetCurrentProcessId();
        uint32_t rw = (uint32_t)root->lpGbl->wWidth;
        uint32_t rh = (uint32_t)root->lpGbl->wHeight;
        int root_slot = -1;

        surf_lock();
        if (qs[0] && qs[0]->used) {
            root_slot = (int)(qs[0] - g_surfs);
        } else {
            root_slot = ht_surf_lcl_find_locked(pid, root);
            if (root_slot < 0 && root->lpSurfMore && root->lpSurfMore->dwSurfaceHandle) {
                root_slot = ht_surf_hdl_find_locked(pid, dd_lcl, root->lpSurfMore->dwSurfaceHandle);
            }
        }
        if (root_slot >= 0) {
            d3d_surf_t *existing_cr = NULL;
            LPATTACHLIST from;
            /* If root is already wired as a child face of an active cubemap root, keep it attached! */
            if (g_surfs[root_slot].cube_root && g_surfs[root_slot].cube_root != &g_surfs[root_slot] &&
                g_surfs[root_slot].cube_root->used && g_surfs[root_slot].cube_root->is_cubemap) {
                existing_cr = g_surfs[root_slot].cube_root;
            }
            /* Otherwise check lpAttachListFrom (handles both star and chained face topologies) */
            for (from = root->lpAttachListFrom; !existing_cr && from; from = from->lpLink) {
                LPDDRAWI_DDRAWSURFACE_LCL p = from->lpAttached;
                if (p && p != root && p->lpGbl &&
                    (lcl_caps2(p) & DDSCAPS2_CUBEMAP) && !(lcl_caps2(p) & DDSCAPS2_MIPMAPSUBLEVEL) &&
                    (uint32_t)p->lpGbl->wWidth == rw && (uint32_t)p->lpGbl->wHeight == rh) {
                    int ps = -1;
                    if (p->lpSurfMore && p->lpSurfMore->dwSurfaceHandle) {
                        ps = ht_surf_hdl_find_locked(pid, dd_lcl, p->lpSurfMore->dwSurfaceHandle);
                    }
                    if (ps < 0) {
                        ps = ht_surf_lcl_find_locked(pid, p);
                    }
                    if (ps >= 0) {
                        if (g_surfs[ps].is_cubemap) {
                            existing_cr = &g_surfs[ps];
                        } else if (g_surfs[ps].cube_root && g_surfs[ps].cube_root->used &&
                                   g_surfs[ps].cube_root->is_cubemap) {
                            existing_cr = g_surfs[ps].cube_root;
                        }
                    }
                }
            }
            if (existing_cr) {
                d3d_surf_t *fs = &g_surfs[root_slot];
                int f = ddcaps2_to_cube_face(root_c2);
                if (f >= 0 && f < 6) {
                    fs->cube_root = existing_cr;
                    fs->cube_face = (uint8_t)f;
                    existing_cr->cube_faces[f]      = root;
                    existing_cr->cube_face_surfs[f] = fs;
                    existing_cr->cube_face_caps[f]  = root->ddsCaps.dwCaps;
                    existing_cr->cube_face_mask  |= (uint8_t)(1u << f);
                    existing_cr->cube_dirty_mask |= (uint8_t)(1u << f);
                    existing_cr->tex_dirty = 1;
                }
            } else {
                d3d_surf_t *cr = &g_surfs[root_slot];
                cr->is_cubemap      = 1u;
                cr->cube_face_mask  = 0u;
                cr->cube_dirty_mask = 0x3Fu;
                cr->tex_dirty       = 1;
                d3d_zero(cr->cube_faces, sizeof(cr->cube_faces));
                d3d_zero(cr->cube_face_surfs, sizeof(cr->cube_face_surfs));
                d3d_zero(cr->cube_face_caps, sizeof(cr->cube_face_caps));
                for (k = 0; k < tail; k++) {
                    LPDDRAWI_DDRAWSURFACE_LCL fl = q[k];
                    DWORD fc2 = lcl_caps2(fl);
                    if (fl && fl->lpGbl && (fc2 & DDSCAPS2_CUBEMAP) && !(fc2 & DDSCAPS2_MIPMAPSUBLEVEL) &&
                        (uint32_t)fl->lpGbl->wWidth == rw && (uint32_t)fl->lpGbl->wHeight == rh) {
                        int f = ddcaps2_to_cube_face(fc2);
                        if (f >= 0 && f < 6) {
                            int fslot = -1;
                            if (qs[k] && qs[k]->used) {
                                fslot = (int)(qs[k] - g_surfs);
                            } else {
                                if (fl->lpSurfMore && fl->lpSurfMore->dwSurfaceHandle) {
                                    fslot = ht_surf_hdl_find_locked(pid, dd_lcl, fl->lpSurfMore->dwSurfaceHandle);
                                }
                                if (fslot < 0) {
                                    fslot = ht_surf_lcl_find_locked(pid, fl);
                                }
                            }
                            cr->cube_faces[f]      = fl;
                            cr->cube_face_surfs[f] = (fslot >= 0) ? &g_surfs[fslot] : NULL;
                            cr->cube_face_caps[f]  = fl->ddsCaps.dwCaps;
                            cr->cube_face_mask    |= (uint8_t)(1u << f);
                            if (fslot >= 0) {
                                g_surfs[fslot].cube_root = cr;
                                g_surfs[fslot].cube_face = (uint8_t)f;
                            }
                        }
                    }
                }
            }
        }
        surf_unlock();
    }

    /* [2.3] Tag mip_level & mip_root (and inherited cube_root/face) on DDSCAPS_3DDEVICE mip sublevels */
    if (allow_mip_sub) {
        DWORD pid = GetCurrentProcessId();
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        if (is_mipmap_sublevel(root)) {
            LPDDRAWI_DDRAWSURFACE_LCL top = find_mipmap_root(root);
            if (top && top != root) {
                uint32_t nm = collect_mip_chain(top, mips), lv;
                surf_lock();
                {
                    int tslot = -1;
                    if (top->lpSurfMore && top->lpSurfMore->dwSurfaceHandle) {
                        tslot = ht_surf_hdl_find_locked(pid, dd_lcl, top->lpSurfMore->dwSurfaceHandle);
                    }
                    if (tslot < 0) {
                        tslot = ht_surf_lcl_find_locked(pid, top);
                    }
                    for (lv = 1u; tslot >= 0 && lv < nm; lv++) {
                        int sslot = -1;
                        if (mips[lv]->lpSurfMore && mips[lv]->lpSurfMore->dwSurfaceHandle) {
                            sslot = ht_surf_hdl_find_locked(pid, dd_lcl, mips[lv]->lpSurfMore->dwSurfaceHandle);
                        }
                        if (sslot < 0) {
                            sslot = ht_surf_lcl_find_locked(pid, mips[lv]);
                        }
                        if (sslot >= 0) {
                            g_surfs[sslot].mip_level = (uint8_t)lv;
                            g_surfs[sslot].mip_root  = &g_surfs[tslot];
                            if (g_surfs[tslot].cube_root) {
                                g_surfs[sslot].cube_root = g_surfs[tslot].cube_root;
                                g_surfs[sslot].cube_face = g_surfs[tslot].cube_face;
                            }
                        }
                    }
                }
                surf_unlock();
            }
        } else {
            for (k = 0; k < tail; k++) {
                LPDDRAWI_DDRAWSURFACE_LCL fl = q[k];
                uint32_t nm, lv;
                if (!fl || !(fl->ddsCaps.dwCaps & DDSCAPS_MIPMAP) || is_mipmap_sublevel(fl)) continue;
                nm = collect_mip_chain(fl, mips);
                if (nm <= 1u) continue;
                surf_lock();
                {
                    int tslot = (qs[k] && qs[k]->used) ? (int)(qs[k] - g_surfs) : -1;
                    if (tslot < 0 && fl->lpSurfMore && fl->lpSurfMore->dwSurfaceHandle) {
                        tslot = ht_surf_hdl_find_locked(pid, dd_lcl, fl->lpSurfMore->dwSurfaceHandle);
                    }
                    if (tslot < 0) {
                        tslot = ht_surf_lcl_find_locked(pid, fl);
                    }
                    for (lv = 1u; tslot >= 0 && lv < nm; lv++) {
                        int sslot = -1;
                        if (mips[lv]->lpSurfMore && mips[lv]->lpSurfMore->dwSurfaceHandle) {
                            sslot = ht_surf_hdl_find_locked(pid, dd_lcl, mips[lv]->lpSurfMore->dwSurfaceHandle);
                        }
                        if (sslot < 0) {
                            sslot = ht_surf_lcl_find_locked(pid, mips[lv]);
                        }
                        if (sslot >= 0) {
                            g_surfs[sslot].mip_level = (uint8_t)lv;
                            g_surfs[sslot].mip_root  = &g_surfs[tslot];
                            if (g_surfs[tslot].cube_root) {
                                g_surfs[sslot].cube_root = g_surfs[tslot].cube_root;
                                g_surfs[sslot].cube_face = g_surfs[tslot].cube_face;
                            }
                        }
                    }
                }
                surf_unlock();
            }
        }
    }
}

/* Convert BGRA8 host backing pixels into a raw linear surface (32-bpp ARGB/XRGB or 16-bpp 565/1555/4444) */
static void convert_bgra8_to_raw(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                                 uint32_t dst_fp, uint32_t dst_pitch,
                                 uint32_t dst_w, uint32_t dst_h,
                                 uint32_t dst_bpp, uint32_t dst_rmask,
                                 int do_flush_front) {
    viogpu_ddhal_shm_t *shm = viogpu_dd_get_shm();
    uint32_t w, h, y, x;
    if (!src || !dst_fp) return;
    w = (src_w < dst_w) ? src_w : dst_w;
    h = (src_h < dst_h) ? src_h : dst_h;
    if (w == 0u || h == 0u) return;

    if (dst_bpp == 32u && dst_pitch >= w * 4u) {
        for (y = 0u; y < h; y++) {
            d3d_memcpy((uint8_t *)(uintptr_t)dst_fp + y * dst_pitch,
                       src + y * src_w, w * 4u);
        }
    } else if (dst_bpp == 16u && dst_pitch >= w * 2u) {
        for (y = 0u; y < h; y++) {
            const uint32_t *sr = src + y * src_w;
            uint16_t *dr = (uint16_t *)((uint8_t *)(uintptr_t)dst_fp + y * dst_pitch);
            if (dst_rmask == 0x7C00u) {
                /* ARGB1555 / X1R5G5B5 */
                for (x = 0u; x < w; x++) {
                    uint32_t p = sr[x];
                    dr[x] = (uint16_t)(((p >> 16) & 0x8000u) |
                                       (((p >> 19) & 0x1Fu) << 10) |
                                       (((p >> 11) & 0x1Fu) <<  5) |
                                        ((p >>  3) & 0x1Fu));
                }
            } else if (dst_rmask == 0x0F00u) {
                /* ARGB4444 / X4R4G4B4 */
                for (x = 0u; x < w; x++) {
                    uint32_t p = sr[x];
                    dr[x] = (uint16_t)((((p >> 28) & 0xFu) << 12) |
                                       (((p >> 20) & 0xFu) <<  8) |
                                       (((p >> 12) & 0xFu) <<  4) |
                                        ((p >>  4) & 0xFu));
                }
            } else {
                /* RGB565 (0xF800) */
                for (x = 0u; x < w; x++) {
                    uint32_t p = sr[x];
                    dr[x] = (uint16_t)((((p >> 19) & 0x1Fu) << 11) |
                                       (((p >> 10) & 0x3Fu) <<  5) |
                                        ((p >>  3) & 0x1Fu));
                }
            }
        }
    }

    if (do_flush_front && shm && dst_fp != 0u) {
        uint32_t active_front = shm->front_fp ? shm->front_fp : shm->fb_linear;
        if (dst_fp == active_front) {
            viogpu_dd_sync_rect_to_scanout(dst_fp, dst_pitch, 0u, 0u, w, h);
        }
    }
}

static void convert_bgra8_to_ddraw(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                                   LPDDRAWI_DDRAWSURFACE_LCL lcl, int do_flush_front) {
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    viogpu_ddhal_shm_t *shm;
    uint32_t dst_bpp = 32u, dst_rmask = 0xF800u;

    if (!src || !lcl || !lcl->lpGbl) return;
    gbl = lcl->lpGbl;
    shm = viogpu_dd_get_shm();
    if ((lcl->dwFlags & DDRAWISURF_HASPIXELFORMAT) ||
        (gbl->ddpfSurface.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC))) {
        DDPIXELFORMAT pf = gbl->ddpfSurface;
        if ((pf.dwFlags & DDPF_D3DFORMAT) ||
            ((pf.dwFlags & DDPF_FOURCC) && pf.dwFourCC > 0u && pf.dwFourCC < 256u)) {
            decode_d3dfmt_to_ddpf(pf.dwFourCC, &pf);
        }
        if (pf.dwRGBBitCount) dst_bpp = pf.dwRGBBitCount;
        else if (shm && shm->bpp) dst_bpp = shm->bpp;
        dst_rmask = pf.dwRBitMask;
    } else if (shm && shm->bpp) {
        dst_bpp = shm->bpp;
    }
    convert_bgra8_to_raw(src, src_w, src_h,
                         (uint32_t)gbl->fpVidMem, (uint32_t)gbl->lPitch,
                         (uint32_t)gbl->wWidth, (uint32_t)gbl->wHeight,
                         dst_bpp, dst_rmask, do_flush_front);
}

static void convert_bgra8_to_surf(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                                  const d3d_surf_t *s, int do_flush_front) {
    if (!src || !s) return;
    if (s->is_dx8_snap) {
        viogpu_ddhal_shm_t *shm = viogpu_dd_get_shm();
        uint32_t dst_bpp = s->ddpf.dwRGBBitCount ? s->ddpf.dwRGBBitCount
                           : ((shm && shm->bpp) ? shm->bpp : 32u);
        uint32_t dst_rmask = s->ddpf.dwRBitMask ? s->ddpf.dwRBitMask : 0xF800u;
        convert_bgra8_to_raw(src, src_w, src_h,
                             s->fp_vidmem, s->pitch, s->width, s->height,
                             dst_bpp, dst_rmask, do_flush_front);
    } else {
        convert_bgra8_to_ddraw(src, src_w, src_h, s->surf_lcl, do_flush_front);
    }
}

static void gpu_readback_res_layer_into(d3d_ctx_t *ctx, uint32_t res_id,
                                        uint32_t *backing, uint32_t backing_sz,
                                        uint32_t level, uint32_t layer,
                                        uint32_t w, uint32_t h,
                                        LPDDRAWI_DDRAWSURFACE_LCL lcl, int do_flush_front) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    if (!ctx || !res_id || !backing || w == 0u || h == 0u || w * h * 4u > backing_sz) return;
    cb_flush(ctx);

    d3d_zero(&xfer, sizeof(xfer));
    xfer.ctx_id = ctx->ctx_id;
    xfer.res_id = res_id;
    xfer.level  = level;
    xfer.z      = layer;
    xfer.w      = w;
    xfer.h      = h;
    xfer.d      = 1u;
    xfer.stride = w * 4u;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
    ctx_mark_all_slots_idle(ctx);

    convert_bgra8_to_ddraw(backing, w, h, lcl, do_flush_front);
}

static void gpu_readback_res_layer_to_surf(d3d_ctx_t *ctx, uint32_t res_id,
                                           uint32_t *backing, uint32_t backing_sz,
                                           uint32_t level, uint32_t layer,
                                           uint32_t w, uint32_t h,
                                           const d3d_surf_t *s, int do_flush_front) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    const d3d_surf_t *owner = s;
    uint32_t elem_sz = 4u;
    int raw_native = 0;

    if (!ctx || !res_id || !backing || !s || w == 0u || h == 0u) return;
    if (s->cube_root && s->cube_root->used) owner = s->cube_root;
    else if (s->mip_root && s->mip_root->used) owner = s->mip_root;
    if (owner && owner->tex_res_id == res_id && owner->tex_is_native &&
        !owner->tex_is_dxt && owner->tex_elem_sz > 0u &&
        owner->tex_pipe_fmt != PIPE_FORMAT_B8G8R8A8_UNORM) {
        elem_sz    = (uint32_t)owner->tex_elem_sz;
        raw_native = 1;
    }
    if ((uint64_t)w * (uint64_t)h * (uint64_t)elem_sz > (uint64_t)backing_sz) return;
    cb_flush(ctx);

    d3d_zero(&xfer, sizeof(xfer));
    xfer.ctx_id = ctx->ctx_id;
    xfer.res_id = res_id;
    xfer.level  = level;
    xfer.z      = layer;
    xfer.w      = w;
    xfer.h      = h;
    xfer.d      = 1u;
    xfer.stride = w * elem_sz;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
    ctx_mark_all_slots_idle(ctx);

    if (raw_native) {
        uint32_t dst_fp = 0u, dst_pitch = 0u, dst_w = 0u, dst_h = 0u, cw, ch, y;
        if (s->is_dx8_snap) {
            dst_fp = s->fp_vidmem; dst_pitch = s->pitch; dst_w = s->width; dst_h = s->height;
        } else if (s->surf_lcl && s->surf_lcl->lpGbl) {
            dst_fp    = (uint32_t)s->surf_lcl->lpGbl->fpVidMem;
            dst_pitch = (uint32_t)s->surf_lcl->lpGbl->lPitch;
            dst_w     = (uint32_t)s->surf_lcl->lpGbl->wWidth;
            dst_h     = (uint32_t)s->surf_lcl->lpGbl->wHeight;
        }
        cw = (w < dst_w) ? w : dst_w;
        ch = (h < dst_h) ? h : dst_h;
        if (dst_fp && cw > 0u && ch > 0u && dst_pitch >= cw * elem_sz) {
            const uint8_t *sb = (const uint8_t *)backing;
            uint8_t *db = (uint8_t *)(uintptr_t)dst_fp;
            for (y = 0u; y < ch; y++) {
                d3d_memcpy(db + y * dst_pitch, sb + y * w * elem_sz, cw * elem_sz);
            }
        }
        return;
    }

    convert_bgra8_to_surf(backing, w, h, s, do_flush_front);
}

/* Sync VirGL persistent backbuffer into a DirectDraw linear surface (32-bpp OR 16-bpp 565/1555/4444!) */
static void ctx_readback_bb_into(d3d_ctx_t *ctx, LPDDRAWI_DDRAWSURFACE_LCL lcl, int do_flush_front) {
    if (!ctx || !ctx->bb_res_id || !ctx->bb_backing) return;
    gpu_readback_res_layer_into(ctx, ctx->bb_res_id, ctx->bb_backing, ctx->bb_w * ctx->bb_h * 4u,
                                0u, 0u, ctx->bb_w, ctx->bb_h, lcl, do_flush_front);
}

/* [Wave B] Read back presented front-buffer (ctx->pres_res_id) without touching overwritten bb_res_id! */
static void ctx_readback_pres_into(d3d_ctx_t *ctx, LPDDRAWI_DDRAWSURFACE_LCL lcl,
                                   const d3d_surf_t *surf, int do_flush_front) {
    if (!ctx || (!surf && !lcl)) return;
    if (ctx->pres_res_id && ctx->pres_w > 0u && ctx->pres_h > 0u) {
        viogpu_res_info_t rinfo;
        uint32_t bsz = ctx->pres_w * ctx->pres_h * 4u;
        if (gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                              VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW,
                              ctx->pres_w, ctx->pres_h, 0u, bsz, &rinfo)) {
            uint32_t *backing = (uint32_t *)(uintptr_t)rinfo.backing_linear;
            if (backing && (surf || lcl)) {
                cb_ensure(ctx, 14u);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
                cb_push(ctx, rinfo.res_id);
                cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
                cb_push(ctx, ctx->pres_res_id);
                cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
                cb_push(ctx, ctx->pres_w);
                cb_push(ctx, ctx->pres_h);
                cb_push(ctx, 1u);
                if (surf) {
                    gpu_readback_res_layer_to_surf(ctx, rinfo.res_id, backing, bsz,
                                                   0u, 0u, ctx->pres_w, ctx->pres_h, surf, do_flush_front);
                } else {
                    gpu_readback_res_layer_into(ctx, rinfo.res_id, backing, bsz,
                                                0u, 0u, ctx->pres_w, ctx->pres_h, lcl, do_flush_front);
                }
                gpu_destroy_res(ctx, rinfo.res_id);
                return;
            }
            gpu_destroy_res(ctx, rinfo.res_id);
        }
    }
    if (surf) {
        if (ctx->bb_res_id && ctx->bb_backing) {
            gpu_readback_res_layer_to_surf(ctx, ctx->bb_res_id, ctx->bb_backing, ctx->bb_w * ctx->bb_h * 4u,
                                           0u, 0u, ctx->bb_w, ctx->bb_h, surf, do_flush_front);
        }
    } else if (lcl) {
        ctx_readback_bb_into(ctx, lcl, do_flush_front);
    }
}

static void ctx_ensure_clear_objs(d3d_ctx_t *ctx);

/* [Wave B] Fullscreen hardware gamma ramp present pass: bb_res_id -> 256x1 LUT -> pres_res_id */
static int ctx_present_with_gamma(d3d_ctx_t *ctx, const viogpu_ddhal_shm_t *shm) {
    float qv[16];
    uint32_t vb_off, cur_vb, s;
    if (!ctx || !shm || !ctx->bb_res_id || !ctx->pres_res_id || !ctx->vb_res_id[ctx->vb_buf_idx]) return 0;

    if (!ctx->gamma_lut_res) {
        viogpu_res_info_t rinfo;
        if (!gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                               VIRGL_BIND_SAMPLER_VIEW, 256u, 1u, 0u, 0u, &rinfo)) {
            return 0;
        }
        ctx->gamma_lut_res     = rinfo.res_id;
        ctx->gamma_lut_backing = NULL;
        ctx->gamma_lut_gen     = 0xFFFFFFFFu;
        ctx->gamma_lut_sview   = ctx->next_handle++;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(ctx, ctx->gamma_lut_sview);
        cb_push(ctx, ctx->gamma_lut_res);
        cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, VGL_SWIZ_XYZW);
    }
    if (ctx->gamma_lut_gen != shm->gamma_gen) {
        uint32_t lut[256];
        uint32_t i;
        for (i = 0u; i < 256u; i++) {
            uint32_t r = (uint32_t)(shm->gamma_ramp[0][i] >> 8);
            uint32_t g = (uint32_t)(shm->gamma_ramp[1][i] >> 8);
            uint32_t b = (uint32_t)(shm->gamma_ramp[2][i] >> 8);
            lut[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
        cb_inline_write_tex_box(ctx, ctx->gamma_lut_res, 0u, 0u, 0u, 0u,
                                256u, 1u, 1u, 256u * 4u, 256u * 4u, lut, 256u * 4u);
        ctx->gamma_lut_gen = shm->gamma_gen;
    }

    if (!ctx->bb_sview) {
        ctx->bb_sview = ctx->next_handle++;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(ctx, ctx->bb_sview);
        cb_push(ctx, ctx->bb_res_id);
        cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, PIPE_SWIZZLE_X | (PIPE_SWIZZLE_Y << 3) |
                     (PIPE_SWIZZLE_Z << 6) | (PIPE_SWIZZLE_W << 9));
    }
    if (!ctx->pres_surf_h) {
        ctx->pres_surf_h = ctx->next_handle++;
        cb_ensure(ctx, 6u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(ctx, ctx->pres_surf_h);
        cb_push(ctx, ctx->pres_res_id);
        cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
    }
    if (!ctx->gamma_samp) {
        uint32_t gs0 = VGL_SAMP_S0_EX(PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                                      PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                                      PIPE_TEX_WRAP_CLAMP_TO_EDGE,
                                      PIPE_TEX_FILTER_LINEAR,
                                      PIPE_TEX_MIPFILTER_NONE,
                                      PIPE_TEX_FILTER_LINEAR, 0u);
        ctx->gamma_samp = ctx->next_handle++;
        cb_ensure(ctx, 10u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(ctx, ctx->gamma_samp);
        cb_push(ctx, gs0);
        cb_push(ctx, f2u(0.0f));
        cb_push(ctx, f2u(0.0f));
        cb_push(ctx, f2u(0.0f));
        cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
    }
    if (!ctx->gamma_vs) {
        ctx->gamma_vs = ctx->next_handle++;
        cb_create_shader(ctx, ctx->gamma_vs, PIPE_SHADER_VERTEX,
                         "VERT\n"
                         "DCL IN[0]\n"
                         "DCL OUT[0], POSITION\n"
                         "DCL OUT[1], GENERIC[0]\n"
                         "IMM[0] FLT32 { 0.0, 1.0, 0.0, 0.0 }\n"
                         "MOV OUT[0].xy, IN[0].xyyy\n"
                         "MOV OUT[0].zw, IMM[0].xxxy\n"
                         "MOV OUT[1].xy, IN[0].zwww\n"
                         "MOV OUT[1].zw, IMM[0].xxxy\n"
                         "END\n");
    }
    if (!ctx->gamma_fs) {
        ctx->gamma_fs = ctx->next_handle++;
        cb_create_shader(ctx, ctx->gamma_fs, PIPE_SHADER_FRAGMENT,
                         "FRAG\n"
                         "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
                         "DCL SAMP[0]\n"
                         "DCL SAMP[1]\n"
                         "DCL SVIEW[0], 2D, FLOAT\n"
                         "DCL SVIEW[1], 2D, FLOAT\n"
                         "DCL OUT[0], COLOR\n"
                         "DCL TEMP[0..2]\n"
                         "IMM[0] FLT32 { 0.99609375, 0.001953125, 0.5, 1.0 }\n"
                         "TEX TEMP[0], IN[0], SAMP[0], 2D\n"
                         "MAD TEMP[0].xyz, TEMP[0].xyzz, IMM[0].xxxx, IMM[0].yyyy\n"
                         "MOV TEMP[1].x, TEMP[0].xxxx\n"
                         "MOV TEMP[1].yzw, IMM[0].zzzw\n"
                         "TEX TEMP[2], TEMP[1], SAMP[1], 2D\n"
                         "MOV TEMP[1].x, TEMP[0].yyyy\n"
                         "TEX TEMP[1], TEMP[1], SAMP[1], 2D\n"
                         "MOV TEMP[2].y, TEMP[1].yyyy\n"
                         "MOV TEMP[1].x, TEMP[0].zzzz\n"
                         "MOV TEMP[1].yzw, IMM[0].zzzw\n"
                         "TEX TEMP[1], TEMP[1], SAMP[1], 2D\n"
                         "MOV TEMP[2].z, TEMP[1].zzzz\n"
                         "MOV TEMP[2].w, TEMP[0].wwww\n"
                         "MOV OUT[0], TEMP[2]\n"
                         "END\n");
    }

    ctx_ensure_clear_objs(ctx);

    qv[0]  = -1.0f; qv[1]  =  1.0f; qv[2]  = 0.0f; qv[3]  = 0.0f;
    qv[4]  =  1.0f; qv[5]  =  1.0f; qv[6]  = 1.0f; qv[7]  = 0.0f;
    qv[8]  = -1.0f; qv[9]  = -1.0f; qv[10] = 0.0f; qv[11] = 1.0f;
    qv[12] =  1.0f; qv[13] = -1.0f; qv[14] = 1.0f; qv[15] = 1.0f;

    vb_off = (ctx->vb_cursor + 15u) & ~15u;
    if (vb_off + 64u > DYN_VB_BYTES) {
        gpu_drain_and_reset_vb(ctx);
        vb_off = 0u;
    }
    cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
    ctx_dyn_vb_write(ctx, vb_off, qv, 64u);

    cb_ensure(ctx, 64u);
    /* Bind pres_surf_h as FBO color0 (no depth) */
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(ctx, 1u);
    cb_push(ctx, 0u);
    cb_push(ctx, ctx->pres_surf_h);

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
    cb_push(ctx, 0u);
    cb_push(ctx, f2u((float)ctx->bb_w * 0.5f));
    cb_push(ctx, f2u(-(float)ctx->bb_h * 0.5f));
    cb_push(ctx, f2u(0.5f));
    cb_push(ctx, f2u((float)ctx->bb_w * 0.5f));
    cb_push(ctx, f2u((float)ctx->bb_h * 0.5f));
    cb_push(ctx, f2u(0.5f));

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, (ctx->bb_w & 0xFFFFu) | ((ctx->bb_h & 0xFFFFu) << 16));

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
    cb_push(ctx, ctx->clear_blend[1]);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));
    cb_push(ctx, ctx->clear_dsa[0]);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));
    cb_push(ctx, ctx->clear_rs);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
    cb_push(ctx, ctx->clear_ve);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
    cb_push(ctx, ctx->gamma_vs);
    cb_push(ctx, PIPE_SHADER_VERTEX);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
    cb_push(ctx, ctx->gamma_fs);
    cb_push(ctx, PIPE_SHADER_FRAGMENT);

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 4u));
    cb_push(ctx, PIPE_SHADER_FRAGMENT);
    cb_push(ctx, 0u);
    cb_push(ctx, ctx->gamma_samp);
    cb_push(ctx, ctx->gamma_samp);

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 4u));
    cb_push(ctx, PIPE_SHADER_FRAGMENT);
    cb_push(ctx, 0u);
    cb_push(ctx, ctx->bb_sview);
    cb_push(ctx, ctx->gamma_lut_sview);

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(ctx, 16u);
    cb_push(ctx, vb_off);
    cb_push(ctx, cur_vb);

    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
    cb_push(ctx, 0u);
    cb_push(ctx, 4u);
    cb_push(ctx, PIPE_PRIM_TRIANGLE_STRIP);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
    cb_push(ctx, 3u);
    cb_push(ctx, 0u);

    /* Immediately unbind bb_sview & FBO so next frame's FBO bind has zero GL feedback loop! */
    if (ctx->white_sview) {
        cb_ensure(ctx, 6u + MAX_TEX_STAGES);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + MAX_TEX_STAGES));
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        cb_push(ctx, 0u);
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            cb_push(ctx, ctx->white_sview);
            ctx->bound_sview[s] = ctx->white_sview;
        }
    } else {
        cb_ensure(ctx, 5u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 4u));
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        for (s = 0u; s < MAX_TEX_STAGES; s++) ctx->bound_sview[s] = 0u;
    }
    cb_ensure(ctx, 3u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);

    for (s = 0u; s < MAX_TEX_STAGES; s++) ctx->bound_samp[s] = 0u;
    if (ctx->dx9) {
        for (s = 0u; s < 8u; s++) {
            ctx->dx9->bound_ext_sview[s] = 0u;
            ctx->dx9->bound_ext_samp[s]  = 0u;
        }
        ctx->dx9->ext_sview_active    = 0u;
        ctx->dx9->ext_samp_dirty_mask = 0xFFu;
    }
    ctx->bound_blend       = ctx->clear_blend[1];
    ctx->bound_blend_cmask = 0xFu;
    ctx->bound_dsa         = ctx->clear_dsa[0];
    ctx->bound_rs          = ctx->clear_rs;
    ctx->bound_ve          = ctx->clear_ve;
    ctx->bound_vs          = ctx->gamma_vs;
    ctx->bound_fs          = ctx->gamma_fs;
    ctx->bound_vb_n        = 0u;
    ctx->fb_dirty          = 1;
    ctx->vp_dirty          = 1;
    ctx->dirty             = CTX_DIRTY_ALL;
    return 1;
}

void ctx_sync_bb_to_ddraw(d3d_ctx_t *ctx) {
    if (!ctx || !ctx->bb_dirty_3d || !ctx->bb_res_id || !ctx->bb_backing) return;
    if (ctx->bb_surf) {
        gpu_readback_res_layer_to_surf(ctx, ctx->bb_res_id, ctx->bb_backing, ctx->bb_w * ctx->bb_h * 4u,
                                       0u, 0u, ctx->bb_w, ctx->bb_h, ctx->bb_surf, 1);
        ctx->bb_surf->tex_dirty    = 1;
        ctx->bb_surf->cpu_dirty_2d = 0;
        bump_tex_mod_gen();
    }
    ctx->bb_dirty_3d         = 0;
    ctx->last_pres_valid     = 0;
    ctx->pres_done_epoch     = ctx->pres_epoch;
    ctx->pres_prev2_epoch    = ctx->pres_epoch;
    ctx->pres_last_epoch     = ctx->pres_epoch;
    ctx->pres_epoch++;
    if (ctx->pres_epoch == 0u) ctx->pres_epoch = 1u;
    if (ctx->zombie_n > 0u) ctx_drain_zombies(ctx, 0);
    {
        uint32_t s;
        cb_flush(ctx);
        for (s = 0u; s < DYN_RING_SLOTS; s++) {
            if (!slot_epoch_busy(ctx->vb_slot_epoch[s],  ctx->pres_done_epoch)) ctx->vb_slot_epoch[s]  = 0u;
            if (!slot_epoch_busy(ctx->ib_slot_epoch[s],  ctx->pres_done_epoch)) ctx->ib_slot_epoch[s]  = 0u;
            if (!slot_epoch_busy(ctx->ubo_slot_epoch[s], ctx->pres_done_epoch)) ctx->ubo_slot_epoch[s] = 0u;
        }
        ctx_invalidate_dyn_vb_cache(ctx);
        ctx->vb_gen++;
    }
    ctx->frame_seq++;
    bump_frame_seq();
}

/* Extract bit shift and bit count from a contiguous bitmask (Z-buffer depth/stencil packing) */
static void z_mask_shift_bits(uint32_t mask, uint32_t *out_shift, uint32_t *out_bits) {
    uint32_t sh = 0u, bits = 0u;
    if (mask == 0u) { *out_shift = 0u; *out_bits = 0u; return; }
    while ((mask & 1u) == 0u) { mask >>= 1; sh++; }
    while (mask & 1u) { mask >>= 1; bits++; }
    *out_shift = sh;
    *out_bits  = bits;
}

/* Resolve effective Z-buffer DDPIXELFORMAT for a surface (with fallback from LCL/GBL) */
static void resolve_zs_ddpf(const d3d_surf_t *s, LPDDRAWI_DDRAWSURFACE_LCL lcl, DDPIXELFORMAT *out_pf) {
    d3d_zero(out_pf, sizeof(*out_pf));
    if (s && (s->ddpf.dwFlags & DDPF_ZBUFFER)) {
        *out_pf = s->ddpf;
    } else if (lcl && lcl->lpGbl && (lcl->lpGbl->ddpfSurface.dwFlags & (DDPF_ZBUFFER | DDPF_D3DFORMAT | DDPF_FOURCC))) {
        *out_pf = lcl->lpGbl->ddpfSurface;
        if ((out_pf->dwFlags & DDPF_D3DFORMAT) ||
            ((out_pf->dwFlags & DDPF_FOURCC) && out_pf->dwFourCC > 0u && out_pf->dwFourCC < 256u)) {
            decode_d3dfmt_to_ddpf(out_pf->dwFourCC, out_pf);
        }
    }
    if (out_pf->dwZBufferBitDepth == 0u) out_pf->dwZBufferBitDepth = 16u;
    if (out_pf->dwZBitMask == 0u) {
        if (out_pf->dwZBufferBitDepth == 16u)      out_pf->dwZBitMask = 0x0000FFFFu;
        else if (out_pf->dwZBufferBitDepth == 24u) out_pf->dwZBitMask = 0x00FFFFFFu;
        else                                       out_pf->dwZBitMask = 0x00FFFFFFu;
    }
}

/* Convert VirGL VIRGL_FORMAT_S8_UINT_Z24_UNORM (GL_UNSIGNED_INT_24_8: [31:8]=Z24, [7:0]=S8)
 * into any DirectDraw/DX8 Z-buffer layout (D16, D15S1, D24, D24X8, D24S8, D24X4S4, D32) */
static void convert_z24s8_to_raw(const uint32_t *src, uint32_t src_w, uint32_t src_h,
                                 const DDPIXELFORMAT *pf,
                                 uint32_t dst_fp, uint32_t dst_pitch,
                                 uint32_t dst_w, uint32_t dst_h) {
    uint32_t w, h, y, x;
    uint32_t zbpp = pf->dwZBufferBitDepth;
    uint32_t zmask = pf->dwZBitMask;
    uint32_t smask = (pf->dwFlags & DDPF_STENCILBUFFER) ? pf->dwStencilBitMask : 0u;
    uint32_t zshift = 0u, zbits = 0u, sshift = 0u, sbits = 0u;
    uint32_t smax = 0u, zmax = 0u;

    if (!src || !dst_fp || zbpp == 0u) return;
    w = (src_w < dst_w) ? src_w : dst_w;
    h = (src_h < dst_h) ? src_h : dst_h;
    if (w == 0u || h == 0u) return;

    z_mask_shift_bits(zmask, &zshift, &zbits);
    z_mask_shift_bits(smask, &sshift, &sbits);
    if (zbits == 0u) return;
    zmax = (zbits >= 32u) ? 0xFFFFFFFFu : ((1u << zbits) - 1u);
    smax = (sbits > 0u && sbits < 32u) ? ((1u << sbits) - 1u) : 0u;

    for (y = 0u; y < h; y++) {
        const uint32_t *sr = src + y * src_w;
        uint8_t *db = (uint8_t *)(uintptr_t)dst_fp + y * dst_pitch;
        if (zbpp == 16u && dst_pitch >= w * 2u) {
            uint16_t *d16 = (uint16_t *)db;
            if (zmask == 0x0000FFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) {
                    uint32_t z24 = sr[x] >> 8;
                    d16[x] = (uint16_t)(((uint64_t)z24 * 65535ULL + 0x7FFFFFULL) / 0x00FFFFFFULL);
                }
            } else {
                for (x = 0u; x < w; x++) {
                    uint32_t z24 = sr[x] >> 8;
                    uint32_t s8  = sr[x] & 0xFFu;
                    uint32_t zv  = (uint32_t)(((uint64_t)z24 * (uint64_t)zmax + 0x7FFFFFULL) / 0x00FFFFFFULL);
                    uint32_t sv  = smask ? (s8 & smax) : 0u;
                    d16[x] = (uint16_t)(((zv << zshift) & zmask) | ((sv << sshift) & smask));
                }
            }
        } else if (zbpp == 24u && dst_pitch >= w * 3u) {
            for (x = 0u; x < w; x++) {
                uint32_t z24 = sr[x] >> 8;
                uint32_t s8  = sr[x] & 0xFFu;
                uint32_t zv  = (zbits == 24u) ? z24
                               : (uint32_t)(((uint64_t)z24 * (uint64_t)zmax + 0x7FFFFFULL) / 0x00FFFFFFULL);
                uint32_t sv  = smask ? (s8 & smax) : 0u;
                uint32_t p   = ((zv << zshift) & zmask) | ((sv << sshift) & smask);
                db[x * 3u + 0u] = (uint8_t)(p & 0xFFu);
                db[x * 3u + 1u] = (uint8_t)((p >> 8) & 0xFFu);
                db[x * 3u + 2u] = (uint8_t)((p >> 16) & 0xFFu);
            }
        } else if (zbpp == 32u && dst_pitch >= w * 4u) {
            uint32_t *d32 = (uint32_t *)db;
            if (zmask == 0x00FFFFFFu && smask == 0xFF000000u) {
                for (x = 0u; x < w; x++) {
                    uint32_t v = sr[x];
                    d32[x] = (v >> 8) | (v << 24);
                }
            } else if (zmask == 0x00FFFFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) d32[x] = sr[x] >> 8;
            } else if (zmask == 0xFFFFFF00u && smask == 0x000000FFu) {
                d3d_memcpy(d32, sr, w * 4u);
            } else if (zmask == 0xFFFFFFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) {
                    uint32_t z24 = sr[x] >> 8;
                    d32[x] = (z24 << 8) | (z24 >> 16);
                }
            } else {
                for (x = 0u; x < w; x++) {
                    uint32_t z24 = sr[x] >> 8;
                    uint32_t s8  = sr[x] & 0xFFu;
                    uint32_t zv  = (zbits == 24u) ? z24 :
                                   ((zbits == 32u) ? ((z24 << 8) | (z24 >> 16))
                                    : (uint32_t)(((uint64_t)z24 * (uint64_t)zmax + 0x7FFFFFULL) / 0x00FFFFFFULL));
                    uint32_t sv  = smask ? (s8 & smax) : 0u;
                    d32[x] = ((zv << zshift) & zmask) | ((sv << sshift) & smask);
                }
            }
        }
    }
}

/* Convert any DirectDraw/DX8 Z-buffer layout into VirGL VIRGL_FORMAT_S8_UINT_Z24_UNORM (GL_UNSIGNED_INT_24_8) */
static void convert_raw_to_z24s8(const DDPIXELFORMAT *pf,
                                 uint32_t src_fp, uint32_t src_pitch,
                                 uint32_t src_w, uint32_t src_h,
                                 uint32_t *dst, uint32_t dst_w, uint32_t dst_h) {
    uint32_t w, h, y, x;
    uint32_t zbpp = pf->dwZBufferBitDepth;
    uint32_t zmask = pf->dwZBitMask;
    uint32_t smask = (pf->dwFlags & DDPF_STENCILBUFFER) ? pf->dwStencilBitMask : 0u;
    uint32_t zshift = 0u, zbits = 0u, sshift = 0u, sbits = 0u;
    uint32_t zmax = 0u;

    if (!dst || !src_fp || zbpp == 0u) return;
    w = (src_w < dst_w) ? src_w : dst_w;
    h = (src_h < dst_h) ? src_h : dst_h;
    if (w == 0u || h == 0u) return;

    z_mask_shift_bits(zmask, &zshift, &zbits);
    z_mask_shift_bits(smask, &sshift, &sbits);
    if (zbits == 0u) return;
    zmax = (zbits >= 32u) ? 0xFFFFFFFFu : ((1u << zbits) - 1u);

    for (y = 0u; y < h; y++) {
        const uint8_t *sb = (const uint8_t *)(uintptr_t)src_fp + y * src_pitch;
        uint32_t *dr = dst + y * dst_w;
        if (zbpp == 16u && src_pitch >= w * 2u) {
            const uint16_t *s16 = (const uint16_t *)sb;
            if (zmask == 0x0000FFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) {
                    uint32_t zv = s16[x];
                    uint32_t z24 = (zv << 8) | (zv >> 8);
                    dr[x] = z24 << 8;
                }
            } else {
                for (x = 0u; x < w; x++) {
                    uint32_t p = s16[x];
                    uint32_t zv = (p & zmask) >> zshift;
                    uint32_t sv = smask ? ((p & smask) >> sshift) : 0u;
                    uint32_t z24 = zmax ? (uint32_t)(((uint64_t)zv * 0x00FFFFFFULL + (zmax >> 1)) / (uint64_t)zmax) : 0u;
                    dr[x] = (z24 << 8) | (sv & 0xFFu);
                }
            }
        } else if (zbpp == 24u && src_pitch >= w * 3u) {
            for (x = 0u; x < w; x++) {
                uint32_t p = (uint32_t)sb[x * 3u + 0u] |
                             ((uint32_t)sb[x * 3u + 1u] << 8) |
                             ((uint32_t)sb[x * 3u + 2u] << 16);
                uint32_t zv = (p & zmask) >> zshift;
                uint32_t sv = smask ? ((p & smask) >> sshift) : 0u;
                uint32_t z24 = (zbits == 24u) ? zv
                               : (zmax ? (uint32_t)(((uint64_t)zv * 0x00FFFFFFULL + (zmax >> 1)) / (uint64_t)zmax) : 0u);
                dr[x] = (z24 << 8) | (sv & 0xFFu);
            }
        } else if (zbpp == 32u && src_pitch >= w * 4u) {
            const uint32_t *s32 = (const uint32_t *)sb;
            if (zmask == 0x00FFFFFFu && smask == 0xFF000000u) {
                for (x = 0u; x < w; x++) {
                    uint32_t v = s32[x];
                    dr[x] = (v << 8) | (v >> 24);
                }
            } else if (zmask == 0x00FFFFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) dr[x] = (s32[x] & 0x00FFFFFFu) << 8;
            } else if (zmask == 0xFFFFFF00u && smask == 0x000000FFu) {
                d3d_memcpy(dr, s32, w * 4u);
            } else if (zmask == 0xFFFFFFFFu && smask == 0u) {
                for (x = 0u; x < w; x++) dr[x] = s32[x] & 0xFFFFFF00u;
            } else {
                for (x = 0u; x < w; x++) {
                    uint32_t p = s32[x];
                    uint32_t zv = (p & zmask) >> zshift;
                    uint32_t sv = smask ? ((p & smask) >> sshift) : 0u;
                    uint32_t z24 = (zbits == 24u) ? zv :
                                   ((zbits == 32u) ? (zv >> 8)
                                    : (zmax ? (uint32_t)(((uint64_t)zv * 0x00FFFFFFULL + (zmax >> 1)) / (uint64_t)zmax) : 0u));
                    dr[x] = (z24 << 8) | (sv & 0xFFu);
                }
            }
        }
    }
}

static void gpu_readback_zs_to_surf(d3d_ctx_t *ctx, uint32_t res_id,
                                    uint32_t *backing, uint32_t backing_sz,
                                    uint32_t w, uint32_t h,
                                    const d3d_surf_t *s, LPDDRAWI_DDRAWSURFACE_LCL fallback_lcl) {
    viogpu_xfer_3d_t xfer;
    DWORD br = 0;
    uint32_t dst_fp = 0u, dst_pitch = 0u, dst_w = 0u, dst_h = 0u;
    DDPIXELFORMAT pf;
    LPDDRAWI_DDRAWSURFACE_LCL lcl = fallback_lcl;

    if (!ctx || !res_id || !backing || w == 0u || h == 0u || w * h * 4u > backing_sz) return;
    if (s) {
        if (s->is_dx8_snap) {
            dst_fp    = s->fp_vidmem;
            dst_pitch = s->pitch;
            dst_w     = s->width;
            dst_h     = s->height;
        } else if (s->surf_lcl && s->surf_lcl->lpGbl) {
            lcl       = s->surf_lcl;
            dst_fp    = (uint32_t)lcl->lpGbl->fpVidMem;
            dst_pitch = (uint32_t)lcl->lpGbl->lPitch;
            dst_w     = (uint32_t)lcl->lpGbl->wWidth;
            dst_h     = (uint32_t)lcl->lpGbl->wHeight;
        }
    }
    if (!dst_fp && lcl && lcl->lpGbl) {
        dst_fp    = (uint32_t)lcl->lpGbl->fpVidMem;
        dst_pitch = (uint32_t)lcl->lpGbl->lPitch;
        dst_w     = (uint32_t)lcl->lpGbl->wWidth;
        dst_h     = (uint32_t)lcl->lpGbl->wHeight;
    }
    if (!dst_fp || dst_w == 0u || dst_h == 0u) return;

    cb_flush(ctx);
    d3d_zero(&xfer, sizeof(xfer));
    xfer.ctx_id = ctx->ctx_id;
    xfer.res_id = res_id;
    xfer.level  = 0u;
    xfer.z      = 0u;
    xfer.w      = w;
    xfer.h      = h;
    xfer.d      = 1u;
    xfer.stride = w * 4u;
    DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
    ctx_mark_all_slots_idle(ctx);

    resolve_zs_ddpf(s, lcl, &pf);
    convert_z24s8_to_raw(backing, w, h, &pf, dst_fp, dst_pitch, dst_w, dst_h);
}

void ctx_sync_bb_zs_to_ddraw(d3d_ctx_t *ctx, LPDDRAWI_DDRAWSURFACE_LCL fallback_lcl) {
    if (!ctx || !ctx->bb_zs_dirty_3d || !ctx->bb_zs_res_id || !ctx->bb_zs_backing) return;
    if (ctx->bb_zs_surf || fallback_lcl) {
        gpu_readback_zs_to_surf(ctx, ctx->bb_zs_res_id, ctx->bb_zs_backing, ctx->bb_zs_backing_sz,
                                ctx->bb_w, ctx->bb_h, ctx->bb_zs_surf, fallback_lcl);
        if (ctx->bb_zs_surf) ctx->bb_zs_surf->cpu_dirty_2d = 0;
    }
    ctx->bb_zs_dirty_3d = 0;
}

void surf_readback_zs_to_ddraw(d3d_surf_t *s) {
    if (!s || !s->is_zs_res || !s->gpu_dirty) return;
    if (!s->tex_res_id || !s->tex_backing || !is_ctx_alive(s->owner_ctx)) return;
    gpu_readback_zs_to_surf(s->owner_ctx, s->tex_res_id, s->tex_backing, s->tex_backing_sz,
                            s->tex_w, s->tex_h, s, NULL);
    s->gpu_dirty    = 0u;
    s->cpu_dirty_2d = 0;
}

static void ctx_upload_zs_from_ddraw(d3d_ctx_t *ctx) {
    uint32_t res_id = 0u, *backing = NULL, backing_sz = 0u, dst_w = 0u, dst_h = 0u;
    uint32_t src_fp = 0u, src_pitch = 0u, src_w = 0u, src_h = 0u, w, h;
    DDPIXELFORMAT pf;
    LPDDRAWI_DDRAWSURFACE_LCL lcl = NULL;

    if (!ctx || !ctx->zs_needs_upload) return;
    ctx->zs_needs_upload = 0;
    if (!ctx->zs_surf || !ctx->active_zs_surf_h) return;

    if (ctx->zs_surf->is_dx8_snap) {
        src_fp    = ctx->zs_surf->fp_vidmem;
        src_pitch = ctx->zs_surf->pitch;
        src_w     = ctx->zs_surf->width;
        src_h     = ctx->zs_surf->height;
    } else if (ctx->zs_surf->surf_lcl && ctx->zs_surf->surf_lcl->lpGbl) {
        lcl       = ctx->zs_surf->surf_lcl;
        src_fp    = (uint32_t)lcl->lpGbl->fpVidMem;
        src_pitch = (uint32_t)lcl->lpGbl->lPitch;
        src_w     = (uint32_t)lcl->lpGbl->wWidth;
        src_h     = (uint32_t)lcl->lpGbl->wHeight;
    }
    if (!src_fp || src_w == 0u || src_h == 0u) return;

    if (ctx->active_zs_surf_h == ctx->bb_zs_surf_h && ctx->bb_zs_res_id && ctx->bb_zs_backing) {
        res_id     = ctx->bb_zs_res_id;
        backing    = ctx->bb_zs_backing;
        backing_sz = ctx->bb_zs_backing_sz;
        dst_w      = ctx->bb_w;
        dst_h      = ctx->bb_h;
    } else if (ctx->zs_surf->is_zs_res && ctx->zs_surf->tex_res_id && ctx->zs_surf->tex_backing) {
        res_id     = ctx->zs_surf->tex_res_id;
        backing    = ctx->zs_surf->tex_backing;
        backing_sz = ctx->zs_surf->tex_backing_sz;
        dst_w      = ctx->zs_surf->tex_w;
        dst_h      = ctx->zs_surf->tex_h;
    }
    if (!res_id || !backing) return;

    w = (dst_w < src_w) ? dst_w : src_w;
    h = (dst_h < src_h) ? dst_h : src_h;
    if (w == 0u || h == 0u || dst_w * h * 4u > backing_sz) return;

    cb_flush(ctx);
    resolve_zs_ddpf(ctx->zs_surf, lcl, &pf);
    convert_raw_to_z24s8(&pf, src_fp, src_pitch, src_w, src_h, backing, dst_w, dst_h);
    gpu_xfer_to_3d_layer(ctx, res_id, 0u, 0u, 0u, 0u, w, h, dst_w * 4u, 0u);
    ctx->zs_surf->cpu_dirty_2d = 0;
}

static inline void ctx_mark_zs_dirty_3d(d3d_ctx_t *ctx) {
    if (!ctx || !ctx->zs_surf || !ctx->active_zs_surf_h) return;
    if (ctx->active_zs_surf_h == ctx->bb_zs_surf_h && ctx->bb_zs_surf) {
        ctx->bb_zs_dirty_3d = 1;
        ctx->bb_zs_surf->cpu_dirty_2d = 0;
    } else if (ctx->zs_surf->is_zs_res) {
        ctx->zs_surf->gpu_dirty    = 1u;
        ctx->zs_surf->cpu_dirty_2d = 0;
    }
}

/* [2.3] Lazy GPU->CPU readback of a 2D RTT (level 0 or mip sublevel) or Cubemap face RTT */
void surf_readback_rtt_to_ddraw(d3d_surf_t *s) {
    if (!s || (!s->is_dx8_snap && !s->surf_lcl)) return;
    if (s->cube_root && s->cube_root->used) {
        d3d_surf_t *cr = s->cube_root;
        uint32_t face = (s->cube_face < 6u) ? (uint32_t)s->cube_face : 0u;
        uint8_t fbit = (uint8_t)(1u << face);
        if (s->mip_level > 0u) {
            if (s->gpu_dirty && cr->tex_res_id && cr->tex_backing && is_ctx_alive(cr->owner_ctx)) {
                gpu_readback_res_layer_to_surf(cr->owner_ctx, cr->tex_res_id,
                                               cr->tex_backing, cr->tex_backing_sz,
                                               (uint32_t)s->mip_level, face,
                                               s->width, s->height, s, 0);
                s->gpu_dirty = 0u;
            }
        } else {
            if ((cr->cube_gpu_dirty & fbit) && cr->tex_res_id && cr->tex_backing && is_ctx_alive(cr->owner_ctx)) {
                gpu_readback_res_layer_to_surf(cr->owner_ctx, cr->tex_res_id,
                                               cr->tex_backing, cr->tex_backing_sz,
                                               0u, face, cr->tex_w, cr->tex_h, s, 0);
                cr->cube_gpu_dirty &= (uint8_t)~fbit;
                s->gpu_dirty = 0u;
            }
        }
        return;
    }
    if (s->is_cubemap) {
        uint32_t face = (s->cube_face < 6u) ? (uint32_t)s->cube_face : 0u;
        uint8_t fbit = (uint8_t)(1u << face);
        if ((s->cube_gpu_dirty & fbit) && s->tex_res_id && s->tex_backing && is_ctx_alive(s->owner_ctx)) {
            gpu_readback_res_layer_to_surf(s->owner_ctx, s->tex_res_id,
                                           s->tex_backing, s->tex_backing_sz,
                                           0u, face, s->tex_w, s->tex_h, s, 0);
            s->cube_gpu_dirty &= (uint8_t)~fbit;
            s->gpu_dirty = 0u;
        }
        return;
    }
    if (s->mip_level > 0u && s->mip_root && s->mip_root->used) {
        d3d_surf_t *mr = s->mip_root;
        if (s->gpu_dirty && mr->tex_res_id && mr->tex_backing && is_ctx_alive(mr->owner_ctx)) {
            gpu_readback_res_layer_to_surf(mr->owner_ctx, mr->tex_res_id,
                                           mr->tex_backing, mr->tex_backing_sz,
                                           (uint32_t)s->mip_level, 0u,
                                           s->width, s->height, s, 0);
            s->gpu_dirty = 0u;
        }
        return;
    }
    if (s->gpu_dirty && s->is_zs_res) {
        surf_readback_zs_to_ddraw(s);
        return;
    }
    if (s->gpu_dirty && !s->is_zs_res && s->tex_res_id && s->tex_backing && is_ctx_alive(s->owner_ctx)) {
        gpu_readback_res_layer_to_surf(s->owner_ctx, s->tex_res_id,
                                       s->tex_backing, s->tex_backing_sz,
                                       0u, 0u, s->tex_w, s->tex_h, s, 0);
        s->gpu_dirty = 0u;
    }
}

/* [2.3] Read back all GPU-dirty faces & mip sublevels of a texture before D3DDP2OP_TEXBLT */
static void surf_readback_rtt_all_for_texblt(d3d_surf_t *s) {
    LPDDRAWI_DDRAWSURFACE_LCL mips[12];
    uint32_t nm, lv;
    if (!s) return;
    if (s->is_cubemap) {
        uint32_t f;
        for (f = 0u; f < 6u; f++) {
            uint8_t fbit = (uint8_t)(1u << f);
            if (s->is_dx8_snap) {
                d3d_surf_t *fs = s->cube_face_surfs[f];
                if (!fs) continue;
                if ((s->cube_gpu_dirty & fbit) && s->tex_res_id && s->tex_backing && is_ctx_alive(s->owner_ctx)) {
                    gpu_readback_res_layer_to_surf(s->owner_ctx, s->tex_res_id,
                                                   s->tex_backing, s->tex_backing_sz,
                                                   0u, f, s->tex_w, s->tex_h, fs, 0);
                    s->cube_gpu_dirty &= (uint8_t)~fbit;
                }
                if ((s->cube_face_caps[f] & DDSCAPS_MIPMAP) && (s->cube_face_caps[f] & DDSCAPS_3DDEVICE)) {
                    for (lv = 1u; lv < (uint32_t)fs->snap_nmips; lv++) {
                        d3d_surf_t *sub = fs->snap_mips[lv].fp ? find_surf_by_fp(fs->snap_mips[lv].fp) : NULL;
                        if (sub && sub->gpu_dirty) surf_readback_rtt_to_ddraw(sub);
                    }
                }
            } else {
                LPDDRAWI_DDRAWSURFACE_LCL fl = s->cube_faces[f];
                if (!fl) continue;
                if ((s->cube_gpu_dirty & fbit) && s->tex_res_id && s->tex_backing && is_ctx_alive(s->owner_ctx)) {
                    gpu_readback_res_layer_into(s->owner_ctx, s->tex_res_id,
                                                s->tex_backing, s->tex_backing_sz,
                                                0u, f, s->tex_w, s->tex_h, fl, 0);
                    s->cube_gpu_dirty &= (uint8_t)~fbit;
                }
                if ((fl->ddsCaps.dwCaps & DDSCAPS_MIPMAP) && (fl->ddsCaps.dwCaps & DDSCAPS_3DDEVICE)) {
                    nm = collect_mip_chain(fl, mips);
                    for (lv = 1u; lv < nm; lv++) {
                        d3d_surf_t *sub = find_surf_by_lcl_exact_ptr(mips[lv]);
                        if (sub && sub->gpu_dirty) surf_readback_rtt_to_ddraw(sub);
                    }
                }
            }
        }
        return;
    }
    surf_readback_rtt_to_ddraw(s);
    if (s->is_dx8_snap) {
        if ((s->caps & DDSCAPS_MIPMAP) && (s->caps & DDSCAPS_3DDEVICE)) {
            for (lv = 1u; lv < (uint32_t)s->snap_nmips; lv++) {
                d3d_surf_t *sub = s->snap_mips[lv].fp ? find_surf_by_fp(s->snap_mips[lv].fp) : NULL;
                if (sub && sub->gpu_dirty) surf_readback_rtt_to_ddraw(sub);
            }
        }
    } else if (s->surf_lcl && (s->caps & DDSCAPS_MIPMAP) && (s->caps & DDSCAPS_3DDEVICE)) {
        nm = collect_mip_chain(s->surf_lcl, mips);
        for (lv = 1u; lv < nm; lv++) {
            d3d_surf_t *sub = find_surf_by_lcl_exact_ptr(mips[lv]);
            if (sub && sub->gpu_dirty) surf_readback_rtt_to_ddraw(sub);
        }
    }
}

/* Zero-Readback Fullscreen 3D Present: binds VirGL persistent backbuffer directly to scanout 0 (16 & 32-bpp)! */
int viogpu_d3d_try_present_3d_ex(LPDDRAWI_DDRAWSURFACE_LCL targ, uint32_t front_fp, int keep_bb_dirty) {
    DWORD pid = GetCurrentProcessId();
    viogpu_ddhal_shm_t *shm = viogpu_dd_get_shm();
    uint32_t fp;
    int i;

    if (!shm || !targ || !targ->lpGbl) return 0;
    /* [2.3] NEVER present an RTT texture directly to scanout! */
    if (targ->ddsCaps.dwCaps & DDSCAPS_TEXTURE) return 0;
    fp = (uint32_t)targ->lpGbl->fpVidMem;

    for (i = 0; i < MAX_D3D_CTXS; i++) {
        d3d_ctx_t *ctx;
        int is_match;
        if (g_ctx_pids[i] != (LONG)pid || !g_ctxs[i]) continue;
        ctx = g_ctxs[i];
        if (!ctx->used || !ctx->bb_dirty_3d || !ctx->bb_res_id || !ctx->bb_surf) continue;
        if (ctx->bb_w != shm->width || ctx->bb_h != shm->height) continue;
        is_match = (!ctx->bb_surf->is_dx8_snap && ctx->bb_surf->surf_lcl == targ) ||
                   (fp != 0 && (ctx->bb_surf->is_dx8_snap
                                ? (ctx->bb_surf->fp_vidmem == fp)
                                : (ctx->bb_surf->surf_lcl && ctx->bb_surf->surf_lcl->lpGbl &&
                                   (uint32_t)ctx->bb_surf->surf_lcl->lpGbl->fpVidMem == fp)));
        if (!is_match) {
            /* Triple/N-buffer DirectDraw flip chains rotate lpSurfTarg across attached
             * flip-chain buffers while ctx->bb_surf stays bound to the D3D backbuffer!
             * [P1-19] Never match offscreen DDSCAPS_3DDEVICE surfaces! */
            DWORD tcaps = targ->ddsCaps.dwCaps;
            DWORD rcaps = ctx->bb_surf->caps;
            if ((tcaps & (DDSCAPS_FLIP | DDSCAPS_BACKBUFFER | DDSCAPS_PRIMARYSURFACE)) &&
                (rcaps & (DDSCAPS_FLIP | DDSCAPS_BACKBUFFER | DDSCAPS_PRIMARYSURFACE))) {
                is_match = 1;
            }
        }
        if (is_match) {
            uint32_t pres_id;

            /* [P1-19] Size pres_res_id independently against bb_w x bb_h so RTTs never touch scanout! */
            if (ctx->pres_res_id && (ctx->pres_w != ctx->bb_w || ctx->pres_h != ctx->bb_h)) {
                if (ctx->pres_surf_h) {
                    cb_destroy_object(ctx, VIRGL_OBJECT_SURFACE, ctx->pres_surf_h);
                    ctx->pres_surf_h = 0u;
                }
                cb_flush(ctx);
                gpu_destroy_res(ctx, ctx->pres_res_id);
                ctx->pres_res_id     = 0;
                ctx->pres_w          = 0;
                ctx->pres_h          = 0;
                ctx->last_pres_valid = 0;
                ctx->last_pres_fp    = 0u;
            }
            if (!ctx->pres_res_id) {
                viogpu_res_info_t rinfo;
                if (gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                                      VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW |
                                      VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT,
                                      ctx->bb_w, ctx->bb_h, 0u, 0u, &rinfo)) {
                    ctx->pres_res_id = rinfo.res_id;
                    ctx->pres_w      = ctx->bb_w;
                    ctx->pres_h      = ctx->bb_h;
                }
            }
            pres_id = ctx->pres_res_id ? ctx->pres_res_id : ctx->bb_res_id;
            if (ctx->pres_res_id) {
                if (!shm->gamma_non_identity || !ctx_present_with_gamma(ctx, shm)) {
                    /* Atomic GPU VRAM copy (glCopyImageSubData) from persistent bb_res_id -> dedicated
                     * scanout front buffer so compositor NEVER samples a mid-frame clear/draw! */
                    cb_ensure(ctx, 14u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_COPY_REGION, 0u, 13u));
                    cb_push(ctx, ctx->pres_res_id);
                    cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
                    cb_push(ctx, ctx->bb_res_id);
                    cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
                    cb_push(ctx, ctx->bb_w);
                    cb_push(ctx, ctx->bb_h);
                    cb_push(ctx, 1u);
                }
            }
            if (cb_submit_and_present(ctx, 0u, pres_id, 0u, 0u, ctx->bb_w, ctx->bb_h)) {
                uint32_t pres_fp = front_fp ? front_fp : fp;
                /* Remember front fp so Lock/Blt on Primary right after Flip/Blt Present
                 * can lazily read back the exact presented VirGL frame on demand! */
                shm->scanout_is_3d   = 1u;
                ctx->last_pres_fp    = pres_fp;
                ctx->last_pres_valid = (pres_fp != 0u) ? 1 : 0;
                if (!keep_bb_dirty) ctx->bb_dirty_3d = 0;
                if (ctx->bb_surf) ctx->bb_surf->cpu_dirty_2d = 0;
                ctx->pres_done_epoch  = ctx->pres_prev2_epoch;
                ctx->pres_prev2_epoch = ctx->pres_last_epoch;
                ctx->pres_last_epoch  = ctx->pres_epoch;
                ctx->pres_epoch++;
                if (ctx->pres_epoch == 0u) ctx->pres_epoch = 1u;
                if (ctx->zombie_n > 0u) ctx_drain_zombies(ctx, 0);
                /* Monotonic ring sub-allocation across Presents: keep appending inside the
                 * current 4 MB VB / 1 MB IB / 2 MB UBO slot (15-180 frames across 3 slots
                 * before offset 0 is ever reused, preventing NVIDIA 4 MB buffer-ghosting
                 * storms!) and rotate cleanly via zero-flush idle wrap in gpu_drain_and_reset_*. */
                {
                    uint32_t s;
                    for (s = 0u; s < DYN_RING_SLOTS; s++) {
                        if (!slot_epoch_busy(ctx->vb_slot_epoch[s],  ctx->pres_done_epoch)) ctx->vb_slot_epoch[s]  = 0u;
                        if (!slot_epoch_busy(ctx->ib_slot_epoch[s],  ctx->pres_done_epoch)) ctx->ib_slot_epoch[s]  = 0u;
                        if (!slot_epoch_busy(ctx->ubo_slot_epoch[s], ctx->pres_done_epoch)) ctx->ubo_slot_epoch[s] = 0u;
                    }
                    ctx_invalidate_dyn_vb_cache(ctx);
                    ctx->vb_gen++;
                }
                ctx->frame_seq++;
                bump_frame_seq();
                shm->d3d_present3d_count++;
                return 1;
            }
        }
    }
    return 0;
}

int viogpu_d3d_try_present_3d(LPDDRAWI_DDRAWSURFACE_LCL targ) {
    return viogpu_d3d_try_present_3d_ex(targ, 0u, 0);
}

void viogpu_d3d_sync_surface(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD pid = GetCurrentProcessId();
    uint32_t fp;
    d3d_surf_t *s;
    int i;
    if (!lcl || !lcl->lpGbl) return;
    fp = (uint32_t)lcl->lpGbl->fpVidMem;

    /* 1. Sync persistent backbuffer, Z-buffer, or recently presented primary if matched */
    for (i = 0; i < MAX_D3D_CTXS; i++) {
        d3d_ctx_t *ctx;
        if (g_ctx_pids[i] != (LONG)pid || !g_ctxs[i]) continue;
        ctx = g_ctxs[i];
        if (!ctx->used) continue;
        if (ctx->bb_dirty_3d && ctx->bb_surf &&
            ((!ctx->bb_surf->is_dx8_snap && ctx->bb_surf->surf_lcl == lcl) ||
             (fp != 0 && (ctx->bb_surf->is_dx8_snap
                          ? (ctx->bb_surf->fp_vidmem == fp)
                          : (ctx->bb_surf->surf_lcl && ctx->bb_surf->surf_lcl->lpGbl &&
                             (uint32_t)ctx->bb_surf->surf_lcl->lpGbl->fpVidMem == fp))))) {
            ctx_sync_bb_to_ddraw(ctx);
        } else if (ctx->bb_dirty_3d && !ctx->bb_surf && ctx->last_bb_lcl == lcl && fp != 0u &&
                   ctx->bb_res_id && ctx->bb_backing) {
            /* Surface restored via RestoreAllSurfaces() without D3DCreateSurfaceEx */
            gpu_readback_res_layer_into(ctx, ctx->bb_res_id, ctx->bb_backing, ctx->bb_w * ctx->bb_h * 4u,
                                        0u, 0u, ctx->bb_w, ctx->bb_h, lcl, 1);
            ctx->bb_dirty_3d = 0;
        } else if (ctx->last_pres_valid && fp != 0 && fp == ctx->last_pres_fp) {
            ctx_readback_pres_into(ctx, lcl, NULL, 0);
            ctx->last_pres_valid = 0;
        }
        if (ctx->bb_zs_dirty_3d &&
            ((ctx->bb_zs_surf &&
              ((!ctx->bb_zs_surf->is_dx8_snap && ctx->bb_zs_surf->surf_lcl == lcl) ||
               (fp != 0 && (ctx->bb_zs_surf->is_dx8_snap
                            ? (ctx->bb_zs_surf->fp_vidmem == fp)
                            : (ctx->bb_zs_surf->surf_lcl && ctx->bb_zs_surf->surf_lcl->lpGbl &&
                               (uint32_t)ctx->bb_zs_surf->surf_lcl->lpGbl->fpVidMem == fp))))) ||
             (!ctx->bb_zs_surf && ctx->last_zs_lcl == lcl && fp != 0u))) {
            ctx_sync_bb_zs_to_ddraw(ctx, lcl);
        }
    }

    /* 2. [2.3] Lazy GPU->CPU readback if lcl is a GPU-dirty 2D RTT, mip sublevel, cubemap face, or per-RTT Z-buffer! */
    s = find_surf_by_lcl(lcl);
    if (s) {
        surf_readback_rtt_to_ddraw(s);
    }
}

void viogpu_d3d_on_surface_modified_rect(LPDDRAWI_DDRAWSURFACE_LCL lcl,
                                         const RECT *rc, uint32_t z0, uint32_t z1) {
    DWORD pid = GetCurrentProcessId();
    d3d_surf_t *s;
    int from_sublevel = 0;
    uint32_t fp;
    int i;
    if (!lcl) return;
    s = find_surf_by_lcl(lcl);
    /* [P1-20 / 2.4] Walk lpAttachListFrom up to mip level 0 / owning cubemap face on sub-level Lock/Blt! */
    if (!s && ((lcl->ddsCaps.dwCaps & DDSCAPS_MIPMAP) ||
               (lcl_caps2(lcl) & (DDSCAPS2_MIPMAPSUBLEVEL | DDSCAPS2_CUBEMAP)))) {
        LPDDRAWI_DDRAWSURFACE_LCL root = find_mipmap_root(lcl);
        if (root && root != lcl) {
            s = find_surf_by_lcl(root);
            from_sublevel = 1;
        }
    }
    if (s) {
        int was_dirty = s->tex_dirty;
        s->tex_dirty    = 1;
        s->cpu_dirty_2d = 1;
        s->gpu_dirty    = 0u;
        if (!from_sublevel && rc != NULL && s->width > 0u && s->height > 0u &&
            !s->is_cubemap && s->mip_level == 0u) {
            int32_t rx0 = (int32_t)rc->left, ry0 = (int32_t)rc->top;
            int32_t rx1 = (int32_t)rc->right, ry1 = (int32_t)rc->bottom;
            uint32_t sd = s->depth ? (uint32_t)s->depth : 1u;
            uint32_t ez0 = z0, ez1 = (z1 > z0) ? z1 : sd;
            if (rx0 < 0) rx0 = 0;
            if (ry0 < 0) ry0 = 0;
            if (rx1 > (int32_t)s->width) rx1 = (int32_t)s->width;
            if (ry1 > (int32_t)s->height) ry1 = (int32_t)s->height;
            if (ez0 > sd) ez0 = sd;
            if (ez1 > sd) ez1 = sd;
            if (rx1 > rx0 && ry1 > ry0 && ez1 > ez0) {
                if (!was_dirty) {
                    s->dirty_has_rect = 1u;
                    s->dirty_x0 = (uint16_t)rx0;
                    s->dirty_y0 = (uint16_t)ry0;
                    s->dirty_x1 = (uint16_t)rx1;
                    s->dirty_y1 = (uint16_t)ry1;
                    s->dirty_z0 = (uint16_t)ez0;
                    s->dirty_z1 = (uint16_t)ez1;
                } else if (s->dirty_has_rect) {
                    if ((uint16_t)rx0 < s->dirty_x0) s->dirty_x0 = (uint16_t)rx0;
                    if ((uint16_t)ry0 < s->dirty_y0) s->dirty_y0 = (uint16_t)ry0;
                    if ((uint16_t)rx1 > s->dirty_x1) s->dirty_x1 = (uint16_t)rx1;
                    if ((uint16_t)ry1 > s->dirty_y1) s->dirty_y1 = (uint16_t)ry1;
                    if ((uint16_t)ez0 < s->dirty_z0) s->dirty_z0 = (uint16_t)ez0;
                    if ((uint16_t)ez1 > s->dirty_z1) s->dirty_z1 = (uint16_t)ez1;
                }
            } else {
                s->dirty_has_rect = 0u;
            }
        } else {
            s->dirty_has_rect = 0u;
        }
        if (s->mip_level > 0u) {
            /* Sublevel CPU modification: keep level-0 GPU-dirty intact, only mark root tex_dirty */
            if (s->mip_root && s->mip_root->used) {
                s->mip_root->tex_dirty      = 1;
                s->mip_root->dirty_has_rect = 0u;
            }
            if (s->cube_root && s->cube_root->used) {
                if (s->cube_face < 6u) {
                    s->cube_root->cube_dirty_mask |= (uint8_t)(1u << s->cube_face);
                } else {
                    s->cube_root->cube_dirty_mask = 0x3Fu;
                }
                s->cube_root->tex_dirty      = 1;
                s->cube_root->dirty_has_rect = 0u;
            }
        } else {
            if (s->cube_root && s->cube_root->used) {
                if (s->cube_face < 6u) {
                    s->cube_root->cube_dirty_mask |= (uint8_t)(1u << s->cube_face);
                    s->cube_root->cube_gpu_dirty  &= (uint8_t)~(1u << s->cube_face);
                } else {
                    s->cube_root->cube_dirty_mask = 0x3Fu;
                    s->cube_root->cube_gpu_dirty  = 0u;
                }
                s->cube_root->tex_dirty      = 1;
                s->cube_root->dirty_has_rect = 0u;
            } else if (s->is_cubemap) {
                s->cube_dirty_mask = 0x3Fu;
                s->cube_gpu_dirty  = 0u;
            }
        }
        bump_tex_mod_gen();
    }

    /* [P1-18] Flag 2D-before-3D upload if the modified surface is an active render target! */
    fp = lcl->lpGbl ? (uint32_t)lcl->lpGbl->fpVidMem : 0u;
    for (i = 0; i < MAX_D3D_CTXS; i++) {
        d3d_ctx_t *ctx;
        if (g_ctx_pids[i] != (LONG)pid || !g_ctxs[i]) continue;
        ctx = g_ctxs[i];
        if (!ctx->used) continue;
        if (fp != 0u && ctx->last_pres_valid && ctx->last_pres_fp == fp) {
            ctx->last_pres_valid = 0;
        }
        if (ctx->rt_surf &&
            (ctx->rt_surf == s ||
             (!ctx->rt_surf->is_dx8_snap && ctx->rt_surf->surf_lcl == lcl) ||
             (fp != 0 && (ctx->rt_surf->is_dx8_snap
                          ? (ctx->rt_surf->fp_vidmem == fp)
                          : (ctx->rt_surf->surf_lcl && ctx->rt_surf->surf_lcl->lpGbl &&
                             (uint32_t)ctx->rt_surf->surf_lcl->lpGbl->fpVidMem == fp))))) {
            ctx->rt_needs_upload = 1;
        }
        if (ctx->zs_surf &&
            (ctx->zs_surf == s ||
             (!ctx->zs_surf->is_dx8_snap && ctx->zs_surf->surf_lcl == lcl) ||
             (fp != 0 && (ctx->zs_surf->is_dx8_snap
                          ? (ctx->zs_surf->fp_vidmem == fp)
                          : (ctx->zs_surf->surf_lcl && ctx->zs_surf->surf_lcl->lpGbl &&
                             (uint32_t)ctx->zs_surf->surf_lcl->lpGbl->fpVidMem == fp))))) {
            ctx->zs_needs_upload = 1;
            if (ctx->zs_surf == ctx->bb_zs_surf) {
                ctx->bb_zs_dirty_3d = 0;
            }
        }
    }
}

void viogpu_d3d_on_surface_modified(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    viogpu_d3d_on_surface_modified_rect(lcl, NULL, 0u, 0u);
}

void viogpu_d3d_on_destroy_surface(LPDDRAWI_DDRAWSURFACE_LCL lcl) {
    DWORD cur_pid = GetCurrentProcessId();
    DWORD target_pid;
    DWORD handle = 0;
    LPDDRAWI_DIRECTDRAW_LCL dd_lcl = NULL;
    uint32_t fp = 0u;
    int victims[8], nv = 0, k;
    surf_gpu_trash_t trash[8];
    int ntrash = 0;
    uint32_t idx;
    DWORD dxver;

    if (!lcl) return;
    target_pid = lcl->dwProcessId ? lcl->dwProcessId : cur_pid;
    if (lcl->lpSurfMore) {
        handle = lcl->lpSurfMore->dwSurfaceHandle;
        dd_lcl = lcl->lpSurfMore->lpDD_lcl;
    }
    if (lcl->lpGbl) {
        fp = (uint32_t)lcl->lpGbl->fpVidMem;
    }

    surf_lock();
    dxver = dxver_tbl_get_locked(target_pid);
    idx = hash_u32_pair(target_pid, (uint32_t)(uintptr_t)lcl, SURF_HT_MASK);
    while (g_ht_lcl[idx] != 0u) {
        int sl = (int)g_ht_lcl[idx] - 1;
        if (g_surfs[sl].used && g_surfs[sl].pid == target_pid && g_surfs[sl].surf_lcl == lcl) {
            if (dxver < 0x0800u || !g_surfs[sl].is_dx8_snap ||
                (handle != 0u && g_surfs[sl].handle == handle) ||
                (fp != 0u && g_surfs[sl].fp_vidmem == fp)) {
                if (nv < 8) victims[nv++] = sl;
            }
        }
        idx = (idx + 1u) & SURF_HT_MASK;
    }
    if (handle != 0 && dd_lcl != NULL) {
        idx = hash_u32_pair(target_pid, handle, SURF_HT_MASK);
        while (g_ht_hdl[idx] != 0u) {
            int sl = (int)g_ht_hdl[idx] - 1;
            if (g_surfs[sl].used && g_surfs[sl].pid == target_pid &&
                g_surfs[sl].handle == handle && g_surfs[sl].dd_lcl == dd_lcl &&
                (g_surfs[sl].surf_lcl == lcl || !(g_surfs[sl].caps & DDSCAPS_FLIP))) {
                int dup = 0;
                for (k = 0; k < nv; k++) if (victims[k] == sl) { dup = 1; break; }
                if (!dup && nv < 8) victims[nv++] = sl;
            }
            idx = (idx + 1u) & SURF_HT_MASK;
        }
    }
    if (dxver >= 0x0800u && fp != 0u) {
        idx = hash_u32_pair(target_pid, fp, SURF_HT_MASK);
        while (g_ht_fp[idx] != 0u) {
            int sl = (int)g_ht_fp[idx] - 1;
            if (g_surfs[sl].used && g_surfs[sl].pid == target_pid &&
                g_surfs[sl].fp_vidmem == fp && g_surfs[sl].is_dx8_snap &&
                (!handle || g_surfs[sl].handle == handle) &&
                (!dd_lcl || !g_surfs[sl].dd_lcl || g_surfs[sl].dd_lcl == dd_lcl)) {
                int dup = 0;
                for (k = 0; k < nv; k++) if (victims[k] == sl) { dup = 1; break; }
                if (!dup && nv < 8) victims[nv++] = sl;
            }
            idx = (idx + 1u) & SURF_HT_MASK;
        }
    }
    for (k = 0; k < nv; k++) {
        if (target_pid == cur_pid) {
            surf_detach_from_ctxs(&g_surfs[victims[k]]);
            surf_evict_slot_locked(victims[k], (ntrash < 8) ? &trash[ntrash++] : NULL);
        } else {
            /* [P0-12] Called from DDHELP.EXE for crashed PID: NEVER touch dead owner_ctx! */
            surf_evict_slot_locked(victims[k], NULL);
        }
    }
    surf_unlock();

    for (k = 0; k < ntrash; k++) surf_release_gpu_trash(&trash[k]);
}

/* ============================================================================
 * Texture Conversion: RGB565/ARGB1555/ARGB4444/XRGB8888/ARGB8888 + DXT1/3/5 + ColorKey
 * ============================================================================ */
static void unpack_rgb565_rgba(uint16_t c, uint8_t out[4]) {
    uint32_t r = (c >> 11) & 0x1Fu;
    uint32_t g = (c >>  5) & 0x3Fu;
    uint32_t b =  c        & 0x1Fu;
    out[0] = (uint8_t)((b << 3) | (b >> 2)); /* B */
    out[1] = (uint8_t)((g << 2) | (g >> 4)); /* G */
    out[2] = (uint8_t)((r << 3) | (r >> 2)); /* R */
    out[3] = 255u;                           /* A */
}

static void decode_dxt_to_bgra8(DWORD fourcc, const uint8_t *src, uint32_t *dst, uint32_t w, uint32_t h) {
    uint32_t bw = (w + 3u) >> 2;
    uint32_t bh = (h + 3u) >> 2;
    uint32_t bx, by, px, py;
    uint32_t blk_sz = (fourcc == FOURCC_DXT1) ? 8u : 16u;

    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            const uint8_t *blk = src + (by * bw + bx) * blk_sz;
            const uint8_t *cblk = (fourcc == FOURCC_DXT1) ? blk : (blk + 8);
            uint16_t c0 = (uint16_t)(cblk[0] | (cblk[1] << 8));
            uint16_t c1 = (uint16_t)(cblk[2] | (cblk[3] << 8));
            uint32_t cbits = (uint32_t)cblk[4] | ((uint32_t)cblk[5] << 8) |
                             ((uint32_t)cblk[6] << 16) | ((uint32_t)cblk[7] << 24);
            uint8_t pal[4][4];
            uint8_t apal[8];
            uint64_t abits5 = 0;

            unpack_rgb565_rgba(c0, pal[0]);
            unpack_rgb565_rgba(c1, pal[1]);
            if (fourcc != FOURCC_DXT1 || c0 > c1) {
                int k;
                for (k = 0; k < 3; k++) {
                    pal[2][k] = (uint8_t)((2u * pal[0][k] + pal[1][k] + 1u) / 3u);
                    pal[3][k] = (uint8_t)((pal[0][k] + 2u * pal[1][k] + 1u) / 3u);
                }
                pal[2][3] = 255u; pal[3][3] = 255u;
            } else {
                int k;
                for (k = 0; k < 3; k++) {
                    pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) >> 1);
                    pal[3][k] = 0u;
                }
                pal[2][3] = 255u; pal[3][3] = 0u;
            }

            if (fourcc == FOURCC_DXT4 || fourcc == FOURCC_DXT5) {
                apal[0] = blk[0]; apal[1] = blk[1];
                if (apal[0] > apal[1]) {
                    apal[2] = (uint8_t)((6u * apal[0] + 1u * apal[1] + 3u) / 7u);
                    apal[3] = (uint8_t)((5u * apal[0] + 2u * apal[1] + 3u) / 7u);
                    apal[4] = (uint8_t)((4u * apal[0] + 3u * apal[1] + 3u) / 7u);
                    apal[5] = (uint8_t)((3u * apal[0] + 4u * apal[1] + 3u) / 7u);
                    apal[6] = (uint8_t)((2u * apal[0] + 5u * apal[1] + 3u) / 7u);
                    apal[7] = (uint8_t)((1u * apal[0] + 6u * apal[1] + 3u) / 7u);
                } else {
                    apal[2] = (uint8_t)((4u * apal[0] + 1u * apal[1] + 2u) / 5u);
                    apal[3] = (uint8_t)((3u * apal[0] + 2u * apal[1] + 2u) / 5u);
                    apal[4] = (uint8_t)((2u * apal[0] + 3u * apal[1] + 2u) / 5u);
                    apal[5] = (uint8_t)((1u * apal[0] + 4u * apal[1] + 2u) / 5u);
                    apal[6] = 0u;
                    apal[7] = 255u;
                }
                abits5 = (uint64_t)blk[2] | ((uint64_t)blk[3] << 8) | ((uint64_t)blk[4] << 16) |
                         ((uint64_t)blk[5] << 24) | ((uint64_t)blk[6] << 32) | ((uint64_t)blk[7] << 40);
            }

            for (py = 0; py < 4u; py++) {
                uint32_t dy = by * 4u + py;
                if (dy >= h) continue;
                for (px = 0; px < 4u; px++) {
                    uint32_t dx = bx * 4u + px;
                    uint32_t idx = py * 4u + px;
                    uint32_t ci = (cbits >> (idx * 2u)) & 3u;
                    uint8_t a = pal[ci][3];
                    if (dx >= w) continue;
                    if (fourcc == FOURCC_DXT2 || fourcc == FOURCC_DXT3) {
                        uint8_t nib = (blk[idx >> 1] >> ((idx & 1u) * 4u)) & 0xFu;
                        a = (uint8_t)(nib * 17u);
                    } else if (fourcc == FOURCC_DXT4 || fourcc == FOURCC_DXT5) {
                        uint32_t ai = (uint32_t)((abits5 >> (idx * 3u)) & 7u);
                        a = apal[ai];
                    }
                    dst[dy * w + dx] = ((uint32_t)a << 24) | ((uint32_t)pal[ci][2] << 16) |
                                       ((uint32_t)pal[ci][1] << 8) | (uint32_t)pal[ci][0];
                }
            }
        }
    }
}

/* [2.1] Isolated noinline PAL8 converter (keeps 1 KB LUT off convert_ddpf_to_bgra8's stack!) */
static __attribute__((noinline)) void convert_pal8_to_bgra8(const PALETTEENTRY *pal, int pal_has_alpha,
                                                            int has_ck, uint32_t ck_lo, uint32_t ck_hi,
                                                            const uint8_t *src, uint32_t spitch,
                                                            uint32_t *dst, uint32_t w, uint32_t h) {
    uint32_t lut[256];
    uint32_t i, y, x;
    uint32_t lo = ck_lo & 0xFFu, hi = ck_hi & 0xFFu;
    for (i = 0; i < 256u; i++) {
        uint32_t r, g, b, a;
        if (pal) {
            r = pal[i].peRed;
            g = pal[i].peGreen;
            b = pal[i].peBlue;
            a = pal_has_alpha ? (uint32_t)pal[i].peFlags : 0xFFu;
        } else {
            r = g = b = i;
            a = 0xFFu;
        }
        if (has_ck) {
            if (i >= lo && i <= hi) a = 0u;
            else if (a == 0u) a = 1u;
        }
        lut[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    for (y = 0; y < h; y++) {
        const uint8_t *sr = src + y * spitch;
        uint32_t *dr = dst + y * w;
        for (x = 0; x < w; x++) {
            dr[x] = lut[sr[x]];
        }
    }
}

/* [Wave B] Isolated noinline A8P8 converter (keeps 1 KB LUT off convert_ddpf_to_bgra8's stack!) */
static __attribute__((noinline)) void convert_a8p8_to_bgra8(const PALETTEENTRY *pal,
                                                            int has_ck, uint32_t ck_lo, uint32_t ck_hi,
                                                            const uint8_t *src, uint32_t spitch,
                                                            uint32_t *dst, uint32_t w, uint32_t h) {
    uint32_t lut[256];
    uint32_t i, y, x;
    uint32_t lo = ck_lo & 0xFFFFu, hi = ck_hi & 0xFFFFu;
    for (i = 0; i < 256u; i++) {
        uint32_t r, g, b;
        if (pal) {
            r = pal[i].peRed;
            g = pal[i].peGreen;
            b = pal[i].peBlue;
        } else {
            r = g = b = i;
        }
        lut[i] = (r << 16) | (g << 8) | b;
    }
    for (y = 0; y < h; y++) {
        const uint16_t *sr = (const uint16_t *)(src + y * spitch);
        uint32_t *dr = dst + y * w;
        for (x = 0; x < w; x++) {
            uint32_t p = sr[x];
            uint32_t a = (p >> 8) & 0xFFu;
            if (has_ck) {
                if (p >= lo && p <= hi) a = 0u;
                else if (a == 0u) a = 1u;
            }
            dr[x] = (a << 24) | lut[p & 0xFFu];
        }
    }
}

void convert_ddpf_to_bgra8(const DDPIXELFORMAT *pf, LPDDRAWI_DDRAWSURFACE_LCL ck_lcl,
                                  const PALETTEENTRY *pal, int pal_has_alpha,
                                  const uint8_t *src, uint32_t spitch,
                                  uint32_t *dst, uint32_t w, uint32_t h, int apply_ck) {
    uint32_t y, x;
    uint32_t flags = pf->dwFlags;
    uint32_t bpp   = pf->dwRGBBitCount;
    uint32_t rmask = pf->dwRBitMask;
    uint32_t amask = (flags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0u;
    int has_ck = (apply_ck && ck_lcl && (ck_lcl->dwFlags & DDRAWISURF_HASCKEYSRCBLT)) ? 1 : 0;
    uint32_t ck_lo = has_ck ? (uint32_t)ck_lcl->ddckCKSrcBlt.dwColorSpaceLowValue  : 0u;
    uint32_t ck_hi = has_ck ? (uint32_t)ck_lcl->ddckCKSrcBlt.dwColorSpaceHighValue : 0u;

    if (flags & DDPF_FOURCC) {
        decode_dxt_to_bgra8(pf->dwFourCC, src, dst, w, h);
        return;
    }
    if (flags & DDPF_PALETTEINDEXED8) {
        if (bpp == 16u && (flags & DDPF_ALPHAPIXELS)) {
            convert_a8p8_to_bgra8(pal, has_ck, ck_lo, ck_hi, src, spitch, dst, w, h);
        } else {
            convert_pal8_to_bgra8(pal, pal_has_alpha, has_ck, ck_lo, ck_hi, src, spitch, dst, w, h);
        }
        return;
    }
    if ((flags & DDPF_RGB) && !(flags & DDPF_BUMPDUDV) &&
        bpp == 32u && rmask == 0x00FF0000u && pf->dwGBitMask == 0x0000FF00u &&
        pf->dwBBitMask == 0x000000FFu && amask == 0xFF000000u && !has_ck) {
        if (spitch == w * 4u) {
            d3d_memcpy(dst, src, w * h * 4u);
        } else {
            for (y = 0u; y < h; y++) {
                d3d_memcpy(dst + y * w, src + y * spitch, w * 4u);
            }
        }
        return;
    }

    for (y = 0; y < h; y++) {
        const uint8_t *sr = src + y * spitch;
        uint32_t *dr = dst + y * w;
        if (flags & DDPF_BUMPDUDV) {
            /* [2.5] Exact zero-drift biased BGRA8 upload: R=enc_du (bits 16..23), G=enc_dv (bits 8..15), B=L8 (bits 0..7), A=0xFF */
            if (bpp == 16u && rmask == 0x001Fu) {
                /* L6V5U5 */
                const uint16_t *s16 = (const uint16_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s16[x];
                    int s_du = (int)((p & 0x1Fu) ^ 0x10u) - 16;
                    int s_dv = (int)(((p >> 5) & 0x1Fu) ^ 0x10u) - 16;
                    uint32_t enc_du = (uint32_t)(s_du * 8 + 128);
                    uint32_t enc_dv = (uint32_t)(s_dv * 8 + 128);
                    uint32_t l6 = (p >> 10) & 0x3Fu;
                    uint32_t L8 = (l6 << 2) | (l6 >> 4);
                    dr[x] = 0xFF000000u | (enc_du << 16) | (enc_dv << 8) | L8;
                }
            } else if (bpp == 16u) {
                /* V8U8 */
                const uint16_t *s16 = (const uint16_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s16[x];
                    uint32_t enc_du = (uint32_t)((int)(int8_t)(p & 0xFFu) + 128);
                    uint32_t enc_dv = (uint32_t)((int)(int8_t)((p >> 8) & 0xFFu) + 128);
                    dr[x] = 0xFF000000u | (enc_du << 16) | (enc_dv << 8) | 0xFFu;
                }
            } else if (bpp == 32u && rmask == 0x0000FFFFu) {
                /* V16U16 (signed 16-bit U, V -> biased 8-bit R, G; B=0xFF, A=0xFF) */
                const uint32_t *s32 = (const uint32_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s32[x];
                    int su = (int)(int16_t)(p & 0xFFFFu);
                    int sv = (int)(int16_t)((p >> 16) & 0xFFFFu);
                    uint32_t enc_u = (uint32_t)(su + 32768) >> 8;
                    uint32_t enc_v = (uint32_t)(sv + 32768) >> 8;
                    dr[x] = 0xFF000000u | (enc_u << 16) | (enc_v << 8) | 0xFFu;
                }
            } else if (bpp == 32u && rmask == 0x000003FFu && amask == 0xC0000000u) {
                /* A2W10V10U10 (signed 10-bit U, V, W -> biased R, G, B; unsigned 2-bit A -> A) */
                const uint32_t *s32 = (const uint32_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s32[x];
                    int su = (int)((p & 0x3FFu) ^ 0x200u) - 512;
                    int sv = (int)(((p >> 10) & 0x3FFu) ^ 0x200u) - 512;
                    int sw = (int)(((p >> 20) & 0x3FFu) ^ 0x200u) - 512;
                    uint32_t enc_u = (uint32_t)(su + 512) >> 2;
                    uint32_t enc_v = (uint32_t)(sv + 512) >> 2;
                    uint32_t enc_w = (uint32_t)(sw + 512) >> 2;
                    uint32_t a = ((p >> 30) & 3u) * 85u;
                    dr[x] = (a << 24) | (enc_u << 16) | (enc_v << 8) | enc_w;
                }
            } else if (bpp == 32u && rmask == 0x000003FFu) {
                /* W11V11U10 (signed 10-bit U, 11-bit V, 11-bit W -> biased R, G, B; A=0xFF) */
                const uint32_t *s32 = (const uint32_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s32[x];
                    int su = (int)((p & 0x3FFu) ^ 0x200u) - 512;
                    int sv = (int)(((p >> 10) & 0x7FFu) ^ 0x400u) - 1024;
                    int sw = (int)(((p >> 21) & 0x7FFu) ^ 0x400u) - 1024;
                    uint32_t enc_u = (uint32_t)(su + 512) >> 2;
                    uint32_t enc_v = (uint32_t)(sv + 1024) >> 3;
                    uint32_t enc_w = (uint32_t)(sw + 1024) >> 3;
                    dr[x] = 0xFF000000u | (enc_u << 16) | (enc_v << 8) | enc_w;
                }
            } else if (bpp == 32u && !(flags & DDPF_BUMPLUMINANCE) && pf->dwRGBAlphaBitMask == 0xFF000000u) {
                /* Q8W8V8U8 (4 signed 8-bit channels U, V, W, Q -> biased R, G, B, A) */
                const uint32_t *s32 = (const uint32_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s32[x];
                    uint32_t enc_u = (uint32_t)((int)(int8_t)(p & 0xFFu) + 128);
                    uint32_t enc_v = (uint32_t)((int)(int8_t)((p >> 8) & 0xFFu) + 128);
                    uint32_t enc_w = (uint32_t)((int)(int8_t)((p >> 16) & 0xFFu) + 128);
                    uint32_t enc_q = (uint32_t)((int)(int8_t)((p >> 24) & 0xFFu) + 128);
                    dr[x] = (enc_q << 24) | (enc_u << 16) | (enc_v << 8) | enc_w;
                }
            } else if (bpp == 32u) {
                /* X8L8V8U8 */
                const uint32_t *s32 = (const uint32_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s32[x];
                    uint32_t enc_du = (uint32_t)((int)(int8_t)(p & 0xFFu) + 128);
                    uint32_t enc_dv = (uint32_t)((int)(int8_t)((p >> 8) & 0xFFu) + 128);
                    uint32_t L8 = (p >> 16) & 0xFFu;
                    dr[x] = 0xFF000000u | (enc_du << 16) | (enc_dv << 8) | L8;
                }
            } else {
                for (x = 0; x < w; x++) dr[x] = 0xFF8080FFu;
            }
        } else if (flags & DDPF_LUMINANCE) {
            if (bpp == 8u) {
                if (amask == 0xF0u) {
                    /* A4L4 */
                    for (x = 0; x < w; x++) {
                        uint32_t p = sr[x];
                        uint32_t L = (p & 0xFu) * 17u;
                        uint32_t a = ((p >> 4) & 0xFu) * 17u;
                        if (has_ck) {
                            if (p >= (ck_lo & 0xFFu) && p <= (ck_hi & 0xFFu)) a = 0u;
                            else if (a == 0u) a = 1u;
                        }
                        dr[x] = (a << 24) | (L << 16) | (L << 8) | L;
                    }
                } else {
                    /* L8 */
                    for (x = 0; x < w; x++) {
                        uint32_t L = sr[x];
                        uint32_t a = (has_ck && L >= (ck_lo & 0xFFu) && L <= (ck_hi & 0xFFu)) ? 0u : 0xFFu;
                        dr[x] = (a << 24) | (L << 16) | (L << 8) | L;
                    }
                }
            } else if (bpp == 16u) {
                /* A8L8 */
                const uint16_t *s16 = (const uint16_t *)sr;
                for (x = 0; x < w; x++) {
                    uint32_t p = s16[x];
                    uint32_t L = p & 0xFFu;
                    uint32_t a = amask ? ((p >> 8) & 0xFFu) : 0xFFu;
                    if (has_ck) {
                        if (p >= (ck_lo & 0xFFFFu) && p <= (ck_hi & 0xFFFFu)) a = 0u;
                        else if (a == 0u) a = 1u;
                    }
                    dr[x] = (a << 24) | (L << 16) | (L << 8) | L;
                }
            } else {
                for (x = 0; x < w; x++) dr[x] = 0xFFFFFFFFu;
            }
        } else if (flags & DDPF_ALPHA) {
            /* A8: RGB = 0, A = byte */
            if (bpp == 8u) {
                for (x = 0; x < w; x++) {
                    dr[x] = ((uint32_t)sr[x]) << 24;
                }
            } else {
                for (x = 0; x < w; x++) dr[x] = 0xFF000000u;
            }
        } else if (bpp == 32u && rmask == 0x000003FFu) {
            /* A2B10G10R10 */
            const uint32_t *s32 = (const uint32_t *)sr;
            for (x = 0; x < w; x++) {
                uint32_t p = s32[x];
                uint32_t r = (p & 0x3FFu) >> 2;
                uint32_t g = ((p >> 10) & 0x3FFu) >> 2;
                uint32_t b = ((p >> 20) & 0x3FFu) >> 2;
                uint32_t a = ((p >> 30) & 3u) * 85u;
                dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (bpp == 32u && rmask == 0x0000FFFFu) {
            /* G16R16: R = low16, G = high16, B = 1.0, A = 1.0 */
            const uint32_t *s32 = (const uint32_t *)sr;
            for (x = 0; x < w; x++) {
                uint32_t p = s32[x];
                uint32_t r = (p & 0xFFFFu) >> 8;
                uint32_t g = (p >> 24) & 0xFFu;
                dr[x] = 0xFF0000FFu | (r << 16) | (g << 8);
            }
        } else if (bpp == 32u) {
            const uint32_t *s32 = (const uint32_t *)sr;
            for (x = 0; x < w; x++) {
                uint32_t p = s32[x];
                uint32_t out = amask ? p : (p | 0xFF000000u);
                if (has_ck) {
                    if ((p & 0x00FFFFFFu) >= (ck_lo & 0x00FFFFFFu) &&
                        (p & 0x00FFFFFFu) <= (ck_hi & 0x00FFFFFFu)) {
                        out &= 0x00FFFFFFu;
                    } else if ((out & 0xFF000000u) == 0u) {
                        out |= 0x01000000u;
                    }
                }
                dr[x] = out;
            }
        } else if (bpp == 24u) {
            /* RGB888 (little-endian B, G, R) */
            for (x = 0; x < w; x++) {
                uint32_t b = sr[x * 3u + 0u];
                uint32_t g = sr[x * 3u + 1u];
                uint32_t r = sr[x * 3u + 2u];
                uint32_t rgb = (r << 16) | (g << 8) | b;
                uint32_t a = (has_ck && rgb >= (ck_lo & 0x00FFFFFFu) && rgb <= (ck_hi & 0x00FFFFFFu)) ? 0u : 0xFF000000u;
                dr[x] = a | rgb;
            }
        } else if (bpp == 16u && rmask == 0xF800u) {
            const uint16_t *s16 = (const uint16_t *)sr;
            for (x = 0; x < w; x++) {
                uint32_t p = s16[x];
                uint32_t r = ((p >> 11) & 0x1Fu);
                uint32_t g = ((p >>  5) & 0x3Fu);
                uint32_t b = ( p        & 0x1Fu);
                uint32_t a = (has_ck && p >= (ck_lo & 0xFFFFu) && p <= (ck_hi & 0xFFFFu)) ? 0u : 0xFF000000u;
                r = (r << 3) | (r >> 2);
                g = (g << 2) | (g >> 4);
                b = (b << 3) | (b >> 2);
                dr[x] = a | (r << 16) | (g << 8) | b;
            }
        } else if (bpp == 16u && rmask == 0x0F00u) {
            /* ARGB4444 & X4R4G4B4 (mask unused top nibble on X4R4G4B4 color-key!) */
            const uint16_t *s16 = (const uint16_t *)sr;
            uint32_t ckm = amask ? 0xFFFFu : 0x0FFFu;
            uint32_t lo = ck_lo & ckm, hi = ck_hi & ckm;
            for (x = 0; x < w; x++) {
                uint32_t p = s16[x];
                uint32_t a = amask ? (((p >> 12) & 0xFu) * 17u) : 0xFFu;
                uint32_t r = ((p >>  8) & 0xFu) * 17u;
                uint32_t g = ((p >>  4) & 0xFu) * 17u;
                uint32_t b = ( p        & 0xFu) * 17u;
                if (has_ck) {
                    if ((p & ckm) >= lo && (p & ckm) <= hi) a = 0u;
                    else if (a == 0u) a = 1u;
                }
                dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (bpp == 16u && rmask == 0x7C00u) {
            /* ARGB1555 & X1R5G5B5 (mask unused top bit on X1R5G5B5 color-key!) */
            const uint16_t *s16 = (const uint16_t *)sr;
            uint32_t ckm = amask ? 0xFFFFu : 0x7FFFu;
            uint32_t lo = ck_lo & ckm, hi = ck_hi & ckm;
            for (x = 0; x < w; x++) {
                uint32_t p = s16[x];
                uint32_t a = (amask && !(p & 0x8000u)) ? 0u : 0xFFu;
                uint32_t r = ((p >> 10) & 0x1Fu);
                uint32_t g = ((p >>  5) & 0x1Fu);
                uint32_t b = ( p        & 0x1Fu);
                if (has_ck) {
                    if ((p & ckm) >= lo && (p & ckm) <= hi) a = 0u;
                    else if (a == 0u) a = 1u;
                }
                r = (r << 3) | (r >> 2);
                g = (g << 3) | (g >> 2);
                b = (b << 3) | (b >> 2);
                dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (bpp == 16u && rmask == 0x00E0u) {
            /* A8R3G3B2 */
            const uint16_t *s16 = (const uint16_t *)sr;
            uint32_t lo = ck_lo & 0xFFFFu, hi = ck_hi & 0xFFFFu;
            for (x = 0; x < w; x++) {
                uint32_t p = s16[x];
                uint32_t a = (p >> 8) & 0xFFu;
                uint32_t r = (p >> 5) & 7u;
                uint32_t g = (p >> 2) & 7u;
                uint32_t b = (p & 3u) * 85u;
                r = (r << 5) | (r << 2) | (r >> 1);
                g = (g << 5) | (g << 2) | (g >> 1);
                if (has_ck) {
                    if (p >= lo && p <= hi) a = 0u;
                    else if (a == 0u) a = 1u;
                }
                dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else if (bpp == 8u && rmask == 0x00E0u) {
            /* R3G3B2 */
            uint32_t lo = ck_lo & 0xFFu, hi = ck_hi & 0xFFu;
            for (x = 0; x < w; x++) {
                uint32_t p = sr[x];
                uint32_t a = (has_ck && p >= lo && p <= hi) ? 0u : 0xFFu;
                uint32_t r = (p >> 5) & 7u;
                uint32_t g = (p >> 2) & 7u;
                uint32_t b = (p & 3u) * 85u;
                r = (r << 5) | (r << 2) | (r >> 1);
                g = (g << 5) | (g << 2) | (g >> 1);
                dr[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        } else {
            static int unk_fmt_logged = 0;
            if (!unk_fmt_logged) {
                unk_fmt_logged = 1;
                d3d_dbg_event("UNK_TEX_FMT", flags, bpp, rmask);
            }
            for (x = 0; x < w; x++) dr[x] = 0xFFFFFFFFu;
        }
    }
}

/* ============================================================================
 * VirGL Context Render Target, Pipeline State & 2-Stage Shader Binding
 * ============================================================================ */
void ctx_bind_fb(d3d_ctx_t *ctx) {
    if (ctx->dx9 && viogpu_dx9_bind_fb(ctx)) return;
    if (!ctx->active_rt_surf_h) return;
    cb_ensure(ctx, 4u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(ctx, 1u);
    /* [P1-17 / 2.3] Only bind active Z-buffer surface when a D3D Z-buffer is actually attached! */
    cb_push(ctx, (ctx->zs_surf && ctx->active_zs_surf_h) ? ctx->active_zs_surf_h : 0u);
    cb_push(ctx, ctx->active_rt_surf_h);
    ctx->fb_dirty = 0;
}

/* [P1-18 / 2.3] Upload CPU/2D Render Target contents into VirGL RT (backbuffer, 2D RTT, or cubemap face)
 * before first 3D draw or partial clear */
static void ctx_upload_rt_from_ddraw(d3d_ctx_t *ctx) {
    LPDDRAWI_DDRAWSURFACE_LCL lcl;
    LPDDRAWI_DDRAWSURFACE_GBL gbl;
    uint32_t res_id, *backing, backing_sz, dst_w, dst_h, level = 0u, layer = 0u;
    uint32_t w, h, src_fp, src_pitch, src_w, src_h, y;
    DDPIXELFORMAT pf;

    if (!ctx || !ctx->rt_needs_upload) return;
    ctx->rt_needs_upload = 0;
    if (!ctx->rt_surf) return;
    if (ctx->rt_surf->is_dx8_snap) {
        if (!ctx->rt_surf->fp_vidmem) return;
        src_fp    = ctx->rt_surf->fp_vidmem;
        src_pitch = ctx->rt_surf->pitch;
        src_w     = ctx->rt_surf->width;
        src_h     = ctx->rt_surf->height;
    } else {
        lcl = ctx->rt_surf->surf_lcl;
        if (!lcl || !lcl->lpGbl || !lcl->lpGbl->fpVidMem) return;
        gbl       = lcl->lpGbl;
        src_fp    = (uint32_t)gbl->fpVidMem;
        src_pitch = (uint32_t)gbl->lPitch;
        src_w     = (uint32_t)gbl->wWidth;
        src_h     = (uint32_t)gbl->wHeight;
    }

    if (ctx->rt_is_rtt) {
        d3d_surf_t *rs = ctx->rt_surf;
        d3d_surf_t *owner = rs;
        if (rs->cube_root && rs->cube_root->used) {
            owner = rs->cube_root;
            layer = (rs->cube_face < 6u) ? (uint32_t)rs->cube_face : 0u;
            level = (uint32_t)rs->mip_level;
        } else if (rs->is_cubemap) {
            owner = rs;
            layer = (rs->cube_face < 6u) ? (uint32_t)rs->cube_face : 0u;
            level = 0u;
        } else if (rs->mip_level > 0u && rs->mip_root && rs->mip_root->used) {
            owner = rs->mip_root;
            layer = 0u;
            level = (uint32_t)rs->mip_level;
        }
        res_id     = owner->tex_res_id;
        backing    = owner->tex_backing;
        backing_sz = owner->tex_backing_sz;
        dst_w      = ctx->rt_w;
        dst_h      = ctx->rt_h;
        if (owner->tex_is_native && !owner->tex_is_dxt && owner->tex_elem_sz > 0u &&
            owner->tex_pipe_fmt != PIPE_FORMAT_B8G8R8A8_UNORM) {
            uint32_t esz = (uint32_t)owner->tex_elem_sz;
            w = (dst_w < src_w) ? dst_w : src_w;
            h = (dst_h < src_h) ? dst_h : src_h;
            if (res_id && backing && w > 0u && h > 0u && src_pitch >= w * esz &&
                (uint64_t)dst_w * (uint64_t)h * (uint64_t)esz <= (uint64_t)backing_sz) {
                cb_flush(ctx);
                for (y = 0u; y < h; y++) {
                    d3d_memcpy((uint8_t *)backing + y * dst_w * esz,
                               (const uint8_t *)(uintptr_t)src_fp + y * src_pitch, w * esz);
                }
                gpu_xfer_to_3d_layer(ctx, res_id, level, 0u, 0u, layer, w, h, dst_w * esz, 0u);
                ctx->rt_surf->cpu_dirty_2d = 0;
                rs->tex_dirty = 0;
                if (rs->cube_root && rs->cube_root->used && rs->cube_face < 6u) {
                    rs->cube_root->cube_dirty_mask &= (uint8_t)~(1u << rs->cube_face);
                    if (rs->cube_root->cube_dirty_mask == 0u) rs->cube_root->tex_dirty = 0;
                } else if (rs->is_cubemap && rs->cube_face < 6u) {
                    rs->cube_dirty_mask &= (uint8_t)~(1u << rs->cube_face);
                    if (rs->cube_dirty_mask == 0u) rs->tex_dirty = 0;
                }
            }
            return;
        }
    } else {
        res_id     = ctx->bb_res_id;
        backing    = ctx->bb_backing;
        backing_sz = ctx->bb_w * ctx->bb_h * 4u;
        dst_w      = ctx->bb_w;
        dst_h      = ctx->bb_h;
    }

    if (!res_id || !backing) return;
    w = (dst_w < src_w) ? dst_w : src_w;
    h = (dst_h < src_h) ? dst_h : src_h;
    if (w == 0u || h == 0u || dst_w * h * 4u > backing_sz) return;

    cb_flush(ctx);
    pf = ctx->rt_surf->ddpf;
    if ((pf.dwFlags & DDPF_RGB) && !(pf.dwFlags & DDPF_BUMPDUDV) &&
        pf.dwRGBBitCount == 32u && pf.dwRBitMask == 0x00FF0000u && src_pitch >= w * 4u) {
        uint32_t amask = (pf.dwFlags & DDPF_ALPHAPIXELS) ? pf.dwRGBAlphaBitMask : 0u;
        for (y = 0u; y < h; y++) {
            if (amask) {
                d3d_memcpy(backing + y * dst_w,
                           (const uint8_t *)(uintptr_t)src_fp + y * src_pitch, w * 4u);
            } else {
                const uint32_t *sr = (const uint32_t *)((const uint8_t *)(uintptr_t)src_fp + y * src_pitch);
                uint32_t *dr = backing + y * dst_w;
                uint32_t x;
                for (x = 0u; x < w; x++) dr[x] = sr[x] | 0xFF000000u;
            }
        }
    } else if (w == dst_w) {
        convert_ddpf_to_bgra8(&pf, NULL, NULL, 0,
                              (const uint8_t *)(uintptr_t)src_fp, src_pitch,
                              backing, w, h, 0);
    } else {
        for (y = 0u; y < h; y++) {
            convert_ddpf_to_bgra8(&pf, NULL, NULL, 0,
                                  (const uint8_t *)(uintptr_t)src_fp + y * src_pitch, src_pitch,
                                  backing + y * dst_w, w, 1u, 0);
        }
    }
    gpu_xfer_to_3d_layer(ctx, res_id, level, 0u, 0u, layer, w, h, dst_w * 4u, 0u);
    ctx->rt_surf->cpu_dirty_2d = 0;
    if (ctx->rt_is_rtt) {
        d3d_surf_t *rs = ctx->rt_surf;
        rs->tex_dirty = 0;
        if (rs->cube_root && rs->cube_root->used && rs->cube_face < 6u) {
            rs->cube_root->cube_dirty_mask &= (uint8_t)~(1u << rs->cube_face);
            if (rs->cube_root->cube_dirty_mask == 0u) rs->cube_root->tex_dirty = 0;
        } else if (rs->is_cubemap && rs->cube_face < 6u) {
            rs->cube_dirty_mask &= (uint8_t)~(1u << rs->cube_face);
            if (rs->cube_dirty_mask == 0u) rs->tex_dirty = 0;
        }
    }
}

/* [2.3] Persistent Backbuffer + Z24S8 Pool (O(1) no-op when size unchanged; NEVER destroyed by RTT switches!) */
int ctx_ensure_bb_size(d3d_ctx_t *ctx, uint32_t w, uint32_t h) {
    viogpu_res_info_t rinfo;
    if (w == 0u) w = 64u;
    if (h == 0u) h = 64u;
    if (ctx->bb_res_id && ctx->bb_w == w && ctx->bb_h == h) return 1;

    cb_flush(ctx);
    if ((ctx->bb_surf_h && ctx->active_rt_surf_h == ctx->bb_surf_h) ||
        (ctx->bb_zs_surf_h && ctx->active_zs_surf_h == ctx->bb_zs_surf_h)) {
        cb_ensure(ctx, 3u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        if (ctx->active_rt_surf_h == ctx->bb_surf_h) {
            ctx->active_rt_surf_h = 0u;
            ctx->active_rt_res_id = 0u;
        }
        if (ctx->active_zs_surf_h == ctx->bb_zs_surf_h) {
            ctx->active_zs_surf_h = 0u;
        }
        ctx->fb_dirty = 1;
    }
    if (ctx->bb_surf_h) {
        cb_destroy_object(ctx, VIRGL_OBJECT_SURFACE, ctx->bb_surf_h);
        ctx->bb_surf_h = 0u;
    }
    if (ctx->bb_sview) {
        cb_destroy_object(ctx, VIRGL_OBJECT_SAMPLER_VIEW, ctx->bb_sview);
        ctx->bb_sview = 0u;
    }
    if (ctx->bb_zs_surf_h) {
        cb_destroy_object(ctx, VIRGL_OBJECT_SURFACE, ctx->bb_zs_surf_h);
        ctx->bb_zs_surf_h = 0u;
    }
    cb_flush(ctx);
    /* [P1-19] Keep ctx->pres_res_id alive & independently sized so mode/RTT changes never tear scanout! */
    if (ctx->bb_res_id) {
        gpu_destroy_res(ctx, ctx->bb_res_id);
        ctx->bb_res_id       = 0u;
        ctx->bb_backing      = NULL;
        ctx->bb_dirty_3d     = 0;
        ctx->last_pres_valid = 0;
    }
    if (ctx->bb_zs_res_id) {
        gpu_destroy_res(ctx, ctx->bb_zs_res_id);
        ctx->bb_zs_res_id     = 0u;
        ctx->bb_zs_backing    = NULL;
        ctx->bb_zs_backing_sz = 0u;
        ctx->bb_zs_dirty_3d   = 0;
        ctx->bb_zs_surf       = NULL;
    }

    /* Create BGRA8 persistent backbuffer Render Target */
    if (!gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                           VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW |
                           VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT,
                           w, h, 0u, w * h * 4u, &rinfo)) {
        return 0;
    }
    ctx->bb_res_id  = rinfo.res_id;
    ctx->bb_backing = (uint32_t *)(uintptr_t)rinfo.backing_linear;
    ctx->bb_w       = w;
    ctx->bb_h       = h;
    ctx->bb_surf_h  = ctx->next_handle++;

    cb_ensure(ctx, 6u + 4u + 4u + 9u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
    cb_push(ctx, ctx->bb_surf_h);
    cb_push(ctx, ctx->bb_res_id);
    cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    /* Zero-initialize fresh host backbuffer texture so un-cleared draws/readbacks never expose stale VRAM */
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(ctx, 1u);
    cb_push(ctx, 0u);
    cb_push(ctx, ctx->bb_surf_h);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, ((w & 0xFFFFu) << 16) | (h & 0xFFFFu));
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
    cb_push(ctx, PIPE_CLEAR_COLOR0);
    cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
    cb_push(ctx, 0u); cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    ctx->fb_dirty = 1;
    ctx->vp_dirty = 1;

    /* Create host GPU Z24S8 Depth-Stencil Buffer with backing for Lock/Blt readback & upload */
    if (gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, VIRGL_FORMAT_S8_UINT_Z24_UNORM,
                          VIRGL_BIND_DEPTH_STENCIL, w, h, 0u, w * h * 4u, &rinfo)) {
        ctx->bb_zs_res_id     = rinfo.res_id;
        ctx->bb_zs_backing    = (uint32_t *)(uintptr_t)rinfo.backing_linear;
        ctx->bb_zs_backing_sz = rinfo.backing_linear ? (w * h * 4u) : 0u;
        ctx->bb_zs_needs_zero = 1;
        ctx->bb_zs_surf_h     = ctx->next_handle++;
        cb_ensure(ctx, 6u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(ctx, ctx->bb_zs_surf_h);
        cb_push(ctx, ctx->bb_zs_res_id);
        cb_push(ctx, VIRGL_FORMAT_S8_UINT_Z24_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
    }
    return 1;
}

/* [Wave C] Map DirectDraw/DX8 DDPIXELFORMAT to native VirGL PIPE_FORMAT_* + swizzle.
 * Returns 1 if native GPU upload is supported (non-RTT, non-colorkey), else 0 (use BGRA8 CPU path). */
int ddpf_to_native_virgl_fmt(const DDPIXELFORMAT *pf, int is_rtt, int is_vol, int ck_en,
                             uint32_t *out_pipe_fmt, uint32_t *out_swizzle,
                             uint32_t *out_elem_or_blk, int *out_is_dxt,
                             int *out_is_snorm) {
    uint32_t flags, bpp, rmask, gmask, bmask, amask;
    *out_pipe_fmt    = PIPE_FORMAT_B8G8R8A8_UNORM;
    *out_swizzle     = VGL_SWIZ_XYZW;
    *out_elem_or_blk = 4u;
    *out_is_dxt      = 0;
    *out_is_snorm    = 0;
    if (viogpu_dx9_ddpf_to_virgl(pf, is_rtt, is_vol, ck_en,
                                 out_pipe_fmt, out_swizzle, out_elem_or_blk,
                                 out_is_dxt, out_is_snorm)) {
        return 1;
    }
    if (!pf || is_rtt || ck_en) return 0;

    flags = pf->dwFlags;
    bpp   = pf->dwRGBBitCount;
    rmask = pf->dwRBitMask;
    gmask = pf->dwGBitMask;
    bmask = pf->dwBBitMask;
    amask = (flags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0u;

    if (flags & DDPF_FOURCC) {
        /* 3D S3TC volume textures: OpenGL Core / NV_vtc uses 4x4x4 blocks or rejects 3D DXT,
         * whereas D3D8 uses per-slice 4x4x1 blocks -> decode 3D DXT to BGRA8 on upload. */
        if (is_vol) return 0;
        if (pf->dwFourCC == FOURCC_DXT1) {
            *out_pipe_fmt = PIPE_FORMAT_DXT1_RGBA; *out_elem_or_blk = 8u; *out_is_dxt = 1;
            return 1;
        }
        if (pf->dwFourCC == FOURCC_DXT3) {
            *out_pipe_fmt = PIPE_FORMAT_DXT3_RGBA; *out_elem_or_blk = 16u; *out_is_dxt = 1;
            return 1;
        }
        if (pf->dwFourCC == FOURCC_DXT5) {
            *out_pipe_fmt = PIPE_FORMAT_DXT5_RGBA; *out_elem_or_blk = 16u; *out_is_dxt = 1;
            return 1;
        }
        return 0;
    }
    if (flags & DDPF_PALETTEINDEXED8) return 0;

    if (flags & DDPF_BUMPDUDV) {
        if (flags & DDPF_BUMPLUMINANCE) {
            /* L6V5U5 & X8L8V8U8 -> R16G16B16A16_SNORM {signed U, signed V, unsigned L in [0,1], 1}
             * Works natively in BOTH EMBM and regular FFP/PS8 sampling with zero shader bias! */
            if ((bpp == 16u && rmask == 0x001Fu) || bpp == 32u) {
                *out_pipe_fmt    = PIPE_FORMAT_R16G16B16A16_SNORM;
                *out_swizzle     = VGL_SWIZ_XYZ1;
                *out_elem_or_blk = 8u;
                *out_is_snorm    = 1;
                return 1;
            }
            return 0;
        }
        if (bpp == 16u && rmask == 0x00FFu) {
            /* V8U8 -> R8G8_SNORM {X, Y, 1, 1} */
            *out_pipe_fmt = PIPE_FORMAT_R8G8_SNORM;
            *out_swizzle  = VGL_SWIZ_XY11;
            *out_elem_or_blk = 2u;
            *out_is_snorm = 1;
            return 1;
        }
        if (bpp == 32u && rmask == 0x00FFu && pf->dwRGBAlphaBitMask == 0xFF000000u) {
            /* Q8W8V8U8 -> R8G8B8A8_SNORM {X, Y, Z, W} */
            *out_pipe_fmt = PIPE_FORMAT_R8G8B8A8_SNORM;
            *out_swizzle  = VGL_SWIZ_XYZW;
            *out_elem_or_blk = 4u;
            *out_is_snorm = 1;
            return 1;
        }
        if (bpp == 32u && rmask == 0x0000FFFFu) {
            /* V16U16 -> R16G16_SNORM {X, Y, 1, 1} */
            *out_pipe_fmt = PIPE_FORMAT_R16G16_SNORM;
            *out_swizzle  = VGL_SWIZ_XY11;
            *out_elem_or_blk = 4u;
            *out_is_snorm = 1;
            return 1;
        }
        if (bpp == 32u && rmask == 0x000003FFu && amask == 0u) {
            /* W11V11U10 -> R16G16B16A16_SNORM {X, Y, Z, 1} (sign-extended to 16-bit on upload) */
            *out_pipe_fmt = PIPE_FORMAT_R16G16B16A16_SNORM;
            *out_swizzle  = VGL_SWIZ_XYZ1;
            *out_elem_or_blk = 8u;
            *out_is_snorm = 1;
            return 1;
        }
        return 0;
    }

    if (flags & DDPF_LUMINANCE) {
        if (bpp == 8u && amask == 0u) {
            *out_pipe_fmt = PIPE_FORMAT_L8_UNORM;
            *out_elem_or_blk = 1u;
            return 1;
        }
        if (bpp == 16u && rmask == 0x00FFu && amask == 0xFF00u) {
            /* A8L8 -> R8G8_UNORM with swizzle {X, X, X, Y} */
            *out_pipe_fmt = PIPE_FORMAT_R8G8_UNORM;
            *out_swizzle  = VGL_SWIZ_XXXY;
            *out_elem_or_blk = 2u;
            return 1;
        }
        return 0;
    }

    if (flags & DDPF_ALPHA) {
        if (bpp == 8u) {
            *out_pipe_fmt = PIPE_FORMAT_A8_UNORM;
            *out_elem_or_blk = 1u;
            return 1;
        }
        return 0;
    }

    if (flags & DDPF_RGB) {
        if (bpp == 32u && rmask == 0x00FF0000u && gmask == 0x0000FF00u && bmask == 0x000000FFu) {
            if (amask == 0xFF000000u) {
                *out_pipe_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
                *out_elem_or_blk = 4u;
                return 1;
            }
            if (amask == 0u) {
                *out_pipe_fmt = PIPE_FORMAT_B8G8R8X8_UNORM;
                *out_elem_or_blk = 4u;
                return 1;
            }
        } else if (bpp == 16u) {
            if (rmask == 0xF800u && gmask == 0x07E0u && bmask == 0x001Fu && amask == 0u) {
                *out_pipe_fmt = PIPE_FORMAT_B5G6R5_UNORM;
                *out_elem_or_blk = 2u;
                return 1;
            }
            if (rmask == 0x7C00u && gmask == 0x03E0u && bmask == 0x001Fu) {
                *out_pipe_fmt = (amask == 0x8000u) ? PIPE_FORMAT_B5G5R5A1_UNORM : PIPE_FORMAT_B5G5R5X1_UNORM;
                *out_elem_or_blk = 2u;
                return 1;
            }
            if (rmask == 0x0F00u && gmask == 0x00F0u && bmask == 0x000Fu) {
                *out_pipe_fmt = (amask == 0xF000u) ? PIPE_FORMAT_B4G4R4A4_UNORM : PIPE_FORMAT_B4G4R4X4_UNORM;
                *out_elem_or_blk = 2u;
                return 1;
            }
        }
    }
    return 0;
}

static void convert_bump_to_snorm16(const DDPIXELFORMAT *pf, const uint8_t *src,
                                    uint32_t spitch, int16_t *dst, uint32_t w, uint32_t h) {
    uint32_t y, x;
    if ((pf->dwFlags & DDPF_BUMPLUMINANCE) && pf->dwBumpBitCount == 16u) {
        /* L6V5U5: 5-bit signed U, 5-bit signed V, 6-bit unsigned L in [0, +1] */
        for (y = 0u; y < h; y++) {
            const uint16_t *s16 = (const uint16_t *)(src + y * spitch);
            int16_t *dr = dst + y * w * 4u;
            for (x = 0u; x < w; x++) {
                uint32_t p = s16[x];
                int32_t su = (int32_t)((p & 0x1Fu) << 27) >> 27;
                int32_t sv = (int32_t)(((p >> 5) & 0x1Fu) << 27) >> 27;
                uint32_t l6 = (p >> 10) & 0x3Fu;
                int32_t u16 = (su == -16) ? -32768 : ((su * 32767) / 15);
                int32_t v16 = (sv == -16) ? -32768 : ((sv * 32767) / 15);
                int32_t l16 = (int32_t)((l6 * 32767u + 31u) / 63u);
                dr[x * 4u + 0u] = (int16_t)u16;
                dr[x * 4u + 1u] = (int16_t)v16;
                dr[x * 4u + 2u] = (int16_t)l16;
                dr[x * 4u + 3u] = (int16_t)32767;
            }
        }
        return;
    }
    if ((pf->dwFlags & DDPF_BUMPLUMINANCE) && pf->dwBumpBitCount == 32u) {
        /* X8L8V8U8: 8-bit signed U, 8-bit signed V, 8-bit unsigned L in [0, +1] */
        for (y = 0u; y < h; y++) {
            const uint32_t *s32 = (const uint32_t *)(src + y * spitch);
            int16_t *dr = dst + y * w * 4u;
            for (x = 0u; x < w; x++) {
                uint32_t p = s32[x];
                int32_t su = (int32_t)(int8_t)(p & 0xFFu);
                int32_t sv = (int32_t)(int8_t)((p >> 8) & 0xFFu);
                uint32_t l8 = (p >> 16) & 0xFFu;
                int32_t u16 = (su >= 0) ? ((su << 8) | (su << 1) | (su >> 6))
                                        : ((su == -128) ? -32768 : -(((-su) << 8) | ((-su) << 1) | ((-su) >> 6)));
                int32_t v16 = (sv >= 0) ? ((sv << 8) | (sv << 1) | (sv >> 6))
                                        : ((sv == -128) ? -32768 : -(((-sv) << 8) | ((-sv) << 1) | ((-sv) >> 6)));
                int32_t l16 = (int32_t)((l8 * 32767u + 127u) / 255u);
                dr[x * 4u + 0u] = (int16_t)u16;
                dr[x * 4u + 1u] = (int16_t)v16;
                dr[x * 4u + 2u] = (int16_t)l16;
                dr[x * 4u + 3u] = (int16_t)32767;
            }
        }
        return;
    }
    /* W11V11U10 */
    for (y = 0u; y < h; y++) {
        const uint32_t *s32 = (const uint32_t *)(src + y * spitch);
        int16_t *dr = dst + y * w * 4u;
        for (x = 0u; x < w; x++) {
            uint32_t p = s32[x];
            int32_t su = (int32_t)((p & 0x3FFu) << 22) >> 22;
            int32_t sv = (int32_t)(((p >> 10) & 0x7FFu) << 21) >> 21;
            int32_t sw = (int32_t)(((p >> 21) & 0x7FFu) << 21) >> 21;
            int32_t u16 = (su >= 0) ? ((su << 6) | (su >> 3)) : ((su == -512) ? -32768 : -(((-su) << 6) | ((-su) >> 3)));
            int32_t v16 = (sv >= 0) ? ((sv << 5) | (sv >> 5)) : ((sv == -1024) ? -32768 : -(((-sv) << 5) | ((-sv) >> 5)));
            int32_t w16 = (sw >= 0) ? ((sw << 5) | (sw >> 5)) : ((sw == -1024) ? -32768 : -(((-sw) << 5) | ((-sw) >> 5)));
            dr[x * 4u + 0u] = (int16_t)u16;
            dr[x * 4u + 1u] = (int16_t)v16;
            dr[x * 4u + 2u] = (int16_t)w16;
            dr[x * 4u + 3u] = (int16_t)32767;
        }
    }
}

/* [Wave C] Unified native/BGRA8, in-band/DMA, 2D/Cube/3D-volume sub-box texture uploader */
void tex_upload_subbox(d3d_ctx_t *ctx, d3d_surf_t *ts, uint32_t lv,
                              uint32_t bx, uint32_t by, uint32_t bz,
                              uint32_t bw, uint32_t bh, uint32_t bd,
                              uint32_t full_w, uint32_t full_h,
                              const uint8_t *src_base, uint32_t spitch, uint32_t slice_pitch,
                              LPDDRAWI_DDRAWSURFACE_LCL ck_lcl,
                              const PALETTEENTRY *pal, int pal_has_alpha, int want_ck,
                              int *flushed_for_dma) {
    uint32_t sz, ry;
    if (!ctx || !ts || !ts->tex_res_id || !src_base || !bw || !bh || !bd) return;

    if (ts->tex_is_native && ts->tex_is_dxt) {
        uint32_t blk_sz = ts->tex_elem_sz ? (uint32_t)ts->tex_elem_sz : 8u;
        uint32_t x0 = bx & ~3u, y0 = by & ~3u;
        uint32_t x1 = (bx + bw + 3u) & ~3u;
        uint32_t y1 = (by + bh + 3u) & ~3u;
        uint32_t full_bw = (full_w + 3u) >> 2;
        uint32_t full_bh = (full_h + 3u) >> 2;
        uint32_t full_row_b = full_bw * blk_sz;
        uint32_t eff_sp = (slice_pitch >= full_row_b * full_bh) ? slice_pitch : (full_row_b * full_bh);
        uint32_t uw, uh, box_bw, box_bh, dst_stride, dst_slice;
        if (x1 > full_w) x1 = full_w;
        if (y1 > full_h) y1 = full_h;
        if (x1 <= x0 || y1 <= y0) return;
        uw = x1 - x0; uh = y1 - y0;
        box_bw = (uw + 3u) >> 2; box_bh = (uh + 3u) >> 2;
        dst_stride = box_bw * blk_sz;
        dst_slice  = box_bh * dst_stride;

        /* VirGLRenderer 1.1.0 compressed 3D upload computes comp_size for 1 slice only -> upload 1 slice per call!
         * [Wave 2] Chunk >32 KB slices into <=32 KB 4-row block-strips via in-band INLINE_WRITE (0 sync drains!) */
        for (sz = 0u; sz < bd; sz++) {
            uint32_t cur_z = bz + sz;
            const uint8_t *sptr = ts->tex_is_vol ? (src_base + cur_z * eff_sp) : src_base;
            if (dst_stride > 0u && dst_stride <= INLINE_WRITE_MAX) {
                uint32_t strip_bh = INLINE_WRITE_MAX / dst_stride;
                uint32_t by_blk;
                if (strip_bh == 0u) strip_bh = 1u;
                for (by_blk = 0u; by_blk < box_bh; by_blk += strip_bh) {
                    uint32_t cur_bh = box_bh - by_blk;
                    uint32_t cur_y, cur_uh, cur_bytes;
                    if (cur_bh > strip_bh) cur_bh = strip_bh;
                    cur_y     = y0 + (by_blk << 2);
                    cur_uh    = cur_bh << 2;
                    if (cur_y + cur_uh > y1) cur_uh = y1 - cur_y;
                    cur_bytes = cur_bh * dst_stride;
                    if (x0 == 0u && box_bw == full_bw) {
                        cb_inline_write_tex_box(ctx, ts->tex_res_id, lv, x0, cur_y, cur_z,
                                                uw, cur_uh, 1u, dst_stride, cur_bytes,
                                                sptr + ((y0 >> 2) + by_blk) * full_row_b, cur_bytes);
                    } else {
                        uint32_t ndw = (cur_bytes + 3u) >> 2;
                        uint8_t *outp;
                        cb_ensure(ctx, 12u + ndw);
                        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                        cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
                        cb_push(ctx, dst_stride); cb_push(ctx, cur_bytes);
                        cb_push(ctx, x0); cb_push(ctx, cur_y); cb_push(ctx, cur_z);
                        cb_push(ctx, uw); cb_push(ctx, cur_uh); cb_push(ctx, 1u);
                        ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
                        outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
                        for (ry = 0u; ry < cur_bh; ry++) {
                            d3d_memcpy(outp + ry * dst_stride,
                                       sptr + ((y0 >> 2) + by_blk + ry) * full_row_b + (x0 >> 2) * blk_sz,
                                       dst_stride);
                        }
                        ctx->cb_dwords += ndw;
                    }
                }
            } else if (ts->tex_backing && dst_slice <= ts->tex_backing_sz) {
                uint8_t *dstp = (uint8_t *)ts->tex_backing;
                if (flushed_for_dma && !*flushed_for_dma) { cb_flush(ctx); *flushed_for_dma = 1; }
                if (x0 == 0u && box_bw == full_bw) {
                    d3d_memcpy(dstp, sptr + (y0 >> 2) * full_row_b, dst_slice);
                } else {
                    for (ry = 0u; ry < box_bh; ry++) {
                        d3d_memcpy(dstp + ry * dst_stride,
                                   sptr + ((y0 >> 2) + ry) * full_row_b + (x0 >> 2) * blk_sz,
                                   dst_stride);
                    }
                }
                gpu_xfer_to_3d_box(ctx, ts->tex_res_id, lv, x0, y0, cur_z,
                                   uw, uh, 1u, dst_stride, dst_slice, 0u);
            }
        }
        return;
    }

    if (ts->tex_is_native && ts->tex_pipe_fmt == PIPE_FORMAT_R16G16B16A16_SNORM &&
        !((ts->ddpf.dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) && ts->ddpf.dwFourCC == MY_D3DFMT_Q16W16V16U16)) {
        /* W11V11U10 / X8L8V8U8 / L6V5U5 -> R16G16B16A16_SNORM (8 bytes/texel) */
        uint32_t src_bpp    = (ts->ddpf.dwBumpBitCount == 16u) ? 2u : 4u;
        uint32_t dst_stride = bw * 8u;
        uint32_t dst_slice  = dst_stride * bh;
        uint32_t total_b    = dst_slice * bd;
        uint32_t eff_sp     = slice_pitch ? slice_pitch : (spitch * full_h);
        if (total_b <= INLINE_WRITE_MAX) {
            uint32_t ndw = (total_b + 3u) >> 2;
            uint8_t *outp;
            cb_ensure(ctx, 12u + ndw);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
            cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
            cb_push(ctx, dst_stride); cb_push(ctx, dst_slice);
            cb_push(ctx, bx); cb_push(ctx, by); cb_push(ctx, bz);
            cb_push(ctx, bw); cb_push(ctx, bh); cb_push(ctx, bd);
            ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
            outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
            for (sz = 0u; sz < bd; sz++) {
                const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base)
                                      + by * spitch + bx * src_bpp;
                convert_bump_to_snorm16(&ts->ddpf, sptr, spitch, (int16_t *)(outp + sz * dst_slice), bw, bh);
            }
            ctx->cb_dwords += ndw;
        } else if (dst_stride > 0u && dst_stride <= INLINE_WRITE_MAX) {
            uint32_t strip_h = INLINE_WRITE_MAX / dst_stride;
            if (strip_h == 0u) strip_h = 1u;
            for (sz = 0u; sz < bd; sz++) {
                const uint8_t *sbase = ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base;
                for (ry = 0u; ry < bh; ry += strip_h) {
                    uint32_t cur_h = bh - ry;
                    uint32_t cur_b, ndw;
                    uint8_t *outp;
                    if (cur_h > strip_h) cur_h = strip_h;
                    cur_b = cur_h * dst_stride;
                    ndw   = (cur_b + 3u) >> 2;
                    cb_ensure(ctx, 12u + ndw);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                    cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                    cb_push(ctx, bx); cb_push(ctx, by + ry); cb_push(ctx, bz + sz);
                    cb_push(ctx, bw); cb_push(ctx, cur_h); cb_push(ctx, 1u);
                    ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
                    outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
                    convert_bump_to_snorm16(&ts->ddpf, sbase + (by + ry) * spitch + bx * src_bpp,
                                            spitch, (int16_t *)outp, bw, cur_h);
                    ctx->cb_dwords += ndw;
                }
            }
        } else if (ts->tex_backing && dst_slice <= ts->tex_backing_sz) {
            uint32_t max_sl = ts->tex_backing_sz / dst_slice;
            if (max_sl == 0u) max_sl = 1u;
            for (sz = 0u; sz < bd; ) {
                uint32_t cur_d = bd - sz, k;
                if (cur_d > max_sl) cur_d = max_sl;
                if (flushed_for_dma && !*flushed_for_dma) { cb_flush(ctx); *flushed_for_dma = 1; }
                for (k = 0u; k < cur_d; k++) {
                    const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz + k) * eff_sp) : src_base)
                                          + by * spitch + bx * src_bpp;
                    convert_bump_to_snorm16(&ts->ddpf, sptr, spitch,
                                            (int16_t *)((uint8_t *)ts->tex_backing + k * dst_slice),
                                            bw, bh);
                }
                gpu_xfer_to_3d_box(ctx, ts->tex_res_id, lv, bx, by, bz + sz,
                                   bw, bh, cur_d, dst_stride, dst_slice, 0u);
                sz += cur_d;
            }
        }
        return;
    }

    if (ts->tex_is_native) {
        /* Direct-copy native uncompressed format (1, 2, or 4 bytes/pixel) */
        uint32_t bpp        = ts->tex_elem_sz ? (uint32_t)ts->tex_elem_sz : 4u;
        uint32_t dst_stride = bw * bpp;
        uint32_t dst_slice  = dst_stride * bh;
        uint32_t total_b    = dst_slice * bd;
        uint32_t eff_sp     = slice_pitch ? slice_pitch : (spitch * full_h);
        if (total_b <= INLINE_WRITE_MAX) {
            uint32_t ndw = (total_b + 3u) >> 2;
            uint8_t *outp;
            cb_ensure(ctx, 12u + ndw);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
            cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
            cb_push(ctx, dst_stride); cb_push(ctx, dst_slice);
            cb_push(ctx, bx); cb_push(ctx, by); cb_push(ctx, bz);
            cb_push(ctx, bw); cb_push(ctx, bh); cb_push(ctx, bd);
            ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
            outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
            if (!ts->tex_is_vol && bx == 0u && spitch == dst_stride) {
                d3d_memcpy(outp, src_base + by * spitch, dst_slice);
            } else if (ts->tex_is_vol && bx == 0u && by == 0u &&
                       spitch == dst_stride && eff_sp == dst_slice) {
                d3d_memcpy(outp, src_base + bz * eff_sp, total_b);
            } else {
                for (sz = 0u; sz < bd; sz++) {
                    const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base)
                                          + by * spitch + bx * bpp;
                    uint8_t *dp = outp + sz * dst_slice;
                    if (spitch == dst_stride) {
                        d3d_memcpy(dp, sptr, dst_slice);
                    } else {
                        for (ry = 0u; ry < bh; ry++) {
                            d3d_memcpy(dp + ry * dst_stride, sptr + ry * spitch, dst_stride);
                        }
                    }
                }
            }
            ctx->cb_dwords += ndw;
        } else if (dst_stride > 0u && dst_stride <= INLINE_WRITE_MAX) {
            uint32_t strip_h = INLINE_WRITE_MAX / dst_stride;
            if (strip_h == 0u) strip_h = 1u;
            for (sz = 0u; sz < bd; sz++) {
                const uint8_t *sbase = ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base;
                for (ry = 0u; ry < bh; ry += strip_h) {
                    uint32_t cur_h = bh - ry;
                    uint32_t cur_b, ndw, r;
                    uint8_t *outp;
                    const uint8_t *sptr;
                    if (cur_h > strip_h) cur_h = strip_h;
                    cur_b = cur_h * dst_stride;
                    ndw   = (cur_b + 3u) >> 2;
                    sptr  = sbase + (by + ry) * spitch + bx * bpp;
                    cb_ensure(ctx, 12u + ndw);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                    cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                    cb_push(ctx, bx); cb_push(ctx, by + ry); cb_push(ctx, bz + sz);
                    cb_push(ctx, bw); cb_push(ctx, cur_h); cb_push(ctx, 1u);
                    ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
                    outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
                    if (spitch == dst_stride) {
                        d3d_memcpy(outp, sptr, cur_b);
                    } else {
                        for (r = 0u; r < cur_h; r++) {
                            d3d_memcpy(outp + r * dst_stride, sptr + r * spitch, dst_stride);
                        }
                    }
                    ctx->cb_dwords += ndw;
                }
            }
        } else if (ts->tex_backing && dst_slice <= ts->tex_backing_sz) {
            uint32_t max_sl = ts->tex_backing_sz / dst_slice;
            if (max_sl == 0u) max_sl = 1u;
            for (sz = 0u; sz < bd; ) {
                uint32_t cur_d = bd - sz, k;
                uint8_t *dstp = (uint8_t *)ts->tex_backing;
                if (cur_d > max_sl) cur_d = max_sl;
                if (flushed_for_dma && !*flushed_for_dma) { cb_flush(ctx); *flushed_for_dma = 1; }
                if (ts->tex_is_vol && bx == 0u && by == 0u &&
                    spitch == dst_stride && eff_sp == dst_slice) {
                    d3d_memcpy(dstp, src_base + (bz + sz) * eff_sp, cur_d * dst_slice);
                } else {
                    for (k = 0u; k < cur_d; k++) {
                        const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz + k) * eff_sp) : src_base)
                                              + by * spitch + bx * bpp;
                        uint8_t *dp = dstp + k * dst_slice;
                        if (spitch == dst_stride) {
                            d3d_memcpy(dp, sptr, dst_slice);
                        } else {
                            for (ry = 0u; ry < bh; ry++) {
                                d3d_memcpy(dp + ry * dst_stride, sptr + ry * spitch, dst_stride);
                            }
                        }
                    }
                }
                gpu_xfer_to_3d_box(ctx, ts->tex_res_id, lv, bx, by, bz + sz,
                                   bw, bh, cur_d, dst_stride, dst_slice, 0u);
                sz += cur_d;
            }
        }
        return;
    }

    /* Fallback CPU-converted BGRA8 path (RTTs, color-keyed textures, PAL8, DXT2/4, L6V5U5, etc.) */
    {
        uint32_t dst_stride, dst_slice, total_b, eff_sp, src_bpp;
        if (ts->ddpf.dwFlags & DDPF_FOURCC) {
            bx = 0u; by = 0u; bw = full_w; bh = full_h;
        }
        src_bpp    = (ts->ddpf.dwFlags & DDPF_FOURCC) ? 0u : (ts->ddpf.dwRGBBitCount >> 3);
        dst_stride = bw * 4u;
        dst_slice  = dst_stride * bh;
        total_b    = dst_slice * bd;
        eff_sp     = slice_pitch ? slice_pitch : (spitch * full_h);
        if (total_b <= INLINE_WRITE_MAX) {
            uint32_t ndw = (total_b + 3u) >> 2;
            uint32_t *outp;
            cb_ensure(ctx, 12u + ndw);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
            cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
            cb_push(ctx, dst_stride); cb_push(ctx, dst_slice);
            cb_push(ctx, bx); cb_push(ctx, by); cb_push(ctx, bz);
            cb_push(ctx, bw); cb_push(ctx, bh); cb_push(ctx, bd);
            outp = &ctx->cb[ctx->cb_dwords];
            for (sz = 0u; sz < bd; sz++) {
                const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base)
                                      + by * spitch + bx * src_bpp;
                convert_ddpf_to_bgra8(&ts->ddpf, ck_lcl, pal, pal_has_alpha,
                                      sptr, spitch, outp + sz * (bw * bh), bw, bh, want_ck);
            }
            ctx->cb_dwords += ndw;
        } else if (!(ts->ddpf.dwFlags & DDPF_FOURCC) && dst_stride > 0u && dst_stride <= INLINE_WRITE_MAX) {
            uint32_t strip_h = INLINE_WRITE_MAX / dst_stride;
            if (strip_h == 0u) strip_h = 1u;
            for (sz = 0u; sz < bd; sz++) {
                const uint8_t *sbase = ts->tex_is_vol ? (src_base + (bz + sz) * eff_sp) : src_base;
                for (ry = 0u; ry < bh; ry += strip_h) {
                    uint32_t cur_h = bh - ry;
                    uint32_t cur_b, ndw;
                    uint32_t *outp;
                    if (cur_h > strip_h) cur_h = strip_h;
                    cur_b = cur_h * dst_stride;
                    ndw   = (cur_b + 3u) >> 2;
                    cb_ensure(ctx, 12u + ndw);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
                    cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
                    cb_push(ctx, dst_stride); cb_push(ctx, cur_b);
                    cb_push(ctx, bx); cb_push(ctx, by + ry); cb_push(ctx, bz + sz);
                    cb_push(ctx, bw); cb_push(ctx, cur_h); cb_push(ctx, 1u);
                    outp = &ctx->cb[ctx->cb_dwords];
                    convert_ddpf_to_bgra8(&ts->ddpf, ck_lcl, pal, pal_has_alpha,
                                          sbase + (by + ry) * spitch + bx * src_bpp,
                                          spitch, outp, bw, cur_h, want_ck);
                    ctx->cb_dwords += ndw;
                }
            }
        } else if (ts->tex_backing && dst_slice <= ts->tex_backing_sz) {
            uint32_t max_sl = ts->tex_backing_sz / dst_slice;
            if (max_sl == 0u) max_sl = 1u;
            for (sz = 0u; sz < bd; ) {
                uint32_t cur_d = bd - sz, k;
                if (cur_d > max_sl) cur_d = max_sl;
                if (flushed_for_dma && !*flushed_for_dma) { cb_flush(ctx); *flushed_for_dma = 1; }
                for (k = 0u; k < cur_d; k++) {
                    const uint8_t *sptr = (ts->tex_is_vol ? (src_base + (bz + sz + k) * eff_sp) : src_base)
                                          + by * spitch + bx * src_bpp;
                    convert_ddpf_to_bgra8(&ts->ddpf, ck_lcl, pal, pal_has_alpha,
                                          sptr, spitch, ts->tex_backing + k * (bw * bh), bw, bh, want_ck);
                }
                gpu_xfer_to_3d_box(ctx, ts->tex_res_id, lv, bx, by, bz + sz,
                                   bw, bh, cur_d, dst_stride, dst_slice, 0u);
                sz += cur_d;
            }
        }
    }
}

/* Fill an omitted cubemap face mip level with opaque black in the texture's native or BGRA8 format */
static void tex_fill_opaque_black_buf(const d3d_surf_t *ts, uint8_t *dst, uint32_t dst_bytes,
                                      uint32_t mw, uint32_t mh) {
    uint32_t i, n;
    if (!ts->tex_is_native || ts->tex_pipe_fmt == PIPE_FORMAT_B8G8R8A8_UNORM) {
        uint32_t *p32 = (uint32_t *)dst;
        n = mw * mh;
        for (i = 0u; i < n; i++) p32[i] = 0xFF000000u;
    } else if (ts->tex_pipe_fmt == PIPE_FORMAT_B5G5R5A1_UNORM ||
               ts->tex_pipe_fmt == PIPE_FORMAT_B4G4R4A4_UNORM ||
               (ts->tex_pipe_fmt == PIPE_FORMAT_R8G8_UNORM && ts->tex_swizzle == VGL_SWIZ_XXXY)) {
        uint16_t *p16 = (uint16_t *)dst;
        uint16_t val = (ts->tex_pipe_fmt == PIPE_FORMAT_B5G5R5A1_UNORM) ? 0x8000u
                       : ((ts->tex_pipe_fmt == PIPE_FORMAT_B4G4R4A4_UNORM) ? 0xF000u : 0xFF00u);
        n = mw * mh;
        for (i = 0u; i < n; i++) p16[i] = val;
    } else if (ts->tex_pipe_fmt == PIPE_FORMAT_DXT3_RGBA) {
        uint32_t nblk = dst_bytes >> 4;
        d3d_zero(dst, dst_bytes);
        for (i = 0u; i < nblk; i++) {
            uint32_t *b32 = (uint32_t *)(dst + i * 16u);
            b32[0] = 0xFFFFFFFFu;
            b32[1] = 0xFFFFFFFFu;
        }
    } else if (ts->tex_pipe_fmt == PIPE_FORMAT_DXT5_RGBA) {
        uint32_t nblk = dst_bytes >> 4;
        d3d_zero(dst, dst_bytes);
        for (i = 0u; i < nblk; i++) {
            dst[i * 16u + 0u] = 0xFFu;
            dst[i * 16u + 1u] = 0xFFu;
        }
    } else {
        d3d_zero(dst, dst_bytes);
    }
}

static void tex_fill_black_layer(d3d_ctx_t *ctx, d3d_surf_t *ts, uint32_t lv, uint32_t layer,
                                 uint32_t mw, uint32_t mh, int *flushed_for_dma) {
    uint32_t dst_stride, dst_bytes;
    if (!ctx || !ts || !ts->tex_res_id || !mw || !mh) return;
    if (ts->tex_is_native && ts->tex_is_dxt) {
        uint32_t blk_sz = ts->tex_elem_sz ? (uint32_t)ts->tex_elem_sz : 8u;
        dst_stride = ((mw + 3u) >> 2) * blk_sz;
        dst_bytes  = ((mh + 3u) >> 2) * dst_stride;
    } else {
        uint32_t bpp = ts->tex_is_native ? (uint32_t)ts->tex_elem_sz : 4u;
        dst_stride = mw * bpp;
        dst_bytes  = dst_stride * mh;
    }
    if (dst_bytes <= INLINE_WRITE_MAX) {
        uint32_t ndw = (dst_bytes + 3u) >> 2;
        uint8_t *outp;
        cb_ensure(ctx, 12u + ndw);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw));
        cb_push(ctx, ts->tex_res_id); cb_push(ctx, lv); cb_push(ctx, 0u);
        cb_push(ctx, dst_stride); cb_push(ctx, dst_bytes);
        cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, layer);
        cb_push(ctx, mw); cb_push(ctx, mh); cb_push(ctx, 1u);
        ctx->cb[ctx->cb_dwords + ndw - 1u] = 0u;
        outp = (uint8_t *)&ctx->cb[ctx->cb_dwords];
        tex_fill_opaque_black_buf(ts, outp, dst_bytes, mw, mh);
        ctx->cb_dwords += ndw;
    } else if (ts->tex_backing && dst_bytes <= ts->tex_backing_sz) {
        if (flushed_for_dma && !*flushed_for_dma) { cb_flush(ctx); *flushed_for_dma = 1; }
        tex_fill_opaque_black_buf(ts, (uint8_t *)ts->tex_backing, dst_bytes, mw, mh);
        gpu_xfer_to_3d_box(ctx, ts->tex_res_id, lv, 0u, 0u, layer, mw, mh, 1u, dst_stride, dst_bytes, 0u);
    }
}

/* [2.3 + DX8 Ph2.3 + Wave C] Ensure VirGL GPU texture resource (2D, CUBE, or 3D Volume) using
 * native PIPE_FORMAT_* for non-RTT non-colorkey textures and BGRA8 for RTT/colorkey/legacy formats. */
int surf_ensure_gpu_tex(d3d_ctx_t *ctx, d3d_surf_t *ts, int require_rt, int want_ck,
                               LPDDRAWI_DDRAWSURFACE_LCL *out_mips, uint32_t *out_nmips) {
    LPDDRAWI_DDRAWSURFACE_LCL tmp_mips[12];
    LPDDRAWI_DDRAWSURFACE_LCL *mp = out_mips ? out_mips : tmp_mips;
    int is_cube, is_vol, want_rt;
    uint32_t nmips = 1u, vol_d = 1u, f;
    uint32_t want_fmt, want_swiz, elem_or_blk;
    int is_native, is_dxt, is_snorm;

    if (!ctx || !ts || ts->width == 0u || ts->height == 0u) return 0;
    is_vol  = (ts->is_volume != 0u) ? 1 : 0;
    vol_d   = is_vol ? (ts->depth ? (uint32_t)ts->depth : 1u) : 1u;
    want_rt = (!is_vol && (require_rt || (ts->caps & DDSCAPS_3DDEVICE))) ? 1 : 0;
    /* Fast O(1) path BEFORE 140-line ddpf_to_native_virgl_fmt() + cubemap face scan! */
    if (__builtin_expect(ts->tex_res_id && ts->tex_sview && ts->owner_ctx == ctx &&
                         !ts->is_zs_res && !out_mips &&
                         ts->tex_w == ts->width && ts->tex_h == ts->height &&
                         ts->tex_d == vol_d && ts->tex_is_vol == (uint8_t)is_vol &&
                         ts->tex_ck_key == (uint8_t)(want_ck ? 1u : 0u) &&
                         (!want_rt || ts->tex_bind_rt) &&
                         (!ts->tex_native_failed || !ts->tex_is_native), 1)) {
        if (out_nmips) *out_nmips = ts->tex_levels ? ts->tex_levels : 1u;
        return 1;
    }
    is_cube = (!is_vol && ts->is_cubemap && ts->width == ts->height) ? 1 : 0;
    if (is_cube && !want_rt) {
        for (f = 0u; f < 6u; f++) {
            if (ts->is_dx8_snap) {
                if (ts->cube_face_caps[f] & DDSCAPS_3DDEVICE) {
                    want_rt = 1;
                    break;
                }
            } else if (ts->cube_faces[f] && (ts->cube_faces[f]->ddsCaps.dwCaps & DDSCAPS_3DDEVICE)) {
                want_rt = 1;
                break;
            }
        }
    }

    if (!ts->tex_native_failed) {
        is_native = ddpf_to_native_virgl_fmt(&ts->ddpf, want_rt, is_vol, want_ck,
                                             &want_fmt, &want_swiz, &elem_or_blk,
                                             &is_dxt, &is_snorm);
    } else {
        is_native   = 0;
        want_fmt    = PIPE_FORMAT_B8G8R8A8_UNORM;
        want_swiz   = VGL_SWIZ_XYZW;
        elem_or_blk = 4u;
        is_dxt      = 0;
        is_snorm    = 0;
    }

    /* Fast O(1) path when already allocated with matching context, dimensions, format, target & RT bind */
    if (ts->tex_res_id && ts->tex_sview && ts->owner_ctx == ctx && !ts->is_zs_res &&
        ts->tex_w == ts->width && ts->tex_h == ts->height &&
        ts->tex_d == vol_d && ts->tex_is_vol == (uint8_t)is_vol &&
        ts->tex_pipe_fmt == want_fmt && ts->tex_swizzle == want_swiz &&
        ts->tex_is_native == (uint8_t)is_native &&
        (!want_rt || ts->tex_bind_rt) && !out_mips) {
        if (out_nmips) *out_nmips = ts->tex_levels ? ts->tex_levels : 1u;
        return 1;
    }

    if (ts->is_dx8_snap) {
        if (is_cube) {
            nmips = ts->snap_nmips ? (uint32_t)ts->snap_nmips : 1u;
            for (f = 0u; f < 6u; f++) {
                if (ts->cube_face_surfs[f] && ts->cube_face_surfs[f]->snap_nmips > 0u) {
                    nmips = (uint32_t)ts->cube_face_surfs[f]->snap_nmips;
                    break;
                }
            }
        } else {
            nmips = ts->snap_nmips ? (uint32_t)ts->snap_nmips : 1u;
        }
    } else if (is_cube) {
        LPDDRAWI_DDRAWSURFACE_LCL first_face = ts->surf_lcl;
        for (f = 0u; f < 6u; f++) {
            if (ts->cube_faces[f]) { first_face = ts->cube_faces[f]; break; }
        }
        if (first_face) nmips = collect_mip_chain(first_face, mp);
    } else if (ts->surf_lcl) {
        nmips = collect_mip_chain(ts->surf_lcl, mp);
    }
    if (nmips == 0u) nmips = 1u;
    /* [DX9] AUTOGENMIPMAP / LIGHTWEIGHTMIPMAP expose only level 0 in CreateSurfaceEx; compute full mip chain! */
    if (!is_vol && nmips == 1u && (ts->dx9_flags & (D3D_SURF_DX9_AUTOGEN | D3D_SURF_DX9_LIGHTMIP))) {
        uint32_t mw = ts->width, mh = ts->height;
        while ((mw > 1u || mh > 1u) && nmips < 13u) {
            if (mw > 1u) mw >>= 1;
            if (mh > 1u) mh >>= 1;
            nmips++;
        }
    }
    if (out_nmips) *out_nmips = nmips;

    if (ts->tex_res_id && (ts->owner_ctx != ctx || ts->is_zs_res || ts->tex_levels != nmips ||
                           ts->tex_w != ts->width || ts->tex_h != ts->height ||
                           ts->tex_d != vol_d || ts->tex_is_vol != (uint8_t)is_vol ||
                           ts->tex_pipe_fmt != want_fmt || ts->tex_swizzle != want_swiz ||
                           ts->tex_is_native != (uint8_t)is_native ||
                           (want_rt && !ts->tex_bind_rt))) {
        surf_release_gpu_tex(ts);
        ts->tex_dirty = 1;
        if (is_cube) ts->cube_dirty_mask = 0x3Fu;
    }

    if (!ts->tex_res_id) {
        viogpu_res_info_t rinfo;
        uint32_t backing_sz = 0u;
        uint32_t bind = VIRGL_BIND_SAMPLER_VIEW | (want_rt ? VIRGL_BIND_RENDER_TARGET : 0u);
        int ok = 0, attempt;
        for (attempt = 0; attempt < 2; attempt++) {
            uint32_t slice0_bytes = is_dxt
                ? (((ts->width + 3u) >> 2) * ((ts->height + 3u) >> 2) * elem_or_blk)
                : (ts->width * ts->height * elem_or_blk);
            if (is_vol) {
                uint64_t vol0 = (uint64_t)slice0_bytes * (uint64_t)vol_d;
                if (vol0 <= (uint64_t)INLINE_WRITE_MAX) {
                    backing_sz = 0u;
                } else if (vol0 <= (uint64_t)(16u * 1024u * 1024u)) {
                    backing_sz = (uint32_t)vol0;
                } else {
                    backing_sz = (slice0_bytes > (16u * 1024u * 1024u)) ? slice0_bytes : (16u * 1024u * 1024u);
                }
                ok = gpu_create_res_3d(ctx, VIRGL_PIPE_TEXTURE_3D, want_fmt,
                                       VIRGL_BIND_SAMPLER_VIEW, ts->width, ts->height, vol_d, 1u,
                                       nmips - 1u, backing_sz, &rinfo);
                if (!ok && backing_sz > slice0_bytes) {
                    backing_sz = slice0_bytes;
                    ok = gpu_create_res_3d(ctx, VIRGL_PIPE_TEXTURE_3D, want_fmt,
                                           VIRGL_BIND_SAMPLER_VIEW, ts->width, ts->height, vol_d, 1u,
                                           nmips - 1u, backing_sz, &rinfo);
                }
            } else {
                backing_sz = (want_rt || slice0_bytes > INLINE_WRITE_MAX) ? slice0_bytes : 0u;
                if (is_cube) {
                    ok = gpu_create_res_arr(ctx, VIRGL_PIPE_TEXTURE_CUBE, want_fmt,
                                            bind, ts->width, ts->height, 6u, nmips - 1u, backing_sz, &rinfo);
                } else {
                    ok = gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, want_fmt,
                                           bind, ts->width, ts->height, nmips - 1u, backing_sz, &rinfo);
                }
            }
            if (!ok && ctx->zombie_n > 0u) {
                ctx_drain_zombies(ctx, 1);
                if (is_vol) {
                    ok = gpu_create_res_3d(ctx, VIRGL_PIPE_TEXTURE_3D, want_fmt,
                                           VIRGL_BIND_SAMPLER_VIEW, ts->width, ts->height, vol_d, 1u,
                                           nmips - 1u, backing_sz, &rinfo);
                } else if (is_cube) {
                    ok = gpu_create_res_arr(ctx, VIRGL_PIPE_TEXTURE_CUBE, want_fmt,
                                            bind, ts->width, ts->height, 6u, nmips - 1u, backing_sz, &rinfo);
                } else {
                    ok = gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, want_fmt,
                                           bind, ts->width, ts->height, nmips - 1u, backing_sz, &rinfo);
                }
            }
            if (ok || !is_native) break;
            ts->tex_native_failed = 1u;
            is_native   = 0;
            want_fmt    = PIPE_FORMAT_B8G8R8A8_UNORM;
            want_swiz   = VGL_SWIZ_XYZW;
            elem_or_blk = 4u;
            is_dxt      = 0;
            is_snorm    = 0;
        }
        if (ok) {
            ts->owner_ctx         = ctx;
            ts->tex_res_id        = rinfo.res_id;
            ts->tex_backing       = (uint32_t *)(uintptr_t)rinfo.backing_linear;
            ts->tex_backing_sz    = backing_sz;
            ts->tex_w             = ts->width;
            ts->tex_h             = ts->height;
            ts->tex_d             = (uint16_t)vol_d;
            ts->tex_is_vol        = (uint8_t)is_vol;
            ts->tex_levels        = nmips;
            ts->tex_bind_rt       = (uint8_t)want_rt;
            ts->tex_pipe_fmt      = want_fmt;
            ts->tex_swizzle       = want_swiz;
            ts->tex_is_native     = (uint8_t)is_native;
            ts->tex_is_dxt        = (uint8_t)is_dxt;
            ts->tex_is_snorm      = (uint8_t)is_snorm;
            ts->tex_elem_sz       = (uint8_t)elem_or_blk;
            ts->tex_uploaded_once = 0u;
            ts->tex_ck_key        = (uint8_t)(want_ck ? 1u : 0u);
            ts->is_zs_res         = 0u;
            ts->gpu_dirty         = 0u;
            ts->cube_gpu_dirty    = 0u;
            ts->rtt_mip0_only     = 0u;
            ts->tex_sview         = ctx->next_handle++;
            ts->tex_dirty         = 1;
            if (is_cube) ts->cube_dirty_mask = 0x3Fu;

            cb_ensure(ctx, 7u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
            cb_push(ctx, ts->tex_sview);
            cb_push(ctx, ts->tex_res_id);
            cb_push(ctx, want_fmt);
            cb_push(ctx, is_cube ? (0u | (5u << 16)) : 0u);
            cb_push(ctx, ((nmips - 1u) & 0xFFu) << 8); /* first_level=0 | last_level=nmips-1 */
            cb_push(ctx, want_swiz);
        } else {
            d3d_dbg_event(is_vol ? "VOL_CREATE_FAIL" : (is_cube ? "CUBE_CREATE_FAIL" : "TEX_CREATE_FAIL"),
                          ts->handle, ts->width, ts->height);
            return 0;
        }
    }
    return (ts->tex_res_id && ts->tex_sview) ? 1 : 0;
}

/* [2.3] Auxiliary level-0-only sampler view for mipmapped RTTs when only level 0 was GPU-rendered */
static uint32_t surf_ensure_sview_lvl0(d3d_ctx_t *ctx, d3d_surf_t *ts) {
    if (!ctx || !ts || !ts->tex_res_id) return 0u;
    if (!ts->tex_sview_lvl0) {
        uint32_t layers = (ts->is_cubemap && ts->width == ts->height) ? (0u | (5u << 16)) : 0u;
        uint32_t fmt    = ts->tex_pipe_fmt ? ts->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM;
        uint32_t swiz   = ts->tex_pipe_fmt ? ts->tex_swizzle : VGL_SWIZ_XYZW;
        ts->tex_sview_lvl0 = ctx->next_handle++;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(ctx, ts->tex_sview_lvl0);
        cb_push(ctx, ts->tex_res_id);
        cb_push(ctx, fmt);
        cb_push(ctx, layers);
        cb_push(ctx, 0u); /* first_level=0 | last_level=0 */
        cb_push(ctx, swiz);
    }
    return ts->tex_sview_lvl0;
}

/* [2.3] Dedicated pure-VRAM Z24S8 resource per RTT Z-buffer surface (preserves main bb_zs_res_id intact!) */
uint32_t surf_ensure_zs_gpu(d3d_ctx_t *ctx, d3d_surf_t *zs, uint32_t min_w, uint32_t min_h) {
    uint32_t zw, zh;
    if (!ctx || !zs) return 0u;
    zw = zs->width  ? zs->width  : min_w;
    zh = zs->height ? zs->height : min_h;
    if (zw < min_w) zw = min_w;
    if (zh < min_h) zh = min_h;
    if (zw == 0u) zw = 64u;
    if (zh == 0u) zh = 64u;

    if (zs->tex_res_id && (zs->owner_ctx != ctx || !zs->is_zs_res ||
                           zs->tex_w < zw || zs->tex_h < zh)) {
        surf_release_gpu_tex(zs);
    }
    if (!zs->tex_res_id) {
        viogpu_res_info_t rinfo;
        uint32_t bsz = zw * zh * 4u;
        if (!gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, VIRGL_FORMAT_S8_UINT_Z24_UNORM,
                               VIRGL_BIND_DEPTH_STENCIL, zw, zh, 0u, bsz, &rinfo)) {
            return 0u;
        }
        zs->owner_ctx       = ctx;
        zs->tex_res_id      = rinfo.res_id;
        zs->tex_backing     = (uint32_t *)(uintptr_t)rinfo.backing_linear;
        zs->tex_backing_sz  = rinfo.backing_linear ? bsz : 0u;
        zs->tex_w           = zw;
        zs->tex_h           = zh;
        zs->is_zs_res       = 1u;
        zs->rtt_surf_res_id = rinfo.res_id;
        zs->rtt_surf_h      = ctx->next_handle++;

        cb_ensure(ctx, 6u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
        cb_push(ctx, zs->rtt_surf_h);
        cb_push(ctx, zs->tex_res_id);
        cb_push(ctx, VIRGL_FORMAT_S8_UINT_Z24_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
    }
    return zs->rtt_surf_h;
}

/* [2.3] Unbind RTT sampler views BEFORE binding RTT as an FBO color attachment (prevents GL feedback loop!) */
void ctx_unbind_rtt_from_samplers(d3d_ctx_t *ctx, d3d_surf_t *rtt_owner) {
    uint32_t s;
    int changed = 0, vtx_changed = 0;
    if (!ctx || !rtt_owner || !ctx->white_sview) return;
    if (!rtt_owner->tex_sview && !rtt_owner->tex_sview_lvl0 &&
        !(ctx->dx9 && rtt_owner->tex_res_id)) return;
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        uint32_t bsv = ctx->bound_sview[s];
        if ((rtt_owner->tex_sview && bsv == rtt_owner->tex_sview) ||
            (rtt_owner->tex_sview_lvl0 && bsv == rtt_owner->tex_sview_lvl0) ||
            (ctx->dx9 && rtt_owner->tex_res_id &&
             viogpu_dx9_sview_matches_res(ctx->dx9, rtt_owner->tex_res_id, bsv))) {
            ctx->bound_sview[s] = ctx->white_sview;
            changed = 1;
        }
    }
    if (ctx->dx9 && ctx->dx9->ext_sview_active) {
        for (s = 0u; s < 8u; s++) {
            uint32_t bsv = ctx->dx9->bound_ext_sview[s];
            if ((rtt_owner->tex_sview && bsv == rtt_owner->tex_sview) ||
                (rtt_owner->tex_sview_lvl0 && bsv == rtt_owner->tex_sview_lvl0) ||
                (rtt_owner->tex_res_id &&
                 viogpu_dx9_sview_matches_res(ctx->dx9, rtt_owner->tex_res_id, bsv))) {
                changed = 1;
                break;
            }
        }
    }
    if (ctx->dx9 && ctx->dx9->vtx_sview_active) {
        uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
        for (s = 0u; s < 4u; s++) {
            uint32_t bsv = ctx->dx9->bound_vtx_sview[s];
            if ((rtt_owner->tex_sview && bsv == rtt_owner->tex_sview) ||
                (rtt_owner->tex_sview_lvl0 && bsv == rtt_owner->tex_sview_lvl0) ||
                (rtt_owner->tex_res_id &&
                 viogpu_dx9_sview_matches_res(ctx->dx9, rtt_owner->tex_res_id, bsv))) {
                ctx->dx9->bound_vtx_sview[s] = fb_vsv;
                vtx_changed = 1;
            }
        }
    }
    if (changed) {
        cb_ensure(ctx, 3u + MAX_TEX_STAGES);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + MAX_TEX_STAGES));
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        cb_push(ctx, 0u);
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            uint32_t v = ctx->bound_sview[s] ? ctx->bound_sview[s] : ctx->white_sview;
            cb_push(ctx, v);
            ctx->bound_sview[s] = v;
        }
        if (ctx->dx9 && ctx->dx9->ext_sview_active) {
            for (s = 0u; s < 8u; s++) ctx->dx9->bound_ext_sview[s] = 0u;
            ctx->dx9->ext_sview_active = 0u;
        }
        ctx->dirty |= CTX_DIRTY_TEX;
    }
    if (vtx_changed) {
        uint32_t fb_vsv = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 6u));
        cb_push(ctx, PIPE_SHADER_VERTEX);
        cb_push(ctx, 0u);
        for (s = 0u; s < 4u; s++) {
            uint32_t v = ctx->dx9->bound_vtx_sview[s] ? ctx->dx9->bound_vtx_sview[s] : fb_vsv;
            cb_push(ctx, v);
            ctx->dx9->bound_vtx_sview[s] = v;
        }
        ctx->dx9->vtx_tex_dirty = 1u;
    }
}

static inline int is_surf_rtt(const d3d_ctx_t *ctx, const d3d_surf_t *s) {
    if (!s || s->width == 0u || s->height == 0u) return 0;
    if (s->caps & (DDSCAPS_PRIMARYSURFACE | DDSCAPS_BACKBUFFER | DDSCAPS_FLIP)) return 0;
    if (s->caps & DDSCAPS_TEXTURE) return 1;
    if (ctx && ctx->bb_surf && s != ctx->bb_surf && (s->caps & DDSCAPS_3DDEVICE)) return 1;
    return 0;
}

static void ctx_mark_rt_dirty_3d(d3d_ctx_t *ctx);

/* [2.3] Unified Zero-Readback Render Target Switcher (Backbuffer, 2D RTT, Mip RTT, & Cubemap Face RTT!) */
int ctx_set_render_target(d3d_ctx_t *ctx, d3d_surf_t *new_rt, d3d_surf_t *new_zs) {
    int is_rtt = is_surf_rtt(ctx, new_rt);
    uint32_t target_rt_res_id = 0u, target_rt_surf_h = 0u, target_zs_surf_h = 0u;
    uint32_t new_w = 0u, new_h = 0u, old_w = ctx->rt_w, old_h = ctx->rt_h;
    d3d_surf_t *rtt_owner = NULL;
    int needs_up = 0, fresh_offscreen_rt = 0, fbo_changed = 0;

    /* Fast O(1) no-op when binding exact same RT and Z-buffer while FBO is already valid */
    if (new_rt == ctx->rt_surf && new_zs == ctx->zs_surf &&
        ctx->active_rt_res_id != 0u && ctx->active_rt_surf_h != 0u && !ctx->fb_dirty) {
        return 1;
    }

    /* Only sync previous backbuffer if switching between TWO distinct non-texture non-flip offscreen RTs!
     * NEVER read back when switching to/from RTTs or rotating DDSCAPS_FLIP flip-chain buffers! */
    {
        int switched_bb = (!is_rtt && ctx->bb_surf && new_rt && new_rt != ctx->bb_surf &&
                           !((ctx->bb_surf->caps & DDSCAPS_FLIP) && (new_rt->caps & DDSCAPS_FLIP)));
        if (switched_bb && ctx->bb_dirty_3d) {
            ctx_sync_bb_to_ddraw(ctx);
        }
        if (!is_rtt && switched_bb) {
            /* Force upload when returning to another distinct non-flip offscreen RT sharing bb_res_id */
            if (new_rt) new_rt->cpu_dirty_2d = 1u;
        }
    }

    if (is_rtt) {
        if ((new_rt->cube_root && new_rt->cube_root->used) || new_rt->is_cubemap) {
            /* Dynamic Cubemap Face RTT (face 0..5, mip level 0 or sublevel) */
            d3d_surf_t *root = (new_rt->cube_root && new_rt->cube_root->used) ? new_rt->cube_root : new_rt;
            uint32_t face = (new_rt->cube_face < 6u) ? (uint32_t)new_rt->cube_face : 0u;
            uint32_t lv   = (uint32_t)new_rt->mip_level;
            uint8_t  fbit = (uint8_t)(1u << face);

            if (!surf_ensure_gpu_tex(ctx, root, 1, 0, NULL, NULL)) return 0;
            if (lv == 0u) {
                if (!root->rtt_cube_surf[face]) {
                    root->rtt_cube_surf[face] = ctx->next_handle++;
                    cb_ensure(ctx, 6u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
                    cb_push(ctx, root->rtt_cube_surf[face]);
                    cb_push(ctx, root->tex_res_id);
                    cb_push(ctx, root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM);
                    cb_push(ctx, 0u);
                    cb_push(ctx, face | (face << 16));
                }
                target_rt_surf_h = root->rtt_cube_surf[face];
                needs_up = (new_rt->cpu_dirty_2d ||
                            ((root->cube_dirty_mask & fbit) && !(root->cube_gpu_dirty & fbit))) ? 1 : 0;
            } else {
                if (new_rt->rtt_surf_h &&
                    (new_rt->owner_ctx != ctx || new_rt->rtt_surf_res_id != root->tex_res_id)) {
                    surf_release_gpu_tex(new_rt);
                }
                if (!new_rt->rtt_surf_h) {
                    new_rt->owner_ctx       = ctx;
                    new_rt->rtt_surf_res_id = root->tex_res_id;
                    new_rt->rtt_surf_h      = ctx->next_handle++;
                    cb_ensure(ctx, 6u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
                    cb_push(ctx, new_rt->rtt_surf_h);
                    cb_push(ctx, root->tex_res_id);
                    cb_push(ctx, root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM);
                    cb_push(ctx, lv);
                    cb_push(ctx, face | (face << 16));
                }
                target_rt_surf_h = new_rt->rtt_surf_h;
                needs_up = (new_rt->cpu_dirty_2d || (new_rt->tex_dirty && !new_rt->gpu_dirty)) ? 1 : 0;
            }
            target_rt_res_id = root->tex_res_id;
            rtt_owner        = root;
            new_w            = new_rt->width  ? new_rt->width  : root->width;
            new_h            = new_rt->height ? new_rt->height : root->height;
        } else {
            /* 2D RTT (top-level or mipmap sublevel) */
            d3d_surf_t *root = (new_rt->mip_level > 0u && new_rt->mip_root && new_rt->mip_root->used)
                               ? new_rt->mip_root : new_rt;
            uint32_t lv = (root != new_rt) ? (uint32_t)new_rt->mip_level : 0u;
            int had_res = (root->tex_res_id != 0u && root->owner_ctx == ctx) ? 1 : 0;

            if (!surf_ensure_gpu_tex(ctx, root, 1, 0, NULL, NULL)) return 0;
            if (new_rt != root && new_rt->rtt_surf_h &&
                (new_rt->owner_ctx != ctx || new_rt->rtt_surf_res_id != root->tex_res_id)) {
                surf_release_gpu_tex(new_rt);
            }
            if (!new_rt->rtt_surf_h) {
                new_rt->owner_ctx       = ctx;
                new_rt->rtt_surf_res_id = root->tex_res_id;
                new_rt->rtt_surf_h      = ctx->next_handle++;
                cb_ensure(ctx, 6u);
                cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
                cb_push(ctx, new_rt->rtt_surf_h);
                cb_push(ctx, root->tex_res_id);
                cb_push(ctx, root->tex_pipe_fmt ? root->tex_pipe_fmt : PIPE_FORMAT_B8G8R8A8_UNORM);
                cb_push(ctx, lv);
                cb_push(ctx, 0u);
            }
            target_rt_res_id = root->tex_res_id;
            target_rt_surf_h = new_rt->rtt_surf_h;
            rtt_owner        = root;
            new_w            = new_rt->width  ? new_rt->width  : root->width;
            new_h            = new_rt->height ? new_rt->height : root->height;
            if (!had_res && !(new_rt->caps & DDSCAPS_TEXTURE) && !new_rt->cpu_dirty_2d && !new_rt->gpu_dirty) {
                /* Brand-new untouched offscreen RT: initialize GPU RT to black rather than uploading
                 * uninitialized freed VRAM (prevents stale VRAM leaking into sub-rect Clears!). */
                fresh_offscreen_rt = 1;
                needs_up           = 0;
            } else {
                needs_up = (new_rt->cpu_dirty_2d || (new_rt->tex_dirty && !new_rt->gpu_dirty)) ? 1 : 0;
            }
        }
    } else {
        /* Persistent Backbuffer / Primary (O(1) no-op if size unchanged!) */
        uint32_t w = (new_rt && new_rt->width)  ? new_rt->width  : (ctx->bb_w ? ctx->bb_w : 640u);
        uint32_t h = (new_rt && new_rt->height) ? new_rt->height : (ctx->bb_h ? ctx->bb_h : 480u);
        if (!ctx_ensure_bb_size(ctx, w, h)) return 0;
        target_rt_res_id = ctx->bb_res_id;
        target_rt_surf_h = ctx->bb_surf_h;
        new_w            = ctx->bb_w;
        new_h            = ctx->bb_h;
        if (new_rt) {
            ctx->bb_surf     = new_rt;
            ctx->last_bb_lcl = new_rt->is_dx8_snap ? NULL : new_rt->surf_lcl;
            ctx->last_bb_hdl = new_rt->handle;
        }
        needs_up         = (new_rt && new_rt->cpu_dirty_2d) ? 1 : 0;
    }

    /* Per-Z-buffer depth-stencil resolution: sync any other context owning dirty GPU depth for
     * new_zs (e.g. multi-device sharing one RT/Z surface!), then reuse bb_zs_surf_h or allocate per-Z */
    if (new_zs) {
        int other_synced = 0;
        {
            DWORD pid = GetCurrentProcessId();
            int ci;
            for (ci = 0; ci < MAX_D3D_CTXS; ci++) {
                d3d_ctx_t *o;
                if (g_ctx_pids[ci] != (LONG)pid || !g_ctxs[ci] || g_ctxs[ci] == ctx) continue;
                o = g_ctxs[ci];
                if (!o->used) continue;
                if (o->bb_zs_dirty_3d && o->bb_zs_surf == new_zs) {
                    ctx_sync_bb_zs_to_ddraw(o, NULL);
                    other_synced = 1;
                }
            }
            if (new_zs->is_zs_res && new_zs->gpu_dirty && new_zs->owner_ctx && new_zs->owner_ctx != ctx) {
                surf_readback_zs_to_ddraw(new_zs);
                other_synced = 1;
            }
            if (other_synced) new_zs->cpu_dirty_2d = 1;
        }
        if (!is_rtt && ctx->bb_zs_surf_h &&
            (!ctx->bb_zs_surf || ctx->bb_zs_surf == new_zs) &&
            !new_zs->is_zs_res &&
            (!new_zs->width || (new_zs->width == ctx->bb_w && new_zs->height == ctx->bb_h))) {
            ctx->bb_zs_surf  = new_zs;
            target_zs_surf_h = ctx->bb_zs_surf_h;
        } else if (is_rtt && ctx->bb_zs_surf && new_zs == ctx->bb_zs_surf &&
                   !new_zs->is_zs_res &&
                   ctx->bb_zs_surf_h && new_w <= ctx->bb_w && new_h <= ctx->bb_h) {
            target_zs_surf_h = ctx->bb_zs_surf_h;
        } else {
            target_zs_surf_h = surf_ensure_zs_gpu(ctx, new_zs, new_w, new_h);
        }
    }

    /* Unbind RTT sampler views BEFORE emitting SET_FRAMEBUFFER_STATE to prevent GL feedback loop! */
    if (is_rtt && rtt_owner) {
        ctx_unbind_rtt_from_samplers(ctx, rtt_owner);
    }

    fbo_changed = (ctx->active_rt_surf_h != target_rt_surf_h ||
                   ctx->active_zs_surf_h != target_zs_surf_h ||
                   (ctx->dx9 && (ctx->dx9->mrt_surf_h[0] != target_rt_surf_h || ctx->dx9->mrt_is_null[0])) ||
                   ctx->fb_dirty) ? 1 : 0;

    ctx->rt_surf          = new_rt;
    ctx->zs_surf          = new_zs;
    ctx->cur_zs_smask     = (uint8_t)ctx_zs_stencil_mask(ctx);
    ctx->last_rt_lcl      = (new_rt && !new_rt->is_dx8_snap) ? new_rt->surf_lcl : NULL;
    ctx->last_rt_hdl      = new_rt ? new_rt->handle : 0u;
    ctx->last_zs_lcl      = (new_zs && !new_zs->is_dx8_snap) ? new_zs->surf_lcl : NULL;
    ctx->last_zs_hdl      = new_zs ? new_zs->handle : 0u;
    ctx->rt_is_rtt        = is_rtt;
    ctx->rt_w             = new_w;
    ctx->rt_h             = new_h;
    ctx->active_rt_res_id = target_rt_res_id;
    ctx->active_rt_surf_h = target_rt_surf_h;
    ctx->active_zs_surf_h = target_zs_surf_h;
    ctx->rt_needs_upload  = needs_up;
    ctx->zs_needs_upload  = (new_zs && new_zs->cpu_dirty_2d) ? 1 : 0;
    ctx->fb_dirty         = fbo_changed;

    if (ctx->dx9) {
        uint32_t rt0_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
        if (is_rtt) {
            if (rtt_owner && rtt_owner->tex_pipe_fmt)      rt0_fmt = rtt_owner->tex_pipe_fmt;
            else if (new_rt && new_rt->tex_pipe_fmt)       rt0_fmt = new_rt->tex_pipe_fmt;
        }
        ctx->dx9->mrt_surf[0]     = new_rt;
        ctx->dx9->mrt_res_id[0]   = target_rt_res_id;
        ctx->dx9->mrt_surf_h[0]   = target_rt_surf_h;
        ctx->dx9->mrt_pipe_fmt[0] = rt0_fmt;
        ctx->dx9->mrt_is_null[0]  = 0u;
        if (target_rt_surf_h) ctx->dx9->mrt_bound_mask |=  1u;
        else                  ctx->dx9->mrt_bound_mask &= (uint8_t)~1u;
    }

    if (fbo_changed) {
        ctx_bind_fb(ctx);
    }
    if (fresh_offscreen_rt ||
        (ctx->bb_zs_needs_zero && target_zs_surf_h && target_zs_surf_h == ctx->bb_zs_surf_h && !ctx->zs_needs_upload)) {
        uint32_t init_mask = 0u;
        if (fresh_offscreen_rt) init_mask |= PIPE_CLEAR_COLOR0;
        if (ctx->bb_zs_needs_zero && target_zs_surf_h && target_zs_surf_h == ctx->bb_zs_surf_h && !ctx->zs_needs_upload) {
            init_mask |= PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL;
            ctx->bb_zs_needs_zero = 0;
        }
        cb_ensure(ctx, 13u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, (new_w & 0xFFFFu) | ((new_h & 0xFFFFu) << 16));
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
        cb_push(ctx, init_mask);
        cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
        cb_push(ctx, 0u); cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        if (fresh_offscreen_rt) ctx_mark_rt_dirty_3d(ctx);
    }
    if (new_w != old_w || new_h != old_h || ctx->vp_w == 0u || ctx->vp_h == 0u) {
        ctx->vp_x = 0u;
        ctx->vp_y = 0u;
        ctx->vp_w = new_w;
        ctx->vp_h = new_h;
    }
    ctx->vp_dirty       = 1;
    ctx->vs_const_dirty = 1;
    ctx->dirty         |= CTX_DIRTY_BLEND | CTX_DIRTY_DSA | CTX_DIRTY_TEX | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
    if (ctx->dx9) ctx->dx9->vtx_tex_dirty = 1u;
    return 1;
}

static uint32_t d3d_blend_to_pipe(DWORD b) {
    switch (b) {
    case D3DBLEND_ZERO:            return PIPE_BLENDFACTOR_ZERO;
    case D3DBLEND_ONE:             return PIPE_BLENDFACTOR_ONE;
    case D3DBLEND_SRCCOLOR:        return PIPE_BLENDFACTOR_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR:     return PIPE_BLENDFACTOR_INV_SRC_COLOR;
    case D3DBLEND_SRCALPHA:        return PIPE_BLENDFACTOR_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA:     return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
    case D3DBLEND_DESTALPHA:       return PIPE_BLENDFACTOR_DST_ALPHA;
    case D3DBLEND_INVDESTALPHA:    return PIPE_BLENDFACTOR_INV_DST_ALPHA;
    case D3DBLEND_DESTCOLOR:       return PIPE_BLENDFACTOR_DST_COLOR;
    case D3DBLEND_INVDESTCOLOR:    return PIPE_BLENDFACTOR_INV_DST_COLOR;
    case D3DBLEND_SRCALPHASAT:     return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
    default:                       return PIPE_BLENDFACTOR_ONE;
    }
}

static uint32_t d3d_cmp_to_pipe(DWORD c) {
    switch (c) {
    case D3DCMP_NEVER:        return PIPE_FUNC_NEVER;
    case D3DCMP_LESS:         return PIPE_FUNC_LESS;
    case D3DCMP_EQUAL:        return PIPE_FUNC_EQUAL;
    case D3DCMP_LESSEQUAL:    return PIPE_FUNC_LEQUAL;
    case D3DCMP_GREATER:      return PIPE_FUNC_GREATER;
    case D3DCMP_NOTEQUAL:     return PIPE_FUNC_NOTEQUAL;
    case D3DCMP_GREATEREQUAL: return PIPE_FUNC_GEQUAL;
    default:                  return PIPE_FUNC_ALWAYS;
    }
}

static uint32_t d3d_stencil_op_to_pipe(DWORD op) {
    switch (op) {
    case D3DSTENCILOP_ZERO:    return PIPE_STENCIL_OP_ZERO;
    case D3DSTENCILOP_REPLACE: return PIPE_STENCIL_OP_REPLACE;
    case D3DSTENCILOP_INCRSAT: return PIPE_STENCIL_OP_INCR;
    case D3DSTENCILOP_DECRSAT: return PIPE_STENCIL_OP_DECR;
    case D3DSTENCILOP_INVERT:  return PIPE_STENCIL_OP_INVERT;
    case D3DSTENCILOP_INCR:    return PIPE_STENCIL_OP_INCR_WRAP;
    case D3DSTENCILOP_DECR:    return PIPE_STENCIL_OP_DECR_WRAP;
    default:                   return PIPE_STENCIL_OP_KEEP;
    }
}

static uint32_t d3d_wrap_to_pipe(DWORD a) {
    switch (a) {
    case D3DTADDRESS_CLAMP:  return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
    case D3DTADDRESS_MIRROR: return PIPE_TEX_WRAP_MIRROR_REPEAT;
    case D3DTADDRESS_BORDER: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
    case 5u:                 return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE; /* D3DTADDRESS_MIRRORONCE */
    default:                 return PIPE_TEX_WRAP_REPEAT;
    }
}

static uint32_t d3d_blendop_to_pipe(DWORD op) {
    switch (op) {
    case MY_D3DBLENDOP_SUBTRACT:    return PIPE_BLEND_SUBTRACT;
    case MY_D3DBLENDOP_REVSUBTRACT: return PIPE_BLEND_REVERSE_SUBTRACT;
    case MY_D3DBLENDOP_MIN:         return PIPE_BLEND_MIN;
    case MY_D3DBLENDOP_MAX:         return PIPE_BLEND_MAX;
    case MY_D3DBLENDOP_ADD:
    default:                        return PIPE_BLEND_ADD;
    }
}

static inline int ctx_rt_has_alpha(const d3d_ctx_t *ctx) {
    if (!ctx || !ctx->rt_surf) return 0;
    if (ctx->rt_surf->ddpf.dwFlags & DDPF_D3DFORMAT) {
        DWORD f = ctx->rt_surf->ddpf.dwFourCC;
        return (f == MY_D3DFMT_A8R8G8B8 || f == MY_D3DFMT_A8B8G8R8 ||
                f == MY_D3DFMT_A2B10G10R10 || f == MY_D3DFMT_A2R10G10B10 ||
                f == MY_D3DFMT_A16B16G16R16 || f == MY_D3DFMT_A16B16G16R16F ||
                f == MY_D3DFMT_A32B32G32R32F || f == MY_D3DFMT_A1R5G5B5 ||
                f == MY_D3DFMT_A4R4G4B4) ? 1 : 0;
    }
    return ((ctx->rt_surf->ddpf.dwFlags & DDPF_ALPHAPIXELS) &&
            ctx->rt_surf->ddpf.dwRGBAlphaBitMask != 0u) ? 1 : 0;
}

static inline uint32_t remap_blend_no_dst_alpha(uint32_t f) {
    if (f == PIPE_BLENDFACTOR_DST_ALPHA)     return PIPE_BLENDFACTOR_ONE;
    if (f == PIPE_BLENDFACTOR_INV_DST_ALPHA) return PIPE_BLENDFACTOR_ZERO;
    return f;
}

uint32_t ctx_get_or_create_blend_cso(d3d_ctx_t *ctx, uint32_t b_s0, uint32_t s2) {
    uint32_t h = 0u, hval, idx;
    if (ctx->blend_mru_h && ctx->blend_mru_s0 == b_s0 && ctx->blend_mru_s2 == s2) {
        return ctx->blend_mru_h;
    }
    {
        uint32_t key[2];
        key[0] = b_s0; key[1] = s2;
        hval = hash_dwords(key, 2u);
        idx  = hval & STATE_CACHE_MASK;
        while (ctx->blend_cache[idx].handle != 0u) {
            if (ctx->blend_cache[idx].hash == hval &&
                ctx->blend_cache[idx].s0 == b_s0 &&
                ctx->blend_cache[idx].s2 == s2) {
                h = ctx->blend_cache[idx].handle;
                break;
            }
            idx = (idx + 1u) & STATE_CACHE_MASK;
        }
        if (!h) {
            int i;
            if (ctx->blend_n >= STATE_CACHE_LIMIT) {
                uint32_t ev = (hval ^ (uint32_t)ctx->blend_n) & STATE_CACHE_MASK;
                uint32_t steps, bi, bj;
                for (steps = 0u; steps < STATE_CACHE_SIZE; steps++) {
                    if (ctx->blend_cache[ev].handle != 0u &&
                        ctx->blend_cache[ev].handle != ctx->bound_blend) break;
                    ev = (ev + 1u) & STATE_CACHE_MASK;
                }
                if (ctx->blend_cache[ev].handle != 0u) {
                    if (ctx->blend_mru_h == ctx->blend_cache[ev].handle) ctx->blend_mru_h = 0u;
                    cb_destroy_object(ctx, VIRGL_OBJECT_BLEND, ctx->blend_cache[ev].handle);
                    bi = ev; bj = ev;
                    for (;;) {
                        uint32_t r;
                        bj = (bj + 1u) & STATE_CACHE_MASK;
                        if (ctx->blend_cache[bj].handle == 0u) { ctx->blend_cache[bi].handle = 0u; break; }
                        r = ctx->blend_cache[bj].hash & STATE_CACHE_MASK;
                        if (((bi - r) & STATE_CACHE_MASK) < ((bj - r) & STATE_CACHE_MASK)) {
                            ctx->blend_cache[bi] = ctx->blend_cache[bj];
                            bi = bj;
                        }
                    }
                    ctx->blend_n--;
                }
                idx = hval & STATE_CACHE_MASK;
                while (ctx->blend_cache[idx].handle != 0u) idx = (idx + 1u) & STATE_CACHE_MASK;
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 12u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
            cb_push(ctx, h);
            cb_push(ctx, b_s0);
            cb_push(ctx, 0u);
            cb_push(ctx, s2);
            for (i = 0; i < 7; i++) cb_push(ctx, 0u);
            ctx->blend_cache[idx].s0     = b_s0;
            ctx->blend_cache[idx].s2     = s2;
            ctx->blend_cache[idx].hash   = hval;
            ctx->blend_cache[idx].handle = h;
            ctx->blend_n++;
        }
        ctx->blend_mru_s0 = b_s0;
        ctx->blend_mru_s2 = s2;
        ctx->blend_mru_h  = h;
    }
    return h;
}

static __attribute__((noinline)) void bind_blend_state(d3d_ctx_t *ctx, int any_ck_active) {
    if (ctx->dx9 && viogpu_dx9_bind_blend_state(ctx, any_ck_active)) return;
    uint32_t en    = ctx->rs[D3DRENDERSTATE_ALPHABLENDENABLE] ? 1u : 0u;
    uint32_t src   = d3d_blend_to_pipe(ctx->rs[D3DRENDERSTATE_SRCBLEND]);
    uint32_t dst   = d3d_blend_to_pipe(ctx->rs[D3DRENDERSTATE_DESTBLEND]);
    uint32_t bop   = d3d_blendop_to_pipe(ctx->rs[MY_D3DRS_BLENDOP]);
    uint32_t cmask = ctx->rs[MY_D3DRS_COLORWRITEENABLE] & 0xFu;
    uint32_t b_s0  = ctx->rs[D3DRENDERSTATE_DITHERENABLE] ? (1u << 2) : 0u;
    uint32_t s2, h;

    if (ctx->rs[D3DRENDERSTATE_SRCBLEND] == 12u) { /* D3DBLEND_BOTHSRCALPHA */
        src = PIPE_BLENDFACTOR_SRC_ALPHA;
        dst = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
    } else if (ctx->rs[D3DRENDERSTATE_SRCBLEND] == 13u) { /* D3DBLEND_BOTHINVSRCALPHA */
        src = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
        dst = PIPE_BLENDFACTOR_SRC_ALPHA;
    }
    if (en && !ctx_rt_has_alpha(ctx)) {
        src = remap_blend_no_dst_alpha(src);
        dst = remap_blend_no_dst_alpha(dst);
    }

    if (!en && any_ck_active &&
        ctx->rs[D3DRENDERSTATE_COLORKEYENABLE] &&
        ctx->rs[D3DRENDERSTATE_COLORKEYBLENDENABLE]) {
        en  = 1u;
        bop = PIPE_BLEND_ADD;
        src = PIPE_BLENDFACTOR_SRC_ALPHA;
        dst = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
    }

    if (!en) {
        bop = PIPE_BLEND_ADD;
        src = PIPE_BLENDFACTOR_ONE;
        dst = PIPE_BLENDFACTOR_ZERO;
    }
    s2 = VGL_BLEND_S2(en, bop, src, dst, bop, src, dst, cmask);
    h  = ctx_get_or_create_blend_cso(ctx, b_s0, s2);
    if (ctx->bound_blend != h) {
        cb_ensure(ctx, 2u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
        cb_push(ctx, h);
        ctx->bound_blend       = h;
        ctx->bound_blend_cmask = (uint8_t)cmask;
    }
}

static __attribute__((noinline)) void bind_dsa_state(d3d_ctx_t *ctx, int any_ck_active) {
    if (ctx->dx9 && viogpu_dx9_bind_dsa_state(ctx, any_ck_active)) return;
    int has_zs = (ctx->zs_surf != NULL && ctx->active_zs_surf_h != 0u) ? 1 : 0;
    uint32_t zen   = (has_zs && ctx->rs[D3DRENDERSTATE_ZENABLE]) ? 1u : 0u;
    uint32_t zwr   = (zen && ctx->rs[D3DRENDERSTATE_ZWRITEENABLE]) ? 1u : 0u;
    uint32_t zfn   = d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_ZFUNC]);
    uint32_t aen   = ctx->rs[D3DRENDERSTATE_ALPHATESTENABLE] ? 1u : 0u;
    uint32_t afn   = d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_ALPHAFUNC]);
    uint32_t aref  = ctx->rs[D3DRENDERSTATE_ALPHAREF] & 0xFFu;
    uint32_t sen   = (has_zs && ctx->rs[D3DRENDERSTATE_STENCILENABLE]) ? 1u : 0u;
    uint32_t s_max = ctx_zs_stencil_mask(ctx);
    uint32_t s1    = 0u;
    uint32_t s0, k2, h = 0u, hval, idx;

    if (!aen && any_ck_active && ctx->rs[D3DRENDERSTATE_COLORKEYENABLE]) {
        aen = 1u; afn = PIPE_FUNC_GREATER; aref = 0u;
    }

    if (sen) {
        uint32_t sfn   = d3d_cmp_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILFUNC]);
        uint32_t sfail = d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILFAIL]);
        uint32_t szf   = d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILZFAIL]);
        uint32_t spass = d3d_stencil_op_to_pipe(ctx->rs[D3DRENDERSTATE_STENCILPASS]);
        uint32_t smask = ctx->rs[D3DRENDERSTATE_STENCILMASK] & s_max;
        uint32_t swm   = ctx->rs[D3DRENDERSTATE_STENCILWRITEMASK] & s_max;
        s1 = VGL_DSA_S1(1u, sfn, sfail, spass, szf, smask, swm);
    }

    if (!zen) zfn = PIPE_FUNC_LESS;
    if (!aen) { afn = PIPE_FUNC_ALWAYS; aref = 0u; }
    s0 = VGL_DSA_S0(zen, zwr, zfn, aen, afn);
    k2 = aen ? aref : 0u;

    if (ctx->dsa_mru_h && ctx->dsa_mru_k0 == s0 && ctx->dsa_mru_k1 == s1 && ctx->dsa_mru_k2 == k2) {
        h = ctx->dsa_mru_h;
    } else {
        uint32_t key[3];
        key[0] = s0; key[1] = s1; key[2] = k2;
        hval = hash_dwords(key, 3u);
        idx  = hval & STATE_CACHE_MASK;
        while (ctx->dsa_cache[idx].handle != 0u) {
            if (ctx->dsa_cache[idx].hash == hval &&
                ctx->dsa_cache[idx].k0 == s0 &&
                ctx->dsa_cache[idx].k1 == s1 &&
                ctx->dsa_cache[idx].k2 == k2) {
                h = ctx->dsa_cache[idx].handle;
                break;
            }
            idx = (idx + 1u) & STATE_CACHE_MASK;
        }
        if (!h) {
            float af = (float)aref / 255.0f;
            if (ctx->dsa_n >= STATE_CACHE_LIMIT) {
                uint32_t ev = (hval ^ (uint32_t)ctx->dsa_n) & STATE_CACHE_MASK;
                uint32_t steps, bi, bj;
                for (steps = 0u; steps < STATE_CACHE_SIZE; steps++) {
                    if (ctx->dsa_cache[ev].handle != 0u &&
                        ctx->dsa_cache[ev].handle != ctx->bound_dsa) break;
                    ev = (ev + 1u) & STATE_CACHE_MASK;
                }
                if (ctx->dsa_cache[ev].handle != 0u) {
                    if (ctx->dsa_mru_h == ctx->dsa_cache[ev].handle) ctx->dsa_mru_h = 0u;
                    cb_destroy_object(ctx, VIRGL_OBJECT_DSA, ctx->dsa_cache[ev].handle);
                    bi = ev; bj = ev;
                    for (;;) {
                        uint32_t r;
                        bj = (bj + 1u) & STATE_CACHE_MASK;
                        if (ctx->dsa_cache[bj].handle == 0u) { ctx->dsa_cache[bi].handle = 0u; break; }
                        r = ctx->dsa_cache[bj].hash & STATE_CACHE_MASK;
                        if (((bi - r) & STATE_CACHE_MASK) < ((bj - r) & STATE_CACHE_MASK)) {
                            ctx->dsa_cache[bi] = ctx->dsa_cache[bj];
                            bi = bj;
                        }
                    }
                    ctx->dsa_n--;
                }
                idx = hval & STATE_CACHE_MASK;
                while (ctx->dsa_cache[idx].handle != 0u) idx = (idx + 1u) & STATE_CACHE_MASK;
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 6u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
            cb_push(ctx, h);
            cb_push(ctx, s0);
            cb_push(ctx, s1);
            cb_push(ctx, 0u);
            cb_push(ctx, f2u(af));
            ctx->dsa_cache[idx].k0     = s0;
            ctx->dsa_cache[idx].k1     = s1;
            ctx->dsa_cache[idx].k2     = k2;
            ctx->dsa_cache[idx].hash   = hval;
            ctx->dsa_cache[idx].handle = h;
            ctx->dsa_n++;
        }
        ctx->dsa_mru_k0 = s0;
        ctx->dsa_mru_k1 = s1;
        ctx->dsa_mru_k2 = k2;
        ctx->dsa_mru_h  = h;
    }
    if (ctx->bound_dsa != h) {
        cb_ensure(ctx, 2u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));
        cb_push(ctx, h);
        ctx->bound_dsa = h;
    }
    if (sen) {
        uint32_t sref = ctx->rs[D3DRENDERSTATE_STENCILREF] & s_max;
        uint32_t packed = sref | (sref << 8);
        if (ctx->bound_stencil_ref != packed) {
            cb_ensure(ctx, 2u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
            cb_push(ctx, packed);
            ctx->bound_stencil_ref = packed;
        }
    }
    ctx->bound_zs_smask = (uint8_t)s_max;
}

static float clamp_pt_size_val(const d3d_ctx_t *ctx, float sz) {
    float pmin = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MIN]);
    float pmax = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MAX]);
    if (!(pmin >= 0.0f && pmin <= 64.0f)) pmin = (pmin > 64.0f) ? 64.0f : 0.0f;
    if (!(pmax >= 0.0f && pmax <= 64.0f)) pmax = (pmax > 64.0f) ? 64.0f : 0.0f;
    if (pmax < pmin) pmax = pmin;
    if (!(sz >= pmin)) sz = pmin;
    if (sz > pmax) sz = pmax;
    return sz;
}

static __attribute__((noinline)) void bind_rs_state(d3d_ctx_t *ctx, int is_rhw, int prog_vs_active,
                          int is_pts, int per_vtx_psize, int sprite_en) {
    if (ctx->dx9 && viogpu_dx9_bind_rs_state(ctx, is_rhw, prog_vs_active, is_pts, per_vtx_psize, sprite_en)) return;
    uint32_t flat  = (ctx->rs[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT) ? 1u : 0u;
    uint32_t cull  = PIPE_FACE_NONE;
    uint32_t fill  = PIPE_POLYGON_MODE_FILL;
    uint32_t zbias = ctx->rs[D3DRENDERSTATE_ZBIAS];
    uint32_t clip_mask = (!is_rhw && ctx->rs[D3DRENDERSTATE_CLIPPING])
                         ? (ctx->rs[D3DRENDERSTATE_CLIPPLANEENABLE] & 0x3Fu) : 0u;
    uint32_t s3 = (clip_mask << 24);
    uint32_t pts_size_u = f2u(1.0f);
    uint32_t sprite_mask = 0u;
    uint32_t s0, h = 0u, hval, idx;

    (void)prog_vs_active;
    if (zbias > 16u) zbias = 16u;

    if (ctx->rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CCW) cull = PIPE_FACE_BACK;
    else if (ctx->rs[D3DRENDERSTATE_CULLMODE] == D3DCULL_CW) cull = PIPE_FACE_FRONT;

    if (ctx->rs[D3DRENDERSTATE_FILLMODE] == D3DFILL_WIREFRAME) fill = PIPE_POLYGON_MODE_LINE;
    else if (ctx->rs[D3DRENDERSTATE_FILLMODE] == D3DFILL_POINT) fill = PIPE_POLYGON_MODE_POINT;

    s0 = VGL_RS_S0(flat, cull, fill, 0u);
    if (is_rhw) s0 &= ~VIRGL_RS_S0_DEPTH_CLIP;
    if (zbias > 0u) {
        s0 |= VIRGL_RS_S0_OFFSET_TRI | VIRGL_RS_S0_OFFSET_LINE | VIRGL_RS_S0_OFFSET_POINT;
    }
    if (ctx->rs[D3DRENDERSTATE_LASTPIXEL]) s0 |= (1u << 28);

    if (is_pts || fill == PIPE_POLYGON_MODE_POINT) {
        if (per_vtx_psize) {
            s0 |= VIRGL_RS_S0_POINT_SIZE_PER_VERTEX;
        } else {
            float ps = clamp_pt_size_val(ctx, u2f(ctx->rs[MY_D3DRS_POINTSIZE]));
            pts_size_u = f2u(ps);
        }
        if (is_pts && sprite_en) {
            s0 |= VIRGL_RS_S0_POINT_QUAD_RASTER | VIRGL_RS_S0_SPRITE_COORD_MODE(PIPE_SPRITE_COORD_UPPER_LEFT);
            sprite_mask = 0x1FEu;
        }
    }

    if (ctx->rs_mru_h && ctx->rs_mru_s0 == s0 && ctx->rs_mru_zbias == zbias &&
        ctx->rs_mru_s3 == s3 && ctx->rs_mru_pts == pts_size_u && ctx->rs_mru_sp == sprite_mask) {
        h = ctx->rs_mru_h;
    } else {
        uint32_t key[5];
        key[0] = s0; key[1] = zbias; key[2] = s3; key[3] = pts_size_u; key[4] = sprite_mask;
        hval = hash_dwords(key, 5u);
        idx  = hval & STATE_CACHE_MASK;
        while (ctx->rs_cache[idx].handle != 0u) {
            if (ctx->rs_cache[idx].hash == hval &&
                ctx->rs_cache[idx].s0 == s0 && ctx->rs_cache[idx].zbias == zbias &&
                ctx->rs_cache[idx].s3 == s3 && ctx->rs_cache[idx].pts_size_u == pts_size_u &&
                ctx->rs_cache[idx].sprite_en == sprite_mask) {
                h = ctx->rs_cache[idx].handle;
                break;
            }
            idx = (idx + 1u) & STATE_CACHE_MASK;
        }
        if (!h) {
            float ou = zbias ? -(float)zbias * 16.0f : 0.0f;
            float os = 0.0f;
            if (ctx->rs_n >= STATE_CACHE_LIMIT) {
                uint32_t ev = (hval ^ (uint32_t)ctx->rs_n) & STATE_CACHE_MASK;
                uint32_t steps, bi, bj;
                for (steps = 0u; steps < STATE_CACHE_SIZE; steps++) {
                    if (ctx->rs_cache[ev].handle != 0u &&
                        ctx->rs_cache[ev].handle != ctx->bound_rs) break;
                    ev = (ev + 1u) & STATE_CACHE_MASK;
                }
                if (ctx->rs_cache[ev].handle != 0u) {
                    if (ctx->rs_mru_h == ctx->rs_cache[ev].handle) ctx->rs_mru_h = 0u;
                    cb_destroy_object(ctx, VIRGL_OBJECT_RASTERIZER, ctx->rs_cache[ev].handle);
                    bi = ev; bj = ev;
                    for (;;) {
                        uint32_t r;
                        bj = (bj + 1u) & STATE_CACHE_MASK;
                        if (ctx->rs_cache[bj].handle == 0u) { ctx->rs_cache[bi].handle = 0u; break; }
                        r = ctx->rs_cache[bj].hash & STATE_CACHE_MASK;
                        if (((bi - r) & STATE_CACHE_MASK) < ((bj - r) & STATE_CACHE_MASK)) {
                            ctx->rs_cache[bi] = ctx->rs_cache[bj];
                            bi = bj;
                        }
                    }
                    ctx->rs_n--;
                }
                idx = hval & STATE_CACHE_MASK;
                while (ctx->rs_cache[idx].handle != 0u) idx = (idx + 1u) & STATE_CACHE_MASK;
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
            cb_push(ctx, f2u(ou));
            cb_push(ctx, f2u(os));
            cb_push(ctx, 0u);
            ctx->rs_cache[idx].s0         = s0;
            ctx->rs_cache[idx].zbias      = zbias;
            ctx->rs_cache[idx].s3         = s3;
            ctx->rs_cache[idx].pts_size_u = pts_size_u;
            ctx->rs_cache[idx].sprite_en  = sprite_mask;
            ctx->rs_cache[idx].hash       = hval;
            ctx->rs_cache[idx].handle     = h;
            ctx->rs_n++;
        }
        ctx->rs_mru_s0    = s0;
        ctx->rs_mru_zbias = zbias;
        ctx->rs_mru_s3    = s3;
        ctx->rs_mru_pts   = pts_size_u;
        ctx->rs_mru_sp    = sprite_mask;
        ctx->rs_mru_h     = h;
    }
    if (ctx->bound_rs != h) {
        cb_ensure(ctx, 2u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));
        cb_push(ctx, h);
        ctx->bound_rs = h;
    }
}

static uint32_t get_sampler_handle(d3d_ctx_t *ctx, int stage, uint32_t tk_s,
                                   const uint32_t *protect_hs, uint32_t n_protect) {
    const DWORD *tss = (stage < (int)MAX_TEX_STAGES)
                       ? ctx->tss[stage]
                       : ((stage < 16) ? ctx->dx9->ext_tss[stage - 8] : ctx->dx9->vtx_samp[stage - 16]);
    int is_cube = (tk_s == 2u) ? 1 : 0;
    int is_vol  = (tk_s == 3u) ? 1 : 0;
    int np2_clamp = (!is_cube && !is_vol && ctx->dx9 && stage >= 0 && stage < 20 &&
                     ((ctx->dx9->last_np2_mask & (1u << (uint32_t)stage)) != 0u)) ? 1 : 0;
    uint32_t ws   = (is_cube || np2_clamp) ? PIPE_TEX_WRAP_CLAMP_TO_EDGE : d3d_wrap_to_pipe(tss[D3DTSS_ADDRESSU]);
    uint32_t wt   = (is_cube || np2_clamp) ? PIPE_TEX_WRAP_CLAMP_TO_EDGE : d3d_wrap_to_pipe(tss[D3DTSS_ADDRESSV]);
    uint32_t wr   = is_vol  ? d3d_wrap_to_pipe(tss[MY_D3DTSS_ADDRESSW]) : PIPE_TEX_WRAP_CLAMP_TO_EDGE;
    DWORD min_raw = tss[D3DTSS_MINFILTER];
    DWORD mag_raw = tss[D3DTSS_MAGFILTER];
    DWORD mip_raw = tss[D3DTSS_MIPFILTER];
    int is_dx8    = (ctx->dx_version >= 0x0800u) ? 1 : 0;
    int min_aniso = (min_raw == MY_D3DTEXF_ANISOTROPIC) ? 1 : 0;
    int mag_aniso = is_dx8 ? (mag_raw == MY_D3DTEXF_ANISOTROPIC) : (mag_raw == D3DTFG_ANISOTROPIC);
    uint32_t minf = (min_raw >= D3DTFN_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
    uint32_t magf = (mag_raw >= D3DTFG_LINEAR) ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
    uint32_t mipf = PIPE_TEX_MIPFILTER_NONE;
    uint32_t aniso = 0u;
    DWORD border_col = (!is_cube && (ws == PIPE_TEX_WRAP_CLAMP_TO_BORDER ||
                                     wt == PIPE_TEX_WRAP_CLAMP_TO_BORDER ||
                                     (is_vol && wr == PIPE_TEX_WRAP_CLAMP_TO_BORDER)))
                       ? tss[D3DTSS_BORDERCOLOR] : 0u;
    float lb = u2f(tss[D3DTSS_MIPMAPLODBIAS]);
    DWORD maxmip = tss[D3DTSS_MAXMIPLEVEL];
    float min_lod_f, max_lod_f;
    uint32_t lod_bias_u, min_lod_u, max_lod_u, s0, h = 0u, hval, idx;

    if (is_dx8) {
        if (mip_raw == 1u)      mipf = PIPE_TEX_MIPFILTER_NEAREST;
        else if (mip_raw >= 2u) mipf = PIPE_TEX_MIPFILTER_LINEAR;
    } else {
        if (mip_raw == D3DTFP_POINT)       mipf = PIPE_TEX_MIPFILTER_NEAREST;
        else if (mip_raw == D3DTFP_LINEAR) mipf = PIPE_TEX_MIPFILTER_LINEAR;
    }

    if (maxmip > 12u) maxmip = 12u;
    min_lod_f = (float)maxmip;
    max_lod_f = 12.0f;
    if (mipf == PIPE_TEX_MIPFILTER_NONE) {
        if (ctx->dx_version >= 0x0900u) {
            /* DX9 spec: D3DSAMP_MAXMIPLEVEL is ignored when MIPFILTER == NONE (always level 0) */
            min_lod_f = 0.0f;
            max_lod_f = 0.0f;
        } else if (maxmip > 0u) {
            mipf      = PIPE_TEX_MIPFILTER_NEAREST;
            max_lod_f = min_lod_f;
        }
    }
    min_lod_u = f2u(min_lod_f);
    max_lod_u = f2u(max_lod_f);

    if (min_aniso || mag_aniso) {
        DWORD ma = tss[MY_D3DTSS_MAXANISOTROPY];
        if (ma < 1u) ma = 1u;
        if (ma > 16u) ma = 16u;
        aniso = (uint32_t)ma;
    }

    if (mipf == PIPE_TEX_MIPFILTER_NONE) {
        lod_bias_u = 0u;
    } else {
        if (!(lb >= -16.0f && lb <= 16.0f)) {
            if (lb > 16.0f) lb = 16.0f;
            else if (lb < -16.0f) lb = -16.0f;
            else lb = 0.0f;
        }
        if (lb == 0.0f) lb = 0.0f;
        lod_bias_u = f2u(lb);
    }

    s0 = VGL_SAMP_S0_EX(ws, wt, wr, minf, mipf, magf, aniso);
    if (ctx->samp_mru_h && ctx->samp_mru_s0 == s0 && ctx->samp_mru_bc == (uint32_t)border_col &&
        ctx->samp_mru_lb == lod_bias_u && ctx->samp_mru_minl == min_lod_u && ctx->samp_mru_maxl == max_lod_u) {
        return ctx->samp_mru_h;
    }
    {
        uint32_t key[5];
        key[0] = s0; key[1] = (uint32_t)border_col; key[2] = lod_bias_u; key[3] = min_lod_u; key[4] = max_lod_u;
        hval = hash_dwords(key, 5u);
    }
    idx = hval & STATE_CACHE_MASK;
    while (ctx->samp_cache[idx].handle != 0u) {
        if (ctx->samp_cache[idx].hash       == hval &&
            ctx->samp_cache[idx].s0         == s0 &&
            ctx->samp_cache[idx].border_col == (uint32_t)border_col &&
            ctx->samp_cache[idx].lod_bias_u == lod_bias_u &&
            ctx->samp_cache[idx].min_lod_u  == min_lod_u &&
            ctx->samp_cache[idx].max_lod_u  == max_lod_u) {
            h = ctx->samp_cache[idx].handle;
            break;
        }
        idx = (idx + 1u) & STATE_CACHE_MASK;
    }
    if (!h) {
        if (ctx->samp_n >= STATE_CACHE_LIMIT) {
            uint32_t ev = (hval ^ (uint32_t)ctx->samp_n) & STATE_CACHE_MASK;
            uint32_t steps, bi, bj;
            for (steps = 0u; steps < STATE_CACHE_SIZE; steps++) {
                uint32_t vh = ctx->samp_cache[ev].handle;
                if (vh != 0u) {
                    uint32_t k;
                    int in_use = 0;
                    for (k = 0u; k < MAX_TEX_STAGES; k++) {
                        if (vh == ctx->bound_samp[k]) { in_use = 1; break; }
                    }
                    if (!in_use && ctx->dx9) {
                        for (k = 0u; k < 8u; k++) {
                            if (vh == ctx->dx9->bound_ext_samp[k]) { in_use = 1; break; }
                        }
                        for (k = 0u; !in_use && k < 4u; k++) {
                            if (vh == ctx->dx9->bound_vtx_samp[k]) { in_use = 1; break; }
                        }
                    }
                    for (k = 0u; !in_use && k < n_protect; k++) {
                        if (vh == protect_hs[k]) { in_use = 1; break; }
                    }
                    if (!in_use) break;
                }
                ev = (ev + 1u) & STATE_CACHE_MASK;
            }
            if (ctx->samp_cache[ev].handle != 0u) {
                if (ctx->samp_mru_h == ctx->samp_cache[ev].handle) ctx->samp_mru_h = 0u;
                cb_destroy_object(ctx, VIRGL_OBJECT_SAMPLER_STATE, ctx->samp_cache[ev].handle);
                bi = ev; bj = ev;
                for (;;) {
                    uint32_t r;
                    bj = (bj + 1u) & STATE_CACHE_MASK;
                    if (ctx->samp_cache[bj].handle == 0u) { ctx->samp_cache[bi].handle = 0u; break; }
                    r = ctx->samp_cache[bj].hash & STATE_CACHE_MASK;
                    if (((bi - r) & STATE_CACHE_MASK) < ((bj - r) & STATE_CACHE_MASK)) {
                        ctx->samp_cache[bi] = ctx->samp_cache[bj];
                        bi = bj;
                    }
                }
                ctx->samp_n--;
            }
            idx = hval & STATE_CACHE_MASK;
            while (ctx->samp_cache[idx].handle != 0u) idx = (idx + 1u) & STATE_CACHE_MASK;
        }
        h = ctx->next_handle++;
        cb_ensure(ctx, 10u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_STATE, 9u));
        cb_push(ctx, h);
        cb_push(ctx, s0);
        cb_push(ctx, lod_bias_u);
        cb_push(ctx, min_lod_u);
        cb_push(ctx, max_lod_u);
        cb_push(ctx, f2u((float)((border_col >> 16) & 0xFFu) / 255.0f));
        cb_push(ctx, f2u((float)((border_col >>  8) & 0xFFu) / 255.0f));
        cb_push(ctx, f2u((float)((border_col      ) & 0xFFu) / 255.0f));
        cb_push(ctx, f2u((float)((border_col >> 24) & 0xFFu) / 255.0f));
        ctx->samp_cache[idx].s0         = s0;
        ctx->samp_cache[idx].border_col = (uint32_t)border_col;
        ctx->samp_cache[idx].lod_bias_u = lod_bias_u;
        ctx->samp_cache[idx].min_lod_u  = min_lod_u;
        ctx->samp_cache[idx].max_lod_u  = max_lod_u;
        ctx->samp_cache[idx].hash       = hval;
        ctx->samp_cache[idx].handle     = h;
        ctx->samp_n++;
    }
    ctx->samp_mru_s0   = s0;
    ctx->samp_mru_bc   = (uint32_t)border_col;
    ctx->samp_mru_lb   = lod_bias_u;
    ctx->samp_mru_minl = min_lod_u;
    ctx->samp_mru_maxl = max_lod_u;
    ctx->samp_mru_h    = h;
    return h;
}

/* [2.2 + Wave C] Bind ALL MAX_TEX_STAGES sampler state slots atomically from slot 0
 * while skipping unused stages not in stage_mask (keeps VirGL array non-truncated!). */
static __attribute__((noinline)) void bind_samplers_all(d3d_ctx_t *ctx, const uint32_t tex_kind[16], uint16_t stage_mask) {
    uint32_t h[MAX_TEX_STAGES];
    uint32_t s;
    uint8_t lo_mask    = (uint8_t)(stage_mask & 0xFFu);
    uint8_t check_mask = (uint8_t)(lo_mask & ctx->samp_dirty_mask);
    int changed = 0;
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if ((check_mask & (1u << s)) || ctx->bound_samp[s] == 0u) {
            h[s] = get_sampler_handle(ctx, (int)s, tex_kind[s], h, s);
        } else {
            h[s] = ctx->bound_samp[s];
        }
        if (ctx->bound_samp[s] != h[s]) changed = 1;
    }
    ctx->samp_dirty_mask &= (uint8_t)~lo_mask;
    if (changed) {
        uint32_t *p = cb_alloc(ctx, 3u + MAX_TEX_STAGES);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 2u + MAX_TEX_STAGES);
        p[1] = PIPE_SHADER_FRAGMENT;
        p[2] = 0u;
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            p[3u + s] = h[s];
            ctx->bound_samp[s] = h[s];
        }
    }
    if (ctx->dx9 && (stage_mask & 0xFF00u)) {
        uint32_t eh[8];
        uint8_t hi_mask   = (uint8_t)((stage_mask >> 8) & 0xFFu);
        uint8_t ext_check = (uint8_t)(hi_mask & ctx->dx9->ext_samp_dirty_mask);
        int echanged = 0;
        for (s = 0u; s < 8u; s++) {
            if ((ext_check & (1u << s)) || ctx->dx9->bound_ext_samp[s] == 0u) {
                eh[s] = get_sampler_handle(ctx, (int)(8u + s), tex_kind[8u + s], eh, s);
            } else {
                eh[s] = ctx->dx9->bound_ext_samp[s];
            }
            if (ctx->dx9->bound_ext_samp[s] != eh[s]) echanged = 1;
        }
        ctx->dx9->ext_samp_dirty_mask &= (uint8_t)~hi_mask;
        if (echanged) {
            uint32_t *p = cb_alloc(ctx, 3u + 8u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SAMPLER_STATES, 0u, 2u + 8u);
            p[1] = PIPE_SHADER_FRAGMENT;
            p[2] = 8u;
            for (s = 0u; s < 8u; s++) {
                p[3u + s] = eh[s];
                ctx->dx9->bound_ext_samp[s] = eh[s];
            }
        }
    }
}

/* [2.2] Shared VS/FS active texture stage count (1..MAX_TEX_STAGES) guaranteeing 1:1 varying linkage! */
static uint32_t ctx_active_tex_stages(const d3d_ctx_t *ctx) {
    uint32_t s;
    if (ctx->tss[0][D3DTSS_COLOROP] == D3DTOP_DISABLE || ctx->tss[0][D3DTSS_COLOROP] == 0u) {
        return 1u;
    }
    for (s = 1u; s < MAX_TEX_STAGES; s++) {
        DWORD cop = ctx->tss[s][D3DTSS_COLOROP];
        if (cop == D3DTOP_DISABLE || cop == 0u) return s;
    }
    return MAX_TEX_STAGES;
}

/* [2.1] Per-context DX6/DX7 DP2 palette pool (allocated lazily on first SETPALETTE/UPDATEPALETTE) */
static d3d_dp2_pal_t *dp2_pal_find(d3d_ctx_t *ctx, DWORD handle) {
    int i;
    if (!ctx || !ctx->dp2_pals || !handle) return NULL;
    for (i = 0; i < MAX_DP2_PALS; i++) {
        if (ctx->dp2_pals[i].used && ctx->dp2_pals[i].handle == handle) return &ctx->dp2_pals[i];
    }
    return NULL;
}

static d3d_dp2_pal_t *dp2_pal_get_or_alloc(d3d_ctx_t *ctx, DWORD handle) {
    int i, free_i = -1;
    if (!ctx || !handle) return NULL;
    if (!ctx->dp2_pals) {
        ctx->dp2_pals = (d3d_dp2_pal_t *)VirtualAlloc(NULL,
                                                      sizeof(d3d_dp2_pal_t) * MAX_DP2_PALS,
                                                      MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ctx->dp2_pals) return NULL;
        d3d_zero(ctx->dp2_pals, sizeof(d3d_dp2_pal_t) * MAX_DP2_PALS);
    }
    for (i = 0; i < MAX_DP2_PALS; i++) {
        if (ctx->dp2_pals[i].used && ctx->dp2_pals[i].handle == handle) return &ctx->dp2_pals[i];
        if (free_i < 0 && !ctx->dp2_pals[i].used) free_i = i;
    }
    if (free_i < 0) free_i = (int)(handle % MAX_DP2_PALS);
    d3d_zero(&ctx->dp2_pals[free_i], sizeof(d3d_dp2_pal_t));
    ctx->dp2_pals[free_i].used   = 1;
    ctx->dp2_pals[free_i].handle = handle;
    ctx->dp2_pals[free_i].gen    = 1u;
    return &ctx->dp2_pals[free_i];
}

/* Returns PS8 signed-decode mode: 0=unsigned, 1=signed .xy, 2=signed .xyz, 3=signed .xyzw */
static inline uint32_t ddpf_bump_signed_mode(const DDPIXELFORMAT *pf) {
    if (!(pf->dwFlags & DDPF_BUMPDUDV)) return 0u;
    if (pf->dwBumpBitCount == 32u && !(pf->dwFlags & DDPF_BUMPLUMINANCE)) {
        if (pf->dwBumpDuBitMask == 0x000003FFu) return 2u; /* W11V11U10: .xyz */
        if (pf->dwRGBAlphaBitMask == 0xFF000000u) return 3u; /* Q8W8V8U8: .xyzw */
    }
    return 1u; /* V8U8, L6V5U5, X8L8V8U8, V16U16: .xy */
}

static inline void dx9_note_stage_np2(d3d_ctx_t *ctx, int stage, int is_np2) {
    uint32_t bit;
    int prev;
    if (!ctx->dx9 || stage < 0 || stage >= 20) return;
    bit  = 1u << (uint32_t)stage;
    prev = (ctx->dx9->last_np2_mask & bit) ? 1 : 0;
    if (prev != is_np2) {
        if (is_np2) ctx->dx9->last_np2_mask |= bit;
        else        ctx->dx9->last_np2_mask &= ~bit;
        if (stage < 8) {
            ctx->samp_dirty_mask |= (uint8_t)(1u << stage);
            ctx->dirty |= CTX_DIRTY_SAMP;
        } else if (stage < 16) {
            ctx->dx9->ext_samp_dirty_mask |= (uint8_t)(1u << (stage - 8));
            ctx->dirty |= CTX_DIRTY_SAMP;
        } else {
            ctx->dx9->vtx_samp_dirty_mask |= (uint8_t)(1u << (stage - 16));
        }
    }
}

/* Returns tex_kind: 0 = none (white fallback), 1 = 2D, 2 = CUBE, 3 = 3D volume */
static uint32_t sync_tex_stage(d3d_ctx_t *ctx, int stage, uint32_t *out_sv,
                               int *out_ck_active, int *out_tex_has_alpha,
                               uint32_t *out_bump_mode, int *out_is_sysmem) {
    DWORD th = (stage < (int)MAX_TEX_STAGES)
               ? ctx->tss[stage][D3DTSS_TEXTUREMAP]
               : ((ctx->dx9 && stage < 16)
                  ? ctx->dx9->ext_tss[stage - 8][D3DTSS_TEXTUREMAP]
                  : ((ctx->dx9 && stage < 20)
                     ? ctx->dx9->vtx_samp[stage - 16][D3DTSS_TEXTUREMAP] : 0u));
    int srgb_tex = (ctx->dx9)
                   ? ((stage < 16) ? (int)ctx->dx9->srgb_tex[stage]
                                   : ((stage < 20) ? (int)ctx->dx9->vtx_srgb[stage - 16] : 0))
                   : 0;
    d3d_surf_t *ts = NULL;
    uint32_t sv = ctx->white_sview;
    uint32_t tex_kind = 0u;

    if (out_ck_active) *out_ck_active = 0;
    if (out_tex_has_alpha) *out_tex_has_alpha = 0;
    if (out_bump_mode) *out_bump_mode = 0u;
    if (out_is_sysmem) *out_is_sysmem = 0;

    if (th) {
        ts = (stage < (int)MAX_TEX_STAGES)
             ? ctx_get_tex_surf(ctx, (uint32_t)stage, th)
             : find_surf_by_handle(ctx->dd_lcl, th);
    }

    /* [2.3 + DX9 MRT] Feedback-loop prevention: if sampling ANY currently bound RTT (RT0 or MRT 1..3),
     * substitute 2D white_sview with tex_kind = 1 (NEVER CUBE with 2D white_sview!) */
    if (ts && ctx->rt_is_rtt && ctx->rt_surf) {
        d3d_surf_t *rt_owner = ctx->rt_surf;
        if (rt_owner->cube_root && rt_owner->cube_root->used) rt_owner = rt_owner->cube_root;
        else if (rt_owner->mip_root && rt_owner->mip_root->used) rt_owner = rt_owner->mip_root;
        if (ts == ctx->rt_surf || ts == rt_owner ||
            (ts->cube_root && ts->cube_root == rt_owner) ||
            (ts->mip_root && ts->mip_root == rt_owner)) {
            dx9_note_stage_np2(ctx, stage, 0);
            *out_sv = ctx->white_sview;
            return ctx->white_sview ? 1u : 0u;
        }
    }
    if (ts && ctx->dx9 && (ctx->dx9->mrt_bound_mask & 0x0Eu)) {
        uint32_t mi;
        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
            d3d_surf_t *ms = (ctx->dx9->mrt_bound_mask & (1u << mi)) ? ctx->dx9->mrt_surf[mi] : NULL;
            if (ms) {
                d3d_surf_t *mo = (ms->cube_root && ms->cube_root->used) ? ms->cube_root
                                 : ((ms->mip_root && ms->mip_root->used) ? ms->mip_root : ms);
                if (ts == ms || ts == mo ||
                    (ts->cube_root && ts->cube_root == mo) ||
                    (ts->mip_root && ts->mip_root == mo)) {
                    dx9_note_stage_np2(ctx, stage, 0);
                    *out_sv = ctx->white_sview;
                    return ctx->white_sview ? 1u : 0u;
                }
            }
        }
    }

    /* [DX8 Ph2.3 + Wave C] 3D Volume Texture path (native VirGL formats + single-call multi-slice upload) */
    if (ts && ts->is_volume && ts->width > 0 && ts->height > 0 && ts->depth > 0 &&
        (ts->is_dx8_snap ? (ts->fp_vidmem != 0u) : (ts->surf_lcl && ts->surf_lcl->lpGbl && ts->surf_lcl->lpGbl->fpVidMem != 0))) {
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        uint32_t nmips = 1u;
        if (!ts->is_dx8_snap) {
            uint32_t cur_fp = (uint32_t)ts->surf_lcl->lpGbl->fpVidMem;
            if (cur_fp != 0u && cur_fp != ts->fp_vidmem) {
                surf_update_fp(ts, cur_fp);
                ts->tex_dirty      = 1;
                ts->dirty_has_rect = 0u;
            }
            ts->pitch       = (uint32_t)ts->surf_lcl->lpGbl->lPitch;
            ts->slice_pitch = (uint32_t)ts->surf_lcl->lpGbl->dwBlockSizeY;
            if (ts->slice_pitch == 0u && ts->pitch > 0u) ts->slice_pitch = ts->pitch * ts->height;
        }
        if (!surf_ensure_gpu_tex(ctx, ts, 0, 0, NULL, &nmips)) {
            dx9_note_stage_np2(ctx, stage, 0);
            *out_sv = sv;
            return 0u;
        }
        if (ts->tex_res_id && ts->tex_sview) {
            const PALETTEENTRY *pal_entries = NULL;
            int pal_has_alpha = 0;
            LPDDRAWI_DDRAWPALETTE_GBL cur_pal_gbl = NULL;
            DWORD cur_pal_hdl = 0u, cur_pal_stamp = 0u, cur_pal_flags = 0u;
            uint32_t cur_pal_gen = 0u;

            if (ts->ddpf.dwFlags & DDPF_PALETTEINDEXED8) {
                d3d_dp2_pal_t *dp = ts->dp2_pal_hdl ? dp2_pal_find(ctx, ts->dp2_pal_hdl) : NULL;
                if (dp) {
                    cur_pal_hdl   = dp->handle;
                    cur_pal_gen   = dp->gen;
                    cur_pal_flags = ts->dp2_pal_flags | dp->flags;
                    pal_entries   = dp->entries;
                    pal_has_alpha = (cur_pal_flags & (DDPCAPS_ALPHA | DDRAWIPAL_ALPHA)) ? 1 : 0;
                } else if (!ts->is_dx8_snap && ts->surf_lcl && ts->surf_lcl->lpDDPalette &&
                           ts->surf_lcl->lpDDPalette->lpLcl && ts->surf_lcl->lpDDPalette->lpLcl->lpGbl) {
                    LPDDRAWI_DDRAWPALETTE_GBL pg = ts->surf_lcl->lpDDPalette->lpLcl->lpGbl;
                    cur_pal_gbl   = pg;
                    cur_pal_gen   = pal_get_gen(ctx->pid, pg);
                    cur_pal_stamp = pg->dwContentsStamp;
                    cur_pal_flags = pg->dwFlags;
                    pal_entries   = pg->lpColorTable;
                    pal_has_alpha = (pg->dwFlags & (DDRAWIPAL_ALPHA | DDPCAPS_ALPHA)) ? 1 : 0;
                }
                if (cur_pal_gbl   != ts->uploaded_pal_gbl   ||
                    cur_pal_hdl   != ts->uploaded_pal_hdl   ||
                    cur_pal_gen   != ts->uploaded_pal_gen   ||
                    cur_pal_stamp != ts->uploaded_pal_stamp ||
                    cur_pal_flags != ts->uploaded_pal_flags) {
                    ts->tex_dirty      = 1;
                    ts->dirty_has_rect = 0u;
                }
            }

            if (ts->tex_dirty) {
                uint32_t lv, up_n;
                int flushed_dma = 0;
                int use_partial = (ts->tex_uploaded_once && ts->dirty_has_rect &&
                                   ts->dirty_x1 > ts->dirty_x0 && ts->dirty_y1 > ts->dirty_y0 &&
                                   ts->dirty_z1 > ts->dirty_z0) ? 1 : 0;
                if (ts->is_dx8_snap) {
                    uint32_t sn = ts->snap_nmips ? (uint32_t)ts->snap_nmips : 1u;
                    up_n = (sn < ts->tex_levels) ? sn : ts->tex_levels;
                    if (use_partial) {
                        uint32_t lfp    = ts->snap_nmips ? ts->snap_mips[0].fp : ts->fp_vidmem;
                        uint32_t lpitch = ts->snap_nmips ? ts->snap_mips[0].pitch : ts->pitch;
                        uint32_t lsp    = ts->snap_nmips ? ts->snap_mips[0].slice_pitch : ts->slice_pitch;
                        uint32_t mw     = ts->snap_nmips ? (uint32_t)ts->snap_mips[0].w : ts->width;
                        uint32_t mh     = ts->snap_nmips ? (uint32_t)ts->snap_mips[0].h : ts->height;
                        uint32_t md     = ts->snap_nmips ? (uint32_t)ts->snap_mips[0].d : (uint32_t)ts->depth;
                        uint32_t x0 = ts->dirty_x0, y0 = ts->dirty_y0, z0 = ts->dirty_z0;
                        uint32_t x1 = ts->dirty_x1, y1 = ts->dirty_y1, z1 = ts->dirty_z1;
                        if (x1 > mw) x1 = mw;
                        if (y1 > mh) y1 = mh;
                        if (z1 > md) z1 = md;
                        if (lfp && x1 > x0 && y1 > y0 && z1 > z0) {
                            tex_upload_subbox(ctx, ts, 0u, x0, y0, z0, x1 - x0, y1 - y0, z1 - z0,
                                              mw, mh, (const uint8_t *)(uintptr_t)lfp, lpitch, lsp,
                                              NULL, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                    } else {
                        for (lv = 0u; lv < up_n; lv++) {
                            uint32_t lfp    = ts->snap_nmips ? ts->snap_mips[lv].fp : ts->fp_vidmem;
                            uint32_t lpitch = ts->snap_nmips ? ts->snap_mips[lv].pitch : ts->pitch;
                            uint32_t lsp    = ts->snap_nmips ? ts->snap_mips[lv].slice_pitch : ts->slice_pitch;
                            uint32_t mw     = ts->snap_nmips ? (uint32_t)ts->snap_mips[lv].w : ts->width;
                            uint32_t mh     = ts->snap_nmips ? (uint32_t)ts->snap_mips[lv].h : ts->height;
                            uint32_t md     = ts->snap_nmips ? (uint32_t)ts->snap_mips[lv].d : (uint32_t)ts->depth;
                            if (!lfp || mw == 0u || mh == 0u || md == 0u) break;
                            tex_upload_subbox(ctx, ts, lv, 0u, 0u, 0u, mw, mh, md,
                                              mw, mh, (const uint8_t *)(uintptr_t)lfp, lpitch, lsp,
                                              NULL, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                        ts->tex_uploaded_once = 1u;
                    }
                } else {
                    nmips = collect_mip_chain(ts->surf_lcl, mips);
                    if (nmips == 0u) nmips = 1u;
                    up_n = (nmips < ts->tex_levels) ? nmips : ts->tex_levels;
                    if (use_partial && mips[0] && mips[0]->lpGbl && mips[0]->lpGbl->fpVidMem) {
                        LPDDRAWI_DDRAWSURFACE_LCL ml = mips[0];
                        uint32_t mw = (uint32_t)ml->lpGbl->wWidth;
                        uint32_t mh = (uint32_t)ml->lpGbl->wHeight;
                        uint32_t md = (uint32_t)lcl_vol_depth(ml);
                        uint32_t x0 = ts->dirty_x0, y0 = ts->dirty_y0, z0 = ts->dirty_z0;
                        uint32_t x1 = ts->dirty_x1, y1 = ts->dirty_y1, z1 = ts->dirty_z1;
                        if (x1 > mw) x1 = mw;
                        if (y1 > mh) y1 = mh;
                        if (z1 > md) z1 = md;
                        if (x1 > x0 && y1 > y0 && z1 > z0) {
                            tex_upload_subbox(ctx, ts, 0u, x0, y0, z0, x1 - x0, y1 - y0, z1 - z0,
                                              mw, mh, (const uint8_t *)(uintptr_t)ml->lpGbl->fpVidMem,
                                              (uint32_t)ml->lpGbl->lPitch, (uint32_t)ml->lpGbl->dwBlockSizeY,
                                              ts->surf_lcl, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                    } else {
                        for (lv = 0u; lv < up_n; lv++) {
                            LPDDRAWI_DDRAWSURFACE_LCL ml = mips[lv];
                            uint32_t mw = (uint32_t)ml->lpGbl->wWidth;
                            uint32_t mh = (uint32_t)ml->lpGbl->wHeight;
                            uint32_t md = (uint32_t)lcl_vol_depth(ml);
                            uint32_t lfp = (uint32_t)ml->lpGbl->fpVidMem;
                            if (!lfp || mw == 0u || mh == 0u || md == 0u) break;
                            tex_upload_subbox(ctx, ts, lv, 0u, 0u, 0u, mw, mh, md,
                                              mw, mh, (const uint8_t *)(uintptr_t)lfp,
                                              (uint32_t)ml->lpGbl->lPitch, (uint32_t)ml->lpGbl->dwBlockSizeY,
                                              ts->surf_lcl, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                        ts->tex_uploaded_once = 1u;
                    }
                }
                ts->uploaded_pal_gbl   = cur_pal_gbl;
                ts->uploaded_pal_hdl   = cur_pal_hdl;
                ts->uploaded_pal_gen   = cur_pal_gen;
                ts->uploaded_pal_stamp = cur_pal_stamp;
                ts->uploaded_pal_flags = cur_pal_flags;
                ts->tex_dirty          = 0;
                ts->dirty_has_rect     = 0u;
            }
            if (srgb_tex) {
                uint32_t ssv = viogpu_dx9_get_srgb_sview(ctx, ts, 0);
                sv = ssv ? ssv : ts->tex_sview;
            } else {
                sv = ts->tex_sview;
            }
            if (out_tex_has_alpha) {
                *out_tex_has_alpha = ((ts->ddpf.dwFlags & (DDPF_ALPHAPIXELS | DDPF_ALPHA | DDPF_FOURCC)) != 0 ||
                                      pal_has_alpha) ? 1 : 0;
            }
            if (out_bump_mode) {
                *out_bump_mode = ts->tex_is_snorm ? 0u : ddpf_bump_signed_mode(&ts->ddpf);
            }
            tex_kind = 3u;
        }
        dx9_note_stage_np2(ctx, stage, 0);
        *out_sv = sv;
        return tex_kind;
    }

    /* [2.4 + 2.3 + Wave C] Cubemap path (PIPE_TEXTURE_CUBE, native formats + in-band transfers + RTT fast path) */
    if (ts && ts->is_cubemap && ts->width > 0 && ts->height > 0 && ts->width == ts->height) {
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        uint32_t nmips = 1u, f;
        int ck_en = ctx->rs[D3DRENDERSTATE_COLORKEYENABLE] ? 1 : 0;
        uint32_t cur_ck_has = ts->is_dx8_snap ? ts->ck_has
                              : ((ts->surf_lcl && (ts->surf_lcl->dwFlags & DDRAWISURF_HASCKEYSRCBLT)) ? 1u : 0u);
        uint32_t cur_ck_lo  = ts->is_dx8_snap ? ts->ck_lo
                              : (cur_ck_has ? (uint32_t)ts->surf_lcl->ddckCKSrcBlt.dwColorSpaceLowValue : 0u);
        uint32_t cur_ck_hi  = ts->is_dx8_snap ? ts->ck_hi
                              : (cur_ck_has ? (uint32_t)ts->surf_lcl->ddckCKSrcBlt.dwColorSpaceHighValue : 0u);
        int want_ck = (ck_en && cur_ck_has) ? 1 : 0;

        if (!surf_ensure_gpu_tex(ctx, ts, 0, want_ck, NULL, &nmips)) {
            dx9_note_stage_np2(ctx, stage, 0);
            *out_sv = sv;
            return 0u;
        }
        if (ts->tex_res_id && ts->tex_sview) {
            const PALETTEENTRY *pal_entries = NULL;
            int pal_has_alpha = 0;
            LPDDRAWI_DDRAWPALETTE_GBL cur_pal_gbl = NULL;
            DWORD cur_pal_hdl = 0u, cur_pal_stamp = 0u, cur_pal_flags = 0u;
            uint32_t cur_pal_gen = 0u;

            if (!ts->is_dx8_snap && !ts->cube_gpu_dirty &&
                ((ts->caps & DDSCAPS_SYSTEMMEMORY) ||
                 (ts->surf_lcl && (ts->surf_lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY)))) {
                DWORD stamp = 0u;
                uint32_t lv;
                if (out_is_sysmem) *out_is_sysmem = 1;
                for (f = 0u; f < 6u; f++) {
                    LPDDRAWI_DDRAWSURFACE_LCL fl = ts->cube_faces[f];
                    uint32_t fn;
                    if (!fl) continue;
                    fn = collect_mip_chain(fl, mips);
                    for (lv = 0u; lv < fn; lv++) {
                        LPDDRAWI_DDRAWSURFACE_GBL mg = mips[lv]->lpGbl;
                        if (mg) {
                            LPDDRAWI_DDRAWSURFACE_GBL_MORE gm = GET_LPDDRAWSURFACE_GBL_MORE(mg);
                            stamp = (stamp * 33u) ^ (DWORD)(uintptr_t)mg->fpVidMem;
                            if (gm && gm->dwSize >= (DWORD)(__builtin_offsetof(DDRAWI_DDRAWSURFACE_GBL_MORE, dwContentsStamp) + 4u)) {
                                stamp = (stamp * 33u) ^ gm->dwContentsStamp;
                            }
                        }
                    }
                }
                if (!ts->has_stamp || stamp != ts->last_contents_stamp) {
                    ts->last_contents_stamp = stamp;
                    ts->has_stamp = 1;
                    ts->tex_dirty = 1;
                    ts->cube_dirty_mask = 0x3Fu;
                }
            }

            if (!ts->cube_gpu_dirty &&
                (want_ck != ts->ck_applied ||
                 (want_ck && (cur_ck_lo != ts->ck_lo || cur_ck_hi != ts->ck_hi)))) {
                ts->tex_dirty = 1;
                ts->cube_dirty_mask = 0x3Fu;
            }

            if (!ts->cube_gpu_dirty && (ts->ddpf.dwFlags & DDPF_PALETTEINDEXED8)) {
                d3d_dp2_pal_t *dp = ts->dp2_pal_hdl ? dp2_pal_find(ctx, ts->dp2_pal_hdl) : NULL;
                if (dp) {
                    cur_pal_hdl   = dp->handle;
                    cur_pal_gen   = dp->gen;
                    cur_pal_flags = ts->dp2_pal_flags | dp->flags;
                    pal_entries   = dp->entries;
                    pal_has_alpha = (cur_pal_flags & (DDPCAPS_ALPHA | DDRAWIPAL_ALPHA)) ? 1 : 0;
                } else if (!ts->is_dx8_snap && ts->surf_lcl && ts->surf_lcl->lpDDPalette &&
                           ts->surf_lcl->lpDDPalette->lpLcl && ts->surf_lcl->lpDDPalette->lpLcl->lpGbl) {
                    LPDDRAWI_DDRAWPALETTE_GBL pg = ts->surf_lcl->lpDDPalette->lpLcl->lpGbl;
                    cur_pal_gbl   = pg;
                    cur_pal_gen   = pal_get_gen(ctx->pid, pg);
                    cur_pal_stamp = pg->dwContentsStamp;
                    cur_pal_flags = pg->dwFlags;
                    pal_entries   = pg->lpColorTable;
                    pal_has_alpha = (pg->dwFlags & (DDRAWIPAL_ALPHA | DDPCAPS_ALPHA)) ? 1 : 0;
                }
                if (cur_pal_gbl   != ts->uploaded_pal_gbl   ||
                    cur_pal_hdl   != ts->uploaded_pal_hdl   ||
                    cur_pal_gen   != ts->uploaded_pal_gen   ||
                    cur_pal_stamp != ts->uploaded_pal_stamp ||
                    cur_pal_flags != ts->uploaded_pal_flags) {
                    ts->tex_dirty = 1;
                    ts->cube_dirty_mask = 0x3Fu;
                }
            }

            if (ts->tex_dirty || ts->cube_dirty_mask != 0u) {
                uint8_t dmask = ts->cube_dirty_mask;
                uint32_t lv;
                int flushed_dma = 0;
                if (dmask == 0u && ts->tex_dirty) {
                    dmask = (uint8_t)(0x3Fu & ~ts->cube_gpu_dirty);
                }
                if (dmask != 0u) {
                    for (f = 0u; f < 6u; f++) {
                        uint32_t mw = ts->width, mh = ts->height;
                        if (!(dmask & (1u << f))) continue;
                        if (ts->is_dx8_snap) {
                            d3d_surf_t *fs = ts->cube_face_surfs[f];
                            if (fs && (fs->snap_nmips > 0u ? fs->snap_mips[0].fp : fs->fp_vidmem) != 0u) {
                                uint32_t fn = fs->snap_nmips ? (uint32_t)fs->snap_nmips : 1u;
                                int is_rtt_tex = ((ts->caps & DDSCAPS_3DDEVICE) ||
                                                  (ts->cube_face_caps[f] & DDSCAPS_3DDEVICE)) ? 1 : 0;
                                int any_lv_gpu_dirty = 0;
                                for (lv = 0u; lv < nmips; lv++) {
                                    uint32_t lfp = 0u, lpitch = 0u, lw = 0u, lh = 0u;
                                    if (lv < fn) {
                                        lfp    = fs->snap_nmips ? fs->snap_mips[lv].fp : fs->fp_vidmem;
                                        lpitch = fs->snap_nmips ? fs->snap_mips[lv].pitch : fs->pitch;
                                        lw     = fs->snap_nmips ? (uint32_t)fs->snap_mips[lv].w : fs->width;
                                        lh     = fs->snap_nmips ? (uint32_t)fs->snap_mips[lv].h : fs->height;
                                    }
                                    if (is_rtt_tex) {
                                        if (lv == 0u && (ts->cube_gpu_dirty & (1u << f))) {
                                            any_lv_gpu_dirty = 1;
                                            if (mw > 1u) mw >>= 1;
                                            if (mh > 1u) mh >>= 1;
                                            continue;
                                        }
                                        if (lv > 0u && lfp != 0u) {
                                            d3d_surf_t *ms = find_surf_by_fp(lfp);
                                            if (ms && ms->gpu_dirty) {
                                                any_lv_gpu_dirty = 1;
                                                if (mw > 1u) mw >>= 1;
                                                if (mh > 1u) mh >>= 1;
                                                continue;
                                            }
                                        }
                                    }
                                    if (lfp != 0u && lw > 0u && lh > 0u) {
                                        tex_upload_subbox(ctx, ts, lv, 0u, 0u, f, lw, lh, 1u,
                                                          lw, lh, (const uint8_t *)(uintptr_t)lfp, lpitch, 0u,
                                                          NULL, pal_entries, pal_has_alpha, 0, &flushed_dma);
                                    } else if (mw > 0u && mh > 0u) {
                                        tex_fill_black_layer(ctx, ts, lv, f, mw, mh, &flushed_dma);
                                    }
                                    if (mw > 1u) mw >>= 1;
                                    if (mh > 1u) mh >>= 1;
                                }
                                if (!any_lv_gpu_dirty) {
                                    ts->cube_gpu_dirty &= (uint8_t)~(1u << f);
                                }
                            } else {
                                for (lv = 0u; lv < nmips; lv++) {
                                    if (mw > 0u && mh > 0u) {
                                        tex_fill_black_layer(ctx, ts, lv, f, mw, mh, &flushed_dma);
                                    }
                                    if (mw > 1u) mw >>= 1;
                                    if (mh > 1u) mh >>= 1;
                                }
                                ts->cube_gpu_dirty &= (uint8_t)~(1u << f);
                            }
                        } else {
                            LPDDRAWI_DDRAWSURFACE_LCL fl = ts->cube_faces[f];
                            if (fl && fl->lpGbl && fl->lpGbl->fpVidMem != 0) {
                                uint32_t fn = collect_mip_chain(fl, mips);
                                int is_rtt_tex = (ts->caps & DDSCAPS_3DDEVICE) ? 1 : 0;
                                int any_lv_gpu_dirty = 0;
                                for (lv = 0u; lv < nmips; lv++) {
                                    if (is_rtt_tex) {
                                        if (lv == 0u && (ts->cube_gpu_dirty & (1u << f))) {
                                            any_lv_gpu_dirty = 1;
                                            if (mw > 1u) mw >>= 1;
                                            if (mh > 1u) mh >>= 1;
                                            continue;
                                        }
                                        if (lv > 0u && lv < fn) {
                                            d3d_surf_t *ms = find_surf_by_lcl_exact_ptr(mips[lv]);
                                            if (ms && ms->gpu_dirty) {
                                                any_lv_gpu_dirty = 1;
                                                if (mw > 1u) mw >>= 1;
                                                if (mh > 1u) mh >>= 1;
                                                continue;
                                            }
                                        }
                                    }
                                    if (lv < fn && mips[lv]->lpGbl && mips[lv]->lpGbl->fpVidMem != 0) {
                                        uint32_t lw = (uint32_t)mips[lv]->lpGbl->wWidth;
                                        uint32_t lh = (uint32_t)mips[lv]->lpGbl->wHeight;
                                        if (lw > 0u && lh > 0u) {
                                            tex_upload_subbox(ctx, ts, lv, 0u, 0u, f, lw, lh, 1u,
                                                              lw, lh, (const uint8_t *)(uintptr_t)mips[lv]->lpGbl->fpVidMem,
                                                              (uint32_t)mips[lv]->lpGbl->lPitch, 0u,
                                                              ts->surf_lcl, pal_entries, pal_has_alpha, want_ck, &flushed_dma);
                                        }
                                    } else if (mw > 0u && mh > 0u) {
                                        tex_fill_black_layer(ctx, ts, lv, f, mw, mh, &flushed_dma);
                                    }
                                    if (mw > 1u) mw >>= 1;
                                    if (mh > 1u) mh >>= 1;
                                }
                                if (!any_lv_gpu_dirty) {
                                    ts->cube_gpu_dirty &= (uint8_t)~(1u << f);
                                }
                            } else {
                                for (lv = 0u; lv < nmips; lv++) {
                                    if (mw > 0u && mh > 0u) {
                                        tex_fill_black_layer(ctx, ts, lv, f, mw, mh, &flushed_dma);
                                    }
                                    if (mw > 1u) mw >>= 1;
                                    if (mh > 1u) mh >>= 1;
                                }
                                ts->cube_gpu_dirty &= (uint8_t)~(1u << f);
                            }
                        }
                    }
                    ts->ck_has             = cur_ck_has;
                    ts->ck_applied         = want_ck;
                    ts->ck_lo              = cur_ck_lo;
                    ts->ck_hi              = cur_ck_hi;
                    ts->uploaded_pal_gbl   = cur_pal_gbl;
                    ts->uploaded_pal_hdl   = cur_pal_hdl;
                    ts->uploaded_pal_gen   = cur_pal_gen;
                    ts->uploaded_pal_stamp = cur_pal_stamp;
                    ts->uploaded_pal_flags = cur_pal_flags;
                    ts->tex_uploaded_once  = 1u;
                    if (ts->cube_gpu_dirty == 0u) ts->rtt_mip0_only = 0u;
                }
                ts->cube_dirty_mask = 0u;
                ts->tex_dirty       = 0;
                ts->dirty_has_rect  = 0u;
                /* [DX9] AUTOGENMIPMAP cubemap: regenerate sublevels across all 6 faces after level-0 upload! */
                if (ctx->dx9 && (ts->dx9_flags & D3D_SURF_DX9_AUTOGEN) && ts->tex_levels > 1u) {
                    viogpu_dx9_generate_mips(ctx, ts, D3DTFG_LINEAR);
                }
            } else if (ctx->dx9 && (ts->dx9_flags & D3D_SURF_DX9_AUTOGEN) &&
                       ts->rtt_mip0_only && ts->tex_levels > 1u) {
                viogpu_dx9_generate_mips(ctx, ts, D3DTFG_LINEAR);
            }
            {
                int lvl0_only = (ts->tex_levels > 1u && ts->rtt_mip0_only) ? 1 : 0;
                uint32_t ssv = srgb_tex ? viogpu_dx9_get_srgb_sview(ctx, ts, lvl0_only) : 0u;
                if (ssv) {
                    sv = ssv;
                } else if (lvl0_only) {
                    uint32_t sv0 = surf_ensure_sview_lvl0(ctx, ts);
                    sv = sv0 ? sv0 : ts->tex_sview;
                } else {
                    sv = ts->tex_sview;
                }
            }
            if (out_ck_active) *out_ck_active = want_ck;
            if (out_tex_has_alpha) {
                *out_tex_has_alpha = ((ts->ddpf.dwFlags & (DDPF_ALPHAPIXELS | DDPF_ALPHA | DDPF_FOURCC)) != 0 ||
                                      pal_has_alpha || want_ck) ? 1 : 0;
            }
            if (out_bump_mode) {
                *out_bump_mode = ts->tex_is_snorm ? 0u : ddpf_bump_signed_mode(&ts->ddpf);
            }
            tex_kind = 2u;
        }
        dx9_note_stage_np2(ctx, stage, 0);
        *out_sv = sv;
        return tex_kind;
    }

    if (ts && ts->width > 0 && ts->height > 0 &&
        (ts->is_dx8_snap
         ? (ts->fp_vidmem != 0u || ts->gpu_dirty)
         : (ts->surf_lcl && ts->surf_lcl->lpGbl &&
            (ts->surf_lcl->lpGbl->fpVidMem != 0 || ts->gpu_dirty)))) {
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        uint32_t nmips = 1u;
        int ck_en = ctx->rs[D3DRENDERSTATE_COLORKEYENABLE] ? 1 : 0;
        uint32_t cur_ck_has = ts->is_dx8_snap ? ts->ck_has
                              : ((ts->surf_lcl->dwFlags & DDRAWISURF_HASCKEYSRCBLT) ? 1u : 0u);
        uint32_t cur_ck_lo  = ts->is_dx8_snap ? ts->ck_lo
                              : (cur_ck_has ? (uint32_t)ts->surf_lcl->ddckCKSrcBlt.dwColorSpaceLowValue : 0u);
        uint32_t cur_ck_hi  = ts->is_dx8_snap ? ts->ck_hi
                              : (cur_ck_has ? (uint32_t)ts->surf_lcl->ddckCKSrcBlt.dwColorSpaceHighValue : 0u);
        int want_ck = (ck_en && cur_ck_has) ? 1 : 0;

        if (!ts->is_dx8_snap) {
            uint32_t cur_fp = (uint32_t)ts->surf_lcl->lpGbl->fpVidMem;
            if (cur_fp != 0u && cur_fp != ts->fp_vidmem) {
                surf_update_fp(ts, cur_fp);
                ts->tex_dirty      = 1;
                ts->dirty_has_rect = 0u;
                ts->gpu_dirty      = 0u;
            }
            ts->pitch = (uint32_t)ts->surf_lcl->lpGbl->lPitch;
        }

        if (!surf_ensure_gpu_tex(ctx, ts, 0, want_ck, NULL, &nmips)) {
            dx9_note_stage_np2(ctx, stage, 0);
            *out_sv = sv;
            return 0u;
        }
        if (ts->tex_res_id && ts->tex_sview) {
            const PALETTEENTRY *pal_entries = NULL;
            int pal_has_alpha = 0;
            LPDDRAWI_DDRAWPALETTE_GBL cur_pal_gbl = NULL;
            DWORD cur_pal_hdl = 0u, cur_pal_stamp = 0u, cur_pal_flags = 0u;
            uint32_t cur_pal_gen = 0u;
            int mips_collected = 0;

            if (!ts->gpu_dirty) {
                if (!ts->is_dx8_snap &&
                    ((ts->caps & DDSCAPS_SYSTEMMEMORY) || (ts->surf_lcl->ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY))) {
                    DWORD stamp = 0u;
                    uint32_t lv;
                    if (out_is_sysmem) *out_is_sysmem = 1;
                    nmips = collect_mip_chain(ts->surf_lcl, mips);
                    if (nmips == 0u) nmips = 1u;
                    mips_collected = 1;
                    for (lv = 0u; lv < nmips; lv++) {
                        LPDDRAWI_DDRAWSURFACE_GBL mg = mips[lv]->lpGbl;
                        if (mg) {
                            LPDDRAWI_DDRAWSURFACE_GBL_MORE gm = GET_LPDDRAWSURFACE_GBL_MORE(mg);
                            if (gm && gm->dwSize >= (DWORD)(__builtin_offsetof(DDRAWI_DDRAWSURFACE_GBL_MORE, dwContentsStamp) + 4u)) {
                                stamp = (stamp * 33u) ^ gm->dwContentsStamp;
                            }
                        }
                    }
                    if (!ts->has_stamp || stamp != ts->last_contents_stamp) {
                        ts->last_contents_stamp = stamp;
                        ts->has_stamp           = 1;
                        ts->tex_dirty           = 1;
                        ts->dirty_has_rect      = 0u;
                    }
                }

                if (want_ck != ts->ck_applied ||
                    (want_ck && (cur_ck_lo != ts->ck_lo || cur_ck_hi != ts->ck_hi))) {
                    ts->tex_dirty      = 1;
                    ts->dirty_has_rect = 0u;
                }

                if (ts->ddpf.dwFlags & DDPF_PALETTEINDEXED8) {
                    d3d_dp2_pal_t *dp = ts->dp2_pal_hdl ? dp2_pal_find(ctx, ts->dp2_pal_hdl) : NULL;
                    if (dp) {
                        cur_pal_hdl   = dp->handle;
                        cur_pal_gen   = dp->gen;
                        cur_pal_flags = ts->dp2_pal_flags | dp->flags;
                        pal_entries   = dp->entries;
                        pal_has_alpha = (cur_pal_flags & (DDPCAPS_ALPHA | DDRAWIPAL_ALPHA)) ? 1 : 0;
                    } else if (!ts->is_dx8_snap && ts->surf_lcl->lpDDPalette &&
                               ts->surf_lcl->lpDDPalette->lpLcl && ts->surf_lcl->lpDDPalette->lpLcl->lpGbl) {
                        LPDDRAWI_DDRAWPALETTE_GBL pg = ts->surf_lcl->lpDDPalette->lpLcl->lpGbl;
                        cur_pal_gbl   = pg;
                        cur_pal_gen   = pal_get_gen(ctx->pid, pg);
                        cur_pal_stamp = pg->dwContentsStamp;
                        cur_pal_flags = pg->dwFlags;
                        pal_entries   = pg->lpColorTable;
                        pal_has_alpha = (pg->dwFlags & (DDRAWIPAL_ALPHA | DDPCAPS_ALPHA)) ? 1 : 0;
                    }
                    if (cur_pal_gbl   != ts->uploaded_pal_gbl   ||
                        cur_pal_hdl   != ts->uploaded_pal_hdl   ||
                        cur_pal_gen   != ts->uploaded_pal_gen   ||
                        cur_pal_stamp != ts->uploaded_pal_stamp ||
                        cur_pal_flags != ts->uploaded_pal_flags) {
                        ts->tex_dirty      = 1;
                        ts->dirty_has_rect = 0u;
                    }
                }
            }

            if (ts->tex_dirty) {
                uint32_t lv, up_n;
                int is_rtt_tex = (ts->caps & DDSCAPS_3DDEVICE) ? 1 : 0;
                int any_lv_gpu_dirty = 0;
                int flushed_dma = 0;
                int use_partial = (!is_rtt_tex && ts->tex_uploaded_once && ts->dirty_has_rect &&
                                   ts->dirty_x1 > ts->dirty_x0 && ts->dirty_y1 > ts->dirty_y0) ? 1 : 0;
                if (ts->is_dx8_snap) {
                    uint32_t sn = ts->snap_nmips ? (uint32_t)ts->snap_nmips : 1u;
                    up_n = (sn < ts->tex_levels) ? sn : ts->tex_levels;
                    if (use_partial) {
                        uint32_t lfp    = ts->snap_nmips ? ts->snap_mips[0].fp : ts->fp_vidmem;
                        uint32_t lpitch = ts->snap_nmips ? ts->snap_mips[0].pitch : ts->pitch;
                        uint32_t mw     = ts->snap_nmips ? (uint32_t)ts->snap_mips[0].w : ts->width;
                        uint32_t mh     = ts->snap_nmips ? (uint32_t)ts->snap_mips[0].h : ts->height;
                        uint32_t x0 = ts->dirty_x0, y0 = ts->dirty_y0;
                        uint32_t x1 = ts->dirty_x1, y1 = ts->dirty_y1;
                        if (x1 > mw) x1 = mw;
                        if (y1 > mh) y1 = mh;
                        if (lfp && x1 > x0 && y1 > y0) {
                            tex_upload_subbox(ctx, ts, 0u, x0, y0, 0u, x1 - x0, y1 - y0, 1u,
                                              mw, mh, (const uint8_t *)(uintptr_t)lfp, lpitch, 0u,
                                              NULL, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                    } else {
                        for (lv = 0u; lv < up_n; lv++) {
                            uint32_t lfp    = ts->snap_nmips ? ts->snap_mips[lv].fp : ts->fp_vidmem;
                            uint32_t lpitch = ts->snap_nmips ? ts->snap_mips[lv].pitch : ts->pitch;
                            uint32_t mw     = ts->snap_nmips ? (uint32_t)ts->snap_mips[lv].w : ts->width;
                            uint32_t mh     = ts->snap_nmips ? (uint32_t)ts->snap_mips[lv].h : ts->height;
                            if (is_rtt_tex) {
                                if (lv == 0u && ts->gpu_dirty) {
                                    any_lv_gpu_dirty = 1;
                                    continue;
                                }
                                if (lv > 0u && lfp != 0u) {
                                    d3d_surf_t *ms = find_surf_by_fp(lfp);
                                    if (ms && ms->gpu_dirty) {
                                        any_lv_gpu_dirty = 1;
                                        continue;
                                    }
                                }
                            }
                            if (!lfp || mw == 0u || mh == 0u) break;
                            tex_upload_subbox(ctx, ts, lv, 0u, 0u, 0u, mw, mh, 1u,
                                              mw, mh, (const uint8_t *)(uintptr_t)lfp, lpitch, 0u,
                                              NULL, pal_entries, pal_has_alpha, 0, &flushed_dma);
                        }
                        ts->tex_uploaded_once = 1u;
                    }
                } else {
                    if (!mips_collected) {
                        nmips = collect_mip_chain(ts->surf_lcl, mips);
                        if (nmips == 0u) nmips = 1u;
                    }
                    up_n = (nmips < ts->tex_levels) ? nmips : ts->tex_levels;
                    if (use_partial && mips[0] && mips[0]->lpGbl && mips[0]->lpGbl->fpVidMem) {
                        LPDDRAWI_DDRAWSURFACE_LCL ml = mips[0];
                        uint32_t mw = (uint32_t)ml->lpGbl->wWidth;
                        uint32_t mh = (uint32_t)ml->lpGbl->wHeight;
                        uint32_t x0 = ts->dirty_x0, y0 = ts->dirty_y0;
                        uint32_t x1 = ts->dirty_x1, y1 = ts->dirty_y1;
                        if (x1 > mw) x1 = mw;
                        if (y1 > mh) y1 = mh;
                        if (x1 > x0 && y1 > y0) {
                            tex_upload_subbox(ctx, ts, 0u, x0, y0, 0u, x1 - x0, y1 - y0, 1u,
                                              mw, mh, (const uint8_t *)(uintptr_t)ml->lpGbl->fpVidMem,
                                              (uint32_t)ml->lpGbl->lPitch, 0u,
                                              ts->surf_lcl, pal_entries, pal_has_alpha, want_ck, &flushed_dma);
                        }
                    } else {
                        for (lv = 0u; lv < up_n; lv++) {
                            LPDDRAWI_DDRAWSURFACE_LCL ml = mips[lv];
                            uint32_t mw = (uint32_t)ml->lpGbl->wWidth;
                            uint32_t mh = (uint32_t)ml->lpGbl->wHeight;
                            if (is_rtt_tex) {
                                if (lv == 0u && ts->gpu_dirty) {
                                    any_lv_gpu_dirty = 1;
                                    continue;
                                }
                                if (lv > 0u) {
                                    d3d_surf_t *ms = find_surf_by_lcl_exact_ptr(ml);
                                    if (ms && ms->gpu_dirty) {
                                        any_lv_gpu_dirty = 1;
                                        continue;
                                    }
                                }
                            }
                            if (!ml->lpGbl->fpVidMem || mw == 0u || mh == 0u) break;
                            tex_upload_subbox(ctx, ts, lv, 0u, 0u, 0u, mw, mh, 1u,
                                              mw, mh, (const uint8_t *)(uintptr_t)ml->lpGbl->fpVidMem,
                                              (uint32_t)ml->lpGbl->lPitch, 0u,
                                              ts->surf_lcl, pal_entries, pal_has_alpha, want_ck, &flushed_dma);
                        }
                        ts->tex_uploaded_once = 1u;
                    }
                }
                ts->ck_has             = cur_ck_has;
                ts->ck_applied         = want_ck;
                ts->ck_lo              = cur_ck_lo;
                ts->ck_hi              = cur_ck_hi;
                ts->uploaded_pal_gbl   = cur_pal_gbl;
                ts->uploaded_pal_hdl   = cur_pal_hdl;
                ts->uploaded_pal_gen   = cur_pal_gen;
                ts->uploaded_pal_stamp = cur_pal_stamp;
                ts->uploaded_pal_flags = cur_pal_flags;
                if (!any_lv_gpu_dirty) {
                    ts->gpu_dirty     = 0u;
                    ts->rtt_mip0_only = 0u;
                }
                ts->tex_dirty          = 0;
                ts->dirty_has_rect     = 0u;
                /* [DX9] AUTOGENMIPMAP: automatically regenerate sublevels whenever level 0 was uploaded! */
                if (ctx->dx9 && (ts->dx9_flags & D3D_SURF_DX9_AUTOGEN) &&
                    ts->tex_levels > 1u && up_n < ts->tex_levels) {
                    viogpu_dx9_generate_mips(ctx, ts, D3DTFG_LINEAR);
                }
            } else if (ctx->dx9 && (ts->dx9_flags & D3D_SURF_DX9_AUTOGEN) &&
                       ts->rtt_mip0_only && ts->tex_levels > 1u) {
                /* [DX9] AUTOGENMIPMAP | RENDERTARGET: regenerate sublevels after GPU drew to level 0! */
                viogpu_dx9_generate_mips(ctx, ts, D3DTFG_LINEAR);
            }
            {
                int lvl0_only = (ts->tex_levels > 1u && ts->rtt_mip0_only) ? 1 : 0;
                uint32_t ssv = srgb_tex ? viogpu_dx9_get_srgb_sview(ctx, ts, lvl0_only) : 0u;
                if (ssv) {
                    sv = ssv;
                } else if (lvl0_only) {
                    uint32_t sv0 = surf_ensure_sview_lvl0(ctx, ts);
                    sv = sv0 ? sv0 : ts->tex_sview;
                } else {
                    sv = ts->tex_sview;
                }
            }
            if (out_ck_active) *out_ck_active = want_ck;
            if (out_tex_has_alpha) {
                *out_tex_has_alpha = ((ts->ddpf.dwFlags & (DDPF_ALPHAPIXELS | DDPF_ALPHA | DDPF_FOURCC)) != 0 ||
                                      pal_has_alpha || want_ck) ? 1 : 0;
            }
            if (out_bump_mode) {
                *out_bump_mode = ts->tex_is_snorm ? 0u : ddpf_bump_signed_mode(&ts->ddpf);
            }
            tex_kind = 1u;
            if (ctx->dx9) {
                int is_np2 = (ts->tex_w > 0u && ts->tex_h > 0u &&
                              ((ts->tex_w & (ts->tex_w - 1u)) != 0u ||
                               (ts->tex_h & (ts->tex_h - 1u)) != 0u)) ? 1 : 0;
                dx9_note_stage_np2(ctx, stage, is_np2);
            }
        }
    } else if (th != 0) {
        d3d_dbg_event("TEX_MISS", th, (uint32_t)(uintptr_t)ts,
                      ts ? (ts->is_dx8_snap ? ts->fp_vidmem
                            : ((ts->surf_lcl && ts->surf_lcl->lpGbl) ? (uint32_t)ts->surf_lcl->lpGbl->fpVidMem : 0u))
                         : 0u);
    }
    if (tex_kind == 0u) dx9_note_stage_np2(ctx, stage, 0);

    *out_sv = sv;
    return tex_kind;
}

/* [2.2 + DX8 Ph4 + Wave C] Bind ALL MAX_TEX_STAGES sampler views atomically from slot 0
 * while skipping unused stages not in stage_mask when programmable PS is active! */
static __attribute__((noinline)) void sync_and_bind_textures(d3d_ctx_t *ctx, uint32_t out_tex_kind[16],
                                   int *out_any_ck, int *out_tex0_alpha,
                                   uint16_t *out_bump_modes, int force_all_stages,
                                   uint16_t stage_mask) {
    uint32_t sv[16];
    uint32_t s, num_stages = force_all_stages ? MAX_TEX_STAGES : ctx_active_tex_stages(ctx);
    int use_16 = (force_all_stages && ctx->dx9 && (stage_mask & 0xFF00u)) ? 1 : 0;
    int any_ck = 0, a0 = 0, changed = 0, any_sysmem = 0;
    uint8_t ck_mask = 0u;
    uint16_t bmodes = 0u;
    int st0_enabled = force_all_stages ? 1
                      : ((ctx->tss[0][D3DTSS_COLOROP] != D3DTOP_DISABLE &&
                          ctx->tss[0][D3DTSS_COLOROP] != 0u) ? 1 : 0);

    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if (force_all_stages && !(stage_mask & (1u << s)) && ctx->bound_sview[s]) {
            sv[s] = ctx->bound_sview[s];
            out_tex_kind[s] = (uint32_t)ctx->last_tex_kind[s];
            bmodes |= (uint16_t)(ctx->last_bump_modes & (3u << (s * 2u)));
            if (ctx->last_ck_mask & (1u << s)) ck_mask |= (uint8_t)(1u << s);
        } else {
            sv[s] = (force_all_stages && ctx->black_sview) ? ctx->black_sview : ctx->white_sview;
            out_tex_kind[s] = 0u;
        }
    }
    if (st0_enabled) {
        for (s = 0u; s < num_stages; s++) {
            int ck = 0, sysm = 0;
            uint32_t bm = 0u;
            if (force_all_stages && !(stage_mask & (1u << s))) continue;
            out_tex_kind[s] = sync_tex_stage(ctx, (int)s, &sv[s], &ck, (s == 0u) ? &a0 : NULL, &bm, &sysm);
            if (force_all_stages && out_tex_kind[s] == 0u && ctx->black_sview) {
                sv[s] = ctx->black_sview;
            }
            if (ck) ck_mask |= (uint8_t)(1u << s);
            if (sysm) any_sysmem = 1;
            if (bm) bmodes |= (uint16_t)((bm & 3u) << (s * 2u));
        }
    }
    ctx->last_ck_mask = ck_mask;
    any_ck = ((ck_mask & (uint8_t)(stage_mask & 0xFFu)) != 0u) ? 1 : 0;
    if (use_16) {
        for (s = 8u; s < 16u; s++) {
            int ck = 0, sysm = 0;
            out_tex_kind[s] = 0u;
            if (stage_mask & (1u << s)) {
                out_tex_kind[s] = sync_tex_stage(ctx, (int)s, &sv[s], &ck, NULL, NULL, &sysm);
                if (out_tex_kind[s] == 0u && ctx->black_sview) sv[s] = ctx->black_sview;
                if (sysm) any_sysmem = 1;
            } else if (ctx->dx9->bound_ext_sview[s - 8u]) {
                sv[s] = ctx->dx9->bound_ext_sview[s - 8u];
                out_tex_kind[s] = (uint32_t)ctx->dx9->last_ext_tex_kind[s - 8u];
            } else {
                sv[s] = ctx->black_sview ? ctx->black_sview : ctx->white_sview;
            }
        }
    } else {
        for (s = 8u; s < 16u; s++) out_tex_kind[s] = 0u;
    }
    ctx->any_bound_sysmem_tex = (uint8_t)any_sysmem;
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if (ctx->bound_sview[s] != sv[s]) { changed = 1; break; }
    }
    if (use_16) {
        if (!ctx->dx9->ext_sview_active) changed = 1;
        for (s = 0u; !changed && s < 8u; s++) {
            if (ctx->dx9->bound_ext_sview[s] != sv[8u + s]) { changed = 1; break; }
        }
        if (changed) {
            uint32_t *p = cb_alloc(ctx, 3u + 16u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + 16u);
            p[1] = PIPE_SHADER_FRAGMENT;
            p[2] = 0u;
            for (s = 0u; s < 8u; s++) {
                p[3u + s] = sv[s];
                ctx->bound_sview[s] = sv[s];
            }
            for (s = 0u; s < 8u; s++) {
                p[11u + s] = sv[8u + s];
                ctx->dx9->bound_ext_sview[s] = sv[8u + s];
            }
            ctx->dx9->ext_sview_active = 1u;
        }
    } else if (changed) {
        uint32_t *p = cb_alloc(ctx, 3u + MAX_TEX_STAGES);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0u, 2u + MAX_TEX_STAGES);
        p[1] = PIPE_SHADER_FRAGMENT;
        p[2] = 0u;
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            p[3u + s] = sv[s];
            ctx->bound_sview[s] = sv[s];
        }
        if (ctx->dx9 && ctx->dx9->ext_sview_active) {
            for (s = 0u; s < 8u; s++) ctx->dx9->bound_ext_sview[s] = 0u;
            ctx->dx9->ext_sview_active = 0u;
        }
    }
    if (out_any_ck) *out_any_ck = any_ck;
    if (out_tex0_alpha) *out_tex0_alpha = a0;
    if (out_bump_modes) *out_bump_modes = bmodes;
}

/* [2.2] Exact 5-bit packing of DX7 D3DTA_* (bits 0..2=src 0..4, b3=COMPLEMENT, b4=ALPHAREPLICATE) */
static inline uint32_t pack_d3dta(uint32_t a) {
    return (a & 7u) | ((a >> 1) & 0x18u);
}

static void emit_tgsi_load_arg(tgsi_buf_t *tb, const char *dst_reg, uint32_t arg, uint32_t stage) {
    const char *src;
    uint32_t sel = arg & D3DTA_SELECTMASK;
    if (sel == MY_D3DTA_CONSTANT) {
        tb_puts(tb, "MOV ");
        tb_puts(tb, dst_reg);
        tb_reg(tb, ", CONST[", 19u + stage, (arg & D3DTA_ALPHAREPLICATE) ? "].wwww\n" : "]\n");
    } else {
        switch (sel) {
        case D3DTA_TEXTURE:  src = "TEMP[0]"; break;
        case D3DTA_TFACTOR:  src = "CONST[0]"; break;
        case D3DTA_SPECULAR: src = "IN[1]"; break;   /* [Wave B] COLOR[1] = full RGBA Specular */
        case MY_D3DTA_TEMP:  src = "TEMP[6]"; break; /* [DX8] D3DTA_TEMP temporary combiner reg */
        case D3DTA_CURRENT:  src = "TEMP[1]"; break; /* [2.2] Pre-initialized to IN[0] before stage 0 */
        case D3DTA_DIFFUSE:
        default:             src = "IN[0]"; break;
        }
        tb_puts(tb, "MOV ");
        tb_puts(tb, dst_reg);
        tb_puts(tb, ", ");
        tb_puts(tb, src);
        tb_puts(tb, (arg & D3DTA_ALPHAREPLICATE) ? ".wwww\n" : "\n");
    }
    if (arg & D3DTA_COMPLEMENT) {
        tb_puts(tb, "SUB ");
        tb_puts(tb, dst_reg);
        tb_puts(tb, ", IMM[0].xxxx, ");
        tb_puts(tb, dst_reg);
        tb_puts(tb, "\n");
    }
}

/* In-shader EWA anisotropic 2D sampler using DDX/DDY/TXD.
 * Works around upstream libvirglrenderer 1.1.0 omitting GL_TEXTURE_MAX_ANISOTROPY_EXT
 * in vrend_create_sampler_state (GL_ARB_sampler_objects path).
 * Reads base UV from TEMP[7].xy, writes filtered RGBA to TEMP[0], uses scratch TEMP[8..11].
 * Expects IMM[0]={1,2,0.5,0}, IMM[1]={4,1.9921875,-1,1e-12}, IMM[2]={-1.44269504,100,-0.5,0.0625},
 * IMM[3]={0.5,0.25,0.125,0.0625}, IMM[4]={1.0,1/3,1/7,1/15}. */
static void emit_tgsi_sample_2d_aniso(tgsi_buf_t *tb, uint32_t stage, uint32_t aniso_q) {
    static const char *asw[4] = { "xxxx", "yyyy", "zzzz", "wwww" };
    uint32_t qi = (aniso_q >= 1u && aniso_q <= 4u) ? (aniso_q - 1u) : 3u;
    uint32_t ntaps = 1u << (qi + 1u); /* 2, 4, 8, or 16 */
    uint32_t k;

    tb_puts(tb,
            "DDX TEMP[8].xy, TEMP[7].xyyy\n"
            "DDY TEMP[9].xy, TEMP[7].xyyy\n"
            "MUL TEMP[10].xy, TEMP[8].xyyy, TEMP[8].xyyy\n"
            "ADD TEMP[8].z, TEMP[10].xxxx, TEMP[10].yyyy\n"
            "MUL TEMP[10].xy, TEMP[9].xyyy, TEMP[9].xyyy\n"
            "ADD TEMP[8].w, TEMP[10].xxxx, TEMP[10].yyyy\n"
            "SLT TEMP[9].z, TEMP[8].zzzz, TEMP[8].wwww\n"
            "MAX TEMP[10].z, TEMP[8].zzzz, TEMP[8].wwww\n"
            "MIN TEMP[10].w, TEMP[8].zzzz, TEMP[8].wwww\n"
            "LRP TEMP[11].xy, TEMP[9].zzzz, TEMP[8].xyyy, TEMP[9].xyyy\n"
            "LRP TEMP[10].xy, TEMP[9].zzzz, TEMP[9].xyyy, TEMP[8].xyyy\n"
            "MAX TEMP[8].x, TEMP[10].zzzz, IMM[1].wwww\n"
            "RCP TEMP[8].x, TEMP[8].xxxx\n"
            "MUL TEMP[8].y, TEMP[10].wwww, TEMP[8].xxxx\n"
            "MAX TEMP[8].z, TEMP[8].yyyy, IMM[1].wwww\n"
            "RSQ TEMP[8].z, TEMP[8].zzzz\n"
            "MUL TEMP[8].y, TEMP[8].yyyy, TEMP[8].zzzz\n");
    tb_puts(tb, "MAX TEMP[8].y, TEMP[8].yyyy, IMM[3].");
    tb_puts(tb, asw[qi]);
    tb_puts(tb, "\n"
            "MIN TEMP[8].y, TEMP[8].yyyy, IMM[0].xxxx\n"
            "MUL TEMP[11].zw, TEMP[10].xyxy, TEMP[8].yyyy\n"
            "SUB TEMP[8].z, IMM[0].xxxx, TEMP[8].yyyy\n"
            "MUL TEMP[10].xy, TEMP[10].xyyy, TEMP[8].zzzz\n"
            "MAD TEMP[8].xy, TEMP[10].xyyy, IMM[2].zzzz, TEMP[7].xyyy\n");
    tb_puts(tb, "MUL TEMP[10].xy, TEMP[10].xyyy, IMM[4].");
    tb_puts(tb, asw[qi]);
    tb_puts(tb, "\n");

    for (k = 0u; k < ntaps; k++) {
        if (k == 0u) {
            tb_reg(tb, "TXD TEMP[0], TEMP[8].xyyy, TEMP[11].xyyy, TEMP[11].zwww, SAMP[", stage, "], 2D\n");
        } else {
            tb_reg(tb, "TXD TEMP[9], TEMP[8].xyyy, TEMP[11].xyyy, TEMP[11].zwww, SAMP[", stage, "], 2D\n");
            tb_puts(tb, "ADD TEMP[0], TEMP[0], TEMP[9]\n");
        }
        if (k + 1u < ntaps) {
            tb_puts(tb, "ADD TEMP[8].xy, TEMP[8].xyyy, TEMP[10].xyyy\n");
        }
    }
    tb_puts(tb, "MUL TEMP[0], TEMP[0], IMM[3].");
    tb_puts(tb, asw[qi]);
    tb_puts(tb, "\n");
}

static uint32_t stage_aniso_q(const d3d_ctx_t *ctx, uint32_t s, uint32_t tk) {
    DWORD min_raw, ma;
    if (tk != 1u) return 0u;
    min_raw = ctx->tss[s][D3DTSS_MINFILTER];
    /* [Wave C] Gate EWA anisotropic shader sampling strictly on min_aniso != 0 (NOT mag_aniso alone!) */
    if (min_raw != MY_D3DTEXF_ANISOTROPIC) return 0u;
    ma = ctx->tss[s][MY_D3DTSS_MAXANISOTROPY];
    if (ma <= 1u) return 0u;
    if (ma <= 2u) return 1u;
    if (ma <= 4u) return 2u;
    if (ma <= 8u) return 3u;
    return 4u;
}

static int tss_op_reads_texture(uint32_t op, uint32_t a0, uint32_t a1, uint32_t a2) {
    if (op == D3DTOP_DISABLE || op == 0u) return 0;
    if (op == D3DTOP_BUMPENVMAP || op == D3DTOP_BUMPENVMAPLUMINANCE ||
        op == D3DTOP_BLENDTEXTUREALPHA || op == D3DTOP_BLENDTEXTUREALPHAPM) {
        return 1;
    }
    if (op == D3DTOP_SELECTARG1) return ((a1 & D3DTA_SELECTMASK) == D3DTA_TEXTURE) ? 1 : 0;
    if (op == D3DTOP_SELECTARG2) return ((a2 & D3DTA_SELECTMASK) == D3DTA_TEXTURE) ? 1 : 0;
    if ((a1 & D3DTA_SELECTMASK) == D3DTA_TEXTURE) return 1;
    if ((a2 & D3DTA_SELECTMASK) == D3DTA_TEXTURE) return 1;
    if ((op == MY_D3DTOP_MULTIPLYADD || op == MY_D3DTOP_LERP) &&
        (a0 & D3DTA_SELECTMASK) == D3DTA_TEXTURE) {
        return 1;
    }
    return 0;
}

static void emit_tgsi_stage(tgsi_buf_t *tb, uint32_t stage, uint32_t tk, int is_proj, int prev_bump,
                            int bump_biased, uint32_t aniso_q,
                            uint32_t cop, uint32_t ca0, uint32_t ca1, uint32_t ca2,
                            uint32_t aop, uint32_t aa0, uint32_t aa1, uint32_t aa2,
                            uint32_t res_temp) {
    uint32_t in_idx = 3u + stage;

    /* [2.5 + Wave C] EMBM Bump Stage: native SNORM returns signed [-1,+1] directly (MOV);
     * CPU-converted BGRA8 biased bump maps decode via affine MAD. */
    if (cop == D3DTOP_BUMPENVMAP || cop == D3DTOP_BUMPENVMAPLUMINANCE) {
        uint32_t bc = 3u + stage * 2u;
        if (tk == 0u) {
            tb_puts(tb, "MOV TEMP[5].xy, IMM[0].wwww\n");
            if (cop == D3DTOP_BUMPENVMAPLUMINANCE) {
                tb_puts(tb, "MOV TEMP[5].z, IMM[0].xxxx\n");
            }
            return;
        }
        if (tk == 3u) {
            if (is_proj) {
                tb_reg(tb, "TXP TEMP[0], IN[", in_idx, "], SAMP[");
            } else {
                tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyzz, SAMP[");
            }
            tb_putu(tb, stage); tb_puts(tb, "], 3D\n");
        } else if (tk == 2u) {
            tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyzz, SAMP[");
            tb_putu(tb, stage); tb_puts(tb, "], CUBE\n");
        } else if (is_proj) {
            tb_reg(tb, "TXP TEMP[0], IN[", in_idx, "], SAMP[");
            tb_putu(tb, stage); tb_puts(tb, "], 2D\n");
        } else {
            tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyyy, SAMP[");
            tb_putu(tb, stage); tb_puts(tb, "], 2D\n");
        }
        if (bump_biased) {
            tb_puts(tb, "MAD TEMP[5].xy, TEMP[0].xyyy, IMM[1].yyyy, IMM[1].zzzz\n");
        } else {
            tb_puts(tb, "MOV TEMP[5].xy, TEMP[0].xyyy\n");
        }
        /* (du', dv') = (du*m00 + dv*m10, du*m01 + dv*m11) using CONST[bc+0] = {m00, m01, m10, m11} */
        tb_reg(tb, "MUL TEMP[2].xy, TEMP[5].xxxx, CONST[", bc, "].xyyy\n");
        tb_reg(tb, "MAD TEMP[5].xy, TEMP[5].yyyy, CONST[", bc, "].zwww, TEMP[2].xyyy\n");
        if (cop == D3DTOP_BUMPENVMAPLUMINANCE) {
            tb_reg(tb, "MAD_SAT TEMP[5].z, TEMP[0].zzzz, CONST[", bc + 1u, "].xxxx, CONST[");
            tb_putu(tb, bc + 1u); tb_puts(tb, "].yyyy\n");
        }
        return;
    }

    /* Sample stage texture into TEMP[0] (2D, projected 2D TXP [P1-27], CUBE [2.4], 3D [DX8], or EMBM [2.5]) */
    if (tk == 0u) {
        /* Unbound texture fallback when only ALPHAOP reads D3DTA_TEXTURE: (0, 0, 0, 1) */
        tb_puts(tb, "MOV TEMP[0], IMM[0].wwwx\n");
    } else if (prev_bump != 0) {
        if (tk == 3u) {
            if (is_proj) {
                tb_reg(tb, "MAD TEMP[2].xy, TEMP[5].xyyy, IN[", in_idx, "].wwww, IN[");
                tb_putu(tb, in_idx); tb_puts(tb, "].xyyy\n");
                tb_reg(tb, "MOV TEMP[2].zw, IN[", in_idx, "]\n");
                tb_reg(tb, "TXP TEMP[0], TEMP[2], SAMP[", stage, "], 3D\n");
            } else {
                tb_reg(tb, "ADD TEMP[2].xy, IN[", in_idx, "].xyyy, TEMP[5].xyyy\n");
                tb_reg(tb, "MOV TEMP[2].z, IN[", in_idx, "].zzzz\n");
                tb_reg(tb, "TEX TEMP[0], TEMP[2].xyzz, SAMP[", stage, "], 3D\n");
            }
        } else if (tk == 2u) {
            tb_reg(tb, "ADD TEMP[2].xy, IN[", in_idx, "].xyyy, TEMP[5].xyyy\n");
            tb_reg(tb, "MOV TEMP[2].z, IN[", in_idx, "].zzzz\n");
            tb_reg(tb, "TEX TEMP[0], TEMP[2].xyzz, SAMP[", stage, "], CUBE\n");
        } else if (is_proj) {
            if (aniso_q > 0u) {
                tb_reg(tb, "ABS TEMP[7].z, IN[", in_idx, "].wwww\n");
                tb_puts(tb, "SLT TEMP[7].z, IMM[1].wwww, TEMP[7].zzzz\n");
                tb_reg(tb, "LRP TEMP[7].w, TEMP[7].zzzz, IN[", in_idx, "].wwww, IMM[0].xxxx\n");
                tb_puts(tb, "RCP TEMP[7].w, TEMP[7].wwww\n");
                tb_reg(tb, "MAD TEMP[7].xy, IN[", in_idx, "].xyyy, TEMP[7].wwww, TEMP[5].xyyy\n");
                emit_tgsi_sample_2d_aniso(tb, stage, aniso_q);
            } else {
                /* (u + du'*q, v + dv'*q) / q == u/q + du', v/q + dv' while preserving TEMP[5].z luminance */
                tb_reg(tb, "MAD TEMP[5].xy, TEMP[5].xyyy, IN[", in_idx, "].wwww, IN[");
                tb_putu(tb, in_idx); tb_puts(tb, "].xyyy\n");
                tb_reg(tb, "MOV TEMP[5].w, IN[", in_idx, "].wwww\n");
                tb_reg(tb, "TXP TEMP[0], TEMP[5], SAMP[", stage, "], 2D\n");
            }
        } else {
            if (aniso_q > 0u) {
                tb_reg(tb, "ADD TEMP[7].xy, IN[", in_idx, "].xyyy, TEMP[5].xyyy\n");
                emit_tgsi_sample_2d_aniso(tb, stage, aniso_q);
            } else {
                tb_reg(tb, "ADD TEMP[5].xy, IN[", in_idx, "].xyyy, TEMP[5].xyyy\n");
                tb_reg(tb, "TEX TEMP[0], TEMP[5].xyyy, SAMP[", stage, "], 2D\n");
            }
        }
        if (prev_bump == 2) {
            /* BUMPENVMAPLUMINANCE scales all 4 channels (RGBA) by L' */
            tb_puts(tb, "MUL TEMP[0], TEMP[0], TEMP[5].zzzz\n");
        }
    } else if (tk == 3u) {
        if (is_proj) {
            tb_reg(tb, "TXP TEMP[0], IN[", in_idx, "], SAMP[");
        } else {
            tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyzz, SAMP[");
        }
        tb_putu(tb, stage); tb_puts(tb, "], 3D\n");
    } else if (tk == 2u) {
        tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyzz, SAMP[");
        tb_putu(tb, stage); tb_puts(tb, "], CUBE\n");
    } else if (is_proj) {
        if (aniso_q > 0u) {
            tb_reg(tb, "ABS TEMP[7].z, IN[", in_idx, "].wwww\n");
            tb_puts(tb, "SLT TEMP[7].z, IMM[1].wwww, TEMP[7].zzzz\n");
            tb_reg(tb, "LRP TEMP[7].w, TEMP[7].zzzz, IN[", in_idx, "].wwww, IMM[0].xxxx\n");
            tb_puts(tb, "RCP TEMP[7].w, TEMP[7].wwww\n");
            tb_reg(tb, "MUL TEMP[7].xy, IN[", in_idx, "].xyyy, TEMP[7].wwww\n");
            emit_tgsi_sample_2d_aniso(tb, stage, aniso_q);
        } else {
            tb_reg(tb, "TXP TEMP[0], IN[", in_idx, "], SAMP[");
            tb_putu(tb, stage); tb_puts(tb, "], 2D\n");
        }
    } else if (aniso_q > 0u) {
        tb_reg(tb, "MOV TEMP[7].xy, IN[", in_idx, "].xyyy\n");
        emit_tgsi_sample_2d_aniso(tb, stage, aniso_q);
    } else {
        tb_reg(tb, "TEX TEMP[0], IN[", in_idx, "].xyyy, SAMP[");
        tb_putu(tb, stage); tb_puts(tb, "], 2D\n");
    }

    /* Color Op -> TEMP[4].xyz (skip dead operand MOVs on SELECTARG1/SELECTARG2) */
    if (cop != D3DTOP_SELECTARG2) emit_tgsi_load_arg(tb, "TEMP[2]", ca1, stage);
    if (cop != D3DTOP_SELECTARG1) emit_tgsi_load_arg(tb, "TEMP[3]", ca2, stage);
    if (cop == MY_D3DTOP_MULTIPLYADD || cop == MY_D3DTOP_LERP) {
        emit_tgsi_load_arg(tb, "TEMP[7]", ca0, stage);
    }
    switch (cop) {
    case D3DTOP_SELECTARG1:
        tb_puts(tb, "MOV TEMP[4].xyz, TEMP[2]\n");
        break;
    case D3DTOP_SELECTARG2:
        tb_puts(tb, "MOV TEMP[4].xyz, TEMP[3]\n");
        break;
    case D3DTOP_ADD:
        tb_puts(tb, "ADD_SAT TEMP[4].xyz, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_ADDSIGNED:
        tb_puts(tb, "ADD TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "SUB_SAT TEMP[4].xyz, TEMP[4], IMM[0].zzzz\n");
        break;
    case D3DTOP_ADDSIGNED2X:
        tb_puts(tb, "ADD TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "SUB TEMP[4].xyz, TEMP[4], IMM[0].zzzz\n"
                    "MUL_SAT TEMP[4].xyz, TEMP[4], IMM[0].yyyy\n");
        break;
    case D3DTOP_SUBTRACT:
        tb_puts(tb, "SUB_SAT TEMP[4].xyz, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_ADDSMOOTH:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "SUB TEMP[4].xyz, TEMP[3], TEMP[4]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[2], TEMP[4]\n");
        break;
    case D3DTOP_MODULATE2X:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "MUL_SAT TEMP[4].xyz, TEMP[4], IMM[0].yyyy\n");
        break;
    case D3DTOP_MODULATE4X:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "MUL_SAT TEMP[4].xyz, TEMP[4], IMM[1].xxxx\n");
        break;
    case D3DTOP_BLENDDIFFUSEALPHA:
        tb_puts(tb, "LRP TEMP[4].xyz, IN[0].wwww, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_BLENDTEXTUREALPHA:
        tb_puts(tb, "LRP TEMP[4].xyz, TEMP[0].wwww, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_BLENDFACTORALPHA:
        tb_puts(tb, "LRP TEMP[4].xyz, CONST[0].wwww, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_BLENDTEXTUREALPHAPM:
        tb_puts(tb, "SUB TEMP[4].xyz, IMM[0].xxxx, TEMP[0].wwww\n"
                    "MUL TEMP[4].xyz, TEMP[3], TEMP[4]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[2], TEMP[4]\n");
        break;
    case D3DTOP_BLENDCURRENTALPHA:
        tb_puts(tb, "LRP TEMP[4].xyz, TEMP[1].wwww, TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_MODULATEALPHA_ADDCOLOR:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2].wwww, TEMP[3]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[4], TEMP[2]\n");
        break;
    case D3DTOP_MODULATECOLOR_ADDALPHA:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2], TEMP[3]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[4], TEMP[2].wwww\n");
        break;
    case D3DTOP_MODULATEINVALPHA_ADDCOLOR:
        tb_puts(tb, "SUB TEMP[4].xyz, IMM[0].xxxx, TEMP[2].wwww\n"
                    "MUL TEMP[4].xyz, TEMP[4], TEMP[3]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[4], TEMP[2]\n");
        break;
    case D3DTOP_MODULATEINVCOLOR_ADDALPHA:
        tb_puts(tb, "SUB TEMP[4].xyz, IMM[0].xxxx, TEMP[2]\n"
                    "MUL TEMP[4].xyz, TEMP[4], TEMP[3]\n"
                    "ADD_SAT TEMP[4].xyz, TEMP[4], TEMP[2].wwww\n");
        break;
    case D3DTOP_DOTPRODUCT3:
        /* Per DX8 spec: DOTPRODUCT3 writes replicated dot3*4 to all 4 channels (RGBA) and skips ALPHAOP */
        tb_puts(tb, "SUB TEMP[2].xyz, TEMP[2], IMM[0].zzzz\n"
                    "SUB TEMP[3].xyz, TEMP[3], IMM[0].zzzz\n"
                    "DP3 TEMP[4], TEMP[2], TEMP[3]\n"
                    "MUL_SAT TEMP[4], TEMP[4], IMM[1].xxxx\n");
        tb_puts(tb, res_temp ? "MOV TEMP[6], TEMP[4]\n" : "MOV TEMP[1], TEMP[4]\n");
        return;
    case MY_D3DTOP_MULTIPLYADD:
        tb_puts(tb, "MAD_SAT TEMP[4].xyz, TEMP[2], TEMP[3], TEMP[7]\n");
        break;
    case MY_D3DTOP_LERP:
        tb_puts(tb, "LRP TEMP[4].xyz, TEMP[7], TEMP[2], TEMP[3]\n");
        break;
    case D3DTOP_MODULATE:
    default:
        tb_puts(tb, "MUL TEMP[4].xyz, TEMP[2], TEMP[3]\n");
        break;
    }

    /* Alpha Op -> TEMP[4].w */
    if (aop == D3DTOP_DISABLE) {
        /* Preserve destination register's existing .w channel untouched (including TEMP[6].w!) */
        tb_puts(tb, res_temp ? "MOV TEMP[6].xyz, TEMP[4]\n" : "MOV TEMP[1].xyz, TEMP[4]\n");
        return;
    } else {
        if (aop != D3DTOP_SELECTARG2) emit_tgsi_load_arg(tb, "TEMP[2]", aa1, stage);
        if (aop != D3DTOP_SELECTARG1) emit_tgsi_load_arg(tb, "TEMP[3]", aa2, stage);
        if (aop == MY_D3DTOP_MULTIPLYADD || aop == MY_D3DTOP_LERP) {
            emit_tgsi_load_arg(tb, "TEMP[7]", aa0, stage);
        }
        switch (aop) {
        case D3DTOP_SELECTARG1:
            tb_puts(tb, "MOV TEMP[4].w, TEMP[2].wwww\n");
            break;
        case D3DTOP_SELECTARG2:
            tb_puts(tb, "MOV TEMP[4].w, TEMP[3].wwww\n");
            break;
        case D3DTOP_ADD:
            tb_puts(tb, "ADD_SAT TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_ADDSIGNED:
            tb_puts(tb, "ADD TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n"
                        "SUB_SAT TEMP[4].w, TEMP[4].wwww, IMM[0].zzzz\n");
            break;
        case D3DTOP_ADDSIGNED2X:
            tb_puts(tb, "ADD TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n"
                        "SUB TEMP[4].w, TEMP[4].wwww, IMM[0].zzzz\n"
                        "MUL_SAT TEMP[4].w, TEMP[4].wwww, IMM[0].yyyy\n");
            break;
        case D3DTOP_SUBTRACT:
            tb_puts(tb, "SUB_SAT TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_ADDSMOOTH:
            tb_puts(tb, "MUL TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n"
                        "SUB TEMP[4].w, TEMP[3].wwww, TEMP[4].wwww\n"
                        "ADD_SAT TEMP[4].w, TEMP[2].wwww, TEMP[4].wwww\n");
            break;
        case D3DTOP_MODULATE2X:
            tb_puts(tb, "MUL TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n"
                        "MUL_SAT TEMP[4].w, TEMP[4].wwww, IMM[0].yyyy\n");
            break;
        case D3DTOP_MODULATE4X:
            tb_puts(tb, "MUL TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n"
                        "MUL_SAT TEMP[4].w, TEMP[4].wwww, IMM[1].xxxx\n");
            break;
        case D3DTOP_BLENDDIFFUSEALPHA:
            tb_puts(tb, "LRP TEMP[4].w, IN[0].wwww, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_BLENDTEXTUREALPHA:
            tb_puts(tb, "LRP TEMP[4].w, TEMP[0].wwww, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_BLENDFACTORALPHA:
            tb_puts(tb, "LRP TEMP[4].w, CONST[0].wwww, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_BLENDTEXTUREALPHAPM:
            tb_puts(tb, "SUB TEMP[4].w, IMM[0].xxxx, TEMP[0].wwww\n"
                        "MUL TEMP[4].w, TEMP[3].wwww, TEMP[4].wwww\n"
                        "ADD_SAT TEMP[4].w, TEMP[2].wwww, TEMP[4].wwww\n");
            break;
        case D3DTOP_BLENDCURRENTALPHA:
            tb_puts(tb, "LRP TEMP[4].w, TEMP[1].wwww, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_DOTPRODUCT3:
            tb_puts(tb, "SUB TEMP[2].xyz, TEMP[2], IMM[0].zzzz\n"
                        "SUB TEMP[3].xyz, TEMP[3], IMM[0].zzzz\n"
                        "DP3 TEMP[4].w, TEMP[2], TEMP[3]\n"
                        "MUL_SAT TEMP[4].w, TEMP[4].wwww, IMM[1].xxxx\n");
            break;
        case MY_D3DTOP_MULTIPLYADD:
            tb_puts(tb, "MAD_SAT TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww, TEMP[7].wwww\n");
            break;
        case MY_D3DTOP_LERP:
            tb_puts(tb, "LRP TEMP[4].w, TEMP[7].wwww, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        case D3DTOP_MODULATE:
        default:
            tb_puts(tb, "MUL TEMP[4].w, TEMP[2].wwww, TEMP[3].wwww\n");
            break;
        }
    }
    tb_puts(tb, res_temp ? "MOV TEMP[6], TEMP[4]\n" : "MOV TEMP[1], TEMP[4]\n");
}

static __attribute__((noinline)) void bind_fragment_shader(d3d_ctx_t *ctx, const uint32_t tex_kind[MAX_TEX_STAGES],
                                 uint32_t proj_mask, int tex0_has_alpha,
                                 uint16_t bump_signed_modes,
                                 uint32_t fs_fog_mode, uint32_t fs_fog_use_z) {
    uint32_t num_stages = ctx_active_tex_stages(ctx);
    uint32_t cop[MAX_TEX_STAGES], ca0[MAX_TEX_STAGES], ca1[MAX_TEX_STAGES], ca2[MAX_TEX_STAGES];
    uint32_t aop[MAX_TEX_STAGES], aa0[MAX_TEX_STAGES], aa1[MAX_TEX_STAGES], aa2[MAX_TEX_STAGES];
    uint32_t res_temp[MAX_TEX_STAGES], aniso_q[MAX_TEX_STAGES], bump_biased[MAX_TEX_STAGES];
    uint32_t tk[MAX_TEX_STAGES];
    uint32_t key[FS_KEY_DWORDS];
    uint32_t eff_proj_mask = 0u;
    uint32_t spec_en = ctx->rs[D3DRENDERSTATE_SPECULARENABLE] ? 1u : 0u;
    uint32_t fog_en  = ctx->rs[D3DRENDERSTATE_FOGENABLE] ? 1u : 0u;
    uint32_t eff_fog_mode  = fog_en ? (fs_fog_mode & 3u) : 0u;
    uint32_t eff_fog_use_z = (eff_fog_mode != 0u) ? (fs_fog_use_z & 3u) : 0u;
    uint32_t s, need_fs_n, h = 0u, hval = 0u, idx = 0u;
    int color_stopped = 0, alpha_stopped = 0, max_bump_stage = -1, max_const_stage = -1, any_aniso = 0, tb_ovf = 0;

    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        bump_biased[s] = 0u;
        if (s >= num_stages || color_stopped) {
            cop[s] = D3DTOP_DISABLE;
            ca0[s] = ca1[s] = ca2[s] = aop[s] = aa0[s] = aa1[s] = aa2[s] = res_temp[s] = aniso_q[s] = 0u;
            tk[s]  = 0u;
            continue;
        }
        cop[s] = ctx->tss[s][D3DTSS_COLOROP];
        ca0[s] = ctx->tss[s][MY_D3DTSS_COLORARG0] & 0x3Fu;
        ca1[s] = ctx->tss[s][D3DTSS_COLORARG1] & 0x3Fu;
        ca2[s] = ctx->tss[s][D3DTSS_COLORARG2] & 0x3Fu;
        aop[s] = ctx->tss[s][D3DTSS_ALPHAOP];
        aa0[s] = ctx->tss[s][MY_D3DTSS_ALPHAARG0] & 0x3Fu;
        aa1[s] = ctx->tss[s][D3DTSS_ALPHAARG1] & 0x3Fu;
        aa2[s] = ctx->tss[s][D3DTSS_ALPHAARG2] & 0x3Fu;
        res_temp[s] = ((ctx->tss[s][MY_D3DTSS_RESULTARG] & D3DTA_SELECTMASK) == MY_D3DTA_TEMP) ? 1u : 0u;
        tk[s]  = tex_kind[s];
        aniso_q[s] = 0u;

        if (s == 0u) {
            if (ctx->legacy_modulate_alpha && tk[0] != 0u) {
                if (tex0_has_alpha) {
                    aop[0] = D3DTOP_SELECTARG1; aa1[0] = D3DTA_TEXTURE;
                } else {
                    aop[0] = D3DTOP_SELECTARG2; aa2[0] = D3DTA_DIFFUSE;
                }
            }
            if (cop[0] == D3DTOP_DISABLE || cop[0] == 0u) {
                tk[0] = 0u; cop[0] = D3DTOP_DISABLE;
                ca0[0] = ca1[0] = ca2[0] = aop[0] = aa0[0] = aa1[0] = aa2[0] = res_temp[0] = 0u;
                color_stopped = 1; alpha_stopped = 1;
                continue;
            }
            if (tk[0] == 0u && tss_op_reads_texture(cop[0], ca0[0], ca1[0], ca2[0])) {
                tk[0] = 0u; cop[0] = D3DTOP_DISABLE;
                ca0[0] = ca1[0] = ca2[0] = aop[0] = aa0[0] = aa1[0] = aa2[0] = res_temp[0] = 0u;
                color_stopped = 1; alpha_stopped = 1;
                continue;
            }
        } else {
            if (cop[s] == D3DTOP_DISABLE || cop[s] == 0u) {
                tk[s] = 0u; cop[s] = D3DTOP_DISABLE;
                ca0[s] = ca1[s] = ca2[s] = aop[s] = aa0[s] = aa1[s] = aa2[s] = res_temp[s] = 0u;
                color_stopped = 1;
                continue;
            }
            if (tk[s] == 0u && tss_op_reads_texture(cop[s], ca0[s], ca1[s], ca2[s])) {
                tk[s] = 0u; cop[s] = D3DTOP_DISABLE;
                ca0[s] = ca1[s] = ca2[s] = aop[s] = aa0[s] = aa1[s] = aa2[s] = res_temp[s] = 0u;
                color_stopped = 1;
                continue;
            }
        }

        if (cop[s] == D3DTOP_BUMPENVMAP || cop[s] == D3DTOP_BUMPENVMAPLUMINANCE) {
            if (s + 1u < MAX_TEX_STAGES) {
                ca0[s] = ca1[s] = ca2[s] = aop[s] = aa0[s] = aa1[s] = aa2[s] = res_temp[s] = 0u;
                bump_biased[s] = ((bump_signed_modes >> (s * 2u)) & 3u) ? 1u : 0u;
                if ((int)s > max_bump_stage) max_bump_stage = (int)s;
                if ((tk[s] == 1u || tk[s] == 3u) && (proj_mask & (1u << s))) eff_proj_mask |= (1u << s);
            } else {
                tk[s] = 0u; cop[s] = D3DTOP_DISABLE;
                ca0[s] = ca1[s] = ca2[s] = aop[s] = aa0[s] = aa1[s] = aa2[s] = res_temp[s] = 0u;
                color_stopped = 1;
            }
        } else {
            if (alpha_stopped || aop[s] == D3DTOP_DISABLE || aop[s] == 0u) {
                alpha_stopped = 1;
                aop[s] = D3DTOP_DISABLE;
                aa0[s] = aa1[s] = aa2[s] = 0u;
            }
            if (cop[s] == D3DTOP_SELECTARG1) ca2[s] = 0u;
            else if (cop[s] == D3DTOP_SELECTARG2) ca1[s] = 0u;
            if (cop[s] != MY_D3DTOP_MULTIPLYADD && cop[s] != MY_D3DTOP_LERP) ca0[s] = 0u;
            if (aop[s] == D3DTOP_SELECTARG1) aa2[s] = 0u;
            else if (aop[s] == D3DTOP_SELECTARG2) aa1[s] = 0u;
            if (aop[s] != MY_D3DTOP_MULTIPLYADD && aop[s] != MY_D3DTOP_LERP) aa0[s] = 0u;
            if (!tss_op_reads_texture(cop[s], ca0[s], ca1[s], ca2[s]) &&
                !(aop[s] != D3DTOP_DISABLE && tss_op_reads_texture(aop[s], aa0[s], aa1[s], aa2[s]))) {
                tk[s] = 0u;
            }
            if ((tk[s] == 1u || tk[s] == 3u) && (proj_mask & (1u << s))) eff_proj_mask |= (1u << s);
            if (((cop[s] != D3DTOP_SELECTARG2 && (ca1[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT) ||
                 (cop[s] != D3DTOP_SELECTARG1 && (ca2[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT) ||
                 ((cop[s] == MY_D3DTOP_MULTIPLYADD || cop[s] == MY_D3DTOP_LERP) && (ca0[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT) ||
                 (aop[s] != D3DTOP_DISABLE &&
                  ((aop[s] != D3DTOP_SELECTARG2 && (aa1[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT) ||
                   (aop[s] != D3DTOP_SELECTARG1 && (aa2[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT) ||
                   ((aop[s] == MY_D3DTOP_MULTIPLYADD || aop[s] == MY_D3DTOP_LERP) && (aa0[s] & D3DTA_SELECTMASK) == MY_D3DTA_CONSTANT)))) &&
                (int)s > max_const_stage) {
                max_const_stage = (int)s;
            }
            aniso_q[s] = stage_aniso_q(ctx, s, tk[s]);
            if (aniso_q[s] > 0u) any_aniso = 1;
        }
    }

    key[0] = (spec_en & 1u)
           | ((fog_en & 1u) << 1)
           | ((num_stages & 0xFu) << 2)
           | ((eff_proj_mask & 0xFFu) << 6)
           | ((eff_fog_mode & 3u) << 14)
           | ((eff_fog_use_z & 3u) << 16);
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        key[1u + s * 2u] = (cop[s] & 0x1Fu)
                         | (pack_d3dta(ca1[s]) << 5)
                         | (pack_d3dta(ca2[s]) << 10)
                         | ((aop[s] & 0x1Fu) << 15)
                         | (pack_d3dta(aa1[s]) << 20)
                         | (pack_d3dta(aa2[s]) << 25)
                         | ((tk[s] & 3u) << 30);
        key[2u + s * 2u] = pack_d3dta(ca0[s])
                         | (pack_d3dta(aa0[s]) << 5)
                         | ((res_temp[s] & 1u) << 10)
                         | ((aniso_q[s] & 7u) << 11)
                         | ((bump_biased[s] & 1u) << 14);
    }

    if (max_const_stage >= 0) {
        need_fs_n = 19u + (uint32_t)max_const_stage + 1u;
    } else if (max_bump_stage >= 0) {
        need_fs_n = 3u + ((uint32_t)max_bump_stage + 1u) * 2u;
    } else if (eff_fog_mode != 0u) {
        need_fs_n = 3u;
    } else {
        need_fs_n = 2u;
    }

    if (ctx->fs_mru_h && d3d_memeq_dw(ctx->fs_mru_w, key, FS_KEY_DWORDS)) {
        h = ctx->fs_mru_h;
    } else {
        hval = hash_dwords(key, FS_KEY_DWORDS);
        idx  = hval & FS_CACHE_MASK;
        while (ctx->fs_cache[idx].handle != 0u) {
            if (ctx->fs_cache[idx].hash == hval &&
                d3d_memeq_dw(ctx->fs_cache[idx].w, key, FS_KEY_DWORDS)) {
                ctx->fs_cache[idx].last_frame = ctx->frame_seq;
                h = ctx->fs_cache[idx].handle;
                break;
            }
            idx = (idx + 1u) & FS_CACHE_MASK;
        }
    }
    if (!h) {
        tgsi_buf_t tb;
        int prev_bump = 0;
        tb_init(&tb, ctx->tgsi_scratch, (uint32_t)sizeof(ctx->tgsi_scratch));

        tb_puts(&tb,
                "FRAG\n"
                "DCL IN[0], COLOR[0], COLOR\n"
                "DCL IN[1], COLOR[1], COLOR\n"
                "DCL IN[2], GENERIC[0], PERSPECTIVE\n");
        for (s = 0u; s < num_stages; s++) {
            tb_reg(&tb, "DCL IN[", 3u + s, "], GENERIC[");
            tb_putu(&tb, 1u + s);
            tb_puts(&tb, "], PERSPECTIVE\n");
        }
        if (eff_fog_mode != 0u) {
            tb_reg(&tb, "DCL IN[", 3u + num_stages, "], POSITION, LINEAR\n");
        }
        tb_puts(&tb, "DCL OUT[0], COLOR\n");
        for (s = 0u; s < num_stages; s++) {
            if (cop[s] != D3DTOP_DISABLE && tk[s] != 0u) {
                tb_reg(&tb, "DCL SAMP[", s, "]\n");
            }
        }
        tb_reg(&tb, "DCL CONST[0..", need_fs_n - 1u, "]\n");
        tb_puts(&tb, any_aniso ? "DCL TEMP[0..11]\n" : "DCL TEMP[0..7]\n");
        tb_puts(&tb,
                "IMM[0] FLT32 { 1.0, 2.0, 0.5, 0.0 }\n"
                "IMM[1] FLT32 { 4.0, 1.9921875, -1.0, 0.000000000001 }\n");
        if (eff_fog_mode >= 2u || any_aniso) {
            tb_puts(&tb, "IMM[2] FLT32 { -1.44269504, 100.0, -0.5, 0.0625 }\n");
        }
        if (any_aniso) {
            tb_puts(&tb,
                    "IMM[3] FLT32 { 0.5, 0.25, 0.125, 0.0625 }\n"
                    "IMM[4] FLT32 { 1.0, 0.33333334, 0.14285715, 0.06666667 }\n");
        }
        tb_puts(&tb, "MOV TEMP[1], IN[0]\n"
                     "MOV TEMP[6], IMM[0].wwww\n");

        for (s = 0u; s < num_stages; s++) {
            if (cop[s] == D3DTOP_DISABLE) break;
            emit_tgsi_stage(&tb, s, tk[s], (eff_proj_mask & (1u << s)) ? 1 : 0, prev_bump,
                            (int)bump_biased[s], aniso_q[s],
                            cop[s], ca0[s], ca1[s], ca2[s], aop[s], aa0[s], aa1[s], aa2[s], res_temp[s]);
            if (cop[s] == D3DTOP_BUMPENVMAP)               prev_bump = 1;
            else if (cop[s] == D3DTOP_BUMPENVMAPLUMINANCE) prev_bump = 2;
            else                                           prev_bump = 0;
        }
        if (spec_en) {
            tb_puts(&tb, "ADD_SAT TEMP[1].xyz, TEMP[1], IN[1]\n");
        }
        if (fog_en) {
            if (eff_fog_mode != 0u) {
                if (eff_fog_use_z == 1u) {
                    tb_reg(&tb, "MOV TEMP[0].w, IN[", 3u + num_stages, "].zzzz\n");
                } else {
                    tb_reg(&tb, "ABS TEMP[0].w, IN[", 3u + num_stages, "].wwww\n");
                    tb_puts(&tb, "MAX TEMP[0].w, TEMP[0].wwww, IMM[1].wwww\n"
                                 "RCP TEMP[0].w, TEMP[0].wwww\n");
                }
                if (eff_fog_mode == 1u) {
                    tb_puts(&tb,
                            "SUB TEMP[0].w, CONST[2].xxxx, TEMP[0].wwww\n"
                            "MUL_SAT TEMP[0].w, TEMP[0].wwww, CONST[2].yyyy\n");
                } else if (eff_fog_mode == 2u) {
                    tb_puts(&tb,
                            "MUL TEMP[0].w, TEMP[0].wwww, CONST[2].zzzz\n"
                            "MIN TEMP[0].w, TEMP[0].wwww, IMM[2].yyyy\n"
                            "MUL TEMP[0].w, TEMP[0].wwww, IMM[2].xxxx\n"
                            "EX2 TEMP[0].w, TEMP[0].wwww\n"
                            "MOV_SAT TEMP[0].w, TEMP[0].wwww\n");
                } else {
                    tb_puts(&tb,
                            "MUL TEMP[0].w, TEMP[0].wwww, CONST[2].zzzz\n"
                            "MIN TEMP[0].w, TEMP[0].wwww, IMM[2].yyyy\n"
                            "MUL TEMP[0].w, TEMP[0].wwww, TEMP[0].wwww\n"
                            "MUL TEMP[0].w, TEMP[0].wwww, IMM[2].xxxx\n"
                            "EX2 TEMP[0].w, TEMP[0].wwww\n"
                            "MOV_SAT TEMP[0].w, TEMP[0].wwww\n");
                }
                tb_puts(&tb, "LRP TEMP[1].xyz, TEMP[0].wwww, TEMP[1], CONST[1]\n");
            } else {
                tb_puts(&tb, "LRP TEMP[1].xyz, IN[2].wwww, TEMP[1], CONST[1]\n");
            }
        }
        tb_puts(&tb, "MOV OUT[0], TEMP[1]\nEND\n");

        if (tb.overflow || tb.len + 1u >= tb.cap) {
            d3d_dbg_event("FS_TGSI_TRUNC", tb.len, key[0], key[1]);
            tb_ovf = 1;
            h = ctx->bound_fs;
        } else {
            if (ctx->fs_n >= FS_CACHE_LIMIT) {
                uint32_t ev = FS_CACHE_SIZE, best_age = 0u, steps, bi, bj;
                uint32_t now_f = ctx->frame_seq;
                for (steps = 0u; steps < FS_CACHE_SIZE; steps++) {
                    if (ctx->fs_cache[steps].handle != 0u &&
                        ctx->fs_cache[steps].handle != ctx->bound_fs) {
                        uint32_t age = now_f - ctx->fs_cache[steps].last_frame;
                        if (ev == FS_CACHE_SIZE || age > best_age) {
                            ev = steps;
                            best_age = age;
                        }
                    }
                }
                if (ev < FS_CACHE_SIZE && ctx->fs_cache[ev].handle != 0u) {
                    if (ctx->fs_mru_h == ctx->fs_cache[ev].handle) ctx->fs_mru_h = 0u;
                    cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, ctx->fs_cache[ev].handle);
                    bi = ev; bj = ev;
                    for (;;) {
                        uint32_t r;
                        bj = (bj + 1u) & FS_CACHE_MASK;
                        if (ctx->fs_cache[bj].handle == 0u) { ctx->fs_cache[bi].handle = 0u; break; }
                        r = ctx->fs_cache[bj].hash & FS_CACHE_MASK;
                        if (((bi - r) & FS_CACHE_MASK) < ((bj - r) & FS_CACHE_MASK)) {
                            ctx->fs_cache[bi] = ctx->fs_cache[bj];
                            bi = bj;
                        }
                    }
                    ctx->fs_n--;
                }
                idx = hval & FS_CACHE_MASK;
                while (ctx->fs_cache[idx].handle != 0u) idx = (idx + 1u) & FS_CACHE_MASK;
            }
            h = ctx->next_handle++;
            cb_create_shader(ctx, h, PIPE_SHADER_FRAGMENT, tb.buf);
            d3d_memcpy(ctx->fs_cache[idx].w, key, FS_KEY_DWORDS * 4u);
            ctx->fs_cache[idx].hash       = hval;
            ctx->fs_cache[idx].handle     = h;
            ctx->fs_cache[idx].last_frame = ctx->frame_seq;
            ctx->fs_n++;
        }
    }
    if (h) {
        if (!tb_ovf && ctx->fs_mru_h != h) {
            d3d_memcpy(ctx->fs_mru_w, key, FS_KEY_DWORDS * 4u);
            ctx->fs_mru_h = h;
        }
        if (ctx->bound_fs != h) {
            uint32_t *p = cb_alloc(ctx, 3u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u);
            p[1] = h;
            p[2] = PIPE_SHADER_FRAGMENT;
            ctx->bound_fs = h;
        }
    }

    /* Upload FS CONST[0]=TEXTUREFACTOR, CONST[1]=FOGCOLOR, CONST[2]=FOGPARAM (+ CONST[3..18] EMBM + CONST[19..26] DX9 D3DTA_CONSTANT) */
    {
        DWORD tf = ctx->rs[D3DRENDERSTATE_TEXTUREFACTOR];
        DWORD fc = ctx->rs[D3DRENDERSTATE_FOGCOLOR];
        int dx9_c_dirty = (max_const_stage >= 0 && ctx->dx9 && ctx->dx9->tss_const_dirty) ? 1 : 0;
        if (ctx->fs_const_valid != 1 || tf != ctx->last_tfactor || fc != ctx->last_fog_color ||
            need_fs_n > ctx->fs_const_uploaded_n ||
            (eff_fog_mode != 0u && ctx->fs_fog_dirty) ||
            (max_bump_stage >= 0 && ctx->fs_bump_dirty) ||
            dx9_c_dirty) {
            uint32_t ndw = need_fs_n * 4u;
            uint32_t *p = cb_alloc(ctx, 3u + ndw);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + ndw);
            p[1]  = PIPE_SHADER_FRAGMENT;
            p[2]  = 0u;
            p[3]  = f2u(g_u8_to_f32[(tf >> 16) & 0xFFu]);
            p[4]  = f2u(g_u8_to_f32[(tf >>  8) & 0xFFu]);
            p[5]  = f2u(g_u8_to_f32[(tf      ) & 0xFFu]);
            p[6]  = f2u(g_u8_to_f32[(tf >> 24) & 0xFFu]);
            p[7]  = f2u(g_u8_to_f32[(fc >> 16) & 0xFFu]);
            p[8]  = f2u(g_u8_to_f32[(fc >>  8) & 0xFFu]);
            p[9]  = f2u(g_u8_to_f32[(fc      ) & 0xFFu]);
            p[10] = f2u(1.0f);
            p += 11u;
            if (need_fs_n >= 3u) {
                float fs = u2f(ctx->rs[D3DRENDERSTATE_FOGSTART]);
                float fe = u2f(ctx->rs[D3DRENDERSTATE_FOGEND]);
                float fd = u2f(ctx->rs[D3DRENDERSTATE_FOGDENSITY]);
                float span = fe - fs;
                p[0] = f2u(fe);
                p[1] = (span > 1e-5f || span < -1e-5f) ? f2u(1.0f / span) : f2u(1.0e6f);
                p[2] = f2u(fd);
                p[3] = 0u;
                p += 4u;
                ctx->fs_fog_dirty = 0;
            }
            if (max_const_stage >= 0) {
                uint32_t bs;
                for (bs = 0u; bs < MAX_TEX_STAGES; bs++) {
                    p[0] = ctx->tss[bs][D3DTSS_BUMPENVMAT00];
                    p[1] = ctx->tss[bs][D3DTSS_BUMPENVMAT01];
                    p[2] = ctx->tss[bs][D3DTSS_BUMPENVMAT10];
                    p[3] = ctx->tss[bs][D3DTSS_BUMPENVMAT11];
                    p[4] = ctx->tss[bs][D3DTSS_BUMPENVLSCALE];
                    p[5] = ctx->tss[bs][D3DTSS_BUMPENVLOFFSET];
                    p[6] = 0u;
                    p[7] = 0u;
                    p += 8u;
                }
                for (bs = 0u; bs <= (uint32_t)max_const_stage; bs++) {
                    DWORD cv = ctx->dx9 ? ctx->dx9->tss_const[bs] : 0u;
                    p[0] = f2u(g_u8_to_f32[(cv >> 16) & 0xFFu]);
                    p[1] = f2u(g_u8_to_f32[(cv >>  8) & 0xFFu]);
                    p[2] = f2u(g_u8_to_f32[(cv      ) & 0xFFu]);
                    p[3] = f2u(g_u8_to_f32[(cv >> 24) & 0xFFu]);
                    p += 4u;
                }
                ctx->fs_bump_dirty = 0;
                if (ctx->dx9) ctx->dx9->tss_const_dirty = 0u;
            } else if (max_bump_stage >= 0) {
                uint32_t bs;
                for (bs = 0u; bs <= (uint32_t)max_bump_stage; bs++) {
                    p[0] = ctx->tss[bs][D3DTSS_BUMPENVMAT00];
                    p[1] = ctx->tss[bs][D3DTSS_BUMPENVMAT01];
                    p[2] = ctx->tss[bs][D3DTSS_BUMPENVMAT10];
                    p[3] = ctx->tss[bs][D3DTSS_BUMPENVMAT11];
                    p[4] = ctx->tss[bs][D3DTSS_BUMPENVLSCALE];
                    p[5] = ctx->tss[bs][D3DTSS_BUMPENVLOFFSET];
                    p[6] = 0u;
                    p[7] = 0u;
                    p += 8u;
                }
                ctx->fs_bump_dirty = 0;
            }
            ctx->last_tfactor        = tf;
            ctx->last_fog_color      = fc;
            ctx->fs_const_valid      = 1;
            ctx->fs_const_uploaded_n = need_fs_n;
        }
        ctx->last_fs_has_bump = (max_bump_stage >= 0) ? 1u : 0u;
        ctx->last_fs_has_fog  = (eff_fog_mode != 0u) ? 1u : 0u;
        if (ctx->dx9) ctx->dx9->last_fs_has_const = (max_const_stage >= 0) ? 1u : 0u;
    }
}

/* ============================================================================
 * DX7 Native Raw-FVF Vertex Elements + GPU-Side Hardware T&L Vertex Shaders
 * + Streaming 16-bit Hardware Index Buffers (Zero CPU Per-Vertex Math!)
 * ============================================================================ */
static inline uint32_t fvf_texcoord_floats(DWORD fvf, uint32_t t) {
    DWORD fmt = (fvf >> (t * 2u + 16u)) & 3u;
    switch (fmt) {
    case D3DFVF_TEXTUREFORMAT1: return 1u;
    case D3DFVF_TEXTUREFORMAT3: return 3u;
    case D3DFVF_TEXTUREFORMAT4: return 4u;
    case D3DFVF_TEXTUREFORMAT2:
    default:                    return 2u;
    }
}

static inline int get_effective_vertex_blend(const d3d_ctx_t *ctx, const fvf_layout_t *L) {
    DWORD vb = ctx->rs[D3DRENDERSTATE_VERTEXBLEND];
    int max_w;
    if (vb == 0u || vb == 255u || vb == 256u) return 0;
    if (vb > 3u) vb = 3u;
    if (!L->has_beta || L->beta_cnt == 0u) return 0;
    max_w = (int)L->beta_cnt;
    if (max_w > 3) max_w = 3;
    return ((int)vb < max_w) ? (int)vb : max_w;
}

uint32_t fvf_stride(DWORD fvf) {
    uint32_t s = 0, ti;
    DWORD pos = fvf & D3DFVF_POSITION_MASK;
    DWORD ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    if (pos == D3DFVF_XYZRHW) s += 16u;
    else {
        s += 12u;
        if (pos == D3DFVF_XYZB1) s += 4u;
        else if (pos == D3DFVF_XYZB2) s += 8u;
        else if (pos == D3DFVF_XYZB3) s += 12u;
        else if (pos == D3DFVF_XYZB4) s += 16u;
        else if (pos == D3DFVF_XYZB5) s += 20u;
    }
    if (fvf & D3DFVF_NORMAL)    s += 12u;
    if (fvf & D3DFVF_RESERVED1) s += 4u;
    if (fvf & D3DFVF_DIFFUSE)   s += 4u;
    if (fvf & D3DFVF_SPECULAR)  s += 4u;
    if (ntex > 8u) ntex = 8u;
    for (ti = 0; ti < ntex; ti++) {
        s += fvf_texcoord_floats(fvf, ti) * 4u;
    }
    return s;
}

static uint32_t floats_to_pipe_fmt(uint32_t nf) {
    switch (nf) {
    case 1u: return PIPE_FORMAT_R32_FLOAT;
    case 2u: return PIPE_FORMAT_R32G32_FLOAT;
    case 3u: return PIPE_FORMAT_R32G32B32_FLOAT;
    default: return PIPE_FORMAT_R32G32B32A32_FLOAT;
    }
}

void parse_fvf_layout(DWORD fvf, int indexed_en, fvf_layout_t *L) {
    DWORD pos  = fvf & D3DFVF_POSITION_MASK;
    DWORD ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    uint32_t off = 0, idx = 0, ti;

    d3d_zero(L, sizeof(*L));
    L->is_rhw = (pos == D3DFVF_XYZRHW) ? 1 : 0;

    /* IN[0]: raw position (XYZW for RHW, XYZ for 3D) */
    L->pos_in          = idx;
    L->elem_off[idx]   = 0u;
    L->elem_fmt[idx]   = L->is_rhw ? PIPE_FORMAT_R32G32B32A32_FLOAT : PIPE_FORMAT_R32G32B32_FLOAT;
    L->elem_stream[idx]= 0u;
    idx++;
    off = L->is_rhw ? 16u : 12u;

    /* Optional vertex blend weights beta[0..3] + optional LASTBETA_UBYTE4 palette indices.
     * Authentic MS d3d8.dll strips D3DFVF_LASTBETA_UBYTE4 (0x1000) when forwarding FVF handles
     * via D3DDP2OP_SETVERTEXSHADER; per DX8 DDI rules, when D3DRS_INDEXEDVERTEXBLENDENABLE is
     * enabled on D3DFVF_XYZB1..B5, the final beta DWORD is always packed UBYTE4 matrix indices. */
    if (!L->is_rhw) {
        uint32_t total_betas = 0u;
        if (pos == D3DFVF_XYZB1)      total_betas = 1u;
        else if (pos == D3DFVF_XYZB2) total_betas = 2u;
        else if (pos == D3DFVF_XYZB3) total_betas = 3u;
        else if (pos == D3DFVF_XYZB4) total_betas = 4u;
        else if (pos == D3DFVF_XYZB5) total_betas = 5u;
        if (total_betas > 0u) {
            if ((fvf & MY_D3DFVF_LASTBETA_UBYTE4) || indexed_en) {
                uint32_t bfloats = total_betas - 1u;
                uint32_t b_use   = (bfloats > 4u) ? 4u : bfloats;
                if (b_use > 0u) {
                    L->has_beta        = 1;
                    L->beta_in         = idx;
                    L->beta_cnt        = b_use;
                    L->elem_off[idx]   = off;
                    L->elem_fmt[idx]   = floats_to_pipe_fmt(b_use);
                    L->elem_stream[idx]= 0u;
                    idx++;
                }
                off += bfloats * 4u;
                L->has_blend_idx   = 1;
                L->blend_idx_in    = idx;
                L->elem_off[idx]   = off;
                L->elem_fmt[idx]   = PIPE_FORMAT_R8G8B8A8_USCALED;
                L->elem_stream[idx]= 0u;
                idx++;
                off += 4u;
            } else {
                uint32_t bfloats = (total_betas > 3u) ? 3u : total_betas;
                L->has_beta        = 1;
                L->beta_in         = idx;
                L->beta_cnt        = bfloats;
                L->elem_off[idx]   = off;
                L->elem_fmt[idx]   = floats_to_pipe_fmt(bfloats);
                L->elem_stream[idx]= 0u;
                idx++;
                off += total_betas * 4u;
            }
        }
    }

    if (fvf & D3DFVF_NORMAL) {
        L->has_normal      = 1;
        L->norm_in         = idx;
        L->elem_off[idx]   = off;
        L->elem_fmt[idx]   = PIPE_FORMAT_R32G32B32_FLOAT;
        L->elem_stream[idx]= 0u;
        idx++;
        off += 12u;
    }
    if (fvf & MY_D3DFVF_PSIZE) {
        L->has_psize       = 1;
        L->psize_in        = idx;
        L->elem_off[idx]   = off;
        L->elem_fmt[idx]   = PIPE_FORMAT_R32_FLOAT;
        L->elem_stream[idx]= 0u;
        idx++;
        off += 4u;
    }

    /* Native BGRA8_UNORM reads little-endian D3DCOLOR [B,G,R,A] as float4(R,G,B,A) on GPU! */
    if (fvf & D3DFVF_DIFFUSE) {
        L->has_diff        = 1;
        L->diff_in         = idx;
        L->elem_off[idx]   = off;
        L->elem_fmt[idx]   = PIPE_FORMAT_B8G8R8A8_UNORM;
        L->elem_stream[idx]= 0u;
        idx++;
        off += 4u;
    }
    if (fvf & D3DFVF_SPECULAR) {
        L->has_spec        = 1;
        L->spec_in         = idx;
        L->elem_off[idx]   = off;
        L->elem_fmt[idx]   = PIPE_FORMAT_B8G8R8A8_UNORM;
        L->elem_stream[idx]= 0u;
        idx++;
        off += 4u;
    }

    if (ntex > 8u) ntex = 8u;
    L->ntex = ntex;
    for (ti = 0; ti < ntex && idx < 16u; ti++) {
        uint32_t nf = fvf_texcoord_floats(fvf, ti);
        L->uv_in[ti]       = idx;
        L->uv_nf[ti]       = nf;
        L->elem_off[idx]   = off;
        L->elem_fmt[idx]   = floats_to_pipe_fmt(nf);
        L->elem_stream[idx]= 0u;
        idx++;
        off += nf * 4u;
    }
    L->n_elems = idx;
}

static inline const fvf_layout_t *get_fvf_layout_cached(d3d_ctx_t *ctx, DWORD fvf, int indexed_en) {
    if (__builtin_expect(ctx->last_fvf_valid && ctx->last_fvf_val == fvf && ctx->last_fvf_indexed == indexed_en, 1)) {
        return &ctx->last_fvf_layout;
    }
    parse_fvf_layout(fvf, indexed_en, &ctx->last_fvf_layout);
    ctx->last_fvf_val     = fvf;
    ctx->last_fvf_indexed = indexed_en;
    ctx->last_fvf_valid   = 1;
    return &ctx->last_fvf_layout;
}

static inline void parse_fvf_layout_cached(d3d_ctx_t *ctx, DWORD fvf, int indexed_en, fvf_layout_t *L) {
    const fvf_layout_t *src = get_fvf_layout_cached(ctx, fvf, indexed_en);
    if (L != src) *L = *src;
}

static uint32_t vsdt_to_num_floats(uint8_t dt) {
    switch (dt) {
    case MY_D3DVSDT_FLOAT1: return 1u;
    case MY_D3DVSDT_FLOAT2:
    case MY_D3DVSDT_SHORT2: return 2u;
    case MY_D3DVSDT_FLOAT3: return 3u;
    default:                return 4u;
    }
}

static void build_ff_layout_from_decl(const vs8_decl_t *decl, fvf_layout_t *L) {
    uint32_t i, t;
    d3d_zero(L, sizeof(*L));
    L->n_elems = decl->num_elems;
    for (i = 0u; i < decl->num_elems && i < 16u; i++) {
        L->elem_off[i]    = decl->elem_offset[i];
        L->elem_fmt[i]    = decl->elem_pipe_fmt[i];
        L->elem_stream[i] = decl->elem_stream[i];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_POSITION] >= 0) {
        uint32_t pi = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_POSITION];
        L->pos_in = pi;
        if (decl->elem_dtype[pi] == MY_D3DVSDT_FLOAT4) L->is_rhw = 1;
    }
    if (decl->vreg_to_in[MY_D3DVSDE_BLENDWEIGHT] >= 0) {
        uint32_t bi = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_BLENDWEIGHT];
        L->has_beta = 1;
        L->beta_in  = bi;
        L->beta_cnt = vsdt_to_num_floats(decl->elem_dtype[bi]);
    }
    if (decl->vreg_to_in[MY_D3DVSDE_BLENDINDICES] >= 0) {
        uint32_t bi = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_BLENDINDICES];
        L->has_blend_idx         = 1;
        L->blend_idx_in          = bi;
        L->blend_idx_is_d3dcolor = (decl->elem_dtype[bi] == MY_D3DVSDT_D3DCOLOR) ? 1 : 0;
    }
    if (decl->vreg_to_in[MY_D3DVSDE_NORMAL] >= 0) {
        L->has_normal = 1;
        L->norm_in    = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_NORMAL];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_PSIZE] >= 0) {
        L->has_psize = 1;
        L->psize_in  = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_PSIZE];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_DIFFUSE] >= 0) {
        L->has_diff = 1;
        L->diff_in  = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_DIFFUSE];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_SPECULAR] >= 0) {
        L->has_spec = 1;
        L->spec_in  = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_SPECULAR];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_POSITION2] >= 0) {
        L->has_pos2 = 1;
        L->pos2_in  = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_POSITION2];
    }
    if (decl->vreg_to_in[MY_D3DVSDE_NORMAL2] >= 0) {
        L->has_norm2 = 1;
        L->norm2_in  = (uint32_t)decl->vreg_to_in[MY_D3DVSDE_NORMAL2];
    }
    for (t = 0u; t < 8u; t++) {
        int8_t in_i = decl->vreg_to_in[MY_D3DVSDE_TEXCOORD0 + t];
        if (in_i >= 0) {
            L->uv_in[t] = (uint32_t)in_i;
            L->uv_nf[t] = vsdt_to_num_floats(decl->elem_dtype[(uint32_t)in_i]);
            L->ntex     = t + 1u;
        } else {
            L->uv_in[t] = 0u;
            L->uv_nf[t] = 0u;
        }
    }
}

static __attribute__((noinline)) void bind_ve_for_fvf(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L) {
    uint32_t ve_key = fvf | (L->has_blend_idx ? MY_D3DFVF_LASTBETA_UBYTE4 : 0u);
    uint32_t h = 0u, i, hval, idx;

    if (ctx->ve_mru_h && ctx->ve_mru_key == ve_key) {
        h = ctx->ve_mru_h;
    } else {
        hval = hash_dwords(&ve_key, 1u);
        idx  = hval & STATE_CACHE_MASK;
        while (ctx->ve_cache[idx].handle != 0u) {
            if (ctx->ve_cache[idx].hash == hval && ctx->ve_cache[idx].key == ve_key) {
                h = ctx->ve_cache[idx].handle;
                break;
            }
            idx = (idx + 1u) & STATE_CACHE_MASK;
        }
        if (!h) {
            if (ctx->ve_n >= STATE_CACHE_LIMIT) {
                uint32_t ev = (hval ^ (uint32_t)ctx->ve_n) & STATE_CACHE_MASK;
                uint32_t steps, bi, bj;
                for (steps = 0u; steps < STATE_CACHE_SIZE; steps++) {
                    if (ctx->ve_cache[ev].handle != 0u &&
                        ctx->ve_cache[ev].handle != ctx->bound_ve) break;
                    ev = (ev + 1u) & STATE_CACHE_MASK;
                }
                if (ctx->ve_cache[ev].handle != 0u) {
                    if (ctx->ve_mru_h == ctx->ve_cache[ev].handle) ctx->ve_mru_h = 0u;
                    cb_destroy_object(ctx, VIRGL_OBJECT_VERTEX_ELEMENTS, ctx->ve_cache[ev].handle);
                    bi = ev; bj = ev;
                    for (;;) {
                        uint32_t r;
                        bj = (bj + 1u) & STATE_CACHE_MASK;
                        if (ctx->ve_cache[bj].handle == 0u) { ctx->ve_cache[bi].handle = 0u; break; }
                        r = ctx->ve_cache[bj].hash & STATE_CACHE_MASK;
                        if (((bi - r) & STATE_CACHE_MASK) < ((bj - r) & STATE_CACHE_MASK)) {
                            ctx->ve_cache[bi] = ctx->ve_cache[bj];
                            bi = bj;
                        }
                    }
                    ctx->ve_n--;
                }
                idx = hval & STATE_CACHE_MASK;
                while (ctx->ve_cache[idx].handle != 0u) idx = (idx + 1u) & STATE_CACHE_MASK;
            }
            h = ctx->next_handle++;
            cb_ensure(ctx, 2u + L->n_elems * 4u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + L->n_elems * 4u));
            cb_push(ctx, h);
            for (i = 0u; i < L->n_elems; i++) {
                cb_push(ctx, L->elem_off[i]);
                cb_push(ctx, 0u);
                cb_push(ctx, (uint32_t)L->elem_stream[i]);
                cb_push(ctx, L->elem_fmt[i]);
            }
            ctx->ve_cache[idx].key    = ve_key;
            ctx->ve_cache[idx].hash   = hval;
            ctx->ve_cache[idx].handle = h;
            ctx->ve_n++;
        }
        ctx->ve_mru_key = ve_key;
        ctx->ve_mru_h   = h;
    }
    if (ctx->bound_ve != h) {
        cb_ensure(ctx, 2u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
        cb_push(ctx, h);
        ctx->bound_ve = h;
    }
}

static uint32_t resolve_mat_src_code(int colorv, DWORD src, int has_diff, int has_spec) {
    if (colorv) {
        if (src == D3DMCS_COLOR1 && has_diff) return 1u;
        if (src == D3DMCS_COLOR2 && has_spec) return 2u;
    }
    return 0u; /* D3DMCS_MATERIAL */
}

static void tb_emit_mat_src(tgsi_buf_t *tb, uint32_t dst_temp, uint32_t src_code,
                            uint32_t mat_const, const fvf_layout_t *L) {
    tb_reg(tb, "MOV TEMP[", dst_temp, "], ");
    if (src_code == 1u)      tb_reg(tb, "IN[", L->diff_in, "]\n");
    else if (src_code == 2u) tb_reg(tb, "IN[", L->spec_in, "]\n");
    else                     tb_reg(tb, "CONST[1][", mat_const, "]\n");
}

static void tb_norm3(tgsi_buf_t *tb, uint32_t reg) {
    tb_reg(tb, "DP3 TEMP[12].w, TEMP[", reg, "].xyzz, TEMP[");
    tb_putu(tb, reg);
    tb_puts(tb, "].xyzz\n"
                "MAX TEMP[12].w, TEMP[12].wwww, IMM[1].yyyy\n"
                "RSQ TEMP[12].w, TEMP[12].wwww\n");
    tb_reg(tb, "MUL TEMP[", reg, "].xyz, TEMP[");
    tb_putu(tb, reg);
    tb_puts(tb, "].xyzz, TEMP[12].wwww\n");
}

static void emit_vs_texstage(tgsi_buf_t *tb, int stage, const fvf_layout_t *L,
                             uint32_t tci_mode, uint32_t tci_idx, uint32_t tci_nf,
                             uint32_t ttf_cnt, uint32_t ttf_proj, uint32_t want_3d) {
    uint32_t out_idx = 4u + (uint32_t)stage;
    uint32_t tb_c    = VS_C_TEX_BASE + (uint32_t)stage * 4u;

    if (tci_mode == 1u) {
        /* CAMERASPACENORMAL */
        if (L->has_normal) {
            tb_puts(tb, "MOV TEMP[12].xyz, TEMP[6].xyzz\n"
                        "MOV TEMP[12].w, IMM[0].xxxx\n");
        } else {
            tb_puts(tb, "MOV TEMP[12], IMM[0].wwwx\n");
        }
    } else if (tci_mode == 2u) {
        /* CAMERASPACEPOSITION */
        tb_puts(tb, "MOV TEMP[12].xyz, TEMP[3].xyzz\n"
                    "MOV TEMP[12].w, IMM[0].xxxx\n");
    } else if (tci_mode == 3u) {
        /* CAMERASPACEREFLECTIONVECTOR: always reflect I = normalize(cam_pos) about cam_normal */
        tb_puts(tb, "DP3 TEMP[13].w, TEMP[3].xyzz, TEMP[3].xyzz\n"
                    "MAX TEMP[13].w, TEMP[13].wwww, IMM[1].yyyy\n"
                    "RSQ TEMP[13].w, TEMP[13].wwww\n"
                    "MUL TEMP[13].xyz, TEMP[3].xyzz, TEMP[13].wwww\n");
        if (L->has_normal) {
            tb_puts(tb, "DP3 TEMP[13].w, TEMP[13].xyzz, TEMP[6].xyzz\n"
                        "MUL TEMP[13].w, TEMP[13].wwww, IMM[0].yyyy\n"
                        "MUL TEMP[12].xyz, TEMP[6].xyzz, TEMP[13].wwww\n"
                        "SUB TEMP[12].xyz, TEMP[13].xyzz, TEMP[12].xyzz\n");
        } else {
            tb_puts(tb, "MOV TEMP[12].xyz, TEMP[13].xyzz\n");
        }
        tb_puts(tb, "MOV TEMP[12].w, IMM[0].xxxx\n");
    } else {
        /* PASSTHRU from FVF texcoord set tci_idx */
        uint32_t uin;
        if (tci_idx >= L->ntex || tci_idx >= 8u || tci_nf == 0u) {
            if (ttf_cnt == 0u) {
                tb_reg(tb, "MOV OUT[", out_idx, "], IMM[0].wwwx\n");
                return;
            }
            /* Per DX8 spec: missing PASSTHRU texcoord with ttf_cnt > 0 transforms implicit (0,0,1,0) */
            tb_puts(tb, "MOV TEMP[12], IMM[0].wwxw\n");
        } else {
            uin = L->uv_in[tci_idx];
            if (ttf_cnt == 0u) {
                if (tci_nf == 1u) {
                    tb_reg(tb, "MOV TEMP[12].x, IN[", uin, "].xxxx\n");
                    tb_puts(tb, "MOV TEMP[12].yz, IMM[0].wwww\n"
                                "MOV TEMP[12].w, IMM[0].xxxx\n");
                    tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[12]\n");
                } else if (tci_nf == 2u) {
                    tb_reg(tb, "MOV TEMP[12].xy, IN[", uin, "].xyyy\n");
                    tb_puts(tb, "MOV TEMP[12].z, IMM[0].wwww\n"
                                "MOV TEMP[12].w, IMM[0].xxxx\n");
                    tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[12]\n");
                } else if (tci_nf == 3u) {
                    if (ttf_proj) {
                        /* D3DTTFF_DISABLE | D3DTTFF_PROJECTED with 3-float UV: move .z -> .w for TXP */
                        tb_reg(tb, "MOV TEMP[13].xy, IN[", uin, "].xyyy\n");
                        tb_puts(tb, "MOV TEMP[13].z, IMM[0].wwww\n");
                        tb_reg(tb, "MOV TEMP[13].w, IN[", uin, "].zzzz\n");
                        if (want_3d) {
                            tb_puts(tb, "ABS TEMP[12].x, TEMP[13].wwww\n"
                                        "SLT TEMP[12].x, IMM[1].xxxx, TEMP[12].xxxx\n"
                                        "LRP TEMP[12].y, TEMP[12].xxxx, TEMP[13].wwww, IMM[0].xxxx\n"
                                        "RCP TEMP[12].y, TEMP[12].yyyy\n"
                                        "MUL TEMP[13].xyz, TEMP[13].xyzz, TEMP[12].yyyy\n"
                                        "MOV TEMP[13].w, IMM[0].xxxx\n");
                        }
                        tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[13]\n");
                    } else {
                        tb_reg(tb, "MOV TEMP[12].xyz, IN[", uin, "].xyzz\n");
                        tb_puts(tb, "MOV TEMP[12].w, IMM[0].xxxx\n");
                        tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[12]\n");
                    }
                } else {
                    if (ttf_proj && want_3d) {
                        tb_reg(tb, "MOV TEMP[13], IN[", uin, "]\n");
                        tb_puts(tb, "ABS TEMP[12].x, TEMP[13].wwww\n"
                                    "SLT TEMP[12].x, IMM[1].xxxx, TEMP[12].xxxx\n"
                                    "LRP TEMP[12].y, TEMP[12].xxxx, TEMP[13].wwww, IMM[0].xxxx\n"
                                    "RCP TEMP[12].y, TEMP[12].yyyy\n"
                                    "MUL TEMP[13].xyz, TEMP[13].xyzz, TEMP[12].yyyy\n"
                                    "MOV TEMP[13].w, IMM[0].xxxx\n");
                        tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[13]\n");
                    } else {
                        tb_reg(tb, "MOV OUT[", out_idx, "], IN[");
                        tb_putu(tb, uin);
                        tb_puts(tb, "]\n");
                    }
                }
                return;
            }
            if (tci_nf == 1u) {
                tb_reg(tb, "MOV TEMP[12].x, IN[", uin, "].xxxx\n");
                tb_puts(tb, "MOV TEMP[12].y, IMM[0].xxxx\n"
                            "MOV TEMP[12].zw, IMM[0].wwww\n");
            } else if (tci_nf == 2u) {
                tb_reg(tb, "MOV TEMP[12].xy, IN[", uin, "].xyyy\n");
                tb_puts(tb, "MOV TEMP[12].z, IMM[0].xxxx\n"
                            "MOV TEMP[12].w, IMM[0].wwww\n");
            } else if (tci_nf == 3u) {
                tb_reg(tb, "MOV TEMP[12].xyz, IN[", uin, "].xyzz\n");
                tb_puts(tb, "MOV TEMP[12].w, IMM[0].xxxx\n");
            } else {
                tb_reg(tb, "MOV TEMP[12], IN[", uin, "]\n");
            }
        }
    }

    if (ttf_cnt != 0u) {
        tb_reg(tb, "DP4 TEMP[13].x, TEMP[12], CONST[1][", tb_c + 0u, "]\n");
        if (ttf_cnt == 1u) {
            tb_puts(tb, "MOV TEMP[13].y, IMM[0].wwww\n");
        } else {
            tb_reg(tb, "DP4 TEMP[13].y, TEMP[12], CONST[1][", tb_c + 1u, "]\n");
        }
        if (ttf_proj && (ttf_cnt == 3u || ttf_cnt == 4u)) {
            if (ttf_cnt == 3u) {
                tb_puts(tb, "MOV TEMP[13].z, IMM[0].wwww\n");
                tb_reg(tb, "DP4 TEMP[13].w, TEMP[12], CONST[1][", tb_c + 2u, "]\n");
            } else {
                tb_reg(tb, "DP4 TEMP[13].z, TEMP[12], CONST[1][", tb_c + 2u, "]\n");
                tb_reg(tb, "DP4 TEMP[13].w, TEMP[12], CONST[1][", tb_c + 3u, "]\n");
            }
            if (want_3d) {
                /* Projected 3D/cubemap: divide .xyz by guarded .w in VS (GLSL has no textureProj(samplerCube)) */
                tb_puts(tb, "ABS TEMP[12].x, TEMP[13].wwww\n"
                            "SLT TEMP[12].x, IMM[1].xxxx, TEMP[12].xxxx\n"
                            "LRP TEMP[12].y, TEMP[12].xxxx, TEMP[13].wwww, IMM[0].xxxx\n"
                            "RCP TEMP[12].y, TEMP[12].yyyy\n"
                            "MUL TEMP[13].xyz, TEMP[13].xyzz, TEMP[12].yyyy\n"
                            "MOV TEMP[13].w, IMM[0].xxxx\n");
            }
            /* Else [P1-27]: pass homogeneous (u, v, w, q) verbatim to FS for per-pixel TXP! */
        } else {
            if (ttf_cnt >= 3u) {
                tb_reg(tb, "DP4 TEMP[13].z, TEMP[12], CONST[1][", tb_c + 2u, "]\n");
            } else {
                tb_puts(tb, "MOV TEMP[13].z, IMM[0].wwww\n");
            }
            if (ttf_cnt == 4u) {
                tb_reg(tb, "DP4 TEMP[13].w, TEMP[12], CONST[1][", tb_c + 3u, "]\n");
            } else {
                tb_puts(tb, "MOV TEMP[13].w, IMM[0].xxxx\n");
            }
        }
        tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[13]\n");
    } else {
        if (ttf_proj && !want_3d) {
            tb_puts(tb, "MOV TEMP[12].w, TEMP[12].zzzz\n"
                        "MOV TEMP[12].z, IMM[0].wwww\n");
        }
        /* Preserve full 3D/4D TexGen vector (e.g. CAMERASPACEREFLECTIONVECTOR for cubemaps!) */
        tb_reg(tb, "MOV OUT[", out_idx, "], TEMP[12]\n");
    }
}

static inline void pack_mat4_cols(uint32_t *dst_u32, uint32_t base_vec, const float *M, int n_cols) {
    int c, r;
    for (c = 0; c < n_cols; c++) {
        uint32_t *o = dst_u32 + (base_vec + (uint32_t)c) * 4u;
        for (r = 0; r < 4; r++) o[r] = f2u(M[r * 4 + c]);
    }
}

static inline void ctx_ensure_vp_inv(d3d_ctx_t *ctx, uint32_t vw, uint32_t vh) {
    if (__builtin_expect(ctx->vp_inv_cached_w != vw || ctx->vp_inv_cached_h != vh, 0)) {
        ctx->vp_inv_w        = (vw > 0u) ? ( 1.0f / (float)vw) : 0.0f;
        ctx->vp_neg_inv_h    = (vh > 0u) ? (-1.0f / (float)vh) : 0.0f;
        ctx->vp_inv_cached_w = vw;
        ctx->vp_inv_cached_h = vh;
    }
}

static void ctx_sync_viewport(d3d_ctx_t *ctx, int is_rhw) {
    uint32_t vx = ctx->vp_x, vy = ctx->vp_y;
    uint32_t vw = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
    uint32_t vh = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
    ctx_ensure_vp_inv(ctx, vw, vh);
    if (__builtin_expect(ctx->vp_dirty || ctx->vp_is_rhw != is_rhw, 0)) {
        float minz = ctx->vp_minz, maxz = ctx->vp_maxz;
        int32_t sx1 = (int32_t)vx, sy1 = (int32_t)vy;
        int32_t sx2 = (int32_t)(vx + vw), sy2 = (int32_t)(vy + vh);
        float eff_minz, eff_maxz;
        uint32_t *p;
        if (maxz == minz) { minz = 0.0f; maxz = 1.0f; }
        eff_minz = is_rhw ? 0.0f : minz;
        eff_maxz = is_rhw ? 1.0f : maxz;
        if (ctx->dx9) {
            viogpu_dx9_compute_scissor(ctx, &sx1, &sy1, &sx2, &sy2);
        } else {
            if (sx2 > (int32_t)ctx->rt_w) sx2 = (int32_t)ctx->rt_w;
            if (sy2 > (int32_t)ctx->rt_h) sy2 = (int32_t)ctx->rt_h;
        }
        p = cb_alloc(ctx, 12u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u);
        p[1]  = 0u;
        p[2]  = f2u((float)vw * 0.5f);
        p[3]  = f2u(-(float)vh * 0.5f);
        p[4]  = f2u((eff_maxz - eff_minz) * 0.5f);
        p[5]  = f2u((float)vx + (float)vw * 0.5f);
        p[6]  = f2u((float)vy + (float)vh * 0.5f);
        p[7]  = f2u((eff_maxz + eff_minz) * 0.5f);
        p[8]  = VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u);
        p[9]  = 0u;
        p[10] = ((uint32_t)sx1 & 0xFFFFu) | (((uint32_t)sy1 & 0xFFFFu) << 16);
        p[11] = ((uint32_t)sx2 & 0xFFFFu) | (((uint32_t)sy2 & 0xFFFFu) << 16);
        ctx->vp_dirty  = 0;
        ctx->vp_is_rhw = is_rhw;
    }
}

static inline int ctx_is_ortho_proj(const d3d_ctx_t *ctx) {
    return (d3d_fabsf(ctx->m_proj[3])  < 1e-6f &&
            d3d_fabsf(ctx->m_proj[7])  < 1e-6f &&
            d3d_fabsf(ctx->m_proj[11]) < 1e-6f &&
            d3d_fabsf(ctx->m_proj[15] - 1.0f) < 1e-6f) ? 1 : 0;
}

static __attribute__((noinline)) void sync_ffp_vs_consts_only(d3d_ctx_t *ctx) {
    uint32_t vx = ctx->vp_x, vy = ctx->vp_y;
    uint32_t vw = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
    uint32_t vh = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
    int is_rhw = (int)ctx->ffp_vs_is_rhw;
    int vb_cnt = (int)ctx->ffp_vs_vb_cnt;
    int indexed_blend = (int)ctx->ffp_vs_indexed_blend;
    int do_light = (int)ctx->ffp_vs_do_light;
    int nlights = (int)ctx->ffp_vs_nlights;
    uint32_t needed_groups = ctx->ffp_vs_needed_groups;
    uint32_t need_tex_mask = ctx->ffp_vs_need_tex_mask;
    uint8_t  need_w1_mask = ctx->ffp_vs_need_w1_mask;
    uint8_t  need_w1_it_mask = ctx->ffp_vs_need_w1_it_mask;
    uint32_t need_n = ctx->ffp_vs_need_n;
    int want_mode = ctx->ffp_vs_want_mode;
    uint32_t dm, tmask, s;
    uint8_t  w1m, w1itm;
    int vp_changed;

    ctx_sync_viewport(ctx, is_rhw);
    if (!is_rhw) ctx_update_matrices(ctx);

    vp_changed = (vw != ctx->last_vp_w || vh != ctx->last_vp_h ||
                  (is_rhw && (vx != ctx->last_vp_x || vy != ctx->last_vp_y))) ? 1 : 0;
    if (vp_changed || ctx->vs_const_mode != want_mode) {
        ctx->vs_dirty_mask |= VS_DIRTY_WVP;
        if (vh != ctx->last_vp_h) ctx->vs_dirty_mask |= VS_DIRTY_PTS0;
    }

    dm    = ctx->vs_dirty_mask & needed_groups;
    tmask = need_tex_mask & ctx->vs_texmat_dirty_mask;
    w1m   = (uint8_t)(need_w1_mask & ctx->vs_world1_dirty_mask);
    w1itm = (uint8_t)(need_w1_it_mask & ctx->vs_world1_it_dirty_mask);
    if (need_n > VS_CONST_MAX_VECS) need_n = VS_CONST_MAX_VECS;
    if (dm != 0u || tmask != 0u || w1m != 0u || w1itm != 0u ||
        ctx->vs_const_mode != want_mode || need_n > ctx->vs_const_uploaded_n ||
        ctx->bound_ubo_owner != 1u || !ctx->bound_ubo_res ||
        need_n * 16u > ctx->bound_ubo_len) {
        uint32_t *cbuf = ctx->vs_cbuf;
        uint32_t *p;

        if (dm & VS_DIRTY_WVP) {
            if (is_rhw) {
                float sx =  2.0f * ctx->vp_inv_w;
                float sy =  2.0f * ctx->vp_neg_inv_h;
                float tx = -1.0f - ((float)vx - 0.5f) * sx;
                float ty =  1.0f - ((float)vy - 0.5f) * sy;
                cbuf[0] = f2u(sx); cbuf[1] = f2u(sy); cbuf[2] = f2u(tx); cbuf[3] = f2u(ty);
            } else {
                const float *m = (vb_cnt > 0 || indexed_blend) ? ctx->m_vp : ctx->m_wvp;
                float hpx = ctx->vp_inv_w;
                float hpy = ctx->vp_neg_inv_h;
                float m03 = m[3], m13 = m[7], m23 = m[11], m33 = m[15];
                cbuf[0]  = f2u(m[0]  + hpx * m03); cbuf[1]  = f2u(m[4]  + hpx * m13);
                cbuf[2]  = f2u(m[8]  + hpx * m23); cbuf[3]  = f2u(m[12] + hpx * m33);
                cbuf[4]  = f2u(m[1]  + hpy * m03); cbuf[5]  = f2u(m[5]  + hpy * m13);
                cbuf[6]  = f2u(m[9]  + hpy * m23); cbuf[7]  = f2u(m[13] + hpy * m33);
                cbuf[8]  = f2u(2.0f * m[2]  - m03); cbuf[9]  = f2u(2.0f * m[6]  - m13);
                cbuf[10] = f2u(2.0f * m[10] - m23); cbuf[11] = f2u(2.0f * m[14] - m33);
                cbuf[12] = f2u(m03); cbuf[13] = f2u(m13); cbuf[14] = f2u(m23); cbuf[15] = f2u(m33);
            }
            ctx->last_vp_x = vx; ctx->last_vp_y = vy;
            ctx->last_vp_w = vw; ctx->last_vp_h = vh;
            ctx->vs_dirty_mask &= ~VS_DIRTY_WVP;
        }
        if ((dm & VS_DIRTY_WORLD0) && need_n >= VS_C_WORLD0 + 3u) {
            pack_mat4_cols(cbuf, VS_C_WORLD0, ctx->m_world[0], 3);
            ctx->vs_dirty_mask &= ~VS_DIRTY_WORLD0;
        }
        if ((dm & VS_DIRTY_WORLD0_IT) && need_n >= VS_C_WORLD0_IT + 3u) {
            pack_mat3_it_cols(cbuf, VS_C_WORLD0_IT, ctx->m_world[0]);
            ctx->vs_dirty_mask &= ~VS_DIRTY_WORLD0_IT;
        }
        if ((dm & VS_DIRTY_VIEW) && need_n >= VS_C_VIEW + 3u) {
            pack_mat4_cols(cbuf, VS_C_VIEW, ctx->m_view, 3);
            ctx->vs_dirty_mask &= ~VS_DIRTY_VIEW;
        }
        if ((dm & VS_DIRTY_VIEW_IT) && need_n >= VS_C_VIEW_IT + 3u) {
            pack_mat3_it_cols(cbuf, VS_C_VIEW_IT, ctx->m_view);
            ctx->vs_dirty_mask &= ~VS_DIRTY_VIEW_IT;
        }
        if ((dm & VS_DIRTY_FOG) && need_n >= VS_C_FOG + 1u) {
            float fs = u2f(ctx->rs[D3DRENDERSTATE_FOGSTART]);
            float fe = u2f(ctx->rs[D3DRENDERSTATE_FOGEND]);
            float fd = u2f(ctx->rs[D3DRENDERSTATE_FOGDENSITY]);
            float inv_s = (fe != fs) ? (1.0f / (fe - fs)) : 0.0f;
            cbuf[VS_C_FOG * 4u + 0u] = f2u(fe);
            cbuf[VS_C_FOG * 4u + 1u] = f2u(inv_s);
            cbuf[VS_C_FOG * 4u + 2u] = f2u(fd);
            cbuf[VS_C_FOG * 4u + 3u] = 0u;
            ctx->vs_dirty_mask &= ~VS_DIRTY_FOG;
        }
        if ((dm & VS_DIRTY_MAT) && need_n >= VS_C_MAT_BASE + 7u) {
            DWORD amb = ctx->rs[D3DRENDERSTATE_AMBIENT];
            const D3DMATERIAL7 *mat = &ctx->material;
            uint32_t mb = VS_C_MAT_BASE * 4u;
            float pwr = (mat->dvPower > 0.0f) ? mat->dvPower : 0.0f;
            cbuf[mb +  0u] = f2u(ctx->eye_w[0]);
            cbuf[mb +  1u] = f2u(ctx->eye_w[1]);
            cbuf[mb +  2u] = f2u(ctx->eye_w[2]);
            cbuf[mb +  3u] = 0u;
            cbuf[mb +  4u] = f2u(g_u8_to_f32[(amb >> 16) & 0xFFu]);
            cbuf[mb +  5u] = f2u(g_u8_to_f32[(amb >>  8) & 0xFFu]);
            cbuf[mb +  6u] = f2u(g_u8_to_f32[(amb      ) & 0xFFu]);
            cbuf[mb +  7u] = f2u(pwr);
            cbuf[mb +  8u] = f2u(ctx->view_dir_w[0]);
            cbuf[mb +  9u] = f2u(ctx->view_dir_w[1]);
            cbuf[mb + 10u] = f2u(ctx->view_dir_w[2]);
            cbuf[mb + 11u] = 0u;
            d3d_copy16(cbuf + mb + 12u, &mat->dcvDiffuse);
            d3d_copy16(cbuf + mb + 16u, &mat->dcvAmbient);
            d3d_copy16(cbuf + mb + 20u, &mat->dcvSpecular);
            d3d_copy16(cbuf + mb + 24u, &mat->dcvEmissive);
            ctx->vs_dirty_mask &= ~VS_DIRTY_MAT;
        }
        if ((dm & VS_DIRTY_LIGHTS) && do_light && nlights > 0 && need_n >= VS_C_LIGHT_BASE + (uint32_t)nlights * 6u) {
            int li;
            for (li = 0; li < nlights; li++) {
                const d3d_light_slot_t *ls = &ctx->lights[ctx->active_lights[li]];
                const D3DLIGHT7 *Ld = &ls->data;
                uint32_t b = (VS_C_LIGHT_BASE + (uint32_t)li * 6u) * 4u;
                float cspan = ls->cos_half_theta - ls->cos_half_phi;
                float inv_c = (cspan > 1e-6f) ? (1.0f / cspan) : 1e6f;
                float fo = Ld->dvFalloff;

                if (Ld->dltType == D3DLIGHT_DIRECTIONAL) {
                    cbuf[b + 0u] = f2u(-ls->dir_x);
                    cbuf[b + 1u] = f2u(-ls->dir_y);
                    cbuf[b + 2u] = f2u(-ls->dir_z);
                    cbuf[b + 3u] = 0u;
                } else {
                    cbuf[b + 0u] = f2u(Ld->dvPosition.x);
                    cbuf[b + 1u] = f2u(Ld->dvPosition.y);
                    cbuf[b + 2u] = f2u(Ld->dvPosition.z);
                    cbuf[b + 3u] = f2u((Ld->dvRange >= 0.0f) ? Ld->dvRange : 0.0f);
                }
                cbuf[b + 4u]  = f2u(-ls->dir_x);
                cbuf[b + 5u]  = f2u(-ls->dir_y);
                cbuf[b + 6u]  = f2u(-ls->dir_z);
                cbuf[b + 7u]  = f2u((fo >= 0.0f && fo <= 1e6f) ? fo : 0.0f);
                cbuf[b + 8u]  = f2u(Ld->dvAttenuation0);
                cbuf[b + 9u]  = f2u(Ld->dvAttenuation1);
                cbuf[b + 10u] = f2u(Ld->dvAttenuation2);
                cbuf[b + 11u] = f2u(ls->cos_half_phi);
                cbuf[b + 12u] = f2u(Ld->dcvDiffuse.r);
                cbuf[b + 13u] = f2u(Ld->dcvDiffuse.g);
                cbuf[b + 14u] = f2u(Ld->dcvDiffuse.b);
                cbuf[b + 15u] = f2u(inv_c);
                cbuf[b + 16u] = f2u(Ld->dcvAmbient.r);
                cbuf[b + 17u] = f2u(Ld->dcvAmbient.g);
                cbuf[b + 18u] = f2u(Ld->dcvAmbient.b);
                cbuf[b + 19u] = 0u;
                cbuf[b + 20u] = f2u(Ld->dcvSpecular.r);
                cbuf[b + 21u] = f2u(Ld->dcvSpecular.g);
                cbuf[b + 22u] = f2u(Ld->dcvSpecular.b);
                cbuf[b + 23u] = 0u;
            }
            ctx->vs_dirty_mask &= ~VS_DIRTY_LIGHTS;
        }
        if (tmask != 0u) {
            for (s = 0u; s < MAX_TEX_STAGES; s++) {
                if ((tmask & (1u << s)) && need_n >= VS_C_TEX_BASE + (s + 1u) * 4u) {
                    pack_mat4_cols(cbuf, VS_C_TEX_BASE + s * 4u, ctx->m_tex[s], 4);
                    ctx->vs_texmat_dirty_mask &= ~(1u << s);
                }
            }
        }
        if (w1m != 0u) {
            uint32_t wi;
            for (wi = 0u; wi < 3u; wi++) {
                if ((w1m & (1u << wi)) && need_n >= VS_C_WORLD1_BASE + (wi + 1u) * 3u) {
                    pack_mat4_cols(cbuf, VS_C_WORLD1_BASE + wi * 3u, ctx->m_world[1u + wi], 3);
                    ctx->vs_world1_dirty_mask &= (uint8_t)~(1u << wi);
                }
            }
        }
        if (w1itm != 0u) {
            uint32_t wi;
            for (wi = 0u; wi < 3u; wi++) {
                if ((w1itm & (1u << wi)) && need_n >= VS_C_WORLD1_IT_BASE + (wi + 1u) * 3u) {
                    pack_mat3_it_cols(cbuf, VS_C_WORLD1_IT_BASE + wi * 3u, ctx->m_world[1u + wi]);
                    ctx->vs_world1_it_dirty_mask &= (uint8_t)~(1u << wi);
                }
            }
        }
        if ((dm & VS_DIRTY_CLIP03) && need_n >= VS_C_CLIP_BASE + 4u) {
            d3d_copy64(cbuf + VS_C_CLIP_BASE * 4u, ctx->clip_planes[0]);
            ctx->vs_dirty_mask &= ~VS_DIRTY_CLIP03;
        }
        if ((dm & VS_DIRTY_CLIP45) && need_n >= VS_C_CLIP_BASE + 6u) {
            d3d_copy16(cbuf + (VS_C_CLIP_BASE + 4u) * 4u, ctx->clip_planes[4]);
            d3d_copy16(cbuf + (VS_C_CLIP_BASE + 5u) * 4u, ctx->clip_planes[5]);
            ctx->vs_dirty_mask &= ~VS_DIRTY_CLIP45;
        }
        if ((dm & VS_DIRTY_PTS0) && need_n >= VS_C_PTS_BASE + 1u) {
            float pmin = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MIN]);
            float pmax = u2f(ctx->rs[MY_D3DRS_POINTSIZE_MAX]);
            float psz  = u2f(ctx->rs[MY_D3DRS_POINTSIZE]);
            uint32_t pb = VS_C_PTS_BASE * 4u;
            if (!(pmin >= 0.0f && pmin <= 64.0f)) pmin = (pmin > 64.0f) ? 64.0f : 0.0f;
            if (!(pmax >= 0.0f && pmax <= 64.0f)) pmax = (pmax > 64.0f) ? 64.0f : 0.0f;
            if (pmax < pmin) pmax = pmin;
            if (!(psz >= 0.0f && psz <= 65536.0f)) psz = 1.0f;
            cbuf[pb + 0u] = f2u(psz);
            cbuf[pb + 1u] = f2u(pmin);
            cbuf[pb + 2u] = f2u(pmax);
            cbuf[pb + 3u] = f2u((float)vh);
            ctx->vs_dirty_mask &= ~VS_DIRTY_PTS0;
        }
        if ((dm & VS_DIRTY_PTS1) && need_n >= VS_C_PTS_BASE + 2u) {
            uint32_t pb = (VS_C_PTS_BASE + 1u) * 4u;
            cbuf[pb + 0u] = ctx->rs[MY_D3DRS_POINTSCALE_A];
            cbuf[pb + 1u] = ctx->rs[MY_D3DRS_POINTSCALE_B];
            cbuf[pb + 2u] = ctx->rs[MY_D3DRS_POINTSCALE_C];
            cbuf[pb + 3u] = ctx->rs[MY_D3DRS_TWEENFACTOR];
            ctx->vs_dirty_mask &= ~VS_DIRTY_PTS1;
        }
        if ((dm & VS_DIRTY_PAL) && need_n >= VS_C_PAL_BASE + MAX_WORLD_MATS * 3u) {
            uint32_t mi, pm = ctx->vs_pal_dirty_mask ? ctx->vs_pal_dirty_mask : 0xFFFFu;
            for (mi = 0u; mi < MAX_WORLD_MATS; mi++) {
                if (pm & (1u << mi)) {
                    pack_mat4_cols(cbuf, VS_C_PAL_BASE + mi * 3u, ctx->m_world[mi], 3);
                }
            }
            ctx->vs_pal_dirty_mask = 0u;
            ctx->vs_dirty_mask    &= ~VS_DIRTY_PAL;
        }
        if ((dm & VS_DIRTY_PAL_IT) && need_n >= VS_C_PAL_IT_BASE + MAX_WORLD_MATS * 3u) {
            uint32_t mi, pm = ctx->vs_pal_it_dirty_mask ? ctx->vs_pal_it_dirty_mask : 0xFFFFu;
            for (mi = 0u; mi < MAX_WORLD_MATS; mi++) {
                if (pm & (1u << mi)) {
                    pack_mat3_it_cols(cbuf, VS_C_PAL_IT_BASE + mi * 3u, ctx->m_world[mi]);
                }
            }
            ctx->vs_pal_it_dirty_mask = 0u;
            ctx->vs_dirty_mask       &= ~VS_DIRTY_PAL_IT;
        }

        /* [Wave 3] Zero-copy 256-byte-aligned UBO ring streaming for FFP VS CONST[1][0..need_n-1]:
         * Replaces ~220-DW inline SET_CONSTANT_BUFFER with 6-DW SET_UNIFORM_BUFFER -> 0 cb[] overflows! */
        {
            uint32_t need_bytes = need_n * 16u;
            uint8_t idx = ctx->ubo_buf_idx;
            uint32_t cur_ubo = ctx->ubo_res_id[idx];
            if (cur_ubo) {
                uint32_t ubo_off = (ctx->ubo_cursor + 255u) & ~255u;
                if (ubo_off + need_bytes > DYN_UBO_BYTES) {
                    gpu_drain_and_reset_ubo(ctx);
                    idx     = ctx->ubo_buf_idx;
                    cur_ubo = ctx->ubo_res_id[idx];
                    ubo_off = 0u;
                }
                if (__builtin_expect(ctx->ubo_backing[idx] != NULL, 1)) {
                    d3d_memcpy(ctx->ubo_backing[idx] + ubo_off, cbuf, need_bytes);
                } else {
                    uint32_t ndw = need_n * 4u;
                    uint32_t *iw = cb_alloc(ctx, 12u + ndw);
                    iw[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw);
                    iw[1]  = cur_ubo; iw[2] = 0u; iw[3] = 0u;
                    iw[4]  = need_bytes; iw[5] = 0u;
                    iw[6]  = ubo_off; iw[7] = 0u; iw[8] = 0u;
                    iw[9]  = need_bytes; iw[10] = 1u; iw[11] = 1u;
                    d3d_memcpy(iw + 12u, cbuf, need_bytes);
                }
                ctx->ubo_cursor          = ubo_off + need_bytes;
                ctx->ubo_slot_epoch[idx] = ctx->pres_epoch;

                p = cb_alloc(ctx, 6u);
                p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_UNIFORM_BUFFER, 0u, 5u);
                p[1] = PIPE_SHADER_VERTEX;
                p[2] = 1u;
                p[3] = ubo_off;
                p[4] = need_bytes;
                p[5] = cur_ubo;
                ctx->bound_ubo_res   = cur_ubo;
                ctx->bound_ubo_off   = ubo_off;
                ctx->bound_ubo_len   = need_bytes;
                ctx->bound_ubo_owner = 1u;
            }
        }

        ctx->vs_const_mode       = want_mode;
        ctx->vs_const_uploaded_n = need_n;
    }
    ctx->vs_const_dirty = 0;
}

static __attribute__((noinline)) void sync_viewport_vs_and_consts(d3d_ctx_t *ctx, const fvf_layout_t *L,
                                        const uint32_t tex_kind[MAX_TEX_STAGES],
                                        int per_vtx_psize, int scale_en,
                                        int force_all_tex_outs, int ps_is_14,
                                        uint32_t *out_proj_mask,
                                        uint32_t *out_fs_fog_mode,
                                        uint32_t *out_fs_fog_use_z) {
    int is_rhw = L->is_rhw;
    int vb_cnt = is_rhw ? 0 : get_effective_vertex_blend(ctx, L);
    int indexed_0w = (!is_rhw && ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] &&
                      L->has_blend_idx && ctx->rs[D3DRENDERSTATE_VERTEXBLEND] == 256u) ? 1 : 0;
    int indexed_blend = (!is_rhw && ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] &&
                         L->has_blend_idx && (vb_cnt > 0 || indexed_0w)) ? 1 : 0;
    int tween_en = (!is_rhw && !indexed_blend && vb_cnt == 0 &&
                    ctx->rs[D3DRENDERSTATE_VERTEXBLEND] == 255u && L->has_pos2) ? 1 : 0;
    int norm_n   = ctx->rs[D3DRENDERSTATE_NORMALIZENORMALS] ? 1 : 0;
    int do_light = (!is_rhw && ctx->rs[D3DRENDERSTATE_LIGHTING]) ? 1 : 0;
    int do_spec  = (do_light && ctx->rs[D3DRENDERSTATE_SPECULARENABLE] && L->has_normal) ? 1 : 0;
    int local_viewer = ctx->rs[D3DRENDERSTATE_LOCALVIEWER] ? 1 : 0;
    int colorv = ctx->rs[D3DRENDERSTATE_COLORVERTEX] ? 1 : 0;
    uint32_t clip_mask = (!is_rhw && ctx->rs[D3DRENDERSTATE_CLIPPING])
                         ? (ctx->rs[D3DRENDERSTATE_CLIPPLANEENABLE] & 0x3Fu) : 0u;
    uint32_t clip_vecs = (clip_mask == 0u) ? 0u : ((clip_mask & 0x30u) ? 2u : 1u);
    uint32_t num_stages = force_all_tex_outs ? MAX_TEX_STAGES : ctx_active_tex_stages(ctx);
    int nlights = 0, li;

    uint32_t mat_d = 0, mat_a = 0, mat_e = 0, mat_s = 0;
    uint32_t fog_mode = 0, fog_dist_src = 0;
    uint32_t fs_fog_mode = 0u, fs_fog_use_z = 0u;
    uint32_t tci_mode[MAX_TEX_STAGES], tci_idx[MAX_TEX_STAGES], tci_nf[MAX_TEX_STAGES];
    uint32_t ttf_cnt[MAX_TEX_STAGES], ttf_proj[MAX_TEX_STAGES], want_3d[MAX_TEX_STAGES];
    uint32_t proj_mask = 0u;
    int need_world = 0, need_cam = 0, need_cam_n = 0, need_world_n = 0;
    uint32_t vk[VS_KEY_DWORDS];
    uint32_t vs_h = 0, need_n = 1u;
    int tb_ovf = 0;
    uint32_t s;

    /* 1. Sync VirGL Viewport + Scissor */
    ctx_sync_viewport(ctx, is_rhw);

    if (!is_rhw) ctx_update_matrices(ctx);

    /* 2. Resolve Fog Mode (Per-Pixel Table Fog in FS vs Per-Vertex Fog in VS) */
    if (ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
        DWORD ftm = ctx->rs[D3DRENDERSTATE_FOGTABLEMODE];
        DWORD fvm = ctx->rs[D3DRENDERSTATE_FOGVERTEXMODE];
        if (ftm == D3DFOG_LINEAR || ftm == D3DFOG_EXP || ftm == D3DFOG_EXP2) {
            /* [Wave B] Per-pixel table fog evaluated in FS: Z-fog if ortho proj, else W-fog (1/|pos.w|) */
            if (ftm == D3DFOG_LINEAR)    fs_fog_mode = 1u;
            else if (ftm == D3DFOG_EXP)  fs_fog_mode = 2u;
            else                         fs_fog_mode = 3u;
            fs_fog_use_z = ctx_is_ortho_proj(ctx) ? 1u : 2u;
        } else if (!is_rhw && (fvm == D3DFOG_LINEAR || fvm == D3DFOG_EXP || fvm == D3DFOG_EXP2)) {
            /* Per-vertex fog evaluated in VS (RHW + ftm==NONE leaves fog_mode=0 for app specular.a!) */
            if (fvm == D3DFOG_LINEAR)    fog_mode = 1u;
            else if (fvm == D3DFOG_EXP)  fog_mode = 2u;
            else                         fog_mode = 3u;
            fog_dist_src = ctx->rs[D3DRENDERSTATE_RANGEFOGENABLE] ? 4u : 3u;
        }
    }
    if (out_fs_fog_mode)  *out_fs_fog_mode  = fs_fog_mode;
    if (out_fs_fog_use_z) *out_fs_fog_use_z = fs_fog_use_z;

    /* 3. Resolve Stages 0..(num_stages-1) TexGen, Texture Transforms, 3D Cubemap & Per-Pixel TXP */
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        tci_mode[s] = 0u; tci_idx[s] = 8u; tci_nf[s] = 0u;
        ttf_cnt[s]  = 0u; ttf_proj[s] = 0u; want_3d[s] = 0u;
    }
    for (s = 0u; s < num_stages; s++) {
        DWORD tci  = ctx->tss[s][D3DTSS_TEXCOORDINDEX];
        DWORD mode = tci & 0xFFFF0000u;
        DWORD idx  = tci & 0x0000FFFFu;
        DWORD ttf  = ctx->tss[s][D3DTSS_TEXTURETRANSFORMFLAGS];
        /* [P1-26] Pre-transformed RHW vertices bypass texture transform matrices! */
        DWORD cnt  = is_rhw ? 0u : (ttf & 0xFFu);
        if (cnt > 4u) cnt = 4u;

        if (!is_rhw && mode == D3DTSS_TCI_CAMERASPACENORMAL) {
            tci_mode[s] = 1u; need_cam = 1; need_cam_n = 1;
        } else if (!is_rhw && mode == D3DTSS_TCI_CAMERASPACEPOSITION) {
            tci_mode[s] = 2u; need_cam = 1;
        } else if (!is_rhw && mode == D3DTSS_TCI_CAMERASPACEREFLECTIONVECTOR) {
            tci_mode[s] = 3u; need_cam = 1; need_cam_n = 1;
        } else {
            tci_mode[s] = 0u;
            if (idx < L->ntex && idx < 8u && L->uv_nf[idx] > 0u) {
                tci_idx[s] = idx;
                tci_nf[s]  = L->uv_nf[idx];
            } else {
                tci_idx[s] = 8u;
                tci_nf[s]  = 0u;
            }
        }
        ttf_cnt[s]  = cnt;
        ttf_proj[s] = (!ps_is_14 && (ttf & D3DTTFF_PROJECTED) &&
                       ((!is_rhw && cnt >= 3u) ||
                        (cnt == 0u && (tci_mode[s] != 0u || tci_nf[s] >= 3u)))) ? 1u : 0u;
        want_3d[s]  = (tex_kind[s] == 2u || tex_kind[s] == 3u || (cnt >= 3u && !ttf_proj[s])) ? 1u : 0u;
        if (ttf_proj[s] && tex_kind[s] != 2u && tex_kind[s] != 3u) {
            proj_mask |= (1u << s);
        }
    }
    if (out_proj_mask) *out_proj_mask = proj_mask;

    if (!is_rhw) {
        if (fog_dist_src == 3u || fog_dist_src == 4u || scale_en) need_cam = 1;
        if (do_light || vb_cnt > 0 || indexed_blend || need_cam || clip_vecs > 0u) need_world = 1;
        if (L->has_normal && (do_light || need_cam_n)) need_world_n = 1;
    }

    /* 4. Resolve Lighting Material Sources & Active Light Types */
    d3d_zero(vk, sizeof(vk));
    if (do_light) {
        mat_d = resolve_mat_src_code(colorv, ctx->rs[D3DRENDERSTATE_DIFFUSEMATERIALSOURCE],  L->has_diff, L->has_spec);
        mat_a = resolve_mat_src_code(colorv, ctx->rs[D3DRENDERSTATE_AMBIENTMATERIALSOURCE],  L->has_diff, L->has_spec);
        mat_e = resolve_mat_src_code(colorv, ctx->rs[D3DRENDERSTATE_EMISSIVEMATERIALSOURCE], L->has_diff, L->has_spec);
        mat_s = resolve_mat_src_code(colorv, ctx->rs[D3DRENDERSTATE_SPECULARMATERIALSOURCE], L->has_diff, L->has_spec);
        nlights = ctx->num_active_lights;
        if (nlights > MAX_LIGHTS) nlights = MAX_LIGHTS;
        vk[1] = (uint32_t)nlights;
        for (li = 0; li < nlights; li++) {
            DWORD lt = ctx->lights[ctx->active_lights[li]].data.dltType;
            uint32_t tc = (lt == D3DLIGHT_POINT) ? 1u : ((lt == D3DLIGHT_SPOT) ? 2u : 0u);
            vk[1] |= (tc << (4u + (uint32_t)li * 2u));
        }
    }
    /* [2.7 + 2.8 + DX8 Ph2 + Wave 2] Pack canonicalized feature/slot bits (zero dead bits to prevent duplicates!) */
    {
        int eff_norm_n         = (need_world_n || (need_cam_n && L->has_normal)) ? norm_n : 0;
        int eff_local_viewer   = (do_light && do_spec) ? local_viewer : 0;
        int eff_has_psize      = per_vtx_psize ? L->has_psize : 0;
        int eff_has_beta       = (vb_cnt > 0) ? L->has_beta : 0;
        int eff_has_blend_idx  = indexed_blend ? L->has_blend_idx : 0;
        int eff_tween_norm2    = (tween_en && need_world_n && L->has_norm2) ? 1 : 0;
        uint32_t eff_norm_in   = (L->has_normal && (need_world_n || need_cam_n)) ? L->norm_in : 0u;
        uint32_t eff_diff_in   = L->has_diff ? L->diff_in : 0u;
        uint32_t eff_spec_in   = L->has_spec ? L->spec_in : 0u;
        uint32_t eff_psize_in  = eff_has_psize ? L->psize_in : 0u;
        uint32_t eff_bidx_in   = eff_has_blend_idx ? L->blend_idx_in : 0u;
        uint32_t eff_beta_cnt  = eff_has_beta ? L->beta_cnt : 0u;
        uint32_t eff_beta_in   = eff_has_beta ? L->beta_in : 0u;
        uint32_t eff_pos2_in   = tween_en ? L->pos2_in : 0u;
        uint32_t eff_norm2_in  = eff_tween_norm2 ? L->norm2_in : 0u;
        int eff_bidx_d3dc      = eff_has_blend_idx ? L->blend_idx_is_d3dcolor : 0;

        vk[1] |= ((clip_vecs & 3u) << 20)
              |  ((uint32_t)(eff_norm_n & 1) << 23)
              |  ((uint32_t)(per_vtx_psize & 1) << 24)
              |  ((uint32_t)(scale_en & 1) << 25)
              |  ((uint32_t)(eff_has_psize & 1) << 26)
              |  ((uint32_t)(indexed_blend & 1) << 27)
              |  ((uint32_t)(indexed_0w & 1) << 28)
              |  ((uint32_t)(tween_en & 1) << 29)
              |  ((uint32_t)(eff_has_blend_idx & 1) << 30)
              |  ((uint32_t)(eff_tween_norm2 & 1) << 31);

        /* 5. Build Collision-Free VS Cache Key (0 bitfield overlaps across all 8 stages & decl slots!) */
        vk[0] = ((uint32_t)is_rhw)
              | ((uint32_t)(vb_cnt & 3) << 1)
              | ((uint32_t)L->has_normal << 3)
              | ((uint32_t)L->has_diff << 4)
              | ((uint32_t)L->has_spec << 5)
              | ((uint32_t)do_light << 6)
              | ((uint32_t)do_spec << 7)
              | ((uint32_t)eff_local_viewer << 8)
              | ((fog_mode & 7u) << 9)
              | ((fog_dist_src & 7u) << 12)
              | ((mat_d & 3u) << 15)
              | ((mat_a & 3u) << 17)
              | ((mat_e & 3u) << 19)
              | ((mat_s & 3u) << 21)
              | (((num_stages - 1u) & 7u) << 23)
              | ((uint32_t)eff_has_beta << 26);

        /* Pack exact attribute input slots in vk[2] & vk[VS_KEY_BASE_EXTRA..+1] */
        vk[2] = (L->n_elems & 0x1Fu)
              | ((L->pos_in & 0xFu) << 5)
              | ((eff_norm_in & 0xFu) << 9)
              | ((eff_diff_in & 0xFu) << 13)
              | ((eff_spec_in & 0xFu) << 17)
              | ((eff_psize_in & 0xFu) << 21)
              | ((eff_bidx_in & 0xFu) << 25)
              | ((eff_beta_cnt & 7u) << 29);

        vk[VS_KEY_BASE_EXTRA] = (eff_beta_in & 0xFu)
                              | ((eff_pos2_in & 0xFu) << 4)
                              | ((eff_norm2_in & 0xFu) << 8)
                              | ((uint32_t)(eff_bidx_d3dc & 1) << 12);
        vk[VS_KEY_BASE_EXTRA + 1u] = 0u;
    }

    for (s = 0u; s < num_stages; s++) {
        uint32_t sk = (tci_mode[s] & 3u)
                    | ((tci_idx[s]  & 15u) << 2)
                    | ((tci_nf[s]   & 7u)  << 6)
                    | ((ttf_cnt[s]  & 7u)  << 9)
                    | ((ttf_proj[s] & 1u)  << 12)
                    | ((want_3d[s]  & 1u)  << 13);
        vk[3u + (s >> 1)] |= (sk << ((s & 1u) * 16u));
        if (tci_mode[s] == 0u && tci_idx[s] < 8u) {
            vk[VS_KEY_BASE_EXTRA + 1u] |= ((L->uv_in[tci_idx[s]] & 0xFu) << (s * 4u));
        }
    }

    /* Compute required VS constant buffer length (vec4 count, parameterized via VS_C_*!) */
    if (is_rhw) {
        need_n = 1u;
        if (fog_mode != 0u && need_n < VS_C_FOG + 1u) need_n = VS_C_FOG + 1u;
        for (s = 0u; s < num_stages; s++) {
            if (ttf_cnt[s] != 0u) {
                uint32_t tn = VS_C_TEX_BASE + (s + 1u) * 4u;
                if (need_n < tn) need_n = tn;
            }
        }
        if (per_vtx_psize && need_n < VS_C_PTS_BASE + 1u) need_n = VS_C_PTS_BASE + 1u;
    } else {
        need_n = 4u;
        if (need_world) {
            uint32_t wn = need_world_n ? (VS_C_WORLD0_IT + 3u) : (VS_C_WORLD0 + 3u);
            if (need_n < wn) need_n = wn;
        }
        if (need_cam) {
            uint32_t vn = (need_cam_n && L->has_normal) ? (VS_C_VIEW_IT + 3u) : (VS_C_VIEW + 3u);
            if (need_n < vn) need_n = vn;
        }
        if (fog_mode != 0u && need_n < VS_C_FOG + 1u) need_n = VS_C_FOG + 1u;
        for (s = 0u; s < num_stages; s++) {
            if (ttf_cnt[s] != 0u) {
                uint32_t tn = VS_C_TEX_BASE + (s + 1u) * 4u;
                if (need_n < tn) need_n = tn;
            }
        }
        if (do_light) {
            uint32_t ln = (nlights > 0) ? (VS_C_LIGHT_BASE + (uint32_t)nlights * 6u) : (VS_C_MAT_BASE + 7u);
            if (need_n < ln) need_n = ln;
        }
        if (vb_cnt > 0 && !indexed_blend) {
            uint32_t bn = need_world_n
                          ? (VS_C_WORLD1_IT_BASE + (uint32_t)vb_cnt * 3u)
                          : (VS_C_WORLD1_BASE + (uint32_t)vb_cnt * 3u);
            if (need_n < bn) need_n = bn;
        }
        if (clip_vecs > 0u) {
            uint32_t cn = VS_C_CLIP_BASE + ((clip_vecs == 2u) ? 6u : 4u);
            if (need_n < cn) need_n = cn;
        }
        if (per_vtx_psize || tween_en) {
            uint32_t pn = VS_C_PTS_BASE + ((scale_en || tween_en) ? 2u : 1u);
            if (need_n < pn) need_n = pn;
        }
        if (indexed_blend) {
            uint32_t pal_n = need_world_n
                             ? (VS_C_PAL_IT_BASE + MAX_WORLD_MATS * 3u)
                             : (VS_C_PAL_BASE + MAX_WORLD_MATS * 3u);
            if (need_n < pal_n) need_n = pal_n;
        }
    }

    /* 6. Look up or Generate GPU T&L TGSI Vertex Shader (O(1) 512-slot hash table + 1-entry MRU) */
    {
        uint32_t hval = 0u, idx = 0u;
        if (ctx->vs_mru_h && d3d_memeq_dw(ctx->vs_mru_k, vk, VS_KEY_DWORDS)) {
            vs_h = ctx->vs_mru_h;
        } else {
            hval = hash_dwords(vk, VS_KEY_DWORDS);
            idx  = hval & VS_CACHE_MASK;
            while (ctx->vs_cache[idx].handle != 0u) {
                if (ctx->vs_cache[idx].hash == hval &&
                    d3d_memeq_dw(ctx->vs_cache[idx].k, vk, VS_KEY_DWORDS)) {
                    ctx->vs_cache[idx].last_frame = ctx->frame_seq;
                    vs_h = ctx->vs_cache[idx].handle;
                    break;
                }
                idx = (idx + 1u) & VS_CACHE_MASK;
            }
        }
        if (!vs_h) {
            tgsi_buf_t tb;
            uint32_t ei, next_out;
            tb_init(&tb, ctx->tgsi_scratch, (uint32_t)sizeof(ctx->tgsi_scratch));
            tb_puts(&tb, "VERT\n");
            if (clip_vecs == 1u) {
                tb_puts(&tb, "PROPERTY NUM_CLIPDIST_ENABLED 4\n");
            } else if (clip_vecs >= 2u) {
                tb_puts(&tb, "PROPERTY NUM_CLIPDIST_ENABLED 6\n");
            }
            for (ei = 0u; ei < L->n_elems; ei++) {
                tb_reg(&tb, "DCL IN[", ei, "]\n");
            }
            tb_puts(&tb,
                    "DCL OUT[0], POSITION\n"
                    "DCL OUT[1], COLOR[0]\n"
                    "DCL OUT[2], COLOR[1]\n"
                    "DCL OUT[3], GENERIC[0]\n");
            for (s = 0u; s < num_stages; s++) {
                tb_reg(&tb, "DCL OUT[", 4u + s, "], GENERIC[");
                tb_putu(&tb, 1u + s);
                tb_puts(&tb, "]\n");
            }
            next_out = 4u + num_stages;
            if (clip_vecs >= 1u) {
                tb_reg(&tb, "DCL OUT[", next_out, "], CLIPDIST[0]\n");
                next_out++;
                if (clip_vecs >= 2u) {
                    tb_reg(&tb, "DCL OUT[", next_out, "], CLIPDIST[1]\n");
                    next_out++;
                }
            }
            if (per_vtx_psize) {
                tb_reg(&tb, "DCL OUT[", next_out, "], PSIZE\n");
            }
            if (need_n <= 1u) {
                tb_puts(&tb, "DCL CONST[1][0]\n");
            } else {
                tb_reg(&tb, "DCL CONST[1][0..", need_n - 1u, "]\n");
            }
            if (indexed_blend) {
                tb_puts(&tb, "DCL ADDR[0]\n");
            }
            tb_puts(&tb,
                    "DCL TEMP[0..14]\n"
                    "IMM[0] FLT32 { 1.0, 2.0, 0.5, 0.0 }\n"
                    "IMM[1] FLT32 { 0.000001, 0.000000000001, 0.00001, -1.44269504 }\n"
                    "IMM[2] FLT32 { 0.0000000001, -1.0, 100.0, 10000000000.0 }\n");
            if (indexed_blend) {
                tb_puts(&tb, "IMM[3] FLT32 { 3.0, 15.0, 255.0, 0.0 }\n");
            }

            /* ---- Position & World/Camera Transforms ---- */
            if (is_rhw) {
                tb_reg(&tb, "SLT TEMP[12].x, IMM[0].wwww, IN[", L->pos_in, "].wwww\n");
                tb_reg(&tb, "MAX TEMP[12].y, IN[", L->pos_in, "].wwww, IMM[2].xxxx\n");
                tb_puts(&tb,
                        "MIN TEMP[12].y, TEMP[12].yyyy, IMM[2].wwww\n"
                        "LRP TEMP[12].y, TEMP[12].xxxx, TEMP[12].yyyy, IMM[0].xxxx\n"
                        "RCP TEMP[0].w, TEMP[12].yyyy\n");
                tb_reg(&tb, "MAD TEMP[12].xy, IN[", L->pos_in, "].xyyy, CONST[1][0].xyyy, CONST[1][0].zwww\n");
                /* Hardware GL_DEPTH_CLAMP (VIRGL_RS_S0_DEPTH_CLIP cleared for is_rhw) preserves
                 * exact linear Z interpolation while clamping out-of-range fragments to [0, 1]! */
                tb_reg(&tb, "MOV TEMP[12].z, IN[", L->pos_in, "].zzzz\n");
                tb_puts(&tb,
                        "MAD TEMP[12].z, TEMP[12].zzzz, IMM[0].yyyy, IMM[2].yyyy\n"
                        "MUL TEMP[0].xyz, TEMP[12].xyzz, TEMP[0].wwww\n"
                        "MOV OUT[0], TEMP[0]\n");
            } else if (indexed_blend) {
                static const char *wswiz[4] = { "xxxx", "yyyy", "zzzz", "wwww" };
                int k, n_mats = indexed_0w ? 1 : (vb_cnt + 1);
                tb_reg(&tb, "MOV TEMP[13].xyz, IN[", L->pos_in, "].xyzz\n");
                tb_puts(&tb, "MOV TEMP[13].w, IMM[0].xxxx\n");
                if (indexed_0w) {
                    tb_puts(&tb, "MOV TEMP[3].x, IMM[0].xxxx\n");
                } else if (vb_cnt == 1) {
                    tb_reg(&tb, "MOV TEMP[3].x, IN[", L->beta_in, "].xxxx\n");
                    tb_puts(&tb, "SUB TEMP[3].y, IMM[0].xxxx, TEMP[3].xxxx\n");
                } else if (vb_cnt == 2) {
                    tb_reg(&tb, "MOV TEMP[3].xy, IN[", L->beta_in, "].xyyy\n");
                    tb_puts(&tb, "ADD TEMP[12].x, TEMP[3].xxxx, TEMP[3].yyyy\n"
                                 "SUB TEMP[3].z, IMM[0].xxxx, TEMP[12].xxxx\n");
                } else {
                    tb_reg(&tb, "MOV TEMP[3].xyz, IN[", L->beta_in, "].xyzz\n");
                    tb_puts(&tb, "ADD TEMP[12].x, TEMP[3].xxxx, TEMP[3].yyyy\n"
                                 "ADD TEMP[12].x, TEMP[12].xxxx, TEMP[3].zzzz\n"
                                 "SUB TEMP[3].w, IMM[0].xxxx, TEMP[12].xxxx\n");
                }
                if (L->blend_idx_is_d3dcolor) {
                    tb_reg(&tb, "MUL TEMP[10], IN[", L->blend_idx_in, "].zyxw, IMM[3].zzzz\n");
                }
                for (k = 0; k < n_mats; k++) {
                    if (L->blend_idx_is_d3dcolor) {
                        tb_puts(&tb, "MAX TEMP[12].x, TEMP[10].");
                    } else {
                        tb_reg(&tb, "MAX TEMP[12].x, IN[", L->blend_idx_in, "].");
                    }
                    tb_puts(&tb, wswiz[k]);
                    tb_puts(&tb, ", IMM[0].wwww\n"
                                 "MIN TEMP[12].x, TEMP[12].xxxx, IMM[3].yyyy\n"
                                 "MUL TEMP[12].x, TEMP[12].xxxx, IMM[3].xxxx\n"
                                 "ADD TEMP[12].x, TEMP[12].xxxx, IMM[0].zzzz\n"
                                 "ARL ADDR[0].x, TEMP[12].xxxx\n");
                    tb_reg(&tb, "DP4 TEMP[12].x, TEMP[13], CONST[1][ADDR[0].x+", VS_C_PAL_BASE + 0u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[12].y, TEMP[13], CONST[1][ADDR[0].x+", VS_C_PAL_BASE + 1u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[12].z, TEMP[13], CONST[1][ADDR[0].x+", VS_C_PAL_BASE + 2u, "]\n");
                    if (k == 0) {
                        tb_puts(&tb, "MUL TEMP[1].xyz, TEMP[12].xyzz, TEMP[3].xxxx\n");
                    } else {
                        tb_puts(&tb, "MAD TEMP[1].xyz, TEMP[12].xyzz, TEMP[3].");
                        tb_puts(&tb, wswiz[k]);
                        tb_puts(&tb, ", TEMP[1].xyzz\n");
                    }
                    if (need_world_n) {
                        tb_reg(&tb, "DP3 TEMP[12].x, IN[", L->norm_in, "].xyzz, CONST[1][ADDR[0].x+");
                        tb_putu(&tb, VS_C_PAL_IT_BASE + 0u); tb_puts(&tb, "].xyzz\n");
                        tb_reg(&tb, "DP3 TEMP[12].y, IN[", L->norm_in, "].xyzz, CONST[1][ADDR[0].x+");
                        tb_putu(&tb, VS_C_PAL_IT_BASE + 1u); tb_puts(&tb, "].xyzz\n");
                        tb_reg(&tb, "DP3 TEMP[12].z, IN[", L->norm_in, "].xyzz, CONST[1][ADDR[0].x+");
                        tb_putu(&tb, VS_C_PAL_IT_BASE + 2u); tb_puts(&tb, "].xyzz\n");
                        if (k == 0) {
                            tb_puts(&tb, "MUL TEMP[2].xyz, TEMP[12].xyzz, TEMP[3].xxxx\n");
                        } else {
                            tb_puts(&tb, "MAD TEMP[2].xyz, TEMP[12].xyzz, TEMP[3].");
                            tb_puts(&tb, wswiz[k]);
                            tb_puts(&tb, ", TEMP[2].xyzz\n");
                        }
                    }
                }
                tb_puts(&tb, "MOV TEMP[1].w, IMM[0].xxxx\n");
                if (need_world_n && norm_n) tb_norm3(&tb, 2u);
                tb_puts(&tb,
                        "DP4 TEMP[0].x, TEMP[1], CONST[1][0]\n"
                        "DP4 TEMP[0].y, TEMP[1], CONST[1][1]\n"
                        "DP4 TEMP[0].z, TEMP[1], CONST[1][2]\n"
                        "DP4 TEMP[0].w, TEMP[1], CONST[1][3]\n"
                        "MOV OUT[0], TEMP[0]\n");
            } else if (vb_cnt > 0) {
                static const uint32_t wbase[4] = {
                    VS_C_WORLD0, VS_C_WORLD1_BASE, VS_C_WORLD1_BASE + 3u, VS_C_WORLD1_BASE + 6u
                };
                static const uint32_t wbase_it[4] = {
                    VS_C_WORLD0_IT, VS_C_WORLD1_IT_BASE, VS_C_WORLD1_IT_BASE + 3u, VS_C_WORLD1_IT_BASE + 6u
                };
                static const char *wswiz[4]    = { "xxxx", "yyyy", "zzzz", "wwww" };
                int k;
                tb_reg(&tb, "MOV TEMP[13].xyz, IN[", L->pos_in, "].xyzz\n");
                tb_puts(&tb, "MOV TEMP[13].w, IMM[0].xxxx\n");
                if (vb_cnt == 1) {
                    tb_reg(&tb, "MOV TEMP[3].x, IN[", L->beta_in, "].xxxx\n");
                    tb_puts(&tb, "SUB TEMP[3].y, IMM[0].xxxx, TEMP[3].xxxx\n");
                } else if (vb_cnt == 2) {
                    tb_reg(&tb, "MOV TEMP[3].xy, IN[", L->beta_in, "].xyyy\n");
                    tb_puts(&tb, "ADD TEMP[12].x, TEMP[3].xxxx, TEMP[3].yyyy\n"
                                 "SUB TEMP[3].z, IMM[0].xxxx, TEMP[12].xxxx\n");
                } else {
                    tb_reg(&tb, "MOV TEMP[3].xyz, IN[", L->beta_in, "].xyzz\n");
                    tb_puts(&tb, "ADD TEMP[12].x, TEMP[3].xxxx, TEMP[3].yyyy\n"
                                 "ADD TEMP[12].x, TEMP[12].xxxx, TEMP[3].zzzz\n"
                                 "SUB TEMP[3].w, IMM[0].xxxx, TEMP[12].xxxx\n");
                }
                for (k = 0; k <= vb_cnt; k++) {
                    uint32_t wb    = wbase[k];
                    uint32_t wb_it = wbase_it[k];
                    tb_reg(&tb, "DP4 TEMP[12].x, TEMP[13], CONST[1][", wb + 0u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[12].y, TEMP[13], CONST[1][", wb + 1u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[12].z, TEMP[13], CONST[1][", wb + 2u, "]\n");
                    if (k == 0) {
                        tb_puts(&tb, "MUL TEMP[1].xyz, TEMP[12].xyzz, TEMP[3].xxxx\n");
                    } else {
                        tb_puts(&tb, "MAD TEMP[1].xyz, TEMP[12].xyzz, TEMP[3].");
                        tb_puts(&tb, wswiz[k]);
                        tb_puts(&tb, ", TEMP[1].xyzz\n");
                    }
                    if (need_world_n) {
                        tb_reg(&tb, "DP3 TEMP[12].x, IN[", L->norm_in, "].xyzz, CONST[1][");
                        tb_putu(&tb, wb_it + 0u); tb_puts(&tb, "].xyzz\n");
                        tb_reg(&tb, "DP3 TEMP[12].y, IN[", L->norm_in, "].xyzz, CONST[1][");
                        tb_putu(&tb, wb_it + 1u); tb_puts(&tb, "].xyzz\n");
                        tb_reg(&tb, "DP3 TEMP[12].z, IN[", L->norm_in, "].xyzz, CONST[1][");
                        tb_putu(&tb, wb_it + 2u); tb_puts(&tb, "].xyzz\n");
                        if (k == 0) {
                            tb_puts(&tb, "MUL TEMP[2].xyz, TEMP[12].xyzz, TEMP[3].xxxx\n");
                        } else {
                            tb_puts(&tb, "MAD TEMP[2].xyz, TEMP[12].xyzz, TEMP[3].");
                            tb_puts(&tb, wswiz[k]);
                            tb_puts(&tb, ", TEMP[2].xyzz\n");
                        }
                    }
                }
                tb_puts(&tb, "MOV TEMP[1].w, IMM[0].xxxx\n");
                if (need_world_n && norm_n) tb_norm3(&tb, 2u);
                tb_puts(&tb,
                        "DP4 TEMP[0].x, TEMP[1], CONST[1][0]\n"
                        "DP4 TEMP[0].y, TEMP[1], CONST[1][1]\n"
                        "DP4 TEMP[0].z, TEMP[1], CONST[1][2]\n"
                        "DP4 TEMP[0].w, TEMP[1], CONST[1][3]\n"
                        "MOV OUT[0], TEMP[0]\n");
            } else {
                if (tween_en) {
                    tb_reg(&tb, "LRP TEMP[13].xyz, CONST[1][", VS_C_PTS_BASE + 1u, "].wwww, IN[");
                    tb_putu(&tb, L->pos2_in); tb_puts(&tb, "].xyzz, IN[");
                    tb_putu(&tb, L->pos_in); tb_puts(&tb, "].xyzz\n");
                } else {
                    tb_reg(&tb, "MOV TEMP[13].xyz, IN[", L->pos_in, "].xyzz\n");
                }
                tb_puts(&tb,
                        "MOV TEMP[13].w, IMM[0].xxxx\n"
                        "DP4 TEMP[0].x, TEMP[13], CONST[1][0]\n"
                        "DP4 TEMP[0].y, TEMP[13], CONST[1][1]\n"
                        "DP4 TEMP[0].z, TEMP[13], CONST[1][2]\n"
                        "DP4 TEMP[0].w, TEMP[13], CONST[1][3]\n"
                        "MOV OUT[0], TEMP[0]\n");
                if (need_world) {
                    tb_reg(&tb, "DP4 TEMP[1].x, TEMP[13], CONST[1][", VS_C_WORLD0 + 0u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[1].y, TEMP[13], CONST[1][", VS_C_WORLD0 + 1u, "]\n");
                    tb_reg(&tb, "DP4 TEMP[1].z, TEMP[13], CONST[1][", VS_C_WORLD0 + 2u, "]\n");
                    tb_puts(&tb, "MOV TEMP[1].w, IMM[0].xxxx\n");
                    if (need_world_n) {
                        if (tween_en && L->has_norm2) {
                            tb_reg(&tb, "LRP TEMP[12].xyz, CONST[1][", VS_C_PTS_BASE + 1u, "].wwww, IN[");
                            tb_putu(&tb, L->norm2_in); tb_puts(&tb, "].xyzz, IN[");
                            tb_putu(&tb, L->norm_in); tb_puts(&tb, "].xyzz\n");
                            tb_reg(&tb, "DP3 TEMP[2].x, TEMP[12].xyzz, CONST[1][", VS_C_WORLD0_IT + 0u, "].xyzz\n");
                            tb_reg(&tb, "DP3 TEMP[2].y, TEMP[12].xyzz, CONST[1][", VS_C_WORLD0_IT + 1u, "].xyzz\n");
                            tb_reg(&tb, "DP3 TEMP[2].z, TEMP[12].xyzz, CONST[1][", VS_C_WORLD0_IT + 2u, "].xyzz\n");
                        } else {
                            tb_reg(&tb, "DP3 TEMP[2].x, IN[", L->norm_in, "].xyzz, CONST[1][");
                            tb_putu(&tb, VS_C_WORLD0_IT + 0u); tb_puts(&tb, "].xyzz\n");
                            tb_reg(&tb, "DP3 TEMP[2].y, IN[", L->norm_in, "].xyzz, CONST[1][");
                            tb_putu(&tb, VS_C_WORLD0_IT + 1u); tb_puts(&tb, "].xyzz\n");
                            tb_reg(&tb, "DP3 TEMP[2].z, IN[", L->norm_in, "].xyzz, CONST[1][");
                            tb_putu(&tb, VS_C_WORLD0_IT + 2u); tb_puts(&tb, "].xyzz\n");
                        }
                        if (norm_n) tb_norm3(&tb, 2u);
                    }
                }
            }

            if (!is_rhw && clip_vecs >= 1u) {
                uint32_t cd_out = 4u + num_stages;
                tb_reg(&tb, "DP4 OUT[", cd_out, "].x, TEMP[1], CONST[1][");
                tb_putu(&tb, VS_C_CLIP_BASE + 0u); tb_puts(&tb, "]\n");
                tb_reg(&tb, "DP4 OUT[", cd_out, "].y, TEMP[1], CONST[1][");
                tb_putu(&tb, VS_C_CLIP_BASE + 1u); tb_puts(&tb, "]\n");
                tb_reg(&tb, "DP4 OUT[", cd_out, "].z, TEMP[1], CONST[1][");
                tb_putu(&tb, VS_C_CLIP_BASE + 2u); tb_puts(&tb, "]\n");
                tb_reg(&tb, "DP4 OUT[", cd_out, "].w, TEMP[1], CONST[1][");
                tb_putu(&tb, VS_C_CLIP_BASE + 3u); tb_puts(&tb, "]\n");
                if (clip_vecs >= 2u) {
                    tb_reg(&tb, "DP4 OUT[", cd_out + 1u, "].x, TEMP[1], CONST[1][");
                    tb_putu(&tb, VS_C_CLIP_BASE + 4u); tb_puts(&tb, "]\n");
                    tb_reg(&tb, "DP4 OUT[", cd_out + 1u, "].y, TEMP[1], CONST[1][");
                    tb_putu(&tb, VS_C_CLIP_BASE + 5u); tb_puts(&tb, "]\n");
                    tb_reg(&tb, "MOV OUT[", cd_out + 1u, "].z, IMM[0].xxxx\n");
                    tb_reg(&tb, "MOV OUT[", cd_out + 1u, "].w, IMM[0].xxxx\n");
                }
            }

            if (!is_rhw && need_cam) {
                tb_reg(&tb, "DP4 TEMP[3].x, TEMP[1], CONST[1][", VS_C_VIEW + 0u, "]\n");
                tb_reg(&tb, "DP4 TEMP[3].y, TEMP[1], CONST[1][", VS_C_VIEW + 1u, "]\n");
                tb_reg(&tb, "DP4 TEMP[3].z, TEMP[1], CONST[1][", VS_C_VIEW + 2u, "]\n");
                tb_puts(&tb, "MOV TEMP[3].w, IMM[0].xxxx\n");
                if (need_cam_n && L->has_normal) {
                    tb_reg(&tb, "DP3 TEMP[6].x, TEMP[2].xyzz, CONST[1][", VS_C_VIEW_IT + 0u, "].xyzz\n");
                    tb_reg(&tb, "DP3 TEMP[6].y, TEMP[2].xyzz, CONST[1][", VS_C_VIEW_IT + 1u, "].xyzz\n");
                    tb_reg(&tb, "DP3 TEMP[6].z, TEMP[2].xyzz, CONST[1][", VS_C_VIEW_IT + 2u, "].xyzz\n");
                    if (norm_n) tb_norm3(&tb, 6u);
                }
            }

            if (do_light) {
                tb_emit_mat_src(&tb, 7u, mat_d, VS_C_MAT_BASE + 3u, L);
                tb_emit_mat_src(&tb, 8u, mat_a, VS_C_MAT_BASE + 4u, L);
                if (do_spec) tb_emit_mat_src(&tb, 9u, mat_s, VS_C_MAT_BASE + 5u, L);
                tb_emit_mat_src(&tb, 4u, mat_e, VS_C_MAT_BASE + 6u, L);

                tb_reg(&tb, "MAD TEMP[4].xyz, CONST[1][", VS_C_MAT_BASE + 1u, "].xyzz, TEMP[8].xyzz, TEMP[4].xyzz\n");
                tb_puts(&tb, "MOV TEMP[4].w, TEMP[7].wwww\n");
                /* When D3DRS_SPECULARENABLE is FALSE, FFP passes vertex specular through to v1
                 * (visible to ps_1_x shaders); when TRUE under lighting, specular RGB is strictly
                 * computed by lights (0 without illuminated normals) while alpha still feeds fog. */
                if (!ctx->rs[D3DRENDERSTATE_SPECULARENABLE] && L->has_spec) {
                    tb_reg(&tb, "MOV TEMP[5], IN[", L->spec_in, "]\n");
                } else {
                    tb_puts(&tb, "MOV TEMP[5].xyz, IMM[0].wwww\n");
                    if (L->has_spec) {
                        tb_reg(&tb, "MOV TEMP[5].w, IN[", L->spec_in, "].wwww\n");
                    } else {
                        tb_puts(&tb, "MOV TEMP[5].w, IMM[0].xxxx\n");
                    }
                }

                if (do_spec) {
                    if (local_viewer) {
                        tb_reg(&tb, "SUB TEMP[14].xyz, CONST[1][", VS_C_MAT_BASE + 0u, "].xyzz, TEMP[1].xyzz\n");
                        tb_norm3(&tb, 14u);
                    } else {
                        tb_reg(&tb, "MOV TEMP[14].xyz, CONST[1][", VS_C_MAT_BASE + 2u, "].xyzz\n");
                    }
                }

                for (li = 0; li < nlights; li++) {
                    uint32_t lb = VS_C_LIGHT_BASE + (uint32_t)li * 6u;
                    uint32_t lt = (vk[1] >> (4u + (uint32_t)li * 2u)) & 3u;

                    if (lt == 0u) {
                        tb_reg(&tb, "MAD TEMP[4].xyz, CONST[1][", lb + 4u, "].xyzz, TEMP[8].xyzz, TEMP[4].xyzz\n");
                        if (L->has_normal) {
                            tb_reg(&tb, "DP3 TEMP[12].x, TEMP[2].xyzz, CONST[1][", lb + 0u, "].xyzz\n");
                            tb_puts(&tb, "MAX TEMP[12].y, TEMP[12].xxxx, IMM[0].wwww\n");
                            tb_reg(&tb, "MUL TEMP[13].xyz, CONST[1][", lb + 3u, "].xyzz, TEMP[12].yyyy\n");
                            tb_puts(&tb, "MAD TEMP[4].xyz, TEMP[13].xyzz, TEMP[7].xyzz, TEMP[4].xyzz\n");
                            if (do_spec) {
                                tb_puts(&tb, "SLT TEMP[12].z, IMM[0].wwww, TEMP[12].xxxx\n");
                                tb_reg(&tb, "ADD TEMP[13].xyz, CONST[1][", lb + 0u, "].xyzz, TEMP[14].xyzz\n");
                                tb_puts(&tb,
                                        "DP3 TEMP[13].w, TEMP[13].xyzz, TEMP[13].xyzz\n"
                                        "MAX TEMP[13].w, TEMP[13].wwww, IMM[1].yyyy\n"
                                        "RSQ TEMP[13].w, TEMP[13].wwww\n"
                                        "MUL TEMP[13].xyz, TEMP[13].xyzz, TEMP[13].wwww\n"
                                        "DP3 TEMP[13].w, TEMP[2].xyzz, TEMP[13].xyzz\n"
                                        "SLT TEMP[12].w, IMM[1].xxxx, TEMP[13].wwww\n"
                                        "MAX TEMP[13].w, TEMP[13].wwww, IMM[1].xxxx\n");
                                tb_reg(&tb, "SGE TEMP[13].x, IMM[0].wwww, CONST[1][", VS_C_MAT_BASE + 1u, "].wwww\n");
                                tb_puts(&tb, "MAX TEMP[12].w, TEMP[12].wwww, TEMP[13].xxxx\n");
                                tb_reg(&tb, "POW TEMP[13].w, TEMP[13].wwww, CONST[1][", VS_C_MAT_BASE + 1u, "].wwww\n");
                                tb_puts(&tb,
                                        "MUL TEMP[13].w, TEMP[13].wwww, TEMP[12].zzzz\n"
                                        "MUL TEMP[13].w, TEMP[13].wwww, TEMP[12].wwww\n");
                                tb_reg(&tb, "MUL TEMP[13].xyz, CONST[1][", lb + 5u, "].xyzz, TEMP[13].wwww\n");
                                tb_puts(&tb, "MAD TEMP[5].xyz, TEMP[13].xyzz, TEMP[9].xyzz, TEMP[5].xyzz\n");
                            }
                        }
                    } else {
                        tb_reg(&tb, "SUB TEMP[10].xyz, CONST[1][", lb + 0u, "].xyzz, TEMP[1].xyzz\n");
                        tb_puts(&tb,
                                "DP3 TEMP[10].w, TEMP[10].xyzz, TEMP[10].xyzz\n"
                                "MAX TEMP[11].w, TEMP[10].wwww, IMM[1].yyyy\n"
                                "RSQ TEMP[11].y, TEMP[11].wwww\n"
                                "MUL TEMP[11].z, TEMP[10].wwww, TEMP[11].yyyy\n"
                                "MUL TEMP[10].xyz, TEMP[10].xyzz, TEMP[11].yyyy\n");
                        tb_reg(&tb, "SLT TEMP[12].x, TEMP[11].zzzz, CONST[1][", lb + 0u, "].wwww\n");
                        tb_reg(&tb, "MAD TEMP[12].y, CONST[1][", lb + 2u, "].yyyy, TEMP[11].zzzz, CONST[1][");
                        tb_putu(&tb, lb + 2u); tb_puts(&tb, "].xxxx\n");
                        tb_reg(&tb, "MAD TEMP[12].y, CONST[1][", lb + 2u, "].zzzz, TEMP[10].wwww, TEMP[12].yyyy\n");
                        tb_puts(&tb,
                                "MAX TEMP[12].z, TEMP[12].yyyy, IMM[1].xxxx\n"
                                "RCP TEMP[11].x, TEMP[12].zzzz\n"
                                "MUL TEMP[11].x, TEMP[11].xxxx, TEMP[12].xxxx\n");
                        if (lt == 2u) {
                            tb_reg(&tb, "DP3 TEMP[12].x, TEMP[10].xyzz, CONST[1][", lb + 1u, "].xyzz\n");
                            tb_reg(&tb, "SUB TEMP[12].y, TEMP[12].xxxx, CONST[1][", lb + 2u, "].wwww\n");
                            tb_puts(&tb, "SLT TEMP[12].z, IMM[0].wwww, TEMP[12].yyyy\n");
                            tb_reg(&tb, "MUL_SAT TEMP[12].y, TEMP[12].yyyy, CONST[1][", lb + 3u, "].wwww\n");
                            tb_puts(&tb, "MAX TEMP[12].y, TEMP[12].yyyy, IMM[1].xxxx\n");
                            tb_reg(&tb, "POW TEMP[12].y, TEMP[12].yyyy, CONST[1][", lb + 1u, "].wwww\n");
                            tb_puts(&tb,
                                    "MUL TEMP[11].x, TEMP[11].xxxx, TEMP[12].yyyy\n"
                                    "MUL TEMP[11].x, TEMP[11].xxxx, TEMP[12].zzzz\n");
                        }
                        tb_reg(&tb, "MUL TEMP[13].xyz, CONST[1][", lb + 4u, "].xyzz, TEMP[11].xxxx\n");
                        tb_puts(&tb, "MAD TEMP[4].xyz, TEMP[13].xyzz, TEMP[8].xyzz, TEMP[4].xyzz\n");
                        if (L->has_normal) {
                            tb_puts(&tb,
                                    "DP3 TEMP[12].x, TEMP[2].xyzz, TEMP[10].xyzz\n"
                                    "MAX TEMP[12].y, TEMP[12].xxxx, IMM[0].wwww\n"
                                    "MUL TEMP[12].y, TEMP[12].yyyy, TEMP[11].xxxx\n");
                            tb_reg(&tb, "MUL TEMP[13].xyz, CONST[1][", lb + 3u, "].xyzz, TEMP[12].yyyy\n");
                            tb_puts(&tb, "MAD TEMP[4].xyz, TEMP[13].xyzz, TEMP[7].xyzz, TEMP[4].xyzz\n");
                            if (do_spec) {
                                tb_puts(&tb,
                                        "SLT TEMP[12].z, IMM[0].wwww, TEMP[12].xxxx\n"
                                        "ADD TEMP[13].xyz, TEMP[10].xyzz, TEMP[14].xyzz\n"
                                        "DP3 TEMP[13].w, TEMP[13].xyzz, TEMP[13].xyzz\n"
                                        "MAX TEMP[13].w, TEMP[13].wwww, IMM[1].yyyy\n"
                                        "RSQ TEMP[13].w, TEMP[13].wwww\n"
                                        "MUL TEMP[13].xyz, TEMP[13].xyzz, TEMP[13].wwww\n"
                                        "DP3 TEMP[13].w, TEMP[2].xyzz, TEMP[13].xyzz\n"
                                        "SLT TEMP[12].w, IMM[1].xxxx, TEMP[13].wwww\n"
                                        "MAX TEMP[13].w, TEMP[13].wwww, IMM[1].xxxx\n");
                                tb_reg(&tb, "SGE TEMP[13].x, IMM[0].wwww, CONST[1][", VS_C_MAT_BASE + 1u, "].wwww\n");
                                tb_puts(&tb, "MAX TEMP[12].w, TEMP[12].wwww, TEMP[13].xxxx\n");
                                tb_reg(&tb, "POW TEMP[13].w, TEMP[13].wwww, CONST[1][", VS_C_MAT_BASE + 1u, "].wwww\n");
                                tb_puts(&tb,
                                        "MUL TEMP[13].w, TEMP[13].wwww, TEMP[12].zzzz\n"
                                        "MUL TEMP[13].w, TEMP[13].wwww, TEMP[12].wwww\n"
                                        "MUL TEMP[13].w, TEMP[13].wwww, TEMP[11].xxxx\n");
                                tb_reg(&tb, "MUL TEMP[13].xyz, CONST[1][", lb + 5u, "].xyzz, TEMP[13].wwww\n");
                                tb_puts(&tb, "MAD TEMP[5].xyz, TEMP[13].xyzz, TEMP[9].xyzz, TEMP[5].xyzz\n");
                            }
                        }
                    }
                }
                tb_puts(&tb, "MOV_SAT OUT[1], TEMP[4]\n");
                if (do_spec) tb_puts(&tb, "MOV_SAT TEMP[5].xyz, TEMP[5].xyzz\n");
            } else {
                if (L->has_diff) {
                    tb_reg(&tb, "MOV OUT[1], IN[", L->diff_in, "]\n");
                } else {
                    tb_puts(&tb, "MOV OUT[1], IMM[0].xxxx\n");
                }
                if (L->has_spec) {
                    tb_reg(&tb, "MOV TEMP[5], IN[", L->spec_in, "]\n");
                } else {
                    tb_puts(&tb, "MOV TEMP[5].xyz, IMM[0].wwww\n"
                                 "MOV TEMP[5].w, IMM[0].xxxx\n");
                }
            }

            tb_puts(&tb, "MOV OUT[2], TEMP[5]\n");

            if (fog_mode != 0u) {
                if (fog_dist_src == 1u) {
                    tb_puts(&tb, "MOV TEMP[12].x, TEMP[0].wwww\n");
                } else if (fog_dist_src == 2u) {
                    tb_reg(&tb, "MOV TEMP[12].x, IN[", L->pos_in, "].zzzz\n");
                } else if (fog_dist_src == 3u) {
                    tb_puts(&tb, "ABS TEMP[12].x, TEMP[3].zzzz\n");
                } else if (fog_dist_src == 4u) {
                    tb_puts(&tb,
                            "DP3 TEMP[12].y, TEMP[3].xyzz, TEMP[3].xyzz\n"
                            "MAX TEMP[12].z, TEMP[12].yyyy, IMM[1].yyyy\n"
                            "RSQ TEMP[12].z, TEMP[12].zzzz\n"
                            "MUL TEMP[12].x, TEMP[12].yyyy, TEMP[12].zzzz\n");
                } else {
                    tb_puts(&tb,
                            "MAX TEMP[12].y, TEMP[0].wwww, IMM[1].zzzz\n"
                            "RCP TEMP[12].y, TEMP[12].yyyy\n"
                            "MUL TEMP[12].x, TEMP[0].zzzz, TEMP[12].yyyy\n"
                            "MAD_SAT TEMP[12].x, TEMP[12].xxxx, IMM[0].zzzz, IMM[0].zzzz\n");
                }
                if (fog_mode == 1u) {
                    tb_reg(&tb, "SUB TEMP[12].y, CONST[1][", VS_C_FOG, "].xxxx, TEMP[12].xxxx\n");
                    tb_reg(&tb, "MUL_SAT TEMP[12].y, TEMP[12].yyyy, CONST[1][", VS_C_FOG, "].yyyy\n");
                } else if (fog_mode == 2u) {
                    tb_reg(&tb, "MUL TEMP[12].y, TEMP[12].xxxx, CONST[1][", VS_C_FOG, "].zzzz\n");
                    tb_puts(&tb,
                            "MIN TEMP[12].y, TEMP[12].yyyy, IMM[2].zzzz\n"
                            "MUL TEMP[12].y, TEMP[12].yyyy, IMM[1].wwww\n"
                            "EX2 TEMP[12].y, TEMP[12].yyyy\n"
                            "MOV_SAT TEMP[12].y, TEMP[12].yyyy\n");
                } else {
                    tb_reg(&tb, "MUL TEMP[12].y, TEMP[12].xxxx, CONST[1][", VS_C_FOG, "].zzzz\n");
                    tb_puts(&tb,
                            "MIN TEMP[12].y, TEMP[12].yyyy, IMM[2].zzzz\n"
                            "MUL TEMP[12].y, TEMP[12].yyyy, TEMP[12].yyyy\n"
                            "MUL TEMP[12].y, TEMP[12].yyyy, IMM[1].wwww\n"
                            "EX2 TEMP[12].y, TEMP[12].yyyy\n"
                            "MOV_SAT TEMP[12].y, TEMP[12].yyyy\n");
                }
                tb_puts(&tb, "MOV OUT[3], TEMP[12].yyyy\n");
            } else {
                tb_puts(&tb, "MOV OUT[3], TEMP[5].wwww\n");
            }

            for (s = 0u; s < num_stages; s++) {
                emit_vs_texstage(&tb, (int)s, L, tci_mode[s], tci_idx[s], tci_nf[s],
                                 ttf_cnt[s], ttf_proj[s], want_3d[s]);
            }

            if (per_vtx_psize) {
                if (L->has_psize) {
                    tb_reg(&tb, "MOV TEMP[12].x, IN[", L->psize_in, "].xxxx\n");
                } else {
                    tb_reg(&tb, "MOV TEMP[12].x, CONST[1][", VS_C_PTS_BASE + 0u, "].xxxx\n");
                }
                if (scale_en) {
                    tb_puts(&tb,
                            "DP3 TEMP[12].y, TEMP[3].xyzz, TEMP[3].xyzz\n"
                            "MAX TEMP[12].z, TEMP[12].yyyy, IMM[1].yyyy\n"
                            "RSQ TEMP[12].w, TEMP[12].zzzz\n"
                            "MUL TEMP[12].z, TEMP[12].yyyy, TEMP[12].wwww\n");
                    tb_reg(&tb, "MAD TEMP[12].w, CONST[1][", VS_C_PTS_BASE + 1u, "].yyyy, TEMP[12].zzzz, CONST[1][");
                    tb_putu(&tb, VS_C_PTS_BASE + 1u); tb_puts(&tb, "].xxxx\n");
                    tb_reg(&tb, "MAD TEMP[12].w, CONST[1][", VS_C_PTS_BASE + 1u, "].zzzz, TEMP[12].yyyy, TEMP[12].wwww\n");
                    tb_puts(&tb,
                            "MAX TEMP[12].w, TEMP[12].wwww, IMM[1].yyyy\n"
                            "RSQ TEMP[12].w, TEMP[12].wwww\n"
                            "MUL TEMP[12].x, TEMP[12].xxxx, TEMP[12].wwww\n");
                    tb_reg(&tb, "MUL TEMP[12].x, TEMP[12].xxxx, CONST[1][", VS_C_PTS_BASE + 0u, "].wwww\n");
                }
                tb_reg(&tb, "MAX TEMP[12].x, TEMP[12].xxxx, CONST[1][", VS_C_PTS_BASE + 0u, "].yyyy\n");
                tb_reg(&tb, "MIN TEMP[12].x, TEMP[12].xxxx, CONST[1][", VS_C_PTS_BASE + 0u, "].zzzz\n");
                tb_reg(&tb, "MOV OUT[", next_out, "].x, TEMP[12].xxxx\n");
                tb_puts(&tb,
                        "SLT TEMP[12].y, IMM[0].wwww, TEMP[12].xxxx\n"
                        "LRP TEMP[0].xyz, TEMP[12].yyyy, TEMP[0].xyzz, IMM[2].zzzz\n"
                        "LRP TEMP[0].w, TEMP[12].yyyy, TEMP[0].wwww, IMM[0].xxxx\n"
                        "MOV OUT[0], TEMP[0]\n");
            }
            tb_puts(&tb, "END\n");

            if (tb.overflow || tb.len + 1u >= tb.cap) {
                d3d_dbg_event("VS_TGSI_TRUNC", tb.len, vk[0], vk[1]);
                tb_ovf = 1;
                vs_h = ctx->bound_vs;
            } else {
                if (ctx->vs_n >= VS_CACHE_LIMIT) {
                    uint32_t ev = VS_CACHE_SIZE, best_age = 0u, steps, bi, bj;
                    uint32_t now_f = ctx->frame_seq;
                    for (steps = 0u; steps < VS_CACHE_SIZE; steps++) {
                        if (ctx->vs_cache[steps].handle != 0u &&
                            ctx->vs_cache[steps].handle != ctx->bound_vs) {
                            uint32_t age = now_f - ctx->vs_cache[steps].last_frame;
                            if (ev == VS_CACHE_SIZE || age > best_age) {
                                ev = steps;
                                best_age = age;
                            }
                        }
                    }
                    if (ev < VS_CACHE_SIZE && ctx->vs_cache[ev].handle != 0u) {
                        if (ctx->vs_mru_h == ctx->vs_cache[ev].handle) ctx->vs_mru_h = 0u;
                        cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, ctx->vs_cache[ev].handle);
                        bi = ev; bj = ev;
                        for (;;) {
                            uint32_t r;
                            bj = (bj + 1u) & VS_CACHE_MASK;
                            if (ctx->vs_cache[bj].handle == 0u) { ctx->vs_cache[bi].handle = 0u; break; }
                            r = ctx->vs_cache[bj].hash & VS_CACHE_MASK;
                            if (((bi - r) & VS_CACHE_MASK) < ((bj - r) & VS_CACHE_MASK)) {
                                ctx->vs_cache[bi] = ctx->vs_cache[bj];
                                bi = bj;
                            }
                        }
                        ctx->vs_n--;
                    }
                    idx = hval & VS_CACHE_MASK;
                    while (ctx->vs_cache[idx].handle != 0u) idx = (idx + 1u) & VS_CACHE_MASK;
                }
                vs_h = ctx->next_handle++;
                cb_create_shader(ctx, vs_h, PIPE_SHADER_VERTEX, tb.buf);
                d3d_memcpy(ctx->vs_cache[idx].k, vk, VS_KEY_DWORDS * 4u);
                ctx->vs_cache[idx].hash       = hval;
                ctx->vs_cache[idx].handle     = vs_h;
                ctx->vs_cache[idx].last_frame = ctx->frame_seq;
                ctx->vs_n++;
            }
        }
    }

    if (vs_h) {
        if (!tb_ovf && ctx->vs_mru_h != vs_h) {
            d3d_memcpy(ctx->vs_mru_k, vk, VS_KEY_DWORDS * 4u);
            ctx->vs_mru_h = vs_h;
        }
        if (ctx->bound_vs != vs_h) {
            uint32_t *p = cb_alloc(ctx, 3u);
            p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u);
            p[1] = vs_h;
            p[2] = PIPE_SHADER_VERTEX;
            ctx->bound_vs = vs_h;
        }
    }

    /* 7. Save resolved FFP VS metadata for CTX_DIRTY_FFP_VS_CONST fast path, then upload constants! */
    {
        uint32_t needed_groups = VS_DIRTY_WVP;
        uint32_t need_tex_mask = 0u;
        uint8_t  need_w1_mask = 0u, need_w1_it_mask = 0u;
        if (!is_rhw) {
            if (need_world) {
                needed_groups |= VS_DIRTY_WORLD0;
                if (need_world_n) needed_groups |= VS_DIRTY_WORLD0_IT;
            }
            if (need_cam) {
                needed_groups |= VS_DIRTY_VIEW;
                if (need_cam_n && L->has_normal) needed_groups |= VS_DIRTY_VIEW_IT;
            }
            if (do_light) {
                needed_groups |= VS_DIRTY_MAT;
                if (nlights > 0) needed_groups |= VS_DIRTY_LIGHTS;
            }
            if (vb_cnt > 0 && !indexed_blend) {
                need_w1_mask = (uint8_t)((1u << (uint32_t)vb_cnt) - 1u);
                if (need_world_n) need_w1_it_mask = need_w1_mask;
            }
            if (clip_vecs >= 1u) needed_groups |= VS_DIRTY_CLIP03;
            if (clip_vecs >= 2u) needed_groups |= VS_DIRTY_CLIP45;
            if (indexed_blend) {
                needed_groups |= VS_DIRTY_PAL;
                if (need_world_n) needed_groups |= VS_DIRTY_PAL_IT;
            }
        }
        if (fog_mode != 0u) needed_groups |= VS_DIRTY_FOG;
        for (s = 0u; s < num_stages; s++) {
            if (ttf_cnt[s] != 0u) need_tex_mask |= (1u << s);
        }
        if (per_vtx_psize) needed_groups |= VS_DIRTY_PTS0;
        if (scale_en || tween_en) needed_groups |= VS_DIRTY_PTS1;

        ctx->ffp_vs_meta_valid       = 1u;
        ctx->ffp_vs_is_rhw           = (uint8_t)is_rhw;
        ctx->ffp_vs_vb_cnt           = (uint8_t)vb_cnt;
        ctx->ffp_vs_indexed_blend    = (uint8_t)indexed_blend;
        ctx->ffp_vs_do_light         = (uint8_t)do_light;
        ctx->ffp_vs_nlights          = (uint8_t)nlights;
        ctx->ffp_vs_need_w1_mask     = need_w1_mask;
        ctx->ffp_vs_need_w1_it_mask  = need_w1_it_mask;
        ctx->ffp_vs_need_tex_mask    = need_tex_mask;
        ctx->ffp_vs_needed_groups    = needed_groups;
        ctx->ffp_vs_need_n           = need_n;
        ctx->ffp_vs_want_mode        = is_rhw ? 1 : (indexed_blend ? 10 : (2 + vb_cnt));
    }
    sync_ffp_vs_consts_only(ctx);
}

/* ============================================================================
 * [1.5 + Wave C] Per-Context Persistent Static GPU VB & IB Pool + Hardware Draw Paths
 * ============================================================================ */
static inline int ctx_has_fb_target(const d3d_ctx_t *ctx) {
    return (ctx->active_rt_res_id != 0u || ctx->active_zs_surf_h != 0u ||
            (ctx->dx9 && (ctx->dx9->mrt_bound_mask & 0x0Eu) != 0u)) ? 1 : 0;
}

int ctx_try_get_static_buf_by_fp_cached(d3d_ctx_t *ctx, uint32_t vb_fp,
                                               LPDDRAWI_DDRAWSURFACE_LCL vb_lcl,
                                               const uint8_t *raw_vb_base, int want_ib,
                                               ctx_vb_cache_t *cache,
                                               uint32_t *out_res_id, uint32_t *out_size,
                                               uint32_t *out_track_gen,
                                               uint32_t *out_uploaded_gen) {
    viogpu_ddhal_shm_t *shm = ctx ? ctx->shm : NULL;
    uint32_t snap_size = 0, snap_gen = 0, snap_dirty_lo = 0, snap_dirty_hi = 0, snap_draw_cnt = 0;
    uint32_t snap_sg = 0u;
    int snap_dyn = 0, snap_wlock = 0, snap_cross_frame = 0, found_track = 0;
    int k = -1, svb_idx = -1, free_slot = -1;
    uint32_t cap = want_ib ? STATIC_IB_VRAM_CAP : STATIC_VB_VRAM_CAP;
    uint32_t min_bytes = want_ib ? STATIC_IB_MIN_BYTES : STATIC_VB_MIN_BYTES;
    uint32_t fp_idx = ((vb_fp >> 4) * 2654435761u) & (VB_FP_CACHE_SIZE - 1u);
    ctx_vb_cache_t *fp_c = &ctx->vb_fp_cache[fp_idx];
    viogpu_res_info_t rinfo;

    if (out_track_gen)    *out_track_gen    = 0u;
    if (out_uploaded_gen) *out_uploaded_gen = 0u;
    if (!ctx || !vb_fp || !raw_vb_base || !ctx_has_fb_target(ctx)) return 0;

    /* Lock-free seqlock fast path (stream MRU + 64-entry fp direct cache): 0 lock xchg, 0 hash probes! */
    {
        uint32_t sg = g_vb_struct_gen;
        const ctx_vb_cache_t *hit_c = NULL;
        __asm__ __volatile__ ("" ::: "memory");
        if (__builtin_expect(!(sg & 1u), 1)) {
            if (cache && cache->struct_gen == sg && cache->vb_fp == vb_fp && cache->track_slot >= 0) {
                hit_c = cache;
            } else if (fp_c->struct_gen == sg && fp_c->vb_fp == vb_fp && fp_c->track_slot >= 0) {
                hit_c = fp_c;
            }
        }
        if (__builtin_expect(hit_c != NULL, 1)) {
            const d3d_vb_track_t *t = &g_vb_tracks[hit_c->track_slot];
            int      t_used  = t->used;
            DWORD    t_pid   = t->pid;
            uint32_t t_fp    = t->fp_vidmem;
            uint32_t t_size  = t->size;
            uint32_t t_gen   = t->gen;
            int      t_dyn   = t->is_dynamic;
            int      t_wlock = t->write_lock_depth;
            uint32_t t_lwf   = t->last_write_frame;
            __asm__ __volatile__ ("" ::: "memory");
            if (__builtin_expect(g_vb_struct_gen == sg && t_used &&
                                 t_pid == ctx->pid && t_fp == vb_fp, 1)) {
                if (hit_c->svb_slot >= 0) {
                    d3d_static_vb_t *svb = &ctx->static_vbs[hit_c->svb_slot];
                    if (__builtin_expect(!t_dyn && t_wlock == 0 && svb->used &&
                                         svb->vb_fp == vb_fp && svb->uploaded_gen == t_gen &&
                                         svb->size == t_size && svb->is_ib == (uint8_t)want_ib, 1)) {
                        svb->last_use_seq   = ++ctx->static_vb_seq;
                        svb->last_use_frame = ctx->frame_seq;
                        if (cache && hit_c != cache) *cache = *hit_c;
                        if (shm) shm->d3d_static_vb_hits++;
                        *out_res_id = svb->res_id;
                        *out_size   = svb->size;
                        if (out_track_gen)    *out_track_gen    = t_gen;
                        if (out_uploaded_gen) *out_uploaded_gen = svb->uploaded_gen;
                        return 1;
                    }
                } else if (t_dyn && (t_size < min_bytes || t_size > STATIC_VB_MAX_BYTES ||
                                     (uint32_t)(g_d3d_frame_seq - t_lwf) < 16u)) {
                    if (cache && hit_c != cache) *cache = *hit_c;
                    if (out_track_gen) *out_track_gen = (t_wlock == 0) ? t_gen : 0u;
                    return 0;
                }
            }
        }
    }

    surf_lock();
    snap_sg = g_vb_struct_gen;
    k = ht_vb_fp_find_locked(ctx->pid, vb_fp);
    if (k < 0 && vb_lcl) {
        k = ht_vb_find_locked(ctx->pid, vb_lcl);
        if (k >= 0 && g_vb_tracks[k].fp_vidmem != 0u && g_vb_tracks[k].fp_vidmem != vb_fp) {
            k = -1;
        }
    }
    if (k >= 0) {
        d3d_vb_track_t *t = &g_vb_tracks[k];
        found_track   = 1;
        snap_size     = t->size;
        snap_gen      = t->gen;
        snap_dyn      = t->is_dynamic;
        snap_wlock    = t->write_lock_depth;
        snap_dirty_lo = t->dirty_lo;
        snap_dirty_hi = t->dirty_hi;
        /* Recover buffers flagged dynamic at creation/burst-fill once unmodified for >= 16 frames! */
        if (snap_dyn && snap_wlock == 0 &&
            (uint32_t)(g_d3d_frame_seq - t->last_write_frame) >= 16u &&
            snap_size >= min_bytes && snap_size <= STATIC_VB_MAX_BYTES) {
            t->is_dynamic       = 0;
            t->promoted         = 0;
            t->promo_write_cnt  = 0u;
            t->draw_count       = 1u;
            t->last_draw_gen    = t->gen;
            t->first_draw_frame = ctx->frame_seq;
            snap_dyn            = 0;
        }
        if (!snap_dyn && snap_wlock == 0 && !t->promoted) {
            if (t->last_draw_gen == t->gen) {
                t->draw_count++;
                if (t->first_draw_frame != ctx->frame_seq) snap_cross_frame = 1;
            } else {
                t->last_draw_gen    = t->gen;
                t->first_draw_frame = ctx->frame_seq;
                t->draw_count       = 1u;
            }
            snap_draw_cnt = t->draw_count;
        }
    }
    surf_unlock();

    if (out_track_gen) *out_track_gen = (snap_wlock == 0) ? snap_gen : 0u;

    if (!found_track || snap_wlock > 0 ||
        snap_size < min_bytes || snap_size > STATIC_VB_MAX_BYTES) {
        if (found_track && snap_dyn) {
            fp_c->vb_fp      = vb_fp;
            fp_c->struct_gen = snap_sg;
            fp_c->track_slot = (int16_t)k;
            fp_c->svb_slot   = -1;
            if (cache) *cache = *fp_c;
        }
        return 0;
    }

    svb_idx = svb_ht_find(ctx, vb_fp);

    if (snap_dyn) {
        if (svb_idx >= 0) {
            svb_evict_slot(ctx, svb_idx);
        }
        fp_c->vb_fp      = vb_fp;
        fp_c->struct_gen = snap_sg;
        fp_c->track_slot = (int16_t)k;
        fp_c->svb_slot   = -1;
        if (cache) *cache = *fp_c;
        return 0;
    }

    if (svb_idx >= 0) {
        d3d_static_vb_t *svb = &ctx->static_vbs[svb_idx];
        if (svb->size != snap_size || svb->is_ib != (uint8_t)want_ib) {
            svb_evict_slot(ctx, svb_idx);
            svb_idx = -1;
        } else {
            if (svb->uploaded_gen != snap_gen) {
                uint32_t lo = 0u, hi = snap_size;
                if (snap_dirty_hi > snap_dirty_lo && snap_dirty_hi <= snap_size) {
                    lo = snap_dirty_lo;
                    hi = snap_dirty_hi;
                }
                /* [Wave C P0-1] GPU-ordered in-place update via ring staging + RESOURCE_COPY_REGION! */
                ctx_stage_update_static_buf(ctx, svb->res_id, lo, raw_vb_base + lo, hi - lo);
                svb->uploaded_gen = snap_gen;
                surf_lock();
                k = ht_vb_fp_find_locked(ctx->pid, vb_fp);
                if (k < 0 && vb_lcl) k = ht_vb_find_locked(ctx->pid, vb_lcl);
                if (k >= 0 && g_vb_tracks[k].gen == snap_gen) {
                    g_vb_tracks[k].dirty_lo = 0u;
                    g_vb_tracks[k].dirty_hi = 0u;
                }
                snap_sg = g_vb_struct_gen;
                surf_unlock();
                if (shm) shm->d3d_static_vb_uploads++;
            } else {
                if (shm) shm->d3d_static_vb_hits++;
            }
            svb->last_use_seq   = ++ctx->static_vb_seq;
            svb->last_use_frame = ctx->frame_seq;
            if (k >= 0) {
                fp_c->vb_fp      = vb_fp;
                fp_c->struct_gen = snap_sg;
                fp_c->track_slot = (int16_t)k;
                fp_c->svb_slot   = (int16_t)svb_idx;
                if (cache) *cache = *fp_c;
            }
            *out_res_id = svb->res_id;
            *out_size   = svb->size;
            if (out_uploaded_gen) *out_uploaded_gen = svb->uploaded_gen;
            return 1;
        }
    }

    if (snap_draw_cnt < 2u || !snap_cross_frame) return 0;

    while ((ctx->static_vb_free_top == 0 && ctx->static_vb_hi >= MAX_STATIC_VBS) ||
           ((want_ib ? ctx->static_ib_bytes : ctx->static_vb_bytes) + snap_size > cap)) {
        int victim = -1, any_victim = -1;
        uint32_t min_seq = 0u, any_min_seq = 0u;
        int hi = ctx->static_vb_hi;
        for (k = 0; k < hi; k++) {
            if (!ctx->static_vbs[k].used) continue;
            if ((uint32_t)(ctx->frame_seq - ctx->static_vbs[k].last_use_frame) <= 4u) continue;
            if (ctx->static_vbs[k].is_ib == (uint8_t)want_ib) {
                if (victim < 0 || (int32_t)(ctx->static_vbs[k].last_use_seq - min_seq) < 0) {
                    min_seq = ctx->static_vbs[k].last_use_seq;
                    victim  = k;
                }
            }
            if (any_victim < 0 || (int32_t)(ctx->static_vbs[k].last_use_seq - any_min_seq) < 0) {
                any_min_seq = ctx->static_vbs[k].last_use_seq;
                any_victim  = k;
            }
        }
        if (victim < 0) {
            if (ctx->static_vb_free_top == 0 && ctx->static_vb_hi >= MAX_STATIC_VBS) victim = any_victim;
            else return 0;
        }
        if (victim < 0) return 0;
        svb_evict_slot(ctx, victim);
    }

    if (ctx->static_vb_free_top > 0) {
        free_slot = (int)ctx->static_vb_free[--ctx->static_vb_free_top];
    } else if (ctx->static_vb_hi < MAX_STATIC_VBS) {
        free_slot = ctx->static_vb_hi++;
    } else {
        return 0;
    }

    if (!gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                           want_ib ? VIRGL_BIND_INDEX_BUFFER : VIRGL_BIND_VERTEX_BUFFER,
                           snap_size, 1u, 0u, 0u, &rinfo)) {
        if (ctx->zombie_n == 0u ||
            (ctx_drain_zombies(ctx, 1),
             !gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                                want_ib ? VIRGL_BIND_INDEX_BUFFER : VIRGL_BIND_VERTEX_BUFFER,
                                snap_size, 1u, 0u, 0u, &rinfo))) {
            if (ctx->static_vb_free_top < MAX_STATIC_VBS) {
                ctx->static_vb_free[ctx->static_vb_free_top++] = (uint16_t)free_slot;
            }
            return 0;
        }
    }
    /* Brand-new GPU resource has never been drawn yet: direct chunked inline upload is 100% race-free! */
    cb_inline_write_buf_chunked(ctx, rinfo.res_id, 0u, raw_vb_base, snap_size);
    ctx->static_vbs[free_slot].used           = 1;
    ctx->static_vbs[free_slot].is_ib          = (uint8_t)want_ib;
    ctx->static_vbs[free_slot].vb_fp          = vb_fp;
    ctx->static_vbs[free_slot].res_id         = rinfo.res_id;
    ctx->static_vbs[free_slot].size           = snap_size;
    ctx->static_vbs[free_slot].uploaded_gen   = snap_gen;
    ctx->static_vbs[free_slot].last_use_seq   = ++ctx->static_vb_seq;
    ctx->static_vbs[free_slot].last_use_frame = ctx->frame_seq;
    svb_ht_insert(ctx, free_slot);
    if (want_ib) ctx->static_ib_bytes += snap_size;
    else         ctx->static_vb_bytes += snap_size;

    surf_lock();
    k = ht_vb_fp_find_locked(ctx->pid, vb_fp);
    if (k < 0 && vb_lcl) k = ht_vb_find_locked(ctx->pid, vb_lcl);
    if (k >= 0) {
        g_vb_tracks[k].promoted = 1;
        if (g_vb_tracks[k].gen == snap_gen) {
            g_vb_tracks[k].dirty_lo = 0u;
            g_vb_tracks[k].dirty_hi = 0u;
        }
    }
    snap_sg = g_vb_struct_gen;
    surf_unlock();

    if (k >= 0) {
        fp_c->vb_fp      = vb_fp;
        fp_c->struct_gen = snap_sg;
        fp_c->track_slot = (int16_t)k;
        fp_c->svb_slot   = (int16_t)free_slot;
        if (cache) *cache = *fp_c;
    }
    if (shm) shm->d3d_static_vb_uploads++;
    *out_res_id = rinfo.res_id;
    *out_size   = snap_size;
    if (out_uploaded_gen) *out_uploaded_gen = snap_gen;
    return 1;
}

static inline int ctx_try_get_static_buf_by_fp(d3d_ctx_t *ctx, uint32_t vb_fp,
                                               LPDDRAWI_DDRAWSURFACE_LCL vb_lcl,
                                               const uint8_t *raw_vb_base, int want_ib,
                                               uint32_t *out_res_id, uint32_t *out_size,
                                               uint32_t *out_track_gen) {
    return ctx_try_get_static_buf_by_fp_cached(ctx, vb_fp, vb_lcl, raw_vb_base, want_ib,
                                               want_ib ? &ctx->ib_vb_cache : NULL,
                                               out_res_id, out_size, out_track_gen, NULL);
}

static inline int ctx_try_get_static_vb_by_fp(d3d_ctx_t *ctx, uint32_t vb_fp,
                                              LPDDRAWI_DDRAWSURFACE_LCL vb_lcl,
                                              const uint8_t *raw_vb_base,
                                              uint32_t *out_res_id, uint32_t *out_size,
                                              uint32_t *out_track_gen) {
    return ctx_try_get_static_buf_by_fp_cached(ctx, vb_fp, vb_lcl, raw_vb_base, 0,
                                               &ctx->stream_vb_cache[0],
                                               out_res_id, out_size, out_track_gen, NULL);
}

static inline int ctx_try_get_static_vb(d3d_ctx_t *ctx, LPDDRAWI_DDRAWSURFACE_LCL vb_lcl,
                                        const uint8_t *raw_vb_base,
                                        uint32_t *out_res_id, uint32_t *out_size,
                                        uint32_t *out_track_gen) {
    return ctx_try_get_static_buf_by_fp_cached(ctx, (uint32_t)(uintptr_t)raw_vb_base,
                                               vb_lcl, raw_vb_base, 0,
                                               &ctx->stream_vb_cache[0],
                                               out_res_id, out_size, out_track_gen, NULL);
}

typedef struct {
    const uint8_t      *vbase;
    uint32_t            vb_fp;
    uint32_t            track_gen;
    uint32_t            vtx_size;
    uint32_t            vcount_hint; /* safe upper bound for multi-draw VB promotion */
    DWORD               fvf;
    const fvf_layout_t *layout;      /* Points to &ctx->last_fvf_layout (0 B copy/draw!) */
    uint32_t            vb_res_id;
    int                 is_static;
    uint32_t            static_vb_size;
    int                 uploaded;
    int                 misses;
    uint32_t            u_first;
    uint32_t            u_last;
    uint32_t            u_vb_off;
    uint32_t            u_gen;
} dp2_vb_state_t;

static int dp2_ensure_vb(d3d_ctx_t *ctx, dp2_vb_state_t *vbs, uint32_t req_first, uint32_t req_last) {
    uint32_t u_first, u_last, u_cnt, vbytes, vb_off, cur_vb;
    const uint8_t *src;
    if (!vbs->vbase || !vbs->vtx_size || !ctx_has_fb_target(ctx) || req_last < req_first) return 0;

    if (vbs->is_static) {
        if ((uint64_t)vbs->u_vb_off + ((uint64_t)req_last + 1u) * (uint64_t)vbs->vtx_size <=
            (uint64_t)vbs->static_vb_size) {
            return 1;
        }
        /* Out-of-bounds fallback to streaming dynamic VB */
        vbs->is_static = 0;
        vbs->vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
        vbs->uploaded  = 0;
    }

    cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
    if (!cur_vb) return 0;

    if (vbs->uploaded && vbs->u_gen == ctx->vb_gen &&
        req_first >= vbs->u_first && req_last <= vbs->u_last) {
        return 1;
    }

    /* [Wave C] Cross-draw dynamic VB reuse cache (0 uploads when same fp+gen+stride range already in ring!) */
    if (vbs->vb_fp != 0u && vbs->track_gen != 0u && ctx->dyn_vb_cache[0].valid &&
        ctx->dyn_vb_cache[0].buf_idx == ctx->vb_buf_idx &&
        ctx->dyn_vb_cache[0].fp == vbs->vb_fp &&
        ctx->dyn_vb_cache[0].gen == vbs->track_gen &&
        ctx->dyn_vb_cache[0].stride == vbs->vtx_size) {
        uint32_t blo = req_first * vbs->vtx_size;
        uint32_t bhi = (req_last + 1u) * vbs->vtx_size;
        if (blo >= ctx->dyn_vb_cache[0].lo && bhi <= ctx->dyn_vb_cache[0].hi &&
            ((blo - ctx->dyn_vb_cache[0].lo) % vbs->vtx_size) == 0u) {
            vbs->vb_res_id = cur_vb;
            vbs->uploaded  = 1;
            vbs->u_first   = req_first;
            vbs->u_last    = req_last;
            vbs->u_vb_off  = ctx->dyn_vb_cache[0].ring_off + (blo - ctx->dyn_vb_cache[0].lo);
            vbs->u_gen     = ctx->vb_gen;
            return 1;
        }
    }

    if (vbs->misses >= 1 && vbs->vcount_hint > 0 && req_last < vbs->vcount_hint &&
        vbs->vcount_hint <= 131072u / vbs->vtx_size) {
        u_first = 0u;
        u_last  = vbs->vcount_hint - 1u;
    } else {
        u_first = req_first;
        u_last  = req_last;
    }

    u_cnt  = u_last - u_first + 1u;
    vbytes = u_cnt * vbs->vtx_size;
    if (vbytes > DYN_VB_BYTES) return 0;

    /* [Wave C] Stride-aligned ring VB allocation so SET_VERTEX_BUFFERS uses offset=0 + start/index_bias! */
    vb_off = align_up_stride(ctx->vb_cursor, vbs->vtx_size);
    if (vb_off + vbytes > DYN_VB_BYTES) {
        gpu_drain_and_reset_vb(ctx);
        cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
        vb_off = 0u;
    }

    src = vbs->vbase + u_first * vbs->vtx_size;
    ctx_dyn_vb_write(ctx, vb_off, src, vbytes);

    if (vbs->vb_fp != 0u && vbs->track_gen != 0u) {
        ctx->dyn_vb_cache[0].fp       = vbs->vb_fp;
        ctx->dyn_vb_cache[0].gen      = vbs->track_gen;
        ctx->dyn_vb_cache[0].lo       = u_first * vbs->vtx_size;
        ctx->dyn_vb_cache[0].hi       = (u_last + 1u) * vbs->vtx_size;
        ctx->dyn_vb_cache[0].ring_off = vb_off;
        ctx->dyn_vb_cache[0].stride   = vbs->vtx_size;
        ctx->dyn_vb_cache[0].buf_idx  = ctx->vb_buf_idx;
        ctx->dyn_vb_cache[0].valid    = 1u;
        ctx->dyn_vb_cache_any         = 1u;
    }

    vbs->vb_res_id = cur_vb;
    vbs->uploaded  = 1;
    vbs->misses++;
    vbs->u_first   = u_first;
    vbs->u_last    = u_last;
    vbs->u_vb_off  = vb_off;
    vbs->u_gen     = ctx->vb_gen;
    return 1;
}

/* ============================================================================
 * [DX8 Ph2-4] Vertex Shader (D3DVSD + vs_1_1) & Pixel Shader (ps_1_1..1_4) Pool
 *             O(1) open-addressed power-of-2 hash tables (1024 VS / 2048 PS)
 * ============================================================================ */
static inline uint32_t dx8_hdl_hash(DWORD h) {
    uint32_t x = (uint32_t)h;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    return x;
}

static void dx8_vs_ht_insert(d3d_ctx_t *ctx, uint32_t slot_idx) {
    uint32_t b = dx8_hdl_hash(ctx->vs_objs[slot_idx].handle) & VS8_HT_MASK;
    while (ctx->vs_ht[b] != 0u) {
        if ((uint32_t)ctx->vs_ht[b] - 1u == slot_idx) return;
        b = (b + 1u) & VS8_HT_MASK;
    }
    ctx->vs_ht[b] = (uint16_t)(slot_idx + 1u);
}

static void dx8_vs_ht_remove(d3d_ctx_t *ctx, uint32_t slot_idx, DWORD handle) {
    uint32_t b = dx8_hdl_hash(handle) & VS8_HT_MASK;
    uint32_t bi, bj;
    while (ctx->vs_ht[b] != 0u) {
        if ((uint32_t)ctx->vs_ht[b] - 1u == slot_idx) break;
        b = (b + 1u) & VS8_HT_MASK;
    }
    if (ctx->vs_ht[b] == 0u) return;
    bi = b; bj = b;
    for (;;) {
        uint32_t r;
        bj = (bj + 1u) & VS8_HT_MASK;
        if (ctx->vs_ht[bj] == 0u) { ctx->vs_ht[bi] = 0u; break; }
        r = dx8_hdl_hash(ctx->vs_objs[(uint32_t)ctx->vs_ht[bj] - 1u].handle) & VS8_HT_MASK;
        if (((bi - r) & VS8_HT_MASK) < ((bj - r) & VS8_HT_MASK)) {
            ctx->vs_ht[bi] = ctx->vs_ht[bj];
            bi = bj;
        }
    }
}

static dx8_vs_t *dx8_vs_find(d3d_ctx_t *ctx, DWORD handle) {
    uint32_t b;
    if (!ctx || !ctx->vs_objs || !handle) return NULL;
    b = dx8_hdl_hash(handle) & VS8_HT_MASK;
    while (ctx->vs_ht[b] != 0u) {
        dx8_vs_t *s = &ctx->vs_objs[(uint32_t)ctx->vs_ht[b] - 1u];
        if (s->used && s->handle == handle) return s;
        b = (b + 1u) & VS8_HT_MASK;
    }
    return NULL;
}

static void dx8_vs_release_slot(d3d_ctx_t *ctx, dx8_vs_t *slot, int emit_cb) {
    DWORD old_hdl;
    uint32_t slot_idx;
    if (!slot || !slot->used) return;
    old_hdl  = slot->handle;
    slot_idx = (uint32_t)(slot - ctx->vs_objs);
    if (ctx->cur_vs_obj == slot || ctx->last_draw_prog_vs == slot ||
        ctx->last_draw_decl_hdl == old_hdl) {
        ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE |
                      CTX_DIRTY_RS | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
    }
    if (ctx->cur_vs_obj == slot) ctx->cur_vs_obj = NULL;
    if (ctx->last_draw_prog_vs == slot) ctx->last_draw_prog_vs = NULL;
    if (ctx->last_draw_decl_hdl == old_hdl) ctx->last_draw_decl_hdl = 0u;
    if (ctx->last_vs8_def_obj == slot) ctx->last_vs8_def_obj = NULL;
    if (slot->def_consts) {
        VirtualFree(slot->def_consts, 0, MEM_RELEASE);
        slot->def_consts = NULL;
    }
    if (slot->ve_handle) {
        if (ctx->bound_ve == slot->ve_handle) ctx->bound_ve = 0u;
        if (emit_cb) cb_destroy_object(ctx, VIRGL_OBJECT_VERTEX_ELEMENTS, slot->ve_handle);
        slot->ve_handle = 0u;
    }
    if (slot->virgl_vs_handle) {
        if (ctx->bound_vs == slot->virgl_vs_handle) ctx->bound_vs = 0u;
        if (emit_cb) cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, slot->virgl_vs_handle);
        slot->virgl_vs_handle = 0u;
    }
    if (old_hdl && slot_idx < MAX_DX8_VS) {
        dx8_vs_ht_remove(ctx, slot_idx, old_hdl);
        ctx->vs_alloc_hint = slot_idx;
    }
    slot->used   = 0;
    slot->handle = 0u;
}

static void dx8_vs_delete(d3d_ctx_t *ctx, DWORD handle) {
    dx8_vs_t *s = dx8_vs_find(ctx, handle);
    if (ctx->cur_vs_hdl == handle) {
        ctx->cur_vs_hdl = 0u;
        ctx->cur_vs_obj = NULL;
        ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE |
                      CTX_DIRTY_RS | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
    }
    if (s) dx8_vs_release_slot(ctx, s, 1);
}

static void dx8_apply_vs_decl_consts(d3d_ctx_t *ctx, DWORD handle) {
    dx8_vs_t *vs;
    uint32_t r;
    if (!ctx || !(handle & 1u)) return;
    vs = (ctx->cur_vs_hdl == handle && ctx->cur_vs_obj) ? ctx->cur_vs_obj : dx8_vs_find(ctx, handle);
    if (!vs || vs->decl.num_const_defs == 0u) return;
    for (r = 0u; r < VS8_MAX_CONSTS; r++) {
        if (vs->decl_consts.const_mask[r >> 5] & (1u << (r & 31u))) {
            if (!d3d_memeq4_dw(ctx->vs8_consts[r], vs->decl_consts.const_vals[r])) {
                d3d_copy16(ctx->vs8_consts[r], vs->decl_consts.const_vals[r]);
                ctx->vs8_consts_dirty = 1;
                if (r < (uint32_t)ctx->vs8_dirty_min) ctx->vs8_dirty_min = (uint16_t)r;
                if (ctx->dx9) {
                    d3d_copy16(ctx->dx9->vs_constf[r], vs->decl_consts.const_vals[r]);
                    ctx->dx9->vs_constf_dirty = 1u;
                    if (r < (uint32_t)ctx->dx9->vs_constf_dirty_min) ctx->dx9->vs_constf_dirty_min = (uint16_t)r;
                }
                ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
            }
        }
    }
}

static __attribute__((noinline)) HRESULT dx8_vs_create(d3d_ctx_t *ctx, DWORD handle,
                                                       const uint32_t *decl_toks, uint32_t decl_dwords,
                                                       const uint32_t *code_toks, uint32_t code_dwords) {
    dx8_vs_t *slot = NULL;
    uint32_t i, h_ve;
    if (!ctx || !handle || !decl_toks || decl_dwords == 0u) return DDERR_INVALIDPARAMS;
    if (!ctx->vs_objs) {
        ctx->vs_objs = (dx8_vs_t *)VirtualAlloc(NULL, sizeof(dx8_vs_t) * MAX_DX8_VS,
                                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ctx->vs_objs) return DDERR_OUTOFMEMORY;
        d3d_zero(ctx->vs_objs, sizeof(dx8_vs_t) * MAX_DX8_VS);
    }
    slot = dx8_vs_find(ctx, handle);
    if (slot) {
        dx8_vs_release_slot(ctx, slot, 1);
    } else {
        uint32_t start = ctx->vs_alloc_hint % MAX_DX8_VS;
        for (i = 0u; i < MAX_DX8_VS; i++) {
            uint32_t idx = (start + i) % MAX_DX8_VS;
            if (!ctx->vs_objs[idx].used) {
                slot = &ctx->vs_objs[idx];
                ctx->vs_alloc_hint = (idx + 1u) % MAX_DX8_VS;
                break;
            }
        }
        if (!slot) {
            d3d_dbg_event("DX8_VS_POOL_FULL", handle, 0u, 0u);
            return DDERR_OUTOFMEMORY;
        }
    }
    d3d_zero(slot, sizeof(*slot));
    if (!viogpu_vs8_parse_decl(decl_toks, decl_dwords, &slot->decl, &slot->decl_consts)) {
        d3d_dbg_event("DX8_VS_DECL_FAIL", handle, decl_dwords, 0u);
        return DDERR_INVALIDPARAMS;
    }

    if (code_toks && code_dwords > 0u) {
        if (!viogpu_vs8_compile(code_toks, code_dwords, &slot->decl, 0,
                                ctx->tgsi_scratch, (uint32_t)sizeof(ctx->tgsi_scratch), &slot->info)) {
            d3d_dbg_event("DX8_VS_COMP_FAIL", handle, code_dwords, code_toks[0]);
            return DDERR_INVALIDPARAMS;
        }
        if (slot->info.uses_addr && slot->info.has_def_consts) {
            vs8_decl_consts_t *dc = (vs8_decl_consts_t *)VirtualAlloc(
                NULL, sizeof(vs8_decl_consts_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!dc) return DDERR_OUTOFMEMORY;
            if (viogpu_vs8_extract_defs(code_toks, code_dwords, dc) > 0u) {
                slot->def_consts = dc;
            } else {
                VirtualFree(dc, 0, MEM_RELEASE);
            }
        }
        slot->has_code        = 1;
        slot->virgl_vs_handle = ctx->next_handle++;
        cb_create_shader(ctx, slot->virgl_vs_handle, PIPE_SHADER_VERTEX, ctx->tgsi_scratch);
    } else {
        if (!viogpu_vs8_validate_ff_decl(&slot->decl)) {
            d3d_dbg_event("DX8_VS_FFDECL_FAIL", handle, decl_dwords, 0u);
            return DDERR_INVALIDPARAMS;
        }
        slot->has_code = 0;
        build_ff_layout_from_decl(&slot->decl, &slot->ff_layout);
    }

    /* Build VirGL VIRGL_OBJECT_VERTEX_ELEMENTS directly from parsed multi-stream decl */
    {
        uint32_t ne = slot->decl.num_elems ? slot->decl.num_elems : 1u;
        h_ve = ctx->next_handle++;
        cb_ensure(ctx, 2u + ne * 4u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u + ne * 4u));
        cb_push(ctx, h_ve);
        if (slot->decl.num_elems > 0u) {
            for (i = 0u; i < slot->decl.num_elems; i++) {
                cb_push(ctx, (uint32_t)slot->decl.elem_offset[i]);
                cb_push(ctx, 0u);
                cb_push(ctx, (uint32_t)slot->decl.elem_stream[i]);
                cb_push(ctx, slot->decl.elem_pipe_fmt[i]);
            }
        } else {
            cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, PIPE_FORMAT_R32G32B32_FLOAT);
        }
        slot->ve_handle = h_ve;
    }
    slot->used   = 1;
    slot->handle = handle;
    dx8_vs_ht_insert(ctx, (uint32_t)(slot - ctx->vs_objs));
    if (ctx->cur_vs_hdl == handle) {
        ctx->cur_vs_obj = slot;
        ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE;
    }
    return D3D_OK;
}

static void dx8_ps_ht_insert(d3d_ctx_t *ctx, uint32_t slot_idx) {
    uint32_t b = dx8_hdl_hash(ctx->ps_objs[slot_idx].handle) & PS8_HT_MASK;
    while (ctx->ps_ht[b] != 0u) {
        if ((uint32_t)ctx->ps_ht[b] - 1u == slot_idx) return;
        b = (b + 1u) & PS8_HT_MASK;
    }
    ctx->ps_ht[b] = (uint16_t)(slot_idx + 1u);
}

static void dx8_ps_ht_remove(d3d_ctx_t *ctx, uint32_t slot_idx, DWORD handle) {
    uint32_t b = dx8_hdl_hash(handle) & PS8_HT_MASK;
    uint32_t bi, bj;
    while (ctx->ps_ht[b] != 0u) {
        if ((uint32_t)ctx->ps_ht[b] - 1u == slot_idx) break;
        b = (b + 1u) & PS8_HT_MASK;
    }
    if (ctx->ps_ht[b] == 0u) return;
    bi = b; bj = b;
    for (;;) {
        uint32_t r;
        bj = (bj + 1u) & PS8_HT_MASK;
        if (ctx->ps_ht[bj] == 0u) { ctx->ps_ht[bi] = 0u; break; }
        r = dx8_hdl_hash(ctx->ps_objs[(uint32_t)ctx->ps_ht[bj] - 1u].handle) & PS8_HT_MASK;
        if (((bi - r) & PS8_HT_MASK) < ((bj - r) & PS8_HT_MASK)) {
            ctx->ps_ht[bi] = ctx->ps_ht[bj];
            bi = bj;
        }
    }
}

static dx8_ps_t *dx8_ps_find(d3d_ctx_t *ctx, DWORD handle) {
    uint32_t b;
    if (!ctx || !ctx->ps_objs || !handle) return NULL;
    b = dx8_hdl_hash(handle) & PS8_HT_MASK;
    while (ctx->ps_ht[b] != 0u) {
        dx8_ps_t *s = &ctx->ps_objs[(uint32_t)ctx->ps_ht[b] - 1u];
        if (s->used && s->handle == handle) return s;
        b = (b + 1u) & PS8_HT_MASK;
    }
    return NULL;
}

static void dx8_ps_release_slot(d3d_ctx_t *ctx, dx8_ps_t *slot, int emit_cb) {
    uint32_t v, slot_idx;
    DWORD old_hdl;
    if (!slot || !slot->used) return;
    old_hdl  = slot->handle;
    slot_idx = (uint32_t)(slot - ctx->ps_objs);
    if (ctx->cur_ps_obj == slot || ctx->last_draw_prog_ps == slot) {
        ctx->dirty |= CTX_DIRTY_PS_PROG | CTX_DIRTY_FFP_FS | CTX_DIRTY_FFP_VS |
                      CTX_DIRTY_TEX | CTX_DIRTY_SAMP;
    }
    if (ctx->cur_ps_obj == slot) ctx->cur_ps_obj = NULL;
    if (ctx->last_draw_prog_ps == slot) ctx->last_draw_prog_ps = NULL;
    for (v = 0u; v < MAX_DX8_PS_VARS; v++) {
        if (slot->vars[v].used && slot->vars[v].virgl_ps_handle) {
            if (ctx->bound_fs == slot->vars[v].virgl_ps_handle) ctx->bound_fs = 0u;
            if (emit_cb) cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, slot->vars[v].virgl_ps_handle);
            slot->vars[v].virgl_ps_handle = 0u;
            slot->vars[v].used = 0;
        }
    }
    if (slot->code) {
        VirtualFree(slot->code, 0, MEM_RELEASE);
        slot->code = NULL;
    }
    if (slot->def_consts9) {
        VirtualFree(slot->def_consts9, 0, MEM_RELEASE);
        slot->def_consts9 = NULL;
    }
    if (old_hdl && slot_idx < MAX_DX8_PS) {
        dx8_ps_ht_remove(ctx, slot_idx, old_hdl);
        ctx->ps_alloc_hint = slot_idx;
    }
    slot->code_dwords = 0u;
    slot->used        = 0;
    slot->handle      = 0u;
}

static void dx8_ps_delete(d3d_ctx_t *ctx, DWORD handle) {
    dx8_ps_t *s = dx8_ps_find(ctx, handle);
    if (ctx->cur_ps_hdl == handle) {
        ctx->cur_ps_hdl = 0u;
        ctx->cur_ps_obj = NULL;
        ctx->dirty |= CTX_DIRTY_PS_PROG | CTX_DIRTY_FFP_FS | CTX_DIRTY_FFP_VS |
                      CTX_DIRTY_TEX | CTX_DIRTY_SAMP;
    }
    if (s) dx8_ps_release_slot(ctx, s, 1);
}

static __attribute__((noinline)) HRESULT dx8_ps_create(d3d_ctx_t *ctx, DWORD handle,
                                                       const uint32_t *code_toks, uint32_t code_dwords) {
    dx8_ps_t *slot = NULL;
    uint32_t i, ver = 0u;
    uint8_t tex_mask = 0u, bump_mask = 0u;
    int is_sm2 = 0;
    ps9_info_t info9;
    uint32_t *copy;
    if (!ctx || !handle || !code_toks || code_dwords == 0u || code_dwords > 16384u) {
        return DDERR_INVALIDPARAMS;
    }
    if (ctx->dx9 && (code_toks[0] == MY_D3DPS_VERSION(2u, 0u) ||
                     code_toks[0] == MY_D3DPS_VERSION(2u, 1u) ||
                     code_toks[0] == MY_D3DPS_VERSION(3u, 0u))) {
        int rc = viogpu_ps9_prescan(code_toks, code_dwords, 1, &info9, NULL);
        if (rc != PS9_OK) {
            d3d_dbg_event("DX9_PS2_PRESCAN_FAIL", handle, (uint32_t)rc, code_toks[0]);
            return (rc == PS9_ERR_UNSUPPORTED) ? DDERR_UNSUPPORTED : DDERR_INVALIDPARAMS;
        }
        is_sm2   = 1;
        ver      = info9.version;
        tex_mask = (uint8_t)(info9.samp_used_mask & 0xFFu);
    } else if (code_dwords > 4096u || !viogpu_ps8_prescan(code_toks, code_dwords, &ver, &tex_mask, &bump_mask)) {
        d3d_dbg_event("DX8_PS_PRESCAN_FAIL", handle, code_dwords, code_toks[0]);
        return DDERR_INVALIDPARAMS;
    }
    if (!ctx->ps_objs) {
        ctx->ps_objs = (dx8_ps_t *)VirtualAlloc(NULL, sizeof(dx8_ps_t) * MAX_DX8_PS,
                                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!ctx->ps_objs) return DDERR_OUTOFMEMORY;
        d3d_zero(ctx->ps_objs, sizeof(dx8_ps_t) * MAX_DX8_PS);
    }
    slot = dx8_ps_find(ctx, handle);
    if (slot) {
        dx8_ps_release_slot(ctx, slot, 1);
    } else {
        uint32_t start = ctx->ps_alloc_hint % MAX_DX8_PS;
        for (i = 0u; i < MAX_DX8_PS; i++) {
            uint32_t idx = (start + i) % MAX_DX8_PS;
            if (!ctx->ps_objs[idx].used) {
                slot = &ctx->ps_objs[idx];
                ctx->ps_alloc_hint = (idx + 1u) % MAX_DX8_PS;
                break;
            }
        }
        if (!slot) {
            d3d_dbg_event("DX8_PS_POOL_FULL", handle, 0u, 0u);
            return DDERR_OUTOFMEMORY;
        }
    }
    copy = (uint32_t *)VirtualAlloc(NULL, code_dwords * 4u, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!copy) return DDERR_OUTOFMEMORY;
    d3d_memcpy(copy, code_toks, code_dwords * 4u);
    d3d_zero(slot, sizeof(*slot));
    slot->used             = 1;
    slot->handle           = handle;
    slot->code             = copy;
    slot->code_dwords      = code_dwords;
    slot->version          = ver;
    slot->tex_used_mask    = tex_mask;
    slot->uses_bump_mask   = bump_mask;
    slot->is_sm2           = (uint8_t)is_sm2;
    slot->tex_used_mask_16 = is_sm2 ? info9.samp_used_mask : (uint16_t)tex_mask;
    if (is_sm2) slot->info9 = info9;
    dx8_ps_ht_insert(ctx, (uint32_t)(slot - ctx->ps_objs));
    if (ctx->cur_ps_hdl == handle) {
        ctx->cur_ps_obj = slot;
        ctx->dirty |= CTX_DIRTY_PS_PROG | CTX_DIRTY_FFP_FS;
    }
    return D3D_OK;
}

static inline float clamp_ps8_const(float v) {
    if (v >= -1.0f && v <= 1.0f) return v;
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return 0.0f;
}

static void bind_ps_fallback_fs(d3d_ctx_t *ctx) {
    if (!ctx->ps_fallback_fs) {
        ctx->ps_fallback_fs = ctx->next_handle++;
        cb_create_shader(ctx, ctx->ps_fallback_fs, PIPE_SHADER_FRAGMENT,
                         "FRAG\n"
                         "DCL OUT[0], COLOR\n"
                         "IMM[0] FLT32 { 0.0, 0.0, 0.0, 1.0 }\n"
                         "MOV OUT[0], IMM[0]\n"
                         "END\n");
    }
    if (ctx->bound_fs != ctx->ps_fallback_fs) {
        cb_ensure(ctx, 3u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(ctx, ctx->ps_fallback_fs);
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        ctx->bound_fs = ctx->ps_fallback_fs;
    }
}

/* [Wave 2] Zero-copy 256-byte-aligned UBO ring streaming for DX8 vs_1_0 / vs_1_1 CONST[1][0..max_c-1]:
 * Shrinks per-draw cb[] command footprint from 391 DW (1,564 B) SET_CONSTANT_BUFFER to 6 DW SET_UNIFORM_BUFFER! */
static void sync_dx8_vs_ubo_consts(d3d_ctx_t *ctx, dx8_vs_t *vs) {
    uint32_t max_c = (uint32_t)vs->info.max_const_used;
    uint32_t need_bytes;
    int cur_has_defs, dirty_in_range;
    if (max_c == 0u) return;
    if (max_c > VS8_MAX_CONSTS) max_c = VS8_MAX_CONSTS;
    need_bytes     = max_c * 16u;
    cur_has_defs   = (vs->def_consts != NULL) ? 1 : 0;
    dirty_in_range = (ctx->vs8_consts_dirty && (uint32_t)ctx->vs8_dirty_min < max_c) ? 1 : 0;

    if (dirty_in_range || !ctx->bound_ubo_res ||
        ctx->bound_ubo_owner != 2u ||
        need_bytes > ctx->bound_ubo_len ||
        (cur_has_defs && ctx->last_vs8_def_obj != vs) ||
        (!cur_has_defs && ctx->last_vs8_had_defs)) {
        uint8_t idx = ctx->ubo_buf_idx;
        uint32_t cur_ubo = ctx->ubo_res_id[idx];
        uint32_t ubo_off;
        uint32_t *p;
        if (!cur_ubo) return;
        ubo_off = (ctx->ubo_cursor + 255u) & ~255u;
        if (ubo_off + need_bytes > DYN_UBO_BYTES) {
            gpu_drain_and_reset_ubo(ctx);
            idx     = ctx->ubo_buf_idx;
            cur_ubo = ctx->ubo_res_id[idx];
            ubo_off = 0u;
        }
        if (__builtin_expect(ctx->ubo_backing[idx] != NULL, 1)) {
            uint8_t *dst = ctx->ubo_backing[idx] + ubo_off;
            d3d_memcpy(dst, ctx->vs8_consts, need_bytes);
            if (vs->def_consts) {
                uint32_t r;
                for (r = 0u; r < max_c; r++) {
                    if (vs->def_consts->const_mask[r >> 5] & (1u << (r & 31u))) {
                        d3d_copy16(dst + r * 16u, vs->def_consts->const_vals[r]);
                    }
                }
            }
            ctx->ubo_cursor = ubo_off + need_bytes;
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
            d3d_memcpy(dst, ctx->vs8_consts, need_bytes);
            if (vs->def_consts) {
                uint32_t r;
                for (r = 0u; r < max_c; r++) {
                    if (vs->def_consts->const_mask[r >> 5] & (1u << (r & 31u))) {
                        d3d_copy16(dst + r * 16u, vs->def_consts->const_vals[r]);
                    }
                }
            }
            ctx->ubo_cursor = ubo_off + need_bytes;
            ctx->ubo_slot_epoch[idx] = ctx->pres_epoch;
        }
        p = cb_alloc(ctx, 6u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_UNIFORM_BUFFER, 0u, 5u);
        p[1] = PIPE_SHADER_VERTEX;
        p[2] = 1u;
        p[3] = ubo_off;
        p[4] = need_bytes;
        p[5] = cur_ubo;
        ctx->bound_ubo_res     = cur_ubo;
        ctx->bound_ubo_off     = ubo_off;
        ctx->bound_ubo_len     = need_bytes;
        ctx->bound_ubo_owner   = 2u;
        ctx->vs8_consts_dirty  = 0;
        ctx->vs8_dirty_min     = 0xFFFFu;
        ctx->last_vs8_had_defs = (uint8_t)cur_has_defs;
        ctx->last_vs8_def_obj  = cur_has_defs ? vs : NULL;
    }
}

static inline int ctx_clip_planes_active(const d3d_ctx_t *ctx) {
    return (ctx->rs[D3DRENDERSTATE_CLIPPING] &&
            (ctx->rs[D3DRENDERSTATE_CLIPPLANEENABLE] & 0x3Fu)) ? 1 : 0;
}

static __attribute__((noinline)) void bind_dx8_prog_vs(d3d_ctx_t *ctx, dx8_vs_t *vs,
                             int is_pt_draw,
                             uint32_t *out_fs_fog_mode, uint32_t *out_fs_fog_use_z) {
    uint32_t vw = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
    uint32_t vh = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
    uint32_t pmin_u, pmax_u, vs_h = vs->virgl_vs_handle;
    dx9_vsfunc_t *vs9_vf = (ctx->dx9 && ctx->dx9->cur_vsfunc_obj &&
                            vs == &ctx->dx9->cur_vsfunc_obj->vs8_bridge &&
                            ctx->dx9->cur_vsfunc_obj->is_vs9)
                           ? ctx->dx9->cur_vsfunc_obj : NULL;
    ctx_sync_viewport(ctx, 0);

    if (vs9_vf && vs9_vf->info9.vtf_samp_mask != 0u) {
        vs_h = viogpu_dx9_sync_vtf(ctx, vs9_vf);
    }
    if (vs->ve_handle && ctx->bound_ve != vs->ve_handle) {
        uint32_t *p = cb_alloc(ctx, 2u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u);
        p[1] = vs->ve_handle;
        ctx->bound_ve = vs->ve_handle;
    }
    if (vs_h && ctx->bound_vs != vs_h) {
        uint32_t *p = cb_alloc(ctx, 3u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u);
        p[1] = vs_h;
        p[2] = PIPE_SHADER_VERTEX;
        ctx->bound_vs = vs_h;
    }

    /* [Wave B] Upload user clip planes via VIRGL_CCMD_SET_CLIP_STATE when enabled under vs_1_1 */
    if (ctx->rs[D3DRENDERSTATE_CLIPPING] &&
        (ctx->rs[D3DRENDERSTATE_CLIPPLANEENABLE] & 0x3Fu) &&
        ctx->clip_state_dirty) {
        uint32_t *p = cb_alloc(ctx, 33u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_CLIP_STATE, 0u, 32u);
        d3d_memcpy(p + 1u, ctx->clip_planes, 24u * 4u);
        d3d_zero(p + 25u, 8u * 4u);
        ctx->clip_state_dirty = 0;
    }

    /* Resolve fog for fragment shader under programmable VS: Z-fog if ortho proj, else 1/|IN[pos].w| */
    {
        uint32_t fm = 0u, fuz = 0u;
        if (ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
            DWORD ftm = ctx->rs[D3DRENDERSTATE_FOGTABLEMODE];
            if (ftm == D3DFOG_LINEAR)    fm = 1u;
            else if (ftm == D3DFOG_EXP)  fm = 2u;
            else if (ftm == D3DFOG_EXP2) fm = 3u;
            if (fm != 0u) fuz = ctx_is_ortho_proj(ctx) ? 1u : 2u;
        }
        if (out_fs_fog_mode)  *out_fs_fog_mode  = fm;
        if (out_fs_fog_use_z) *out_fs_fog_use_z = fuz;
    }

    if (is_pt_draw) {
        DWORD r_pmin = ctx->rs[MY_D3DRS_POINTSIZE_MIN];
        DWORD r_pmax = ctx->rs[MY_D3DRS_POINTSIZE_MAX];
        if (!ctx->cached_pt_valid || ctx->cached_pt_pmin_rs != r_pmin || ctx->cached_pt_pmax_rs != r_pmax) {
            float pmin = u2f(r_pmin);
            float pmax = u2f(r_pmax);
            if (!(pmin >= 0.0f && pmin <= 64.0f)) pmin = (pmin > 64.0f) ? 64.0f : 0.0f;
            if (!(pmax >= 0.0f && pmax <= 64.0f)) pmax = (pmax > 64.0f) ? 64.0f : 0.0f;
            if (pmax < pmin) pmax = pmin;
            ctx->cached_pt_pmin_rs = r_pmin;
            ctx->cached_pt_pmax_rs = r_pmax;
            ctx->cached_pt_pmin_u  = f2u(pmin);
            ctx->cached_pt_pmax_u  = f2u(pmax);
            ctx->cached_pt_valid   = 1u;
        }
        pmin_u = ctx->cached_pt_pmin_u;
        pmax_u = ctx->cached_pt_pmax_u;
    } else {
        /* Non-point draws: never trigger PSIZE <= 0 clip-cull on triangles/lines! */
        pmin_u = f2u(1.0f);
        pmax_u = f2u(1.0f);
    }

    /* [DX9 SM 2.0/3.0] Route vs_2_0/2_x/3_0 constant sync through viogpu_dx9_sync_vs9_consts */
    if (ctx->dx9 && ctx->dx9->cur_vsfunc_obj &&
        vs == &ctx->dx9->cur_vsfunc_obj->vs8_bridge && ctx->dx9->cur_vsfunc_obj->is_vs9) {
        viogpu_dx9_sync_vs9_consts(ctx, ctx->dx9->cur_vsfunc_obj, 0, pmin_u, pmax_u);
        return;
    }

    /* CONST[0] = 1-vec4 aux uniform { +1.0f/vw, -1.0f/vh, pt_min, pt_max } (uploaded ONLY on VP/ptsize/mode change!) */
    if (ctx->vs_const_mode != 100 || ctx->vs_const_uploaded_n < 1u ||
        vw != ctx->last_vs8_vw || vh != ctx->last_vs8_vh ||
        pmin_u != ctx->last_vs8_pmin || pmax_u != ctx->last_vs8_pmax) {
        uint32_t *p = cb_alloc(ctx, 7u);
        p[0] = VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 6u);
        p[1] = PIPE_SHADER_VERTEX;
        p[2] = 0u;
        p[3] = f2u(ctx->vp_inv_w);
        p[4] = f2u(ctx->vp_neg_inv_h);
        p[5] = pmin_u;
        p[6] = pmax_u;
        ctx->vs_const_mode       = 100;
        ctx->vs_const_uploaded_n = 1u;
        ctx->last_vs8_vw         = vw;
        ctx->last_vs8_vh         = vh;
        ctx->last_vs8_pmin       = pmin_u;
        ctx->last_vs8_pmax       = pmax_u;
        ctx->last_vs8_aux_slot   = 0u;
    }

    /* CONST[1][0..max_c-1] = DX8 vs_1_1 constants streamed via 256B-aligned UBO ring */
    sync_dx8_vs_ubo_consts(ctx, vs);
}

static __attribute__((noinline)) void bind_dx8_prog_ps(d3d_ctx_t *ctx, dx8_ps_t *ps,
                                                       const uint32_t tex_kind[16],
                                                       uint16_t bump_signed_modes,
                                                       uint32_t fs_fog_mode, uint32_t fs_fog_use_z,
                                                       int is_pts, const dx9_vsfunc_t *active_vf) {
    uint8_t ttargets[PS8_MAX_STAGES];
    uint8_t ps_proj_mask = 0u;
    uint8_t used_mask = ps->tex_used_mask;
    int is_ps14 = (ps->version == MY_D3DPS_VERSION(1u, 4u)) ? 1 : 0;
    uint16_t masked_bump = 0u;
    uint32_t ps_fog_mode = PS8_FOG_NONE;
    uint32_t ps_fog_z = 0u;
    uint32_t s;
    uint64_t vkey = 0ULL;
    dx8_ps_var_t *var = NULL;
    int i;

    if (ps->is_sm2 && ctx->dx9) {
        if (!viogpu_dx9_bind_ps9(ctx, ps, tex_kind, fs_fog_mode, fs_fog_use_z, is_pts, active_vf)) {
            bind_ps_fallback_fs(ctx);
        }
        return;
    }

    for (s = 0u; s < PS8_MAX_STAGES; s++) {
        uint8_t tt = (used_mask & (1u << s))
                     ? ((tex_kind[s] == 2u) ? PS8_TEX_CUBE
                        : ((tex_kind[s] == 3u) ? PS8_TEX_3D : PS8_TEX_2D))
                     : PS8_TEX_2D;
        ttargets[s] = tt;
        vkey |= ((uint64_t)tt << (s * 2u));
        if (used_mask & (1u << s)) {
            if (ps->uses_bump_mask & (1u << s)) {
                masked_bump |= (uint16_t)(bump_signed_modes & (3u << (s * 2u)));
            }
            if (!is_ps14 && s < 4u && (ctx->tss[s][D3DTSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED)) {
                ps_proj_mask |= (uint8_t)(1u << s);
            }
        }
    }
    if (ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
        if (fs_fog_mode >= 1u && fs_fog_mode <= 3u) {
            ps_fog_mode = fs_fog_mode;
            ps_fog_z    = fs_fog_use_z & 3u;
        } else {
            ps_fog_mode = PS8_FOG_VERTEX;
        }
    }
    bump_signed_modes = masked_bump & 0x0FFFu;
    vkey |= ((uint64_t)(ps_fog_mode & 7u) << 12)
         |  ((uint64_t)(ps_fog_z & 3u) << 15)
         |  ((uint64_t)(ps_proj_mask & 0x0Fu) << 17)
         |  ((uint64_t)bump_signed_modes << 21);

    for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
        if (ps->vars[i].used && ps->vars[i].key == vkey) {
            ps->vars[i].last_frame = ctx->frame_seq;
            var = &ps->vars[i];
            break;
        }
    }
    if (!var) {
        ps8_info_t info;
        int rc = viogpu_ps8_compile(ps->code, ps->code_dwords, ttargets, ps_fog_mode, ps_fog_z,
                                    bump_signed_modes, ps_proj_mask,
                                    ctx->tgsi_scratch, (uint32_t)sizeof(ctx->tgsi_scratch), &info);
        if (rc != PS8_OK) {
            d3d_dbg_event("DX8_PS_COMP_FAIL", ps->handle, (uint32_t)rc, ps->code[0]);
            if (ps->code_dwords >= 4u) {
                d3d_dbg_event("DX8_PS_HDR1", ps->code[1], ps->code[2], ps->code[3]);
            }
            /* Cache failed variant as handle 0 with zeroed info and bind solid-black fallback FS */
            for (i = 0; i < (int)MAX_DX8_PS_VARS; i++) {
                if (!ps->vars[i].used) { var = &ps->vars[i]; break; }
            }
            if (var) {
                d3d_zero(var, sizeof(*var));
                var->used = 1;
                var->key  = vkey;
                var->virgl_ps_handle = 0u;
            }
            bind_ps_fallback_fs(ctx);
            return;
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
                    if (ev < 0 || age > best_age) {
                        ev = i;
                        best_age = age;
                    }
                }
            }
            if (ev < 0) ev = 0;
            if (ps->vars[ev].virgl_ps_handle) {
                cb_destroy_object(ctx, VIRGL_OBJECT_SHADER, ps->vars[ev].virgl_ps_handle);
            }
            var = &ps->vars[ev];
        }
        var->used            = 1;
        var->key             = vkey;
        var->last_frame      = ctx->frame_seq;
        var->info            = info;
        var->virgl_ps_handle = ctx->next_handle++;
        cb_create_shader(ctx, var->virgl_ps_handle, PIPE_SHADER_FRAGMENT, ctx->tgsi_scratch);
    }

    if (!var->virgl_ps_handle) {
        bind_ps_fallback_fs(ctx);
        return;
    }

    if (ctx->bound_fs != var->virgl_ps_handle) {
        cb_ensure(ctx, 3u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(ctx, var->virgl_ps_handle);
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        ctx->bound_fs = var->virgl_ps_handle;
    }

    {
        int has_bump       = (var->info.uses_bump_mask != 0u) ? 1 : 0;
        uint32_t fog_base  = var->info.fog_const_base ? (uint32_t)var->info.fog_const_base : (has_bump ? 20u : 8u);
        uint32_t need_n    = (uint32_t)var->info.num_consts_needed;
        int has_fog_consts = (need_n > fog_base) ? 1 : 0;
        int want_valid     = has_bump ? 3 : 2;
        int const_ok       = has_bump ? (ctx->fs_const_valid == 3)
                                      : (has_fog_consts ? (ctx->fs_const_valid == 2)
                                                        : (ctx->fs_const_valid == 2 || ctx->fs_const_valid == 3));
        DWORD fc           = ctx->rs[D3DRENDERSTATE_FOGCOLOR];

        if (need_n == 0u) {
            if (ctx->fs_const_valid < 2 || ctx->fs_const_valid == 4) {
                ctx->fs_const_valid      = 2;
                ctx->fs_const_uploaded_n = 0u;
            }
            ctx->last_ps8_need_n  = 0u;
            ctx->last_fs_has_bump = 0u;
            ctx->last_fs_has_fog  = 0u;
            return;
        }

        if (ctx->ps8_consts_dirty || !const_ok ||
            need_n > ctx->fs_const_uploaded_n ||
            (has_bump && ctx->fs_bump_dirty) ||
            (has_fog_consts && (ctx->fs_fog_dirty || fc != ctx->last_fog_color))) {
            uint32_t ndw  = need_n * 4u;
            uint32_t c8_n = (need_n < 8u) ? need_n : 8u;
            uint32_t c;
            cb_ensure(ctx, 3u + ndw);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + ndw));
            cb_push(ctx, PIPE_SHADER_FRAGMENT);
            cb_push(ctx, 0u);
            /* CONST[0..c8_n-1]: c0..c7 clamped to [-1, +1] (NaN -> 0) cached & blasted via d3d_memcpy! */
            if (ctx->ps8_consts_dirty) {
                for (c = 0u; c < 8u; c++) {
                    ctx->ps8_clamped_u[c * 4u + 0u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][0]));
                    ctx->ps8_clamped_u[c * 4u + 1u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][1]));
                    ctx->ps8_clamped_u[c * 4u + 2u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][2]));
                    ctx->ps8_clamped_u[c * 4u + 3u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][3]));
                }
            }
            d3d_memcpy(&ctx->cb[ctx->cb_dwords], ctx->ps8_clamped_u, c8_n * 16u);
            ctx->cb_dwords += c8_n * 4u;
            if (has_bump && need_n >= 20u) {
                /* CONST[8..13]: per-stage bump matrices (M00, M01, M10, M11) */
                for (c = 0u; c < 6u; c++) {
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVMAT00]);
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVMAT01]);
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVMAT10]);
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVMAT11]);
                }
                /* CONST[14..19]: per-stage bump luminance (lscale, loffset, 0, 0) */
                for (c = 0u; c < 6u; c++) {
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVLSCALE]);
                    cb_push(ctx, ctx->tss[c][D3DTSS_BUMPENVLOFFSET]);
                    cb_push(ctx, 0u);
                    cb_push(ctx, 0u);
                }
                ctx->fs_bump_dirty = 0;
            }
            if (has_fog_consts && need_n >= fog_base + 2u) {
                float fs = u2f(ctx->rs[D3DRENDERSTATE_FOGSTART]);
                float fe = u2f(ctx->rs[D3DRENDERSTATE_FOGEND]);
                float fd = u2f(ctx->rs[D3DRENDERSTATE_FOGDENSITY]);
                float span = fe - fs;
                float inv_s = (span > 1e-5f || span < -1e-5f) ? (1.0f / span) : 1.0e6f;
                /* CONST[fog_base]: fog color */
                cb_push(ctx, f2u(g_u8_to_f32[(fc >> 16) & 0xFFu]));
                cb_push(ctx, f2u(g_u8_to_f32[(fc >>  8) & 0xFFu]));
                cb_push(ctx, f2u(g_u8_to_f32[(fc      ) & 0xFFu]));
                cb_push(ctx, f2u(1.0f));
                /* CONST[fog_base+1]: fog params */
                cb_push(ctx, f2u(fe));
                cb_push(ctx, f2u(inv_s));
                cb_push(ctx, f2u(fd));
                cb_push(ctx, 0u);
                ctx->last_fog_color = fc;
                ctx->fs_fog_dirty   = 0;
            }
            ctx->ps8_consts_dirty    = 0;
            ctx->fs_const_valid      = want_valid;
            ctx->fs_const_uploaded_n = need_n;
        }
        ctx->last_ps8_need_n  = (uint8_t)need_n;
        ctx->last_fs_has_bump = (uint8_t)has_bump;
        ctx->last_fs_has_fog  = (uint8_t)has_fog_consts;
    }
}

/* Fast inline PS 1.x c0..c7 constant-only upload (when no bump/fog constants in CONST[0]) */
static inline void sync_ps8_consts_only(d3d_ctx_t *ctx) {
    uint32_t n = (uint32_t)ctx->last_ps8_need_n;
    uint32_t c;
    if (n > 8u) n = 8u;
    if (n == 0u) return;
    cb_ensure(ctx, 3u + n * 4u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 2u + n * 4u));
    cb_push(ctx, PIPE_SHADER_FRAGMENT);
    cb_push(ctx, 0u);
    for (c = 0u; c < 8u; c++) {
        ctx->ps8_clamped_u[c * 4u + 0u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][0]));
        ctx->ps8_clamped_u[c * 4u + 1u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][1]));
        ctx->ps8_clamped_u[c * 4u + 2u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][2]));
        ctx->ps8_clamped_u[c * 4u + 3u] = f2u(clamp_ps8_const(ctx->ps8_consts[c][3]));
    }
    d3d_memcpy(&ctx->cb[ctx->cb_dwords], ctx->ps8_clamped_u, n * 16u);
    ctx->cb_dwords += n * 4u;
    ctx->ps8_consts_dirty    = 0;
    ctx->fs_const_valid      = 2;
    ctx->fs_const_uploaded_n = n;
}

int ctx_should_skip_point_draw(const d3d_ctx_t *ctx, uint32_t pipe_prim,
                                      const fvf_layout_t *L, const dx8_vs_t *prog_vs) {
    int is_rhw, scale_en, per_vtx_psize;
    float sz;
    if (pipe_prim != PIPE_PRIM_POINTS) return 0;
    is_rhw = (!prog_vs && L && L->is_rhw) ? 1 : 0;
    scale_en = (!is_rhw && !prog_vs && ctx->rs[MY_D3DRS_POINTSCALEENABLE]) ? 1 : 0;
    per_vtx_psize = (scale_en || (!prog_vs && L && L->has_psize) ||
                     (prog_vs && prog_vs->info.writes_pts)) ? 1 : 0;
    if (per_vtx_psize) return 0;
    sz = clamp_pt_size_val(ctx, u2f(ctx->rs[MY_D3DRS_POINTSIZE]));
    return (sz <= 0.0f) ? 1 : 0;
}

static __attribute__((noinline)) void bind_pipeline_for_draw_slow(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                                   uint32_t pipe_prim, dx8_vs_t *prog_vs, dx8_vs_t *decl_vs) {
    uint32_t tex_kind[16];
    uint32_t proj_mask = 0u, fs_fog_mode = 0u, fs_fog_use_z = 0u;
    int any_ck = 0, tex0_alpha = 0;
    uint16_t bump_signed_modes = 0u;
    dx8_ps_t *prog_ps = ctx->cur_ps_obj;
    int is_pts        = (pipe_prim == PIPE_PRIM_POINTS) ? 1 : 0;
    int is_rhw        = (!prog_vs && L->is_rhw) ? 1 : 0;
    int sprite_en     = (is_pts && ctx->rs[MY_D3DRS_POINTSPRITEENABLE]) ? 1 : 0;
    int scale_en      = (is_pts && !is_rhw && !prog_vs && ctx->rs[MY_D3DRS_POINTSCALEENABLE]) ? 1 : 0;
    int per_vtx_psize = (is_pts && (scale_en || (!prog_vs && L->has_psize) ||
                                    (prog_vs && prog_vs->info.writes_pts))) ? 1 : 0;
    int ps_is_14      = (prog_ps && (prog_ps->version == MY_D3DPS_VERSION(1u, 4u) || prog_ps->is_sm2)) ? 1 : 0;
    DWORD decl_hdl    = decl_vs ? decl_vs->handle : 0u;
    uint16_t tex_stage_mask = prog_ps ? (prog_ps->is_sm2 ? prog_ps->tex_used_mask_16 : (uint16_t)prog_ps->tex_used_mask) : 0x00FFu;
    int is_vs9        = (prog_vs && ctx->dx9 && ctx->dx9->cur_vsfunc_obj &&
                         prog_vs == &ctx->dx9->cur_vsfunc_obj->vs8_bridge && ctx->dx9->cur_vsfunc_obj->is_vs9) ? 1 : 0;
    uint32_t s, tmg;

    /* [Wave C] Draw-mode transition guards: force affected dirty bits whenever mode/shader/FVF changes! */
    if (fvf != ctx->last_draw_fvf || decl_hdl != ctx->last_draw_decl_hdl) {
        ctx->dirty |= CTX_DIRTY_VE | CTX_DIRTY_FFP_VS | CTX_DIRTY_RS;
    }
    if (is_pts != ctx->last_draw_is_pts) {
        ctx->dirty |= CTX_DIRTY_RS | CTX_DIRTY_FFP_VS;
        if (prog_vs && prog_vs->info.writes_pts) {
            ctx->dirty |= CTX_DIRTY_VS_PROG;
        }
        if (prog_ps && prog_ps->is_sm2 && prog_ps->info9.is_sm3) {
            ctx->dirty |= CTX_DIRTY_PS_PROG;
        }
    }
    if (is_rhw != ctx->last_draw_is_rhw) {
        ctx->dirty |= CTX_DIRTY_RS | CTX_DIRTY_FFP_VS;
    }
    if (prog_vs != ctx->last_draw_prog_vs) {
        if ((prog_vs != NULL) != (ctx->last_draw_prog_vs != NULL)) {
            /* Crossing FFP <-> vs_1_1 boundary: full pipeline re-sync */
            ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE | CTX_DIRTY_RS |
                          CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
        } else {
            /* Switching between two programmable VS shaders: never dirty FFP!
             * Only dirty RS when SM 3.0 unclamped vertex color or point-size output changes! */
            int new_sm3 = (is_vs9 && ctx->dx9->cur_vsfunc_obj->info9.is_sm3) ? 1 : 0;
            int old_sm3 = ctx->dx9 ? (int)ctx->dx9->last_draw_vs_sm3 : 0;
            ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_VE;
            if (new_sm3 != old_sm3 ||
                (is_pts && prog_vs->info.writes_pts != ctx->last_draw_prog_vs->info.writes_pts)) {
                ctx->dirty |= CTX_DIRTY_RS;
            }
            if (prog_ps && prog_ps->is_sm2 && prog_ps->info9.is_sm3) {
                ctx->dirty |= CTX_DIRTY_PS_PROG;
            }
        }
    }
    if (prog_ps != ctx->last_draw_prog_ps) {
        if (prog_ps && ctx->last_draw_prog_ps) {
            ctx->dirty |= CTX_DIRTY_PS_PROG;
            if ((tex_stage_mask & 0xFF00u) && ctx->dx9 && !ctx->dx9->ext_sview_active) {
                ctx->tex_dirty_mask |= (uint16_t)(tex_stage_mask & 0xFF00u);
            }
        } else {
            ctx->dirty |= CTX_DIRTY_PS_PROG | CTX_DIRTY_FFP_FS | CTX_DIRTY_FFP_VS |
                          CTX_DIRTY_TEX | CTX_DIRTY_SAMP;
            if (prog_vs && !prog_ps) ctx->dirty |= CTX_DIRTY_VS_PROG;
            ctx->tex_dirty_mask  = 0xFFFFu;
            ctx->ffp_tex_dirty   = 1u;
            ctx->samp_dirty_mask = 0xFFu;
            if (ctx->dx9) ctx->dx9->ext_samp_dirty_mask = 0xFFu;
        }
        if (ctx->dx9) {
            uint8_t old_mm = (ctx->last_draw_prog_ps && ctx->last_draw_prog_ps->is_sm2)
                             ? ctx->last_draw_prog_ps->info9.mrt_write_mask : 1u;
            uint8_t new_mm = (prog_ps && prog_ps->is_sm2)
                             ? prog_ps->info9.mrt_write_mask : 1u;
            if (old_mm != new_mm) ctx->dirty |= CTX_DIRTY_BLEND;
        }
    }

    ctx_check_surf_gen(ctx);
    tmg = g_tex_mod_gen;
    if (ctx->cached_tex_mod_gen != tmg || ctx->any_bound_sysmem_tex) {
        ctx->cached_tex_mod_gen = tmg;
        ctx->dirty |= CTX_DIRTY_TEX;
    }

    if (!prog_vs && ctx->lights_list_dirty) {
        ctx_rebuild_active_lights(ctx);
    }

    if (ctx->vp_dirty) ctx->dirty |= prog_vs ? CTX_DIRTY_VS_PROG : CTX_DIRTY_FFP_VS_CONST;
    if (!prog_vs && (ctx->vs_const_dirty || ctx->bound_ubo_owner != 1u || !ctx->bound_ubo_res ||
                     (!is_rhw && (ctx->mat_world0_dirty || ctx->mat_vp_dirty || ctx->mat_view_dirty)))) {
        ctx->dirty |= CTX_DIRTY_FFP_VS_CONST;
    }
    if (ctx->bound_zs_smask != ctx->cur_zs_smask) {
        ctx->dirty |= CTX_DIRTY_DSA;
    }
    if (prog_vs && ctx->clip_state_dirty && ctx_clip_planes_active(ctx)) {
        ctx->dirty |= CTX_DIRTY_VS_PROG;
    }
    /* Shared VS/PS UBO ring pre-rotate guard: ensures VS and PS never wrap across a single draw! */
    if (ctx->dx9 && ctx->ubo_res_id[ctx->ubo_buf_idx] &&
        (((ctx->ubo_cursor + 255u) & ~255u) + 8192u > DYN_UBO_BYTES)) {
        gpu_drain_and_reset_ubo(ctx);
    }
    if (prog_vs) {
        if (is_vs9) {
            dx9_vsfunc_t *vf = ctx->dx9->cur_vsfunc_obj;
            uint8_t vs9_ib_mask = (uint8_t)((vf->info9.uses_int_consts ? 1u : 0u) |
                                            (vf->info9.uses_bool_consts ? 2u : 0u));
            if (vf->info9.vtf_samp_mask != 0u &&
                ((ctx->dirty & CTX_DIRTY_TEX) || ctx->dx9->vtx_tex_dirty ||
                 (ctx->dx9->vtx_samp_dirty_mask & vf->info9.vtf_samp_mask) ||
                 ctx->dx9->any_bound_sysmem_vtx_tex || !ctx->dx9->vtx_sview_active)) {
                ctx->dirty |= CTX_DIRTY_VS_PROG;
            }
            if (ctx->vs_const_mode != 101 ||
                ((ctx->dx9->vs_constib_dirty & vs9_ib_mask) != 0u) ||
                (vf->info9.max_constf_used > 0u &&
                 ((ctx->dx9->vs_constf_dirty && (uint32_t)ctx->dx9->vs_constf_dirty_min < (uint32_t)vf->info9.max_constf_used) ||
                  ctx->bound_ubo_owner != 3u || !ctx->bound_ubo_res))) {
                ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
            }
        } else if (prog_vs->info.max_const_used > 0u &&
                   ((ctx->vs8_consts_dirty && (uint32_t)ctx->vs8_dirty_min < (uint32_t)prog_vs->info.max_const_used) ||
                    ctx->bound_ubo_owner != 2u || !ctx->bound_ubo_res)) {
            ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
        }
    }
    if (prog_ps) {
        if (prog_ps->is_sm2 && ctx->dx9) {
            if (ctx->fs_const_valid != 4 ||
                ((ctx->dx9->ps_constib_dirty & (ctx->dx9->last_ps9_c0_flags & 3u)) != 0u) ||
                (ctx->last_fs_has_fog && ctx->fs_fog_dirty)) {
                ctx->dirty |= CTX_DIRTY_PS_PROG;
            } else if (ctx->dx9->last_ps9_max_constf > 0u &&
                       ((ctx->dx9->ps_constf_dirty && (uint32_t)ctx->dx9->ps_constf_dirty_min < (uint32_t)ctx->dx9->last_ps9_max_constf) ||
                        !ctx->dx9->bound_ps_ubo_res)) {
                ctx->dirty |= CTX_DIRTY_PS_PROG_CONST;
            }
        } else if (ctx->fs_const_valid < 2 || ctx->fs_const_valid == 4 ||
                   (ctx->last_fs_has_bump && ctx->fs_bump_dirty) ||
                   (ctx->last_fs_has_fog && ctx->fs_fog_dirty)) {
            ctx->dirty |= CTX_DIRTY_PS_PROG;
        } else if (ctx->ps8_consts_dirty && ctx->last_ps8_need_n > 0u) {
            ctx->dirty |= CTX_DIRTY_PS_PROG_CONST;
        }
    }
    if (!prog_ps && (ctx->fs_const_valid != 1 ||
                     (ctx->last_fs_has_bump && ctx->fs_bump_dirty) ||
                     (ctx->last_fs_has_fog && ctx->fs_fog_dirty) ||
                     (ctx->dx9 && ctx->dx9->last_fs_has_const && ctx->dx9->tss_const_dirty))) {
        ctx->dirty |= CTX_DIRTY_FFP_FS;
    }

    if (ctx->dx9 && ctx->dx9->bound_srgb_write != (uint8_t)(ctx->rs[MY_D3DRS_SRGBWRITEENABLE] ? 1u : 0u)) {
        ctx->fb_dirty = 1;
    }
    if (ctx->fb_dirty) ctx_bind_fb(ctx);
    if (ctx->rt_needs_upload) ctx_upload_rt_from_ddraw(ctx);
    if (ctx->dx9 && ctx->dx9->mrt_needs_upload_mask) viogpu_dx9_upload_dirty_mrts(ctx);
    if (ctx->zs_needs_upload) ctx_upload_zs_from_ddraw(ctx);

    {
        int need_ext_sview = ((tex_stage_mask & 0xFF00u) && ctx->dx9 && !ctx->dx9->ext_sview_active) ? 1 : 0;
        if ((ctx->dirty & CTX_DIRTY_TEX) || (ctx->tex_dirty_mask & tex_stage_mask) ||
            (!prog_ps && ctx->ffp_tex_dirty) || need_ext_sview) {
            uint8_t tk_changed_mask = 0u, tk_target_chg = 0u;
            if (ctx->dirty & CTX_DIRTY_TEX) ctx->tex_dirty_mask = 0xFFFFu;
            if (need_ext_sview) ctx->tex_dirty_mask |= (uint16_t)(tex_stage_mask & 0xFF00u);
#ifdef VIOGPU_PROF
            uint64_t ptx0 = prof_rdtsc();
            g_prof.tex_bind++;
#endif
            sync_and_bind_textures(ctx, tex_kind, &any_ck, &tex0_alpha, &bump_signed_modes,
                                   (prog_ps != NULL) ? 1 : 0, tex_stage_mask);
#ifdef VIOGPU_PROF
            g_prof.tex_cyc += prof_rdtsc() - ptx0;
#endif
            for (s = 0u; s < MAX_TEX_STAGES; s++) {
                uint8_t old_tk = ctx->last_tex_kind[s];
                uint8_t new_tk = (uint8_t)tex_kind[s];
                if (old_tk != new_tk) {
                    uint8_t old_tt = (old_tk >= 2u) ? old_tk : 1u;
                    uint8_t new_tt = (new_tk >= 2u) ? new_tk : 1u;
                    ctx->last_tex_kind[s] = new_tk;
                    tk_changed_mask |= (uint8_t)(1u << s);
                    if (old_tt != new_tt) tk_target_chg |= (uint8_t)(1u << s);
                }
            }
            if (ctx->dx9 && (tex_stage_mask & 0xFF00u)) {
                uint8_t ext_tk_tgt = 0u;
                for (s = 0u; s < 8u; s++) {
                    uint8_t old_tk = ctx->dx9->last_ext_tex_kind[s];
                    uint8_t new_tk = (uint8_t)tex_kind[8u + s];
                    if (old_tk != new_tk) {
                        uint8_t old_tt = (old_tk >= 2u) ? old_tk : 1u;
                        uint8_t new_tt = (new_tk >= 2u) ? new_tk : 1u;
                        ctx->dx9->last_ext_tex_kind[s] = new_tk;
                        if (old_tt != new_tt) ext_tk_tgt |= (uint8_t)(1u << s);
                    }
                }
                if (ext_tk_tgt) {
                    ctx->dx9->ext_samp_dirty_mask |= ext_tk_tgt;
                    ctx->dirty |= CTX_DIRTY_SAMP | CTX_DIRTY_PS_PROG;
                }
            }
            if (tk_changed_mask) {
                ctx->dirty |= CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS;
            }
            if (tk_target_chg) {
                ctx->samp_dirty_mask |= tk_target_chg;
                ctx->dirty |= CTX_DIRTY_SAMP | CTX_DIRTY_PS_PROG;
            }
            if (ctx->last_tex0_alpha != (uint8_t)tex0_alpha) {
                ctx->last_tex0_alpha = (uint8_t)tex0_alpha;
                if (ctx->legacy_modulate_alpha) ctx->dirty |= CTX_DIRTY_FFP_FS;
            }
            if (ctx->last_bump_modes != bump_signed_modes) {
                ctx->last_bump_modes = bump_signed_modes;
                ctx->dirty |= CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
            }
            ctx->dirty &= ~CTX_DIRTY_TEX;
            if (prog_ps) {
                ctx->tex_dirty_mask &= (uint16_t)~tex_stage_mask;
            } else {
                ctx->tex_dirty_mask &= 0xFF00u;
                ctx->ffp_tex_dirty   = 0u;
            }
        } else {
            for (s = 0u; s < MAX_TEX_STAGES; s++) tex_kind[s] = (uint32_t)ctx->last_tex_kind[s];
            if (ctx->dx9 && (tex_stage_mask & 0xFF00u)) {
                for (s = 0u; s < 8u; s++) tex_kind[8u + s] = (uint32_t)ctx->dx9->last_ext_tex_kind[s];
            } else {
                for (s = 8u; s < 16u; s++) tex_kind[s] = 0u;
            }
            any_ck            = ((ctx->last_ck_mask & (uint8_t)(tex_stage_mask & 0xFFu)) != 0u) ? 1 : 0;
            tex0_alpha        = (int)ctx->last_tex0_alpha;
            bump_signed_modes = ctx->last_bump_modes;
        }
        if (ctx->last_any_ck != (uint8_t)any_ck) {
            ctx->last_any_ck = (uint8_t)any_ck;
            ctx->dirty |= CTX_DIRTY_BLEND | CTX_DIRTY_DSA;
        }
    }

    if ((ctx->dirty & CTX_DIRTY_SAMP) ||
        (ctx->samp_dirty_mask & (uint8_t)(tex_stage_mask & 0xFFu)) ||
        (ctx->dx9 && (ctx->dx9->ext_samp_dirty_mask & (uint8_t)(tex_stage_mask >> 8)))) {
#ifdef VIOGPU_PROF
        g_prof.samp_bind++;
#endif
        bind_samplers_all(ctx, tex_kind, tex_stage_mask);
        ctx->dirty &= ~CTX_DIRTY_SAMP;
    }
    if (ctx->dirty & CTX_DIRTY_BLEND) {
#ifdef VIOGPU_PROF
        g_prof.blend_bind++;
#endif
        bind_blend_state(ctx, any_ck);
        ctx->dirty &= ~CTX_DIRTY_BLEND;
    }
    if (ctx->dirty & CTX_DIRTY_DSA) {
#ifdef VIOGPU_PROF
        g_prof.dsa_bind++;
#endif
        bind_dsa_state(ctx, any_ck);
        ctx->dirty &= ~CTX_DIRTY_DSA;
    }
    if (ctx->dirty & CTX_DIRTY_RS) {
#ifdef VIOGPU_PROF
        g_prof.rast_bind++;
#endif
        bind_rs_state(ctx, is_rhw, (prog_vs != NULL) ? 1 : 0, is_pts, per_vtx_psize, sprite_en);
        ctx->dirty &= ~CTX_DIRTY_RS;
    }

    if (prog_vs) {
        int is_pt_draw = (is_pts || ctx->rs[D3DRENDERSTATE_FILLMODE] == D3DFILL_POINT) ? 1 : 0;
        if (ctx->dirty & CTX_DIRTY_VS_PROG) {
#ifdef VIOGPU_PROF
            g_prof.vs_prog_bind++;
#endif
            bind_dx8_prog_vs(ctx, prog_vs, is_pt_draw, &fs_fog_mode, &fs_fog_use_z);
            if (!prog_ps) {
                for (s = 0u; s < MAX_TEX_STAGES; s++) {
                    if ((tex_kind[s] == 1u || tex_kind[s] == 3u) &&
                        (ctx->tss[s][D3DTSS_TEXTURETRANSFORMFLAGS] & D3DTTFF_PROJECTED)) {
                        proj_mask |= (1u << s);
                    }
                }
            }
            if (ctx->last_proj_mask != (uint8_t)proj_mask ||
                ctx->last_fs_fog_mode != (uint8_t)fs_fog_mode ||
                ctx->last_fs_fog_en != (uint8_t)fs_fog_use_z) {
                ctx->last_proj_mask   = (uint8_t)proj_mask;
                ctx->last_fs_fog_mode = (uint8_t)fs_fog_mode;
                ctx->last_fs_fog_en   = (uint8_t)fs_fog_use_z;
                ctx->dirty |= CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
            }
            ctx->dirty &= ~(CTX_DIRTY_VS_PROG | CTX_DIRTY_VS_PROG_CONST | CTX_DIRTY_VE);
        } else {
            if (ctx->dirty & CTX_DIRTY_VE) {
                if (prog_vs->ve_handle && ctx->bound_ve != prog_vs->ve_handle) {
                    cb_ensure(ctx, 2u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
                    cb_push(ctx, prog_vs->ve_handle);
                    ctx->bound_ve = prog_vs->ve_handle;
                }
                ctx->dirty &= ~CTX_DIRTY_VE;
            }
            if (ctx->dirty & CTX_DIRTY_VS_PROG_CONST) {
#ifdef VIOGPU_PROF
                g_prof.vs_ubo++;
#endif
                if (is_vs9) {
                    uint32_t pmin_u = is_pt_draw ? (ctx->cached_pt_valid ? ctx->cached_pt_pmin_u : ctx->last_vs8_pmin) : f2u(1.0f);
                    uint32_t pmax_u = is_pt_draw ? (ctx->cached_pt_valid ? ctx->cached_pt_pmax_u : ctx->last_vs8_pmax) : f2u(1.0f);
                    viogpu_dx9_sync_vs9_consts(ctx, ctx->dx9->cur_vsfunc_obj, 0, pmin_u, pmax_u);
                } else {
                    sync_dx8_vs_ubo_consts(ctx, prog_vs);
                }
                ctx->dirty &= ~CTX_DIRTY_VS_PROG_CONST;
            }
            proj_mask    = (uint32_t)ctx->last_proj_mask;
            fs_fog_mode  = (uint32_t)ctx->last_fs_fog_mode;
            fs_fog_use_z = (uint32_t)ctx->last_fs_fog_en;
        }
    } else {
        if (ctx->dirty & CTX_DIRTY_VE) {
            if (decl_vs && decl_vs->ve_handle) {
                if (ctx->bound_ve != decl_vs->ve_handle) {
                    uint32_t *p = cb_alloc(ctx, 2u);
                    p[0] = VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u);
                    p[1] = decl_vs->ve_handle;
                    ctx->bound_ve = decl_vs->ve_handle;
                }
            } else {
                bind_ve_for_fvf(ctx, fvf, L);
            }
            ctx->dirty &= ~CTX_DIRTY_VE;
        }
        if (ctx->dirty & CTX_DIRTY_FFP_VS) {
#ifdef VIOGPU_PROF
            uint64_t pvs0 = prof_rdtsc();
            g_prof.ffp_vs_full++;
#endif
            sync_viewport_vs_and_consts(ctx, L, tex_kind, per_vtx_psize, scale_en,
                                        (prog_ps != NULL) ? 1 : 0, ps_is_14,
                                        &proj_mask, &fs_fog_mode, &fs_fog_use_z);
#ifdef VIOGPU_PROF
            g_prof.ffp_vs_cyc += prof_rdtsc() - pvs0;
#endif
            if (ctx->last_proj_mask != (uint8_t)proj_mask ||
                ctx->last_fs_fog_mode != (uint8_t)fs_fog_mode ||
                ctx->last_fs_fog_en != (uint8_t)fs_fog_use_z) {
                ctx->last_proj_mask   = (uint8_t)proj_mask;
                ctx->last_fs_fog_mode = (uint8_t)fs_fog_mode;
                ctx->last_fs_fog_en   = (uint8_t)fs_fog_use_z;
                ctx->dirty |= CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
            }
            ctx->dirty &= ~(CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_VS_CONST);
        } else if (ctx->dirty & CTX_DIRTY_FFP_VS_CONST) {
            if (ctx->ffp_vs_meta_valid) {
#ifdef VIOGPU_PROF
                uint64_t pvc0 = prof_rdtsc();
                g_prof.ffp_vs_const++;
#endif
                sync_ffp_vs_consts_only(ctx);
#ifdef VIOGPU_PROF
                g_prof.ffp_vsc_cyc += prof_rdtsc() - pvc0;
#endif
                proj_mask    = (uint32_t)ctx->last_proj_mask;
                fs_fog_mode  = (uint32_t)ctx->last_fs_fog_mode;
                fs_fog_use_z = (uint32_t)ctx->last_fs_fog_en;
            } else {
#ifdef VIOGPU_PROF
                uint64_t pvs0 = prof_rdtsc();
                g_prof.ffp_vs_full++;
#endif
                sync_viewport_vs_and_consts(ctx, L, tex_kind, per_vtx_psize, scale_en,
                                            (prog_ps != NULL) ? 1 : 0, ps_is_14,
                                            &proj_mask, &fs_fog_mode, &fs_fog_use_z);
#ifdef VIOGPU_PROF
                g_prof.ffp_vs_cyc += prof_rdtsc() - pvs0;
#endif
                if (ctx->last_proj_mask != (uint8_t)proj_mask ||
                    ctx->last_fs_fog_mode != (uint8_t)fs_fog_mode ||
                    ctx->last_fs_fog_en != (uint8_t)fs_fog_use_z) {
                    ctx->last_proj_mask   = (uint8_t)proj_mask;
                    ctx->last_fs_fog_mode = (uint8_t)fs_fog_mode;
                    ctx->last_fs_fog_en   = (uint8_t)fs_fog_use_z;
                    ctx->dirty |= CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG;
                }
            }
            ctx->dirty &= ~CTX_DIRTY_FFP_VS_CONST;
        } else {
            proj_mask    = (uint32_t)ctx->last_proj_mask;
            fs_fog_mode  = (uint32_t)ctx->last_fs_fog_mode;
            fs_fog_use_z = (uint32_t)ctx->last_fs_fog_en;
        }
    }

    if (prog_ps) {
        if (ctx->dirty & CTX_DIRTY_PS_PROG) {
#ifdef VIOGPU_PROF
            g_prof.ps_prog++;
#endif
            bind_dx8_prog_ps(ctx, prog_ps, tex_kind, bump_signed_modes, fs_fog_mode, fs_fog_use_z,
                             is_pts, is_vs9 ? ctx->dx9->cur_vsfunc_obj : NULL);
            ctx->dirty &= ~(CTX_DIRTY_PS_PROG | CTX_DIRTY_PS_PROG_CONST);
        } else if (ctx->dirty & CTX_DIRTY_PS_PROG_CONST) {
            if (prog_ps->is_sm2 && ctx->dx9) {
                viogpu_dx9_sync_ps9_consts(ctx);
            } else if (!ctx->last_fs_has_bump && !ctx->last_fs_has_fog && ctx->fs_const_valid == 2) {
                sync_ps8_consts_only(ctx);
            } else {
                bind_dx8_prog_ps(ctx, prog_ps, tex_kind, bump_signed_modes, fs_fog_mode, fs_fog_use_z,
                                 is_pts, is_vs9 ? ctx->dx9->cur_vsfunc_obj : NULL);
            }
            ctx->dirty &= ~CTX_DIRTY_PS_PROG_CONST;
        }
    } else {
        if (ctx->dirty & CTX_DIRTY_FFP_FS) {
#ifdef VIOGPU_PROF
            uint64_t pfs0 = prof_rdtsc();
            g_prof.ffp_fs++;
#endif
            bind_fragment_shader(ctx, tex_kind, proj_mask, tex0_alpha, bump_signed_modes,
                                 fs_fog_mode, fs_fog_use_z);
#ifdef VIOGPU_PROF
            g_prof.ffp_fs_cyc += prof_rdtsc() - pfs0;
#endif
            ctx->dirty &= ~CTX_DIRTY_FFP_FS;
        }
    }

    ctx->last_draw_fvf      = fvf;
    ctx->last_draw_is_pts   = is_pts;
    ctx->last_draw_is_rhw   = is_rhw;
    ctx->last_draw_decl_hdl = decl_hdl;
    ctx->last_draw_prog_vs  = prog_vs;
    ctx->last_draw_prog_ps  = prog_ps;
    if (ctx->dx9) {
        ctx->dx9->last_draw_vs_sm3 = (uint8_t)((is_vs9 && ctx->dx9->cur_vsfunc_obj->info9.is_sm3) ? 1u : 0u);
    }
}

static inline void bind_pipeline_for_draw(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                                          uint32_t pipe_prim, dx8_vs_t *prog_vs, dx8_vs_t *decl_vs) {
    int is_pts     = (pipe_prim == PIPE_PRIM_POINTS) ? 1 : 0;
    int is_rhw     = (!prog_vs && L->is_rhw) ? 1 : 0;
    DWORD decl_hdl = decl_vs ? decl_vs->handle : 0u;
    uint32_t inactive_dirty =
        (prog_vs ? (CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_VS_CONST)
                 : (CTX_DIRTY_VS_PROG | CTX_DIRTY_VS_PROG_CONST)) |
        (ctx->cur_ps_obj ? CTX_DIRTY_FFP_FS
                         : (CTX_DIRTY_PS_PROG | CTX_DIRTY_PS_PROG_CONST));
    uint32_t allow_dirty = inactive_dirty |
        (prog_vs ? CTX_DIRTY_VS_PROG_CONST : CTX_DIRTY_FFP_VS_CONST) |
        (ctx->cur_ps_obj ? CTX_DIRTY_PS_PROG_CONST : 0u);
    int is_vs9     = (prog_vs && ctx->dx9 && ctx->dx9->cur_vsfunc_obj &&
                      prog_vs == &ctx->dx9->cur_vsfunc_obj->vs8_bridge && ctx->dx9->cur_vsfunc_obj->is_vs9) ? 1 : 0;
    uint16_t tex_stage_mask = ctx->cur_ps_obj
                              ? (ctx->cur_ps_obj->is_sm2 ? ctx->cur_ps_obj->tex_used_mask_16
                                                         : (uint16_t)ctx->cur_ps_obj->tex_used_mask)
                              : 0x00FFu;
    int dx9_block  = 0;
    if (ctx->dx9) {
        d3d_dx9_state_t *dx9 = ctx->dx9;
        int ps_will_ubo = (ctx->cur_ps_obj && ctx->cur_ps_obj->is_sm2 &&
                           dx9->last_ps9_max_constf > 0u &&
                           ((dx9->ps_constf_dirty && (uint32_t)dx9->ps_constf_dirty_min < (uint32_t)dx9->last_ps9_max_constf) ||
                            !dx9->bound_ps_ubo_res)) ? 1 : 0;
        int vs_will_ubo = (prog_vs
                           ? (is_vs9
                              ? (dx9->cur_vsfunc_obj->info9.max_constf_used > 0u &&
                                 ((dx9->vs_constf_dirty && (uint32_t)dx9->vs_constf_dirty_min < (uint32_t)dx9->cur_vsfunc_obj->info9.max_constf_used) ||
                                  ctx->bound_ubo_owner != 3u || !ctx->bound_ubo_res))
                              : (prog_vs->info.max_const_used > 0u &&
                                 ((ctx->vs8_consts_dirty && (uint32_t)ctx->vs8_dirty_min < (uint32_t)prog_vs->info.max_const_used) ||
                                  ctx->bound_ubo_owner != 2u || !ctx->bound_ubo_res)))
                           : ((ctx->dirty & CTX_DIRTY_FFP_VS_CONST) || ctx->vs_const_dirty ||
                              ctx->bound_ubo_owner != 1u || !ctx->bound_ubo_res ||
                              (!is_rhw && (ctx->mat_world0_dirty || ctx->mat_vp_dirty || ctx->mat_view_dirty)))) ? 1 : 0;
        if ((!ctx->cur_ps_obj && dx9->last_fs_has_const && dx9->tss_const_dirty) ||
            dx9->mrt_needs_upload_mask != 0u ||
            dx9->bound_srgb_write != (uint8_t)(ctx->rs[MY_D3DRS_SRGBWRITEENABLE] ? 1u : 0u) ||
            ((dx9->ext_samp_dirty_mask & (uint8_t)(tex_stage_mask >> 8)) != 0u) ||
            ((tex_stage_mask & 0xFF00u) != 0u && !dx9->ext_sview_active) ||
            ((vs_will_ubo || ps_will_ubo) && ctx->ubo_res_id[ctx->ubo_buf_idx] &&
             (((ctx->ubo_cursor + 255u) & ~255u) + 8192u > DYN_UBO_BYTES))) {
            dx9_block = 1;
        } else if (is_vs9) {
            dx9_vsfunc_t *vf = dx9->cur_vsfunc_obj;
            uint8_t vs9_ib_mask = (uint8_t)((vf->info9.uses_int_consts ? 1u : 0u) |
                                            (vf->info9.uses_bool_consts ? 2u : 0u));
            if (ctx->vs_const_mode != 101 || ((dx9->vs_constib_dirty & vs9_ib_mask) != 0u) ||
                (vf->info9.vtf_samp_mask != 0u &&
                 (dx9->vtx_tex_dirty || (dx9->vtx_samp_dirty_mask & vf->info9.vtf_samp_mask) ||
                  dx9->any_bound_sysmem_vtx_tex || !dx9->vtx_sview_active))) {
                dx9_block = 1;
            }
        }
        if (!dx9_block && ctx->cur_ps_obj && ctx->cur_ps_obj->is_sm2) {
            if (ctx->fs_const_valid != 4 ||
                ((dx9->ps_constib_dirty & (dx9->last_ps9_c0_flags & 3u)) != 0u)) {
                dx9_block = 1;
            }
        }
    }
    if (__builtin_expect(
            !dx9_block &&
            ((ctx->dirty & ~allow_dirty) | (uint32_t)ctx->fb_dirty |
             (uint32_t)ctx->vp_dirty | (uint32_t)ctx->lights_list_dirty |
             (uint32_t)ctx->rt_needs_upload | (uint32_t)ctx->zs_needs_upload |
             (uint32_t)(ctx->tex_dirty_mask & tex_stage_mask) |
             (uint32_t)(ctx->samp_dirty_mask & (uint8_t)(tex_stage_mask & 0xFFu)) |
             (uint32_t)(!ctx->cur_ps_obj && ctx->ffp_tex_dirty)) == 0u &&
            ctx->cached_surf_gen == g_surf_gen &&
            ctx->cached_tex_mod_gen == g_tex_mod_gen &&
            !ctx->any_bound_sysmem_tex &&
            ctx->bound_zs_smask == ctx->cur_zs_smask &&
            fvf == ctx->last_draw_fvf &&
            decl_hdl == ctx->last_draw_decl_hdl &&
            is_pts == ctx->last_draw_is_pts &&
            is_rhw == ctx->last_draw_is_rhw &&
            prog_vs == ctx->last_draw_prog_vs &&
            ctx->cur_ps_obj == ctx->last_draw_prog_ps &&
            (!prog_vs || !prog_vs->ve_handle || prog_vs->ve_handle == ctx->bound_ve) &&
            (!decl_vs || !decl_vs->ve_handle || decl_vs->ve_handle == ctx->bound_ve) &&
            !(ctx->last_fs_has_bump && ctx->fs_bump_dirty) &&
            !(ctx->last_fs_has_fog && ctx->fs_fog_dirty) &&
            (ctx->cur_ps_obj
             ? (ctx->cur_ps_obj->is_sm2
                ? (ctx->fs_const_valid == 4)
                : (ctx->fs_const_valid >= 2 && ctx->fs_const_valid != 4 &&
                   (!ctx->ps8_consts_dirty || ctx->last_ps8_need_n == 0u ||
                    (!ctx->last_fs_has_bump && !ctx->last_fs_has_fog))))
             : (ctx->fs_const_valid == 1)), 1)) {
        if (prog_vs) {
            if (!ctx->clip_state_dirty || !ctx_clip_planes_active(ctx)) {
                if (is_vs9) {
                    dx9_vsfunc_t *vf = ctx->dx9->cur_vsfunc_obj;
                    if (vf->info9.max_constf_used > 0u &&
                        ((ctx->dx9->vs_constf_dirty && (uint32_t)ctx->dx9->vs_constf_dirty_min < (uint32_t)vf->info9.max_constf_used) ||
                         ctx->bound_ubo_owner != 3u || !ctx->bound_ubo_res)) {
#ifdef VIOGPU_PROF
                        g_prof.vs_ubo++;
#endif
                        viogpu_dx9_sync_vs9_consts(ctx, vf, 0, ctx->last_vs8_pmin, ctx->last_vs8_pmax);
                    }
                } else {
                    if (prog_vs->info.max_const_used > 0u &&
                        ((ctx->vs8_consts_dirty && (uint32_t)ctx->vs8_dirty_min < (uint32_t)prog_vs->info.max_const_used) ||
                         ctx->bound_ubo_owner != 2u || !ctx->bound_ubo_res)) {
#ifdef VIOGPU_PROF
                        g_prof.vs_ubo++;
#endif
                        sync_dx8_vs_ubo_consts(ctx, prog_vs);
                    }
                }
                ctx->dirty &= ~CTX_DIRTY_VS_PROG_CONST;
                if (ctx->cur_ps_obj) {
                    if (ctx->cur_ps_obj->is_sm2 && ctx->dx9) {
                        if (ctx->dx9->last_ps9_max_constf > 0u &&
                            ((ctx->dx9->ps_constf_dirty && (uint32_t)ctx->dx9->ps_constf_dirty_min < (uint32_t)ctx->dx9->last_ps9_max_constf) ||
                             !ctx->dx9->bound_ps_ubo_res)) {
                            viogpu_dx9_sync_ps9_consts(ctx);
                        }
                    } else if (ctx->ps8_consts_dirty && ctx->last_ps8_need_n > 0u) {
                        sync_ps8_consts_only(ctx);
                    }
                    ctx->dirty &= ~CTX_DIRTY_PS_PROG_CONST;
                }
#ifdef VIOGPU_PROF
                g_prof.bind_fast++;
#endif
                return;
            }
        } else if (ctx->ffp_vs_meta_valid) {
            if ((ctx->dirty & CTX_DIRTY_FFP_VS_CONST) || ctx->vs_const_dirty ||
                ctx->bound_ubo_owner != 1u || !ctx->bound_ubo_res ||
                (!is_rhw && (ctx->mat_world0_dirty || ctx->mat_vp_dirty || ctx->mat_view_dirty))) {
#ifdef VIOGPU_PROF
                uint64_t pvc0 = prof_rdtsc();
                g_prof.ffp_vs_const++;
#endif
                sync_ffp_vs_consts_only(ctx);
#ifdef VIOGPU_PROF
                g_prof.ffp_vsc_cyc += prof_rdtsc() - pvc0;
#endif
            }
            ctx->dirty &= ~CTX_DIRTY_FFP_VS_CONST;
            if (ctx->cur_ps_obj) {
                if (ctx->cur_ps_obj->is_sm2 && ctx->dx9) {
                    if (ctx->dx9->last_ps9_max_constf > 0u &&
                        ((ctx->dx9->ps_constf_dirty && (uint32_t)ctx->dx9->ps_constf_dirty_min < (uint32_t)ctx->dx9->last_ps9_max_constf) ||
                         !ctx->dx9->bound_ps_ubo_res)) {
                        viogpu_dx9_sync_ps9_consts(ctx);
                    }
                } else if (ctx->ps8_consts_dirty && ctx->last_ps8_need_n > 0u) {
                    sync_ps8_consts_only(ctx);
                }
                ctx->dirty &= ~CTX_DIRTY_PS_PROG_CONST;
            }
#ifdef VIOGPU_PROF
            g_prof.bind_fast++;
#endif
            return;
        }
    }
#ifdef VIOGPU_PROF
    {
        uint64_t pbs0 = prof_rdtsc();
        g_prof.bind_slow++;
        bind_pipeline_for_draw_slow(ctx, fvf, L, pipe_prim, prog_vs, decl_vs);
        g_prof.bind_slow_cyc += prof_rdtsc() - pbs0;
    }
#else
    bind_pipeline_for_draw_slow(ctx, fvf, L, pipe_prim, prog_vs, decl_vs);
#endif
}

/* [2.3 + DX9 MRT] Mark a single RTT surface (2D / mip / cubemap face) dirty after GPU write */
static inline void mark_rtt_surf_dirty_3d(d3d_surf_t *rs) {
    int state_changed = 0;
    if (!rs) return;
    rs->cpu_dirty_2d = 0;
    if (rs->cube_root && rs->cube_root->used) {
        d3d_surf_t *cr = rs->cube_root;
        uint8_t fbit = (rs->cube_face < 6u) ? (uint8_t)(1u << rs->cube_face) : 0x3Fu;
        if (rs->mip_level == 0u) {
            if ((cr->cube_gpu_dirty & fbit) != fbit) state_changed = 1;
            cr->cube_gpu_dirty |= fbit;
            cr->cube_dirty_mask &= (uint8_t)~fbit;
            if (cr->cube_dirty_mask == 0u) cr->tex_dirty = 0;
            if (cr->tex_levels > 1u && !cr->rtt_mip0_only) { cr->rtt_mip0_only = 1u; state_changed = 1; }
            rs->tex_dirty = 0;
        } else {
            if (!rs->gpu_dirty) state_changed = 1;
            rs->gpu_dirty = 1u;
            rs->tex_dirty = 0;
            if (cr->rtt_mip0_only) { cr->rtt_mip0_only = 0u; state_changed = 1; }
        }
    } else if (rs->is_cubemap) {
        uint8_t fbit = (rs->cube_face < 6u) ? (uint8_t)(1u << rs->cube_face) : 1u;
        if ((rs->cube_gpu_dirty & fbit) != fbit) state_changed = 1;
        rs->cube_gpu_dirty |= fbit;
        rs->cube_dirty_mask &= (uint8_t)~fbit;
        if (rs->cube_dirty_mask == 0u) rs->tex_dirty = 0;
        if (rs->tex_levels > 1u && !rs->rtt_mip0_only) { rs->rtt_mip0_only = 1u; state_changed = 1; }
    } else if (rs->mip_level > 0u && rs->mip_root && rs->mip_root->used) {
        if (!rs->gpu_dirty) state_changed = 1;
        rs->gpu_dirty = 1u;
        rs->tex_dirty = 0;
        if (rs->mip_root->rtt_mip0_only) { rs->mip_root->rtt_mip0_only = 0u; state_changed = 1; }
    } else {
        if (!rs->gpu_dirty) state_changed = 1;
        rs->gpu_dirty = 1u;
        rs->tex_dirty = 0;
        if (rs->tex_levels > 1u && !rs->rtt_mip0_only) { rs->rtt_mip0_only = 1u; state_changed = 1; }
    }
    if (state_changed) bump_tex_mod_gen();
}

/* [2.3 + DX9 MRT] Mark active RT(s) dirty after GPU color write (backbuffer vs 2D/cube RTT + MRT 1..3) */
static inline void ctx_mark_rt_dirty_3d(d3d_ctx_t *ctx) {
    if (!ctx->dx9 || !ctx->dx9->mrt_is_null[0]) {
        if (__builtin_expect(!ctx->rt_is_rtt, 1)) {
            ctx->bb_dirty_3d = 1;
            if (!ctx->bb_surf || ctx->bb_surf->fp_vidmem == ctx->last_pres_fp) {
                ctx->last_pres_valid = 0;
            }
            if (ctx->bb_surf) ctx->bb_surf->cpu_dirty_2d = 0;
        } else {
            mark_rtt_surf_dirty_3d(ctx->rt_surf);
        }
    }
    if (__builtin_expect(ctx->dx9 != NULL && (ctx->dx9->mrt_bound_mask & 0x0Eu) != 0u, 0)) {
        uint32_t mi;
        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
            if ((ctx->dx9->mrt_bound_mask & (1u << mi)) && ctx->dx9->mrt_surf[mi]) {
                mark_rtt_surf_dirty_3d(ctx->dx9->mrt_surf[mi]);
            }
        }
    }
}

static inline void record_draw_stats(d3d_ctx_t *ctx, uint32_t pipe_prim, uint32_t count) {
    viogpu_ddhal_shm_t *shm = ctx->shm;
    ctx_mark_rt_dirty_3d(ctx);
    if (ctx->zs_surf && ctx->active_zs_surf_h &&
        ctx->rs[D3DRENDERSTATE_ZENABLE] &&
        (ctx->rs[D3DRENDERSTATE_ZWRITEENABLE] || ctx->rs[D3DRENDERSTATE_STENCILENABLE])) {
        ctx_mark_zs_dirty_3d(ctx);
    }
    if (__builtin_expect(shm != NULL, 1)) {
        shm->d3d_draw_count++;
        if (pipe_prim == PIPE_PRIM_TRIANGLES) shm->d3d_tri_count += count / 3u;
        else if ((pipe_prim == PIPE_PRIM_TRIANGLE_STRIP || pipe_prim == PIPE_PRIM_TRIANGLE_FAN) && count >= 3u)
            shm->d3d_tri_count += count - 2u;
    }
}

/* [2.8] D3DRENDERSTATE_WRAP0..7 Cylindrical/Spherical Shortest-Path UV Unwrapping
 * Fast path when ctx->wrap_active_mask == 0u is a single zero test (ZERO overhead!) */
static int ctx_get_active_wrap_uv_mask(const d3d_ctx_t *ctx, const fvf_layout_t *L, uint8_t out_uv_wrap[8]) {
    uint32_t num_stages, s, used_tc_mask = 0u;
    int any = 0;
    if (ctx->wrap_active_mask == 0u || L->ntex == 0u) return 0;
    if (ctx->tss[0][D3DTSS_COLOROP] == D3DTOP_DISABLE || ctx->tss[0][D3DTSS_COLOROP] == 0u) return 0;
    num_stages = ctx_active_tex_stages(ctx);
    for (s = 0u; s < num_stages; s++) {
        DWORD tci  = ctx->tss[s][D3DTSS_TEXCOORDINDEX];
        DWORD mode = tci & 0xFFFF0000u;
        DWORD idx  = tci & 0x0000FFFFu;
        if ((L->is_rhw || mode == D3DTSS_TCI_PASSTHRU) && idx < L->ntex && idx < 8u) {
            used_tc_mask |= (1u << idx);
        }
    }
    used_tc_mask &= ctx->wrap_active_mask;
    if (used_tc_mask == 0u) return 0;
    for (s = 0u; s < 8u; s++) {
        if (used_tc_mask & (1u << s)) {
            uint8_t wm = (uint8_t)(ctx->rs[128u + s] & 0x0Fu);
            uint32_t nf = L->uv_nf[s];
            uint8_t cm = (nf >= 4u) ? 0x0Fu : (uint8_t)((1u << nf) - 1u);
            wm &= cm;
            out_uv_wrap[s] = wm;
            if (wm) any = 1;
        } else {
            out_uv_wrap[s] = 0u;
        }
    }
    return any;
}

static void unwrap_tri_uvs(uint8_t *v0, uint8_t *v1, uint8_t *v2,
                           const fvf_layout_t *L, const uint8_t uv_wrap[8]) {
    uint32_t t, c;
    for (t = 0u; t < L->ntex && t < 8u; t++) {
        uint8_t wm = uv_wrap[t];
        uint32_t off, nf, fmt;
        float *f0, *f1, *f2;
        if (!wm) continue;
        fmt = L->elem_fmt[L->uv_in[t]];
        if (fmt != PIPE_FORMAT_R32_FLOAT && fmt != PIPE_FORMAT_R32G32_FLOAT &&
            fmt != PIPE_FORMAT_R32G32B32_FLOAT && fmt != PIPE_FORMAT_R32G32B32A32_FLOAT) {
            continue;
        }
        off = L->elem_off[L->uv_in[t]];
        nf  = L->uv_nf[t];
        f0  = (float *)(v0 + off);
        f1  = (float *)(v1 + off);
        f2  = (float *)(v2 + off);
        for (c = 0u; c < nf && c < 4u; c++) {
            if (wm & (1u << c)) {
                float u0 = f0[c];
                float d1 = f1[c] - u0;
                float d2 = f2[c] - u0;
                if (d1 > 0.5f)       f1[c] -= 1.0f;
                else if (d1 < -0.5f) f1[c] += 1.0f;
                if (d2 > 0.5f)       f2[c] -= 1.0f;
                else if (d2 < -0.5f) f2[c] += 1.0f;
            }
        }
    }
}

static inline uint32_t read_idx_elem(const void *idx_packed, uint32_t idx_stride, uint32_t k) {
    return (idx_stride == 4u) ? ((const uint32_t *)idx_packed)[k]
                              : (uint32_t)((const uint16_t *)idx_packed)[k];
}

static void draw_gpu_wrapped_tris(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                                  dx8_vs_t *decl_vs,
                                  uint32_t vtx_size, const uint8_t *vbase,
                                  int64_t base_vertex_bytes,
                                  uint32_t pipe_prim,
                                  const void *idx_packed, uint32_t idx_stride,
                                  const D3DHAL_DP2INDEXEDTRIANGLELIST *it_flags,
                                  uint32_t prim_count, const uint8_t uv_wrap[8]) {
    uint32_t max_chunk, done = 0u;
    if (!prim_count || !vbase || !vtx_size || !ctx->vb_res_id[ctx->vb_buf_idx] || !ctx_has_fb_target(ctx)) return;
    if (vtx_size * 3u > DYN_VB_BYTES) return;
    max_chunk = INLINE_WRITE_MAX / (vtx_size * 3u);
    if (max_chunk == 0u) max_chunk = 1u;
    if (max_chunk > 256u) max_chunk = 256u;

    bind_pipeline_for_draw(ctx, fvf, L, PIPE_PRIM_TRIANGLES, NULL, decl_vs);

    while (done < prim_count) {
        uint32_t chunk = prim_count - done;
        uint32_t vcount, vbytes, vb_off, cur_vb, k;
        uint8_t *dst;
        if (chunk > max_chunk) chunk = max_chunk;
        vcount = chunk * 3u;
        vbytes = vcount * vtx_size;
        vb_off = align_up_stride(ctx->vb_cursor, vtx_size);
        if (vb_off + vbytes > DYN_VB_BYTES) {
            gpu_drain_and_reset_vb(ctx);
            vb_off = 0u;
        }
        cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
        if (ctx->vb_backing[ctx->vb_buf_idx]) {
            dst = ctx->vb_backing[ctx->vb_buf_idx] + vb_off;
        } else {
            uint32_t ndw = (vbytes + 3u) >> 2;
            uint32_t *p = cb_alloc(ctx, 12u + ndw);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw);
            p[1]  = cur_vb; p[2] = 0u; p[3] = 0u;
            p[4]  = vbytes; p[5] = 0u;
            p[6]  = vb_off; p[7] = 0u; p[8] = 0u;
            p[9]  = vbytes; p[10] = 1u; p[11] = 1u;
            p[12u + ndw - 1u] = 0u;
            dst = (uint8_t *)(p + 12u);
        }

        for (k = 0u; k < chunk; k++) {
            uint32_t ti = done + k;
            uint32_t i0, i1, i2;
            uint8_t *d0 = dst + (k * 3u + 0u) * vtx_size;
            uint8_t *d1 = dst + (k * 3u + 1u) * vtx_size;
            uint8_t *d2 = dst + (k * 3u + 2u) * vtx_size;
            if (it_flags) {
                i0 = it_flags[ti].wV1;
                i1 = it_flags[ti].wV2;
                i2 = it_flags[ti].wV3;
            } else if (idx_packed) {
                if (pipe_prim == PIPE_PRIM_TRIANGLES) {
                    i0 = read_idx_elem(idx_packed, idx_stride, ti * 3u + 0u);
                    i1 = read_idx_elem(idx_packed, idx_stride, ti * 3u + 1u);
                    i2 = read_idx_elem(idx_packed, idx_stride, ti * 3u + 2u);
                } else if (pipe_prim == PIPE_PRIM_TRIANGLE_STRIP) {
                    if (ti & 1u) {
                        i0 = read_idx_elem(idx_packed, idx_stride, ti);
                        i1 = read_idx_elem(idx_packed, idx_stride, ti + 2u);
                        i2 = read_idx_elem(idx_packed, idx_stride, ti + 1u);
                    } else {
                        i0 = read_idx_elem(idx_packed, idx_stride, ti);
                        i1 = read_idx_elem(idx_packed, idx_stride, ti + 1u);
                        i2 = read_idx_elem(idx_packed, idx_stride, ti + 2u);
                    }
                } else { /* PIPE_PRIM_TRIANGLE_FAN */
                    i0 = read_idx_elem(idx_packed, idx_stride, ti + 1u);
                    i1 = read_idx_elem(idx_packed, idx_stride, ti + 2u);
                    i2 = read_idx_elem(idx_packed, idx_stride, 0u);
                }
            } else {
                if (pipe_prim == PIPE_PRIM_TRIANGLES) {
                    i0 = ti * 3u + 0u;
                    i1 = ti * 3u + 1u;
                    i2 = ti * 3u + 2u;
                } else if (pipe_prim == PIPE_PRIM_TRIANGLE_STRIP) {
                    if (ti & 1u) {
                        i0 = ti;
                        i1 = ti + 2u;
                        i2 = ti + 1u;
                    } else {
                        i0 = ti;
                        i1 = ti + 1u;
                        i2 = ti + 2u;
                    }
                } else { /* PIPE_PRIM_TRIANGLE_FAN */
                    i0 = ti + 1u;
                    i1 = ti + 2u;
                    i2 = 0u;
                }
            }
            d3d_memcpy(d0, vbase + (ptrdiff_t)(base_vertex_bytes + (int64_t)i0 * (int64_t)vtx_size), vtx_size);
            d3d_memcpy(d1, vbase + (ptrdiff_t)(base_vertex_bytes + (int64_t)i1 * (int64_t)vtx_size), vtx_size);
            d3d_memcpy(d2, vbase + (ptrdiff_t)(base_vertex_bytes + (int64_t)i2 * (int64_t)vtx_size), vtx_size);
            unwrap_tri_uvs(d0, d1, d2, L, uv_wrap);
        }

        ctx->vb_cursor = vb_off + vbytes;
        ctx->vb_slot_epoch[ctx->vb_buf_idx] = ctx->pres_epoch;

        ctx_set_vertex_buffer1(ctx, cur_vb, vtx_size, 0u);
        cb_ensure(ctx, 13u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(ctx, vb_off / vtx_size);
        cb_push(ctx, vcount);
        cb_push(ctx, PIPE_PRIM_TRIANGLES);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, vcount - 1u);
        cb_push(ctx, 0u);

        record_draw_stats(ctx, PIPE_PRIM_TRIANGLES, vcount);
        done += chunk;
    }
}

static void draw_gpu_nonindexed(d3d_ctx_t *ctx, dp2_vb_state_t *vbs,
                                uint32_t pipe_prim, uint32_t vstart, uint32_t vcount) {
    uint32_t max_v, off = 0;
    if (!vcount || !vbs->vbase || !vbs->vtx_size) return;
    if (ctx_should_skip_point_draw(ctx, pipe_prim, vbs->layout, NULL)) return;

    if (ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, vbs->layout, uv_wrap)) {
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (vcount / 3u)
                          : ((vcount >= 3u) ? (vcount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, vbs->fvf, vbs->layout, NULL, vbs->vtx_size,
                                  vbs->vbase + vstart * vbs->vtx_size, 0,
                                  pipe_prim, NULL, 0u, NULL, pc, uv_wrap);
            return;
        }
    }

    /* Persistent static GPU VB fast path: entire draw fits directly in host VRAM! */
    if (vbs->is_static && dp2_ensure_vb(ctx, vbs, vstart, vstart + vcount - 1u)) {
        uint32_t vb_off = vbs->u_vb_off + (vstart - vbs->u_first) * vbs->vtx_size;
        uint32_t bind_off = 0u, start_vtx = 0u;
        uint32_t *p;
        if (!stride_div_exact(vb_off, vbs->vtx_size, &start_vtx)) bind_off = vb_off;
        bind_pipeline_for_draw(ctx, vbs->fvf, vbs->layout, pipe_prim, NULL, NULL);
        ctx_set_vertex_buffer1(ctx, vbs->vb_res_id, vbs->vtx_size, bind_off);
        p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = start_vtx; p[2] = vcount; p[3] = pipe_prim;
        p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
        p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vcount - 1u; p[12] = 0u;
        record_draw_stats(ctx, pipe_prim, vcount);
        return;
    }

    max_v = u32_div_stride(DYN_VB_BYTES / 2u, vbs->vtx_size);
    if (max_v < 6u) return;
    max_v -= (max_v % 6u);

    /* Oversized PIPE_PRIM_TRIANGLE_FAN chunking: preserve hub vertex V[vstart] across chunks! */
    if (pipe_prim == PIPE_PRIM_TRIANGLE_FAN && vcount > max_v) {
        uint32_t fan_off = 1u;
        const uint8_t *hub_ptr = vbs->vbase + vstart * vbs->vtx_size;
        if (!ctx->vb_res_id[ctx->vb_buf_idx] || !ctx_has_fb_target(ctx)) return;
        while (fan_off < vcount) {
            uint32_t rem = vcount - fan_off;
            uint32_t chunk = (rem > max_v - 1u) ? (max_v - 1u) : rem;
            uint32_t vc = 1u + chunk;
            uint32_t vbytes = vc * vbs->vtx_size, vb_off, cur_vb;
            uint32_t *p;
            vb_off = align_up_stride(ctx->vb_cursor, vbs->vtx_size);
            if (vb_off + vbytes > DYN_VB_BYTES) {
                gpu_drain_and_reset_vb(ctx);
                vb_off = 0u;
            }
            cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            ctx_dyn_vb_write(ctx, vb_off, hub_ptr, vbs->vtx_size);
            ctx_dyn_vb_write(ctx, vb_off + vbs->vtx_size,
                             vbs->vbase + (vstart + fan_off) * vbs->vtx_size,
                             chunk * vbs->vtx_size);

            bind_pipeline_for_draw(ctx, vbs->fvf, vbs->layout, PIPE_PRIM_TRIANGLE_FAN, NULL, NULL);
            ctx_set_vertex_buffer1(ctx, cur_vb, vbs->vtx_size, 0u);
            p = cb_alloc(ctx, 13u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
            p[1]  = u32_div_stride(vb_off, vbs->vtx_size);
            p[2]  = vc; p[3] = PIPE_PRIM_TRIANGLE_FAN;
            p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
            p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vc - 1u; p[12] = 0u;
            record_draw_stats(ctx, PIPE_PRIM_TRIANGLE_FAN, vc);
            if (chunk == rem) break;
            fan_off += chunk - 1u;
        }
        return;
    }

    while (off < vcount) {
        uint32_t rem = vcount - off;
        uint32_t vc  = (rem > max_v) ? max_v : rem;
        uint32_t cur_start = vstart + off;
        uint32_t vb_off, bind_off = 0u, start_vtx = 0u;
        uint32_t *p;
        if (!dp2_ensure_vb(ctx, vbs, cur_start, cur_start + vc - 1u)) return;

        bind_pipeline_for_draw(ctx, vbs->fvf, vbs->layout, pipe_prim, NULL, NULL);
        vb_off = vbs->u_vb_off + (cur_start - vbs->u_first) * vbs->vtx_size;
        if (!stride_div_exact(vb_off, vbs->vtx_size, &start_vtx)) bind_off = vb_off;

        ctx_set_vertex_buffer1(ctx, vbs->vb_res_id, vbs->vtx_size, bind_off);
        p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = start_vtx; p[2] = vc; p[3] = pipe_prim;
        p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
        p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vc - 1u; p[12] = 0u;

        record_draw_stats(ctx, pipe_prim, vc);

        if (vc == rem) break;
        if (pipe_prim == PIPE_PRIM_TRIANGLE_STRIP) {
            off += vc - 2u;
        } else if (pipe_prim == PIPE_PRIM_LINE_STRIP) {
            off += vc - 1u;
        } else {
            off += vc;
        }
    }
}

static void draw_gpu_immediate(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                               uint32_t vtx_size, const uint8_t *vsrc,
                               uint32_t pipe_prim, uint32_t vcount) {
    uint32_t vbytes = vcount * vtx_size, vb_off, cur_vb;
    if (!vcount || !vsrc || !vtx_size || !ctx->vb_res_id[ctx->vb_buf_idx] || !ctx_has_fb_target(ctx)) return;
    if (ctx_should_skip_point_draw(ctx, pipe_prim, L, NULL)) return;

    if (ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, L, uv_wrap)) {
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (vcount / 3u)
                          : ((vcount >= 3u) ? (vcount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, fvf, L, NULL, vtx_size, vsrc, 0,
                                  pipe_prim, NULL, 0u, NULL, pc, uv_wrap);
            return;
        }
    }
    if (vbytes > DYN_VB_BYTES) return;
    vb_off = align_up_stride(ctx->vb_cursor, vtx_size);
    if (vb_off + vbytes > DYN_VB_BYTES) {
        gpu_drain_and_reset_vb(ctx);
        vb_off = 0u;
    }
    cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
    ctx_dyn_vb_write(ctx, vb_off, vsrc, vbytes);

    bind_pipeline_for_draw(ctx, fvf, L, pipe_prim, NULL, NULL);

    ctx_set_vertex_buffer1(ctx, cur_vb, vtx_size, 0u);
    {
        uint32_t *p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = u32_div_stride(vb_off, vtx_size);
        p[2]  = vcount; p[3] = pipe_prim;
        p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
        p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vcount - 1u; p[12] = 0u;
    }

    record_draw_stats(ctx, pipe_prim, vcount);
}

static void emit_gpu_indexed_draw(d3d_ctx_t *ctx, dp2_vb_state_t *vbs,
                                  uint32_t pipe_prim, uint32_t vb_off,
                                  uint32_t ib_res_id, uint32_t ib_off, uint32_t icount,
                                  int32_t index_bias, uint32_t min_idx, uint32_t max_idx,
                                  uint32_t index_size) {
    uint32_t bind_off = 0u, q = 0u;
    int32_t eff_bias = index_bias;
    uint32_t *p;
    if (ctx_should_skip_point_draw(ctx, pipe_prim, vbs->layout, NULL)) return;
    if (vb_off != 0u) {
        if (stride_div_exact(vb_off, vbs->vtx_size, &q)) eff_bias += (int32_t)q;
        else                                             bind_off  = vb_off;
    }
    bind_pipeline_for_draw(ctx, vbs->fvf, vbs->layout, pipe_prim, NULL, NULL);

    ctx_set_vertex_buffer1(ctx, vbs->vb_res_id, vbs->vtx_size, bind_off);
    ctx_set_index_buffer(ctx, ib_res_id, index_size, ib_off);

    p = cb_alloc(ctx, 13u);
    p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
    p[1]  = 0u;
    p[2]  = icount;
    p[3]  = pipe_prim;
    p[4]  = 1u;
    p[5]  = 0u;
    p[6]  = (uint32_t)eff_bias;
    p[7]  = 0u; p[8] = 0u; p[9] = 0u;
    p[10] = min_idx;
    p[11] = max_idx;
    p[12] = 0u;

    record_draw_stats(ctx, pipe_prim, icount);
}

void *begin_ib_write(d3d_ctx_t *ctx, uint32_t ib_off, uint32_t ibytes,
                            int *out_inline, uint32_t *out_ndw) {
    uint8_t idx = ctx->ib_buf_idx;
    uint8_t *backing = ctx->ib_backing[idx];
    if (__builtin_expect(backing != NULL, 1)) {
        *out_inline = 2; /* Zero-copy PR_SHARED backing -> coalesced VIRGL_CCMD_TRANSFER3D */
        *out_ndw    = 0u;
        return (void *)(backing + ib_off);
    }
    if (ibytes <= INLINE_WRITE_MAX) {
        uint32_t cur_ib = ctx->ib_res_id[idx];
        uint32_t ndw = (ibytes + 3u) >> 2;
        uint32_t *p = cb_alloc(ctx, 12u + ndw);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_RESOURCE_INLINE_WRITE, 0u, 11u + ndw);
        p[1]  = cur_ib; p[2] = 0u; p[3] = 0u;
        p[4]  = ibytes; p[5] = 0u;
        p[6]  = ib_off; p[7] = 0u; p[8] = 0u;
        p[9]  = ibytes; p[10] = 1u; p[11] = 1u;
        p[12u + ndw - 1u] = 0u;
        *out_inline = 1;
        *out_ndw    = ndw;
        return (void *)(p + 12u);
    }
    if (slot_epoch_busy(ctx->ib_slot_epoch[0], ctx->pres_done_epoch)) {
        cb_flush_ex(ctx, 1);
    }
    *out_inline = 0;
    *out_ndw    = 0u;
    return (void *)(ctx->ib_backing[0] + ib_off);
}

void end_ib_write(d3d_ctx_t *ctx, uint32_t ib_off, uint32_t ibytes,
                         int is_inline, uint32_t ndw) {
    uint8_t idx = ctx->ib_buf_idx;
    (void)ndw;
    if (is_inline == 0) {
        uint32_t cur_ib = ctx->ib_res_id[idx];
        cb_inline_write_buf_chunked(ctx, cur_ib, ib_off, ctx->ib_backing[0] + ib_off, ibytes);
    }
    ctx->ib_slot_epoch[idx] = ctx->pres_epoch;
    ctx->ib_cursor = ib_off + ((ibytes + 15u) & ~15u);
}

static void draw_gpu_indexed_packed(d3d_ctx_t *ctx, dp2_vb_state_t *vbs,
                                    uint32_t pipe_prim, uint32_t vstart,
                                    const WORD *src_idx, uint32_t icount) {
    uint32_t min_i = 0xFFFFu, max_i = 0u, k, ibytes = icount * 2u, ib_off, vb_off, ndw = 0;
    int is_inline = 0;
    uint16_t *dst;
    if (!icount || !src_idx || !vbs->vbase || !vbs->vtx_size || !ctx_has_fb_target(ctx)) return;

    if (ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, vbs->layout, uv_wrap)) {
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (icount / 3u)
                          : ((icount >= 3u) ? (icount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, vbs->fvf, vbs->layout, NULL, vbs->vtx_size,
                                  vbs->vbase + vstart * vbs->vtx_size, 0,
                                  pipe_prim, src_idx, 2u, NULL, pc, uv_wrap);
            return;
        }
    }
    if (ibytes > DYN_IB_BYTES || !ctx->ib_res_id[ctx->ib_buf_idx]) return;
    for (k = 0; k < icount; k++) {
        uint32_t v = src_idx[k];
        if (v < min_i) min_i = v;
        if (v > max_i) max_i = v;
    }
    if (!dp2_ensure_vb(ctx, vbs, vstart + min_i, vstart + max_i)) return;
    if (ctx->ib_cursor + ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);

    ib_off = ctx->ib_cursor;
    dst = (uint16_t *)begin_ib_write(ctx, ib_off, ibytes, &is_inline, &ndw);
    if (vstart >= vbs->u_first) {
        vb_off = vbs->u_vb_off + (vstart - vbs->u_first) * vbs->vtx_size;
        d3d_memcpy(dst, src_idx, ibytes);
        end_ib_write(ctx, ib_off, ibytes, is_inline, ndw);
        emit_gpu_indexed_draw(ctx, vbs, pipe_prim, vb_off,
                              ctx->ib_res_id[ctx->ib_buf_idx], ib_off, icount, 0, min_i, max_i, 2u);
    } else {
        uint32_t sub = vbs->u_first - vstart;
        vb_off = vbs->u_vb_off;
        for (k = 0; k < icount; k++) dst[k] = (uint16_t)((uint32_t)src_idx[k] - sub);
        end_ib_write(ctx, ib_off, ibytes, is_inline, ndw);
        emit_gpu_indexed_draw(ctx, vbs, pipe_prim, vb_off,
                              ctx->ib_res_id[ctx->ib_buf_idx], ib_off, icount, 0, min_i - sub, max_i - sub, 2u);
    }
}

static void draw_gpu_indexed_trilist_flags(d3d_ctx_t *ctx, dp2_vb_state_t *vbs,
                                           const D3DHAL_DP2INDEXEDTRIANGLELIST *it, uint32_t tricnt) {
    uint32_t min_i = 0xFFFFu, max_i = 0u, i, icount = tricnt * 3u, ibytes = icount * 2u;
    uint32_t ib_off, vb_off, sub, ndw = 0;
    int is_inline = 0;
    uint16_t *dst;
    if (!tricnt || !it || !vbs->vbase || !vbs->vtx_size || !ctx_has_fb_target(ctx)) return;

    if (ctx->wrap_active_mask != 0u) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, vbs->layout, uv_wrap)) {
            draw_gpu_wrapped_tris(ctx, vbs->fvf, vbs->layout, NULL, vbs->vtx_size,
                                  vbs->vbase, 0, PIPE_PRIM_TRIANGLES, NULL, 0u, it, tricnt, uv_wrap);
            return;
        }
    }
    if (ibytes > DYN_IB_BYTES || !ctx->ib_res_id[ctx->ib_buf_idx]) return;
    for (i = 0; i < tricnt; i++) {
        uint32_t a = it[i].wV1, b = it[i].wV2, c = it[i].wV3;
        if (a < min_i) min_i = a;
        if (a > max_i) max_i = a;
        if (b < min_i) min_i = b;
        if (b > max_i) max_i = b;
        if (c < min_i) min_i = c;
        if (c > max_i) max_i = c;
    }
    if (!dp2_ensure_vb(ctx, vbs, min_i, max_i)) return;
    if (ctx->ib_cursor + ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);

    ib_off = ctx->ib_cursor;
    sub    = vbs->u_first;
    vb_off = vbs->u_vb_off;
    dst    = (uint16_t *)begin_ib_write(ctx, ib_off, ibytes, &is_inline, &ndw);
    for (i = 0; i < tricnt; i++) {
        dst[i * 3u + 0u] = (uint16_t)((uint32_t)it[i].wV1 - sub);
        dst[i * 3u + 1u] = (uint16_t)((uint32_t)it[i].wV2 - sub);
        dst[i * 3u + 2u] = (uint16_t)((uint32_t)it[i].wV3 - sub);
    }
    end_ib_write(ctx, ib_off, ibytes, is_inline, ndw);
    emit_gpu_indexed_draw(ctx, vbs, PIPE_PRIM_TRIANGLES, vb_off,
                          ctx->ib_res_id[ctx->ib_buf_idx], ib_off, icount, 0, min_i - sub, max_i - sub, 2u);
}

/* [P1-16] Lazily create dedicated VirGL pipeline objects for scissored sub-rect clear quads */
static void ctx_ensure_clear_objs(d3d_ctx_t *ctx) {
    int i, m;
    if (ctx->clear_vs) return;

    ctx->clear_vs = ctx->next_handle++;
    cb_create_shader(ctx, ctx->clear_vs, PIPE_SHADER_VERTEX,
                     "VERT\n"
                     "DCL IN[0]\n"
                     "DCL OUT[0], POSITION\n"
                     "MOV OUT[0], IN[0]\n"
                     "END\n");

    ctx->clear_fs = ctx->next_handle++;
    cb_create_shader(ctx, ctx->clear_fs, PIPE_SHADER_FRAGMENT,
                     "FRAG\n"
                     "PROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\n"
                     "DCL OUT[0], COLOR\n"
                     "DCL CONST[0]\n"
                     "MOV OUT[0], CONST[0]\n"
                     "END\n");

    ctx->clear_ve = ctx->next_handle++;
    cb_ensure(ctx, 6u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 5u));
    cb_push(ctx, ctx->clear_ve);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, PIPE_FORMAT_R32G32B32A32_FLOAT);

    ctx->clear_rs = ctx->next_handle++;
    cb_ensure(ctx, 10u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_RASTERIZER, 9u));
    cb_push(ctx, ctx->clear_rs);
    cb_push(ctx, VGL_RS_S0(0u, PIPE_FACE_NONE, PIPE_POLYGON_MODE_FILL, 0u));
    cb_push(ctx, f2u(1.0f));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, f2u(1.0f));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);

    for (i = 0; i < 2; i++) {
        uint32_t s2 = VGL_BLEND_S2(0u, PIPE_BLEND_ADD, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO,
                                   PIPE_BLEND_ADD, PIPE_BLENDFACTOR_ONE, PIPE_BLENDFACTOR_ZERO,
                                   i ? 0xFu : 0x0u);
        int z;
        ctx->clear_blend[i] = ctx->next_handle++;
        cb_ensure(ctx, 12u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
        cb_push(ctx, ctx->clear_blend[i]);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, s2);
        for (z = 0; z < 7; z++) cb_push(ctx, 0u);
    }

    for (m = 0; m < 4; m++) {
        uint32_t cz = (m & 1) ? 1u : 0u;
        uint32_t cs = (m & 2) ? 1u : 0u;
        uint32_t s0 = VGL_DSA_S0(cz, cz, PIPE_FUNC_ALWAYS, 0u, PIPE_FUNC_ALWAYS);
        uint32_t s1 = cs ? VGL_DSA_S1(1u, PIPE_FUNC_ALWAYS, PIPE_STENCIL_OP_REPLACE,
                                      PIPE_STENCIL_OP_REPLACE, PIPE_STENCIL_OP_REPLACE,
                                      0xFFu, 0xFFu) : 0u;
        ctx->clear_dsa[m] = ctx->next_handle++;
        cb_ensure(ctx, 6u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
        cb_push(ctx, ctx->clear_dsa[m]);
        cb_push(ctx, s0);
        cb_push(ctx, s1);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
    }
}

static void ctx_do_clear(d3d_ctx_t *ctx, DWORD flags, DWORD fill_color, float fill_depth,
                         DWORD fill_stencil, DWORD nrects, const RECT *rects) {
    int has_zs = (ctx->zs_surf != NULL && ctx->active_zs_surf_h != 0u) ? 1 : 0;
    uint32_t s_max = ctx_zs_stencil_mask(ctx);
    uint32_t pmask = 0u, color_clear_mask = 0u;
    float r = (float)((fill_color >> 16) & 0xFFu) / 255.0f;
    float g = (float)((fill_color >>  8) & 0xFFu) / 255.0f;
    float b = (float)((fill_color      ) & 0xFFu) / 255.0f;
    float a = (float)((fill_color >> 24) & 0xFFu) / 255.0f;
    RECT vp_rect;
    const RECT *eff_rects;
    DWORD eff_n, i;
    int32_t clip_x1 = 0, clip_y1 = 0;
    int32_t clip_x2 = (int32_t)ctx->rt_w, clip_y2 = (int32_t)ctx->rt_h;
    int is_full_rt = 0, want_srgb_clear = 0, has_mismatched_fb_sz = 0;

    if (!ctx_has_fb_target(ctx)) return;
    if (flags & D3DCLEAR_TARGET) {
        color_clear_mask = ctx->dx9 ? viogpu_dx9_get_rt_clear_mask(ctx)
                                    : (ctx->active_rt_res_id ? PIPE_CLEAR_COLOR0 : 0u);
        pmask |= color_clear_mask;
    }
    if ((flags & D3DCLEAR_ZBUFFER) && has_zs) pmask |= PIPE_CLEAR_DEPTH;
    if ((flags & D3DCLEAR_STENCIL) && has_zs) pmask |= PIPE_CLEAR_STENCIL;
    if (!pmask) return;

    /* [DX9] Windows D3D9 hardware applies D3DRS_SRGBWRITEENABLE during Clear()!
     * OpenGL glClear() (VIRGL_CCMD_CLEAR) writes linear values directly, so when
     * SRGBWRITEENABLE is active we route color clears through the GPU clear_fs quad! */
    if (ctx->dx9 && color_clear_mask && ctx->rs[MY_D3DRS_SRGBWRITEENABLE]) {
        want_srgb_clear = 1;
    }
    if (ctx->fb_dirty) ctx_bind_fb(ctx);

    /* [DX9] Detect oversized MRTs / depth-stencil AND compute unclamped clear bounds
     * (viewport + scissor without clamping to RT0) so oversized clears respect viewport! */
    int32_t uclip_x1 = 0, uclip_y1 = 0, uclip_x2 = 0x3FFFFFFF, uclip_y2 = 0x3FFFFFFF;
    if (ctx->dx9) {
        uint32_t mi;
        if ((pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) && ctx->zs_surf &&
            (ctx->zs_surf->width > ctx->rt_w || ctx->zs_surf->height > ctx->rt_h)) {
            has_mismatched_fb_sz = 1;
        }
        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
            if ((color_clear_mask & (PIPE_CLEAR_COLOR0 << mi)) && ctx->dx9->mrt_surf[mi] &&
                (ctx->dx9->mrt_surf[mi]->width > ctx->rt_w || ctx->dx9->mrt_surf[mi]->height > ctx->rt_h)) {
                has_mismatched_fb_sz = 1;
            }
        }
    }

    if (flags & MY_D3DCLEAR_COMPUTERECTS) {
        uint32_t vx = ctx->vp_x, vy = ctx->vp_y;
        uint32_t vw = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
        uint32_t vh = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
        if ((int32_t)vx > clip_x1)  clip_x1  = (int32_t)vx;
        if ((int32_t)vy > clip_y1)  clip_y1  = (int32_t)vy;
        if ((int32_t)(vx + vw) < clip_x2)  clip_x2  = (int32_t)(vx + vw);
        if ((int32_t)(vy + vh) < clip_y2)  clip_y2  = (int32_t)(vy + vh);
        if ((int32_t)vx > uclip_x1) uclip_x1 = (int32_t)vx;
        if ((int32_t)vy > uclip_y1) uclip_y1 = (int32_t)vy;
        if ((int32_t)(vx + vw) < uclip_x2) uclip_x2 = (int32_t)(vx + vw);
        if ((int32_t)(vy + vh) < uclip_y2) uclip_y2 = (int32_t)(vy + vh);
    }
    if (ctx->dx9 && ctx->rs[MY_D3DRS_SCISSORTESTENABLE] && ctx->dx9->scissor_set) {
        const RECTL *sr = &ctx->dx9->scissor_rect;
        if (sr->left   > clip_x1)  clip_x1  = sr->left;
        if (sr->top    > clip_y1)  clip_y1  = sr->top;
        if (sr->right  < clip_x2)  clip_x2  = sr->right;
        if (sr->bottom < clip_y2)  clip_y2  = sr->bottom;
        if (sr->left   > uclip_x1) uclip_x1 = sr->left;
        if (sr->top    > uclip_y1) uclip_y1 = sr->top;
        if (sr->right  < uclip_x2) uclip_x2 = sr->right;
        if (sr->bottom < uclip_y2) uclip_y2 = sr->bottom;
    }

    /* [P1-16] Per DX7 spec, nrects == 0 defaults to active viewport (vp_x, vp_y, vp_w, vp_h)! */
    if (nrects == 0 || !rects) {
        uint32_t vx = ctx->vp_x, vy = ctx->vp_y;
        uint32_t vw = ctx->vp_w ? ctx->vp_w : ctx->rt_w;
        uint32_t vh = ctx->vp_h ? ctx->vp_h : ctx->rt_h;
        vp_rect.left   = (LONG)vx;
        vp_rect.top    = (LONG)vy;
        vp_rect.right  = (LONG)(vx + vw);
        vp_rect.bottom = (LONG)(vy + vh);
        eff_rects = &vp_rect;
        eff_n     = 1u;
    } else {
        eff_rects = rects;
        eff_n     = nrects;
    }

    if (eff_n == 1u && !want_srgb_clear) {
        int32_t x1 = eff_rects[0].left, y1 = eff_rects[0].top;
        int32_t x2 = eff_rects[0].right, y2 = eff_rects[0].bottom;
        if (x1 < clip_x1) x1 = clip_x1;
        if (y1 < clip_y1) y1 = clip_y1;
        if (x2 > clip_x2) x2 = clip_x2;
        if (y2 > clip_y2) y2 = clip_y2;
        if (x1 <= 0 && y1 <= 0 && x2 >= (int32_t)ctx->rt_w && y2 >= (int32_t)ctx->rt_h) {
            is_full_rt = 1;
        }
    }

    if (is_full_rt) {
        /* Ultra-fast Gallium full-RT clear */
        union { double d; uint32_t u[2]; } du;
        int skip_sc = (!ctx->vp_dirty && ctx->vp_x == 0u && ctx->vp_y == 0u &&
                       ctx->vp_w == ctx->rt_w && ctx->vp_h == ctx->rt_h &&
                       !(ctx->dx9 && ctx->rs[MY_D3DRS_SCISSORTESTENABLE]) &&
                       !has_mismatched_fb_sz) ? 1 : 0;
        du.d = (double)fill_depth;
        if (color_clear_mask) {
            if (ctx->bound_blend_cmask != 0xFu ||
                (ctx->rs[MY_D3DRS_COLORWRITEENABLE] & 0xFu) != 0xFu ||
                (ctx->dx9 && ctx->dx9->mrt_bound_mask > 1u)) {
                ctx_ensure_clear_objs(ctx);
                if (ctx->bound_blend != ctx->clear_blend[1]) {
                    cb_ensure(ctx, 2u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
                    cb_push(ctx, ctx->clear_blend[1]);
                    ctx->bound_blend       = ctx->clear_blend[1];
                    ctx->bound_blend_cmask = 0xFu;
                    ctx->dirty            |= CTX_DIRTY_BLEND;
                }
            }
            ctx->rt_needs_upload = 0;
            if (ctx->dx9) ctx->dx9->mrt_needs_upload_mask = 0u;
            ctx_mark_rt_dirty_3d(ctx);
        }
        if (pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) {
            int has_st = (ctx->zs_surf && (ctx->zs_surf->ddpf.dwFlags & DDPF_STENCILBUFFER)) ? 1 : 0;
            if (ctx->zs_needs_upload && has_st &&
                (pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) != (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) {
                ctx_upload_zs_from_ddraw(ctx);
            } else {
                ctx->zs_needs_upload = 0;
            }
            ctx_mark_zs_dirty_3d(ctx);
        }
        cb_ensure(ctx, 13u);
        if (!skip_sc) {
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
            cb_push(ctx, 0u);
            cb_push(ctx, 0u);
            cb_push(ctx, (ctx->rt_w & 0xFFFFu) | ((ctx->rt_h & 0xFFFFu) << 16));
        }
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
        cb_push(ctx, pmask);
        cb_push(ctx, f2u(r)); cb_push(ctx, f2u(g)); cb_push(ctx, f2u(b)); cb_push(ctx, f2u(a));
        cb_push(ctx, du.u[0]); cb_push(ctx, du.u[1]);
        cb_push(ctx, fill_stencil & s_max);
        if (!skip_sc) ctx->vp_dirty = 1;
        /* [DX9] Clear oversized MRTs 1..3 and/or oversized depth-stencil ONLY when the active
         * viewport/rect extends past RT0 (respecting viewport/scissor so smaller RT0+VP clears
         * never wipe untouched regions of a larger Z-buffer!). */
        if (has_mismatched_fb_sz && ctx->dx9) {
            int32_t ux1 = eff_rects[0].left,  uy1 = eff_rects[0].top;
            int32_t ux2 = eff_rects[0].right, uy2 = eff_rects[0].bottom;
            if (ux1 < uclip_x1) ux1 = uclip_x1;
            if (uy1 < uclip_y1) uy1 = uclip_y1;
            if (ux2 > uclip_x2) ux2 = uclip_x2;
            if (uy2 > uclip_y2) uy2 = uclip_y2;
            if (ux2 > (int32_t)ctx->rt_w || uy2 > (int32_t)ctx->rt_h) {
                uint32_t mi;
                for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
                    d3d_surf_t *ms = ctx->dx9->mrt_surf[mi];
                    if ((color_clear_mask & (PIPE_CLEAR_COLOR0 << mi)) && ms && ctx->dx9->mrt_surf_h[mi] &&
                        (ms->width > ctx->rt_w || ms->height > ctx->rt_h) &&
                        ux1 <= 0 && uy1 <= 0 && ux2 >= (int32_t)ms->width && uy2 >= (int32_t)ms->height) {
                        cb_ensure(ctx, 17u);
                        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
                        cb_push(ctx, 1u); cb_push(ctx, 0u); cb_push(ctx, ctx->dx9->mrt_surf_h[mi]);
                        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
                        cb_push(ctx, 0u); cb_push(ctx, 0u);
                        cb_push(ctx, (ms->width & 0xFFFFu) | ((ms->height & 0xFFFFu) << 16));
                        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
                        cb_push(ctx, PIPE_CLEAR_COLOR0);
                        cb_push(ctx, f2u(r)); cb_push(ctx, f2u(g)); cb_push(ctx, f2u(b)); cb_push(ctx, f2u(a));
                        cb_push(ctx, du.u[0]); cb_push(ctx, du.u[1]);
                        cb_push(ctx, fill_stencil & s_max);
                        ctx->fb_dirty = 1;
                        ctx->vp_dirty = 1;
                    }
                }
                if ((pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) && ctx->zs_surf && ctx->active_zs_surf_h &&
                    (ctx->zs_surf->width > ctx->rt_w || ctx->zs_surf->height > ctx->rt_h) &&
                    ux1 <= 0 && uy1 <= 0 && ux2 >= (int32_t)ctx->zs_surf->width && uy2 >= (int32_t)ctx->zs_surf->height) {
                    uint32_t zpm = pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL);
                    cb_ensure(ctx, 16u);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
                    cb_push(ctx, 0u); cb_push(ctx, ctx->active_zs_surf_h);
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
                    cb_push(ctx, 0u); cb_push(ctx, 0u);
                    cb_push(ctx, (ctx->zs_surf->width & 0xFFFFu) | ((ctx->zs_surf->height & 0xFFFFu) << 16));
                    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
                    cb_push(ctx, zpm);
                    cb_push(ctx, f2u(r)); cb_push(ctx, f2u(g)); cb_push(ctx, f2u(b)); cb_push(ctx, f2u(a));
                    cb_push(ctx, du.u[0]); cb_push(ctx, du.u[1]);
                    cb_push(ctx, fill_stencil & s_max);
                    ctx->fb_dirty = 1;
                    ctx->vp_dirty = 1;
                }
            }
        }
        return;
    }

    /* [P1-16] Sub-rect clear: Gallium VIRGL_CCMD_CLEAR ignores scissor -> emit scissored quad! */
    {
        float cz = fill_depth, ndc_z;
        float qv[16];
        uint32_t vb_off, cur_vb, cb_h, dsa_h;
        int any_drawn = 0;

        for (i = 0; i < eff_n; i++) {
            int32_t x1 = eff_rects[i].left, y1 = eff_rects[i].top;
            int32_t x2 = eff_rects[i].right, y2 = eff_rects[i].bottom;
            if (x1 < clip_x1) x1 = clip_x1;
            if (y1 < clip_y1) y1 = clip_y1;
            if (x2 > clip_x2) x2 = clip_x2;
            if (y2 > clip_y2) y2 = clip_y2;
            if (x2 > x1 && y2 > y1) { any_drawn = 1; break; }
        }
        if (!any_drawn || !ctx->vb_res_id[ctx->vb_buf_idx]) {
            return;
        }

        if (color_clear_mask && ctx->rt_needs_upload) ctx_upload_rt_from_ddraw(ctx);
        if (color_clear_mask && ctx->dx9 && ctx->dx9->mrt_needs_upload_mask) viogpu_dx9_upload_dirty_mrts(ctx);
        if ((pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) && ctx->zs_needs_upload) {
            ctx_upload_zs_from_ddraw(ctx);
        }

        ctx_ensure_clear_objs(ctx);

        if (cz < 0.0f) cz = 0.0f;
        if (cz > 1.0f) cz = 1.0f;
        ndc_z = cz * 2.0f - 1.0f;

        qv[0]  = -1.0f; qv[1]  = -1.0f; qv[2]  = ndc_z; qv[3]  = 1.0f;
        qv[4]  =  1.0f; qv[5]  = -1.0f; qv[6]  = ndc_z; qv[7]  = 1.0f;
        qv[8]  = -1.0f; qv[9]  =  1.0f; qv[10] = ndc_z; qv[11] = 1.0f;
        qv[12] =  1.0f; qv[13] =  1.0f; qv[14] = ndc_z; qv[15] = 1.0f;

        vb_off = (ctx->vb_cursor + 15u) & ~15u;
        if (vb_off + 64u > DYN_VB_BYTES) {
            gpu_drain_and_reset_vb(ctx);
            vb_off = 0u;
        }
        cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
        ctx_dyn_vb_write(ctx, vb_off, qv, 64u);

        cb_h  = ctx->clear_blend[color_clear_mask ? 1 : 0];
        dsa_h = ctx->clear_dsa[((pmask & PIPE_CLEAR_DEPTH) ? 1 : 0) |
                               ((pmask & PIPE_CLEAR_STENCIL) ? 2 : 0)];

        cb_ensure(ctx, 36u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
        cb_push(ctx, 0u);
        cb_push(ctx, f2u((float)ctx->rt_w * 0.5f));
        cb_push(ctx, f2u(-(float)ctx->rt_h * 0.5f));
        cb_push(ctx, f2u(0.5f));
        cb_push(ctx, f2u((float)ctx->rt_w * 0.5f));
        cb_push(ctx, f2u((float)ctx->rt_h * 0.5f));
        cb_push(ctx, f2u(0.5f));

        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));
        cb_push(ctx, cb_h);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));
        cb_push(ctx, dsa_h);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));
        cb_push(ctx, ctx->clear_rs);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u));
        cb_push(ctx, ctx->clear_ve);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(ctx, ctx->clear_vs);
        cb_push(ctx, PIPE_SHADER_VERTEX);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u));
        cb_push(ctx, ctx->clear_fs);
        cb_push(ctx, PIPE_SHADER_FRAGMENT);

        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0u, 6u));
        cb_push(ctx, PIPE_SHADER_FRAGMENT);
        cb_push(ctx, 0u);
        cb_push(ctx, f2u(r)); cb_push(ctx, f2u(g)); cb_push(ctx, f2u(b)); cb_push(ctx, f2u(a));

        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
        cb_push(ctx, 16u);
        cb_push(ctx, vb_off);
        cb_push(ctx, cur_vb);

        if (pmask & PIPE_CLEAR_STENCIL) {
            uint32_t sref = fill_stencil & s_max;
            uint32_t packed = sref | (sref << 8);
            cb_ensure(ctx, 2u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_STENCIL_REF, 0u, 1u));
            cb_push(ctx, packed);
            ctx->bound_stencil_ref = packed;
        }

        for (i = 0; i < eff_n; i++) {
            int32_t x1 = eff_rects[i].left, y1 = eff_rects[i].top;
            int32_t x2 = eff_rects[i].right, y2 = eff_rects[i].bottom;
            if (x1 < clip_x1) x1 = clip_x1;
            if (y1 < clip_y1) y1 = clip_y1;
            if (x2 > clip_x2) x2 = clip_x2;
            if (y2 > clip_y2) y2 = clip_y2;
            if (x2 <= x1 || y2 <= y1) continue;

            cb_ensure(ctx, 17u);
            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_SCISSOR_STATE, 0u, 3u));
            cb_push(ctx, 0u);
            cb_push(ctx, ((uint32_t)x1 & 0xFFFFu) | (((uint32_t)y1 & 0xFFFFu) << 16));
            cb_push(ctx, ((uint32_t)x2 & 0xFFFFu) | (((uint32_t)y2 & 0xFFFFu) << 16));

            cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
            cb_push(ctx, 0u);
            cb_push(ctx, 4u);
            cb_push(ctx, PIPE_PRIM_TRIANGLE_STRIP);
            cb_push(ctx, 0u);
            cb_push(ctx, 0u);
            cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u); cb_push(ctx, 0u);
            cb_push(ctx, 3u);
            cb_push(ctx, 0u);
        }

        /* Update tracked bindings so next normal draw re-binds cleanly */
        ctx->bound_blend         = cb_h;
        ctx->bound_blend_cmask   = color_clear_mask ? 0xFu : 0x0u;
        ctx->bound_dsa           = dsa_h;
        ctx->bound_rs            = ctx->clear_rs;
        ctx->bound_ve            = ctx->clear_ve;
        ctx->bound_vs            = ctx->clear_vs;
        ctx->bound_fs            = ctx->clear_fs;
        ctx->bound_vb_n          = 0u;
        ctx->fs_const_valid      = 0;
        ctx->fs_const_uploaded_n = 0u;
        ctx->fs_bump_dirty       = 1;
        ctx->fs_fog_dirty        = 1;
        ctx->vp_dirty            = 1;
        ctx->dirty              |= CTX_DIRTY_BLEND | CTX_DIRTY_DSA | CTX_DIRTY_RS | CTX_DIRTY_VE |
                                   CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS | CTX_DIRTY_VS_PROG | CTX_DIRTY_PS_PROG;
        if (color_clear_mask) {
            ctx_mark_rt_dirty_3d(ctx);
        }
        if (pmask & (PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL)) {
            ctx_mark_zs_dirty_3d(ctx);
        }
    }
}

static void ctx_init_defaults(d3d_ctx_t *ctx) {
    int s;
    d3d_zero(ctx->rs, sizeof(ctx->rs));
    d3d_zero(ctx->tss, sizeof(ctx->tss));

    ctx->rs[D3DRENDERSTATE_ZENABLE]          = (ctx->zs_surf != NULL) ? 1u : 0u;
    ctx->rs[D3DRENDERSTATE_ZWRITEENABLE]     = 1u;
    ctx->rs[D3DRENDERSTATE_ZFUNC]            = D3DCMP_LESSEQUAL;
    ctx->rs[D3DRENDERSTATE_FILLMODE]         = D3DFILL_SOLID;
    ctx->rs[D3DRENDERSTATE_SHADEMODE]        = D3DSHADE_GOURAUD;
    ctx->rs[D3DRENDERSTATE_LASTPIXEL]        = 1u;
    ctx->rs[D3DRENDERSTATE_CULLMODE]         = D3DCULL_CCW;
    ctx->rs[D3DRENDERSTATE_ALPHABLENDENABLE] = 0u;
    ctx->rs[D3DRENDERSTATE_SRCBLEND]         = D3DBLEND_ONE;
    ctx->rs[D3DRENDERSTATE_DESTBLEND]        = D3DBLEND_ZERO;
    ctx->rs[D3DRENDERSTATE_ALPHATESTENABLE]  = 0u;
    ctx->rs[D3DRENDERSTATE_ALPHAREF]         = 0u;
    ctx->rs[D3DRENDERSTATE_ALPHAFUNC]        = D3DCMP_ALWAYS;
    ctx->rs[D3DRENDERSTATE_TEXTUREFACTOR]    = 0xFFFFFFFFu;
    ctx->rs[D3DRENDERSTATE_STENCILENABLE]    = 0u;
    ctx->rs[D3DRENDERSTATE_STENCILFAIL]      = D3DSTENCILOP_KEEP;
    ctx->rs[D3DRENDERSTATE_STENCILZFAIL]     = D3DSTENCILOP_KEEP;
    ctx->rs[D3DRENDERSTATE_STENCILPASS]      = D3DSTENCILOP_KEEP;
    ctx->rs[D3DRENDERSTATE_STENCILFUNC]      = D3DCMP_ALWAYS;
    ctx->rs[D3DRENDERSTATE_STENCILREF]       = 0u;
    ctx->rs[D3DRENDERSTATE_STENCILMASK]      = 0xFFFFFFFFu;
    ctx->rs[D3DRENDERSTATE_STENCILWRITEMASK] = 0xFFFFFFFFu;
    ctx->rs[D3DRENDERSTATE_FOGENABLE]        = 0u;
    ctx->rs[D3DRENDERSTATE_FOGCOLOR]         = 0u;
    ctx->rs[D3DRENDERSTATE_FOGSTART]         = f2u(0.0f);
    ctx->rs[D3DRENDERSTATE_FOGEND]           = f2u(1.0f);
    ctx->rs[D3DRENDERSTATE_FOGDENSITY]       = f2u(1.0f);
    ctx->rs[D3DRENDERSTATE_RANGEFOGENABLE]   = 0u;
    ctx->rs[D3DRENDERSTATE_CLIPPING]         = 1u;
    ctx->rs[D3DRENDERSTATE_LIGHTING]         = 1u;
    ctx->rs[D3DRENDERSTATE_COLORVERTEX]      = 1u;
    ctx->rs[D3DRENDERSTATE_LOCALVIEWER]      = 1u;
    ctx->rs[D3DRENDERSTATE_NORMALIZENORMALS] = 0u;
    ctx->rs[D3DRENDERSTATE_DIFFUSEMATERIALSOURCE]  = D3DMCS_COLOR1;
    ctx->rs[D3DRENDERSTATE_SPECULARMATERIALSOURCE] = D3DMCS_COLOR2;
    ctx->rs[D3DRENDERSTATE_AMBIENTMATERIALSOURCE]  = D3DMCS_MATERIAL;
    ctx->rs[D3DRENDERSTATE_EMISSIVEMATERIALSOURCE] = D3DMCS_MATERIAL;
    ctx->rs[D3DRENDERSTATE_VERTEXBLEND]            = 0u;
    ctx->rs[MY_D3DRS_POINTSIZE]                    = f2u(1.0f);
    ctx->rs[MY_D3DRS_POINTSIZE_MIN]                = f2u(0.0f);
    ctx->rs[MY_D3DRS_POINTSIZE_MAX]                = f2u(64.0f);
    ctx->rs[MY_D3DRS_POINTSPRITEENABLE]            = 0u;
    ctx->rs[MY_D3DRS_POINTSCALEENABLE]             = 0u;
    ctx->rs[MY_D3DRS_POINTSCALE_A]                 = f2u(1.0f);
    ctx->rs[MY_D3DRS_POINTSCALE_B]                 = f2u(0.0f);
    ctx->rs[MY_D3DRS_POINTSCALE_C]                 = f2u(0.0f);
    ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE]     = 0u;
    ctx->rs[MY_D3DRS_COLORWRITEENABLE]             = MY_D3DCOLORWRITEENABLE_ALL;
    ctx->rs[MY_D3DRS_TWEENFACTOR]                  = f2u(0.0f);
    ctx->rs[MY_D3DRS_BLENDOP]                      = MY_D3DBLENDOP_ADD;

    /* Stage 0 defaults */
    {
        DWORD def_mip = (ctx->dx_version >= 0x0800u) ? 0u : D3DTFP_NONE;
        ctx->tss[0][D3DTSS_COLOROP]       = D3DTOP_MODULATE;
        ctx->tss[0][D3DTSS_COLORARG1]     = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_COLORARG2]     = D3DTA_CURRENT;
        ctx->tss[0][D3DTSS_ALPHAOP]       = D3DTOP_SELECTARG1;
        ctx->tss[0][D3DTSS_ALPHAARG1]     = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_ALPHAARG2]     = D3DTA_CURRENT;
        ctx->tss[0][D3DTSS_ADDRESS]       = D3DTADDRESS_WRAP;
        ctx->tss[0][D3DTSS_ADDRESSU]      = D3DTADDRESS_WRAP;
        ctx->tss[0][D3DTSS_ADDRESSV]      = D3DTADDRESS_WRAP;
        ctx->tss[0][MY_D3DTSS_ADDRESSW]   = D3DTADDRESS_WRAP;
        ctx->tss[0][D3DTSS_MAGFILTER]     = D3DTFG_POINT;
        ctx->tss[0][D3DTSS_MINFILTER]     = D3DTFN_POINT;
        ctx->tss[0][D3DTSS_MIPFILTER]     = def_mip;
        ctx->tss[0][MY_D3DTSS_MAXANISOTROPY] = 1u;
        ctx->tss[0][D3DTSS_TEXCOORDINDEX] = 0u;
        ctx->tss[0][D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
        ctx->tss[0][MY_D3DTSS_COLORARG0]  = D3DTA_CURRENT;
        ctx->tss[0][MY_D3DTSS_ALPHAARG0]  = D3DTA_CURRENT;
        ctx->tss[0][MY_D3DTSS_RESULTARG]  = D3DTA_CURRENT;

        /* [P1-14] Initialize stages 1..7 to D3DTOP_DISABLE (fixes ValidateTextureStageState!) */
        for (s = 1; s < 8; s++) {
            ctx->tss[s][D3DTSS_COLOROP]       = D3DTOP_DISABLE;
            ctx->tss[s][D3DTSS_COLORARG1]     = D3DTA_TEXTURE;
            ctx->tss[s][D3DTSS_COLORARG2]     = D3DTA_CURRENT;
            ctx->tss[s][D3DTSS_ALPHAOP]       = D3DTOP_DISABLE;
            ctx->tss[s][D3DTSS_ALPHAARG1]     = D3DTA_TEXTURE;
            ctx->tss[s][D3DTSS_ALPHAARG2]     = D3DTA_CURRENT;
            ctx->tss[s][D3DTSS_ADDRESS]       = D3DTADDRESS_WRAP;
            ctx->tss[s][D3DTSS_ADDRESSU]      = D3DTADDRESS_WRAP;
            ctx->tss[s][D3DTSS_ADDRESSV]      = D3DTADDRESS_WRAP;
            ctx->tss[s][MY_D3DTSS_ADDRESSW]   = D3DTADDRESS_WRAP;
            ctx->tss[s][D3DTSS_MAGFILTER]     = D3DTFG_POINT;
            ctx->tss[s][D3DTSS_MINFILTER]     = D3DTFN_POINT;
            ctx->tss[s][D3DTSS_MIPFILTER]     = def_mip;
            ctx->tss[s][MY_D3DTSS_MAXANISOTROPY] = 1u;
            ctx->tss[s][D3DTSS_TEXCOORDINDEX] = (DWORD)s;
            ctx->tss[s][D3DTSS_TEXTURETRANSFORMFLAGS] = D3DTTFF_DISABLE;
            ctx->tss[s][MY_D3DTSS_COLORARG0]  = D3DTA_CURRENT;
            ctx->tss[s][MY_D3DTSS_ALPHAARG0]  = D3DTA_CURRENT;
            ctx->tss[s][MY_D3DTSS_RESULTARG]  = D3DTA_CURRENT;
        }
    }

    for (s = 0; s < (int)MAX_WORLD_MATS; s++) mat4_ident(ctx->m_world[s]);
    mat4_ident(ctx->m_view);
    mat4_ident(ctx->m_proj);
    for (s = 0; s < (int)MAX_TEX_STAGES; s++) mat4_ident(ctx->m_tex[s]);
    mat4_ident(ctx->m_vp);
    mat4_ident(ctx->m_wvp);
    ctx->eye_w[0] = 0.0f; ctx->eye_w[1] = 0.0f; ctx->eye_w[2] = 0.0f;
    ctx->view_dir_w[0] = 0.0f; ctx->view_dir_w[1] = 0.0f; ctx->view_dir_w[2] = -1.0f;
    ctx->mat_world0_dirty        = 0;
    ctx->mat_vp_dirty            = 0;
    ctx->mat_view_dirty          = 0;
    ctx->vs_dirty_mask           = VS_DIRTY_ALL;
    ctx->vs_texmat_dirty_mask    = 0xFFu;
    ctx->vs_world1_dirty_mask    = 0x07u;
    ctx->vs_world1_it_dirty_mask = 0x07u;
    ctx->vs_pal_dirty_mask       = 0xFFFFu;
    ctx->vs_pal_it_dirty_mask    = 0xFFFFu;
    ctx->fs_const_valid       = 0;
    ctx->fs_const_uploaded_n  = 0u;
    ctx->fs_bump_dirty        = 1;
    ctx->fs_fog_dirty         = 1;
    ctx->last_fs_has_bump     = 0u;
    ctx->last_fs_has_fog      = 0u;
    ctx->vs_const_dirty       = 1;
    ctx->vs_const_mode        = 0;
    ctx->vs_const_uploaded_n  = 0;
    ctx->num_active_lights    = 0;
    ctx->prev_active_light_n  = 0;
    ctx->prev_active_light_sig = 0u;
    ctx->lights_list_dirty    = 0u;
    ctx->bound_ubo_owner      = 0u;
    ctx->vp_is_rhw            = -1;
    ctx->legacy_modulate_alpha = 0;
    ctx->wrap_active_mask     = 0u;
    d3d_zero(ctx->clip_planes, sizeof(ctx->clip_planes));
    ctx->clip_state_dirty     = 1;

    d3d_zero(&ctx->material, sizeof(ctx->material));
    ctx->bound_stencil_ref  = 0xFFFFFFFFu;
    ctx->bound_zs_smask     = 0xFFu;
    ctx->bound_blend_cmask  = 0xFu;
    ctx->bound_vb_n         = 0u;
    ctx->bound_ib_res       = 0u;
    ctx->vb_slot_epoch[0]   = 0u;
    ctx->vb_slot_epoch[1]   = 0u;
    ctx->ib_slot_epoch[0]   = 0u;
    ctx->ib_slot_epoch[1]   = 0u;
    ctx->cur_vs_hdl         = 0u;
    ctx->cur_ps_hdl         = 0u;
    ctx->cur_vs_obj         = NULL;
    ctx->cur_ps_obj         = NULL;
    d3d_zero(ctx->streams, sizeof(ctx->streams));
    ctx->ib_hdl             = 0u;
    ctx->ib_stride          = 0u;
    d3d_zero(ctx->vs8_consts, sizeof(ctx->vs8_consts));
    d3d_zero(ctx->ps8_consts, sizeof(ctx->ps8_consts));
    d3d_zero(ctx->ps8_clamped_u, sizeof(ctx->ps8_clamped_u));
    ctx->vs8_consts_dirty   = 1;
    ctx->vs8_dirty_min      = 0u;
    ctx->ps8_consts_dirty   = 1;
    ctx->last_ps8_need_n    = 0u;
    ctx->last_ck_mask       = 0u;
    ctx->last_any_ck        = 0u;
    ctx->last_vs8_vw        = 0u;
    ctx->last_vs8_vh        = 0u;
    ctx->last_vs8_pmin      = 0u;
    ctx->last_vs8_pmax      = 0u;
    ctx->last_vs8_aux_slot  = 0xFFFFFFFFu;
    ctx->last_vs8_had_defs  = 0u;
    ctx->last_vs8_def_obj   = NULL;
    ctx->dirty              = CTX_DIRTY_ALL;
    ctx->tex_dirty_mask     = 0xFFFFu;
    ctx->ffp_tex_dirty      = 1u;
    ctx->samp_dirty_mask    = 0xFFu;
    ctx->ffp_vs_meta_valid  = 0u;
    ctx->cached_pt_valid    = 0u;
    ctx->last_draw_fvf      = 0xFFFFFFFFu;
    ctx->last_draw_is_pts   = -1;
    ctx->last_draw_is_rhw   = -1;
    ctx->last_draw_decl_hdl = 0xFFFFFFFFu;
    ctx->last_draw_prog_vs  = NULL;
    ctx->last_draw_prog_ps  = NULL;
    ctx->last_fvf_indexed   = 0;
    ctx->last_fvf_valid     = 0;
    for (s = 0; s < (int)VS8_MAX_STREAMS; s++) {
        ctx->stream_vb_cache[s].struct_gen = 0u;
        ctx->stream_vb_cache[s].track_slot = -1;
        ctx->stream_vb_cache[s].svb_slot   = -1;
    }
    for (s = 0; s < (int)VB_FP_CACHE_SIZE; s++) {
        ctx->vb_fp_cache[s].struct_gen = 0u;
        ctx->vb_fp_cache[s].track_slot = -1;
        ctx->vb_fp_cache[s].svb_slot   = -1;
    }
    ctx->ib_vb_cache.struct_gen = 0u;
    ctx->ib_vb_cache.track_slot = -1;
    ctx->ib_vb_cache.svb_slot   = -1;
}

static d3d_ctx_t *lookup_ctx(ULONG_PTR dwhContext) {
    DWORD pid = GetCurrentProcessId();
    d3d_ctx_t *c;
    if (dwhContext == 0 || dwhContext > MAX_D3D_CTXS) return NULL;
    if (g_ctx_pids[dwhContext - 1] != (LONG)pid) return NULL;
    c = g_ctxs[dwhContext - 1];
    if (!c || !c->used) return NULL;
    return c;
}

static void destroy_ctx_slot(int slot) {
    DWORD pid = GetCurrentProcessId();
    d3d_ctx_t *ctx;
    int i, hi, start = 0;
    if (slot < 0 || slot >= MAX_D3D_CTXS) return;
    if (g_ctx_pids[slot] != (LONG)pid) return;
    ctx = g_ctxs[slot];
    g_ctxs[slot]       = NULL;
    g_ctx_ddlcls[slot] = NULL;
    __asm__ __volatile__ ("" ::: "memory");
    g_ctx_pids[slot]   = 0;
    if (!ctx) return;

    /* Unbind active FBO cleanly before destroying VirGL resources */
    cb_ensure(ctx, 3u);
    cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 2u));
    cb_push(ctx, 0u);
    cb_push(ctx, 0u);
    cb_flush(ctx);
    /* Detach & destroy all VirGL textures/RTTs/per-Z resources owned by this context without holding g_surf_lock across IOCTLs */
    for (;;) {
        uint32_t res_batch[64];
        int nb = 0;
        surf_lock();
        hi = g_surf_hi;
        for (i = start; i < hi && nb < 64; i++) {
            if (g_surfs[i].used && g_surfs[i].pid == pid && g_surfs[i].owner_ctx == ctx) {
                if (g_surfs[i].tex_res_id) res_batch[nb++] = g_surfs[i].tex_res_id;
                surf_detach_gpu_fields(&g_surfs[i], NULL);
                g_surfs[i].tex_dirty = 1;
            }
        }
        start = i;
        surf_unlock();
        for (i = 0; i < nb; i++) gpu_destroy_res(ctx, res_batch[i]);
        if (start >= hi) break;
    }

    /* [1.5] Destroy all pure-VRAM static GPU vertex buffers owned by this context */
    for (i = 0; i < ctx->static_vb_hi; i++) {
        if (ctx->static_vbs[i].used && ctx->static_vbs[i].res_id) {
            gpu_destroy_res(ctx, ctx->static_vbs[i].res_id);
        }
    }
    ctx->static_vb_bytes = 0u;
    ctx->static_ib_bytes = 0u;

    /* Drain any deferred zombie resources before tearing down the context */
    ctx_drain_zombies(ctx, 1);

    if (ctx->bb_res_id)     gpu_destroy_res(ctx, ctx->bb_res_id);
    if (ctx->pres_res_id)   gpu_destroy_res(ctx, ctx->pres_res_id);
    if (ctx->bb_zs_res_id)  gpu_destroy_res(ctx, ctx->bb_zs_res_id);
    for (i = 0; i < (int)DYN_RING_SLOTS; i++) {
        if (ctx->vb_res_id[i])  gpu_destroy_res(ctx, ctx->vb_res_id[i]);
        if (ctx->ib_res_id[i])  gpu_destroy_res(ctx, ctx->ib_res_id[i]);
        if (ctx->ubo_res_id[i]) gpu_destroy_res(ctx, ctx->ubo_res_id[i]);
    }
    if (ctx->white_res_id)  gpu_destroy_res(ctx, ctx->white_res_id);
    if (ctx->black_res_id)  gpu_destroy_res(ctx, ctx->black_res_id);
    if (ctx->gamma_lut_res) gpu_destroy_res(ctx, ctx->gamma_lut_res);
    if (ctx->dx9)           viogpu_dx9_destroy_ctx(ctx);
    if (ctx->ctx_id && ctx->hGpu != INVALID_HANDLE_VALUE) {
        DWORD br = 0;
        DeviceIoControl(ctx->hGpu, IOCTL_VIOGPU_CTX_DESTROY, &ctx->ctx_id, 4u, NULL, 0, &br, NULL);
    }
    if (ctx->vs_objs) {
        for (i = 0; i < (int)MAX_DX8_VS; i++) {
            if (ctx->vs_objs[i].used) dx8_vs_release_slot(ctx, &ctx->vs_objs[i], 0);
        }
        VirtualFree(ctx->vs_objs, 0, MEM_RELEASE);
        ctx->vs_objs = NULL;
    }
    if (ctx->ps_objs) {
        for (i = 0; i < (int)MAX_DX8_PS; i++) {
            if (ctx->ps_objs[i].used) dx8_ps_release_slot(ctx, &ctx->ps_objs[i], 0);
        }
        VirtualFree(ctx->ps_objs, 0, MEM_RELEASE);
        ctx->ps_objs = NULL;
    }
    if (ctx->dp2_pals)   VirtualFree(ctx->dp2_pals, 0, MEM_RELEASE);
    if (ctx->sbs)        VirtualFree(ctx->sbs, 0, MEM_RELEASE);
    if (ctx->submit_buf) VirtualFree(ctx->submit_buf, 0, MEM_RELEASE);
    VirtualFree(ctx, 0, MEM_RELEASE);
}

/* ============================================================================
 * Direct3D 7 HAL Callbacks (D3DHAL_CALLBACKS / D3DHAL_CALLBACKS2 / D3DHAL_CALLBACKS3)
 * ============================================================================ */
static d3d_surf_t *resolve_surf_lcl_preserve_state(LPDDRAWI_DIRECTDRAW_LCL dd_lcl,
                                                   LPDDRAWI_DDRAWSURFACE_LCL lcl,
                                                   int allow_tree) {
    d3d_surf_t *s = NULL;
    DWORD dxver, hdl = 0u;
    uint32_t fp = 0u;
    if (!lcl) return NULL;
    dxver = dxver_tbl_get(GetCurrentProcessId());
    if (lcl->lpSurfMore) hdl = lcl->lpSurfMore->dwSurfaceHandle;
    if (lcl->lpGbl)      fp  = (uint32_t)lcl->lpGbl->fpVidMem;
    /* [DX8 P1-8] Prefer handle / fp lookup before LCL pointer under DX8 (throwaway LCL safety!) */
    if (dxver >= 0x0800u) {
        if (hdl != 0u) s = find_surf_by_handle(dd_lcl, hdl);
        if (!s && fp != 0u && !(lcl->ddsCaps.dwCaps & DDSCAPS_FLIP)) s = find_surf_by_fp(fp);
    }
    if (!s) s = find_surf_by_lcl_exact_ptr(lcl);
    if (s && lcl->lpGbl && (lcl->ddsCaps.dwCaps & DDSCAPS_FLIP) &&
        s->fp_vidmem != fp) {
        sync_flip_chain_handles(dd_lcl, lcl);
    }
    if (s && lcl->lpGbl &&
        s->width == (uint32_t)lcl->lpGbl->wWidth &&
        s->height == (uint32_t)lcl->lpGbl->wHeight &&
        s->fp_vidmem == fp) {
        if (lcl->ddsCaps.dwCaps & DDSCAPS_FLIP) s->caps = lcl->ddsCaps.dwCaps;
        return s;
    }
    if (allow_tree) {
        register_surface_tree(dd_lcl, lcl, 0);
        if (dxver >= 0x0800u) {
            if (hdl != 0u) s = find_surf_by_handle(dd_lcl, hdl);
            if (!s && fp != 0u) s = find_surf_by_fp(fp);
        }
        if (!s) s = find_surf_by_lcl_exact_ptr(lcl);
        if (s) return s;
    }
    return register_one_surface(dd_lcl, lcl);
}

static DWORD WINAPI ContextCreate32(LPD3DHAL_CONTEXTCREATEDATA pd) {
    HANDLE hGpu;
    DWORD cur_pid = GetCurrentProcessId();
    int slot = -1, i;
    d3d_ctx_t *ctx;
    viogpu_ctx_create_t ccreq;
    viogpu_res_info_t rinfo;
    DWORD br = 0;
    LPDDRAWI_DDRAWSURFACE_LCL rt_lcl = NULL, zs_lcl = NULL;
    LPDDRAWI_DIRECTDRAW_LCL dd_lcl = NULL;
    d3d_surf_t *init_rt = NULL, *init_zs = NULL;

    viogpu_dd_ensure_pid_fresh();
    hGpu = viogpu_dd_get_vxd();

    if (hGpu == INVALID_HANDLE_VALUE) {
        pd->ddrval = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    /* [P0-11] Reserve g_ctx_pids[slot] atomically BEFORE allocating ctx! */
    for (i = 0; i < MAX_D3D_CTXS; i++) {
        if (g_ctx_pids[i] == 0 && g_ctxs[i] == NULL) {
            if (atomic_cmpxchg(&g_ctx_pids[i], 0, (LONG)cur_pid) == 0) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) {
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }

    ctx = (d3d_ctx_t *)VirtualAlloc(NULL, sizeof(d3d_ctx_t), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ctx) {
        g_ctx_pids[slot] = 0;
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    d3d_zero(ctx, sizeof(*ctx));
    {
        viogpu_info_t ginfo;
        d3d_zero(&ginfo, sizeof(ginfo));
        if (DeviceIoControl(hGpu, IOCTL_VIOGPU_GET_INFO, NULL, 0, &ginfo, sizeof(ginfo), &br, NULL) &&
            (ginfo.flags & VIOGPU_FLAG_ASYNC_3D_256K)) {
            ctx->cb_max_dwords = CB_MAX_DWORDS_256K;
        } else {
            ctx->cb_max_dwords = CB_MAX_DWORDS_STD;
        }
    }
    ctx->submit_buf = (uint8_t *)VirtualAlloc(NULL,
                                              CB_HDR_BYTES + (CB_PREFIX_DWORDS + ctx->cb_max_dwords) * 4u,
                                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!ctx->submit_buf) {
        VirtualFree(ctx, 0, MEM_RELEASE);
        g_ctx_pids[slot] = 0;
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx->cb          = (uint32_t *)(ctx->submit_buf + CB_HDR_BYTES) + CB_PREFIX_DWORDS;
    ctx->pres_epoch  = 1u;
    ctx->hGpu        = hGpu;
    ctx->shm         = viogpu_dd_get_shm();
    ctx->pid         = cur_pid;
    ctx->cur_pid     = cur_pid;
    ctx->next_handle = 1u;

    d3d_zero(&ccreq, sizeof(ccreq));
    d3d_strcat(ccreq.name, sizeof(ccreq.name), "viogpu-d3d7");
    if (!DeviceIoControl(hGpu, IOCTL_VIOGPU_CTX_CREATE, &ccreq, sizeof(ccreq),
                         &ctx->ctx_id, sizeof(ctx->ctx_id), &br, NULL) || ctx->ctx_id == 0) {
        VirtualFree(ctx->submit_buf, 0, MEM_RELEASE);
        VirtualFree(ctx, 0, MEM_RELEASE);
        g_ctx_pids[slot] = 0;
        pd->ddrval = DDERR_GENERIC;
        return DDHAL_DRIVER_HANDLED;
    }

    /* [P0-10] Detect DX6/DX7/DX8 _LCL* vs DX1-5 _INT* ABI once using bounded version check
     * + DXVERSION per-PID table + crash-proof exact-pointer hash probe (NEVER dereferences unknown lpDDSLcl->lpGbl!) */
    {
        DWORD pid_dxver = dxver_tbl_get(cur_pid);
        /* [DX8/DX9] Fallback latch if runtime invokes ContextCreate(4/5) without prior DXVERSION */
        if (pid_dxver < 0x0900u && pd->dwhContext == 5u) {
            pid_dxver = 0x0900u;
            dxver_tbl_set(cur_pid, pid_dxver);
        } else if (pid_dxver < 0x0800u && pd->dwhContext == 4u) {
            pid_dxver = 0x0800u;
            dxver_tbl_set(cur_pid, pid_dxver);
        }
        ctx->dx_version = pid_dxver;
        if ((pd->dwhContext >= 3u && pd->dwhContext <= 8u) || pid_dxver >= 0x0800u ||
            (pd->lpDDSLcl && find_surf_by_lcl_exact_ptr(pd->lpDDSLcl) != NULL)) {
            ctx->is_dx7 = 1;
            dd_lcl = pd->lpDDLcl;
            rt_lcl = pd->lpDDSLcl;
            zs_lcl = pd->lpDDSZLcl;
        } else {
            ctx->is_dx7 = 0;
            if (pd->lpDDS)  rt_lcl = ((LPDDRAWI_DDRAWSURFACE_INT)pd->lpDDS)->lpLcl;
            if (pd->lpDDSZ) zs_lcl = ((LPDDRAWI_DDRAWSURFACE_INT)pd->lpDDSZ)->lpLcl;
            if (rt_lcl && rt_lcl->lpSurfMore) dd_lcl = rt_lcl->lpSurfMore->lpDD_lcl;
        }
    }
    ctx->dd_lcl = dd_lcl;
    init_rt = resolve_surf_lcl_preserve_state(dd_lcl, rt_lcl, 1);
    init_zs = resolve_surf_lcl_preserve_state(dd_lcl, zs_lcl, 0);

    /* [Wave C + Batch 2 + Wave 2] Allocate triple-buffered 4 MB streaming dynamic vertex buffers
     * with independent PR_SHARED backing pages (graceful fallback to 2 or 1 slots if RAM constrained) */
    if (!gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                           VIRGL_BIND_VERTEX_BUFFER, DYN_VB_BYTES, 1u, 0u, DYN_VB_BYTES, &rinfo)) {
        g_ctxs[slot] = ctx;
        destroy_ctx_slot(slot);
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx->vb_res_id[0]  = rinfo.res_id;
    ctx->vb_backing[0] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
    ctx->vb_num_slots  = 1u;
    for (i = 1; i < (int)DYN_RING_SLOTS; i++) {
        if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                              VIRGL_BIND_VERTEX_BUFFER, DYN_VB_BYTES, 1u, 0u, DYN_VB_BYTES, &rinfo)) {
            ctx->vb_res_id[i]  = rinfo.res_id;
            ctx->vb_backing[i] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
            ctx->vb_num_slots  = (uint8_t)(i + 1);
        } else if (i == 1 && gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                                               VIRGL_BIND_VERTEX_BUFFER, DYN_VB_BYTES, 1u, 0u, 0u, &rinfo)) {
            ctx->vb_res_id[1]  = rinfo.res_id;
            ctx->vb_backing[1] = NULL;
            ctx->vb_num_slots  = 2u;
            break;
        } else {
            break;
        }
    }

    /* [Wave C + Batch 2 + Wave 2] Allocate triple-buffered 1 MB streaming hardware index buffers */
    if (!gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                           VIRGL_BIND_INDEX_BUFFER, DYN_IB_BYTES, 1u, 0u, DYN_IB_BYTES, &rinfo)) {
        g_ctxs[slot] = ctx;
        destroy_ctx_slot(slot);
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx->ib_res_id[0]  = rinfo.res_id;
    ctx->ib_backing[0] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
    ctx->ib_num_slots  = 1u;
    for (i = 1; i < (int)DYN_RING_SLOTS; i++) {
        if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                              VIRGL_BIND_INDEX_BUFFER, DYN_IB_BYTES, 1u, 0u, DYN_IB_BYTES, &rinfo)) {
            ctx->ib_res_id[i]  = rinfo.res_id;
            ctx->ib_backing[i] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
            ctx->ib_num_slots  = (uint8_t)(i + 1);
        } else if (i == 1 && gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                                               VIRGL_BIND_INDEX_BUFFER, DYN_IB_BYTES, 1u, 0u, 0u, &rinfo)) {
            ctx->ib_res_id[1]  = rinfo.res_id;
            ctx->ib_backing[1] = NULL;
            ctx->ib_num_slots  = 2u;
            break;
        } else {
            break;
        }
    }

    /* [Wave 2] Allocate triple-buffered 1 MB streaming UBO ring for DX8 vs_1_0 / vs_1_1 CONST[1] */
    if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                          VIRGL_BIND_CONSTANT_BUFFER, DYN_UBO_BYTES, 1u, 0u, DYN_UBO_BYTES, &rinfo)) {
        ctx->ubo_res_id[0]  = rinfo.res_id;
        ctx->ubo_backing[0] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
        ctx->ubo_num_slots  = 1u;
    } else if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                                 VIRGL_BIND_CONSTANT_BUFFER, DYN_UBO_BYTES, 1u, 0u, 0u, &rinfo)) {
        ctx->ubo_res_id[0]  = rinfo.res_id;
        ctx->ubo_backing[0] = NULL;
        ctx->ubo_num_slots  = 1u;
    }
    if (ctx->ubo_num_slots > 0u) {
        for (i = 1; i < (int)DYN_RING_SLOTS; i++) {
            if (gpu_create_res_ex(ctx, VIRGL_PIPE_BUFFER, PIPE_FORMAT_R8_UNORM,
                                  VIRGL_BIND_CONSTANT_BUFFER, DYN_UBO_BYTES, 1u, 0u, DYN_UBO_BYTES, &rinfo)) {
                ctx->ubo_res_id[i]  = rinfo.res_id;
                ctx->ubo_backing[i] = (uint8_t *)(uintptr_t)rinfo.backing_linear;
                ctx->ubo_num_slots  = (uint8_t)(i + 1);
            } else {
                break;
            }
        }
    }

    /* 1x1 white fallback texture */
    if (gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                          VIRGL_BIND_SAMPLER_VIEW, 1u, 1u, 0u, 4u, &rinfo)) {
        ctx->white_res_id  = rinfo.res_id;
        ctx->white_backing = (uint32_t *)(uintptr_t)rinfo.backing_linear;
        if (ctx->white_backing) ctx->white_backing[0] = 0xFFFFFFFFu;
        gpu_xfer_to_3d_lvl(ctx, ctx->white_res_id, 0u, 0u, 0u, 1u, 1u, 4u, 0u);
        ctx->white_sview = ctx->next_handle++;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(ctx, ctx->white_sview);
        cb_push(ctx, ctx->white_res_id);
        cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, PIPE_SWIZZLE_X | (PIPE_SWIZZLE_Y << 3) |
                     (PIPE_SWIZZLE_Z << 6) | (PIPE_SWIZZLE_W << 9));
    }

    /* [Wave B] 1x1 black (0,0,0,1) fallback texture for unbound stages under ps_1_x */
    if (gpu_create_res_ex(ctx, VIRGL_PIPE_TEXTURE_2D, PIPE_FORMAT_B8G8R8A8_UNORM,
                          VIRGL_BIND_SAMPLER_VIEW, 1u, 1u, 0u, 4u, &rinfo)) {
        ctx->black_res_id  = rinfo.res_id;
        ctx->black_backing = (uint32_t *)(uintptr_t)rinfo.backing_linear;
        if (ctx->black_backing) ctx->black_backing[0] = 0xFF000000u;
        gpu_xfer_to_3d_lvl(ctx, ctx->black_res_id, 0u, 0u, 0u, 1u, 1u, 4u, 0u);
        ctx->black_sview = ctx->next_handle++;
        cb_ensure(ctx, 7u);
        cb_push(ctx, VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, 6u));
        cb_push(ctx, ctx->black_sview);
        cb_push(ctx, ctx->black_res_id);
        cb_push(ctx, PIPE_FORMAT_B8G8R8A8_UNORM);
        cb_push(ctx, 0u);
        cb_push(ctx, 0u);
        cb_push(ctx, PIPE_SWIZZLE_X | (PIPE_SWIZZLE_Y << 3) |
                     (PIPE_SWIZZLE_Z << 6) | (PIPE_SWIZZLE_W << 9));
    }

    ctx->vp_minz   = 0.0f;
    ctx->vp_maxz   = 1.0f;
    ctx->vp_is_rhw = -1;
    if (!ctx_set_render_target(ctx, init_rt, init_zs)) {
        g_ctxs[slot] = ctx;
        destroy_ctx_slot(slot);
        pd->ddrval = DDERR_OUTOFMEMORY;
        return DDHAL_DRIVER_HANDLED;
    }
    cb_flush(ctx);

    ctx_init_defaults(ctx);
    if (ctx->dx_version >= 0x0900u) {
        viogpu_dx9_ensure_ctx(ctx);
        viogpu_dx9_init_defaults(ctx);
    }
    ctx->used          = 1;
    g_ctx_ddlcls[slot] = ctx->dd_lcl;
    __asm__ __volatile__ ("" ::: "memory");
    g_ctxs[slot]       = ctx;

    pd->dwhContext = (ULONG_PTR)(slot + 1);
    pd->ddrval     = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI ContextDestroy32(LPD3DHAL_CONTEXTDESTROYDATA pd) {
    if (pd->dwhContext >= 1u && pd->dwhContext <= MAX_D3D_CTXS &&
        g_ctx_pids[pd->dwhContext - 1] == (LONG)GetCurrentProcessId() &&
        g_ctxs[pd->dwhContext - 1]) {
        destroy_ctx_slot((int)(pd->dwhContext - 1));
    }
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI ContextDestroyAll32(LPD3DHAL_CONTEXTDESTROYALLDATA pd) {
    DWORD cur_pid = GetCurrentProcessId();
    DWORD target_pid = pd->dwPID ? pd->dwPID : cur_pid;
    int i;
    if (target_pid == cur_pid) {
        for (i = 0; i < MAX_D3D_CTXS; i++) {
            if (g_ctx_pids[i] == (LONG)cur_pid && g_ctxs[i]) {
                destroy_ctx_slot(i);
            }
        }
    } else {
        /* [P0-12] Called from DDHELP.EXE to reap a crashed process: evict shared descriptors safely! */
        reap_dead_pid_shared(target_pid, NULL);
        viogpu_dd_purge_exebuf_pid(target_pid);
        viogpu_dd_release_pid_vxd(target_pid, 0);
    }
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI SceneCapture32(LPD3DHAL_SCENECAPTUREDATA pd) {
    d3d_ctx_t *ctx = lookup_ctx(pd->dwhContext);
    if (ctx && pd->dwFlag == D3DHAL_SCENE_CAPTURE_END) {
        /* [Ring-3 Opt] Drop redundant early cb_flush() on EndScene — Present/Flip/Blt/Lock/Sync
         * all flush atomically, keeping single-buffered primary sync intact via ctx_sync_bb_to_ddraw! */
        if (!ctx->rt_is_rtt && ctx->bb_dirty_3d && ctx->rt_surf &&
            (ctx->rt_surf->is_dx8_snap || (ctx->rt_surf->surf_lcl && ctx->rt_surf->surf_lcl->lpGbl))) {
            viogpu_ddhal_shm_t *shm = ctx->shm ? ctx->shm : viogpu_dd_get_shm();
            DWORD rcaps = ctx->rt_surf->is_dx8_snap ? ctx->rt_surf->caps : ctx->rt_surf->surf_lcl->ddsCaps.dwCaps;
            uint32_t fp = ctx->rt_surf->is_dx8_snap ? ctx->rt_surf->fp_vidmem
                          : (uint32_t)ctx->rt_surf->surf_lcl->lpGbl->fpVidMem;
            uint32_t active_front = (shm && shm->front_fp) ? shm->front_fp : (shm ? shm->fb_linear : 0u);
            if (shm && fp != 0 && fp == active_front &&
                !(rcaps & (DDSCAPS_BACKBUFFER | DDSCAPS_FLIP))) {
                ctx_sync_bb_to_ddraw(ctx);
            }
        }
    }
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI SetRenderTarget32(LPD3DHAL_SETRENDERTARGETDATA pd) {
    d3d_ctx_t *ctx = lookup_ctx(pd->dwhContext);
    LPDDRAWI_DDRAWSURFACE_LCL rt_lcl = NULL, zs_lcl = NULL;
    d3d_surf_t *new_rt, *new_zs;
    if (!ctx) { pd->ddrval = D3DHAL_CONTEXT_BAD; return DDHAL_DRIVER_HANDLED; }
    /* [P0-10] Branch cleanly on detected ctx->is_dx7 ABI (no unsafe _LCL*->_INT* fallback!) */
    if (ctx->is_dx7) {
        rt_lcl = pd->lpDDSLcl;
        zs_lcl = pd->lpDDSZLcl;
    } else {
        if (pd->lpDDS)  rt_lcl = ((LPDDRAWI_DDRAWSURFACE_INT)pd->lpDDS)->lpLcl;
        if (pd->lpDDSZ) zs_lcl = ((LPDDRAWI_DDRAWSURFACE_INT)pd->lpDDSZ)->lpLcl;
    }
    new_rt = resolve_surf_lcl_preserve_state(ctx->dd_lcl, rt_lcl, 1);
    new_zs = resolve_surf_lcl_preserve_state(ctx->dd_lcl, zs_lcl, 0);
    ctx_set_render_target(ctx, new_rt, new_zs);
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI Clear2_32(LPD3DHAL_CLEAR2DATA pd) {
    d3d_ctx_t *ctx = lookup_ctx(pd->dwhContext);
    if (!ctx) { pd->ddrval = D3DHAL_CONTEXT_BAD; return DDHAL_DRIVER_HANDLED; }
    ctx_do_clear(ctx, pd->dwFlags, pd->dwFillColor, pd->dvFillDepth,
                 pd->dwFillStencil, pd->dwNumRects, (const RECT *)pd->lpRects);
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI ValidateTextureStageState32(LPD3DHAL_VALIDATETEXTURESTAGESTATEDATA pd) {
    d3d_ctx_t *ctx = lookup_ctx(pd->dwhContext);
    uint32_t s;
    int alpha_disabled = 0;
    if (!ctx) { pd->ddrval = D3DHAL_CONTEXT_BAD; return DDHAL_DRIVER_HANDLED; }

    /* [DX8 Ph4] When a programmable pixel shader is active, fixed-function TSS ops do not apply */
    if (ctx->cur_ps_hdl != 0u) {
        if (dx8_ps_find(ctx, ctx->cur_ps_hdl) != NULL) {
            pd->dwNumPasses = 1u;
            pd->ddrval = D3D_OK;
        } else {
            pd->dwNumPasses = 0u;
            pd->ddrval = DDERR_INVALIDPARAMS;
        }
        return DDHAL_DRIVER_HANDLED;
    }

    /* [2.2 + 2.5 + DX8] Full DX7/DX8-compliant multi-stage & EMBM validation */
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        DWORD cop = ctx->tss[s][D3DTSS_COLOROP];
        DWORD aop = ctx->tss[s][D3DTSS_ALPHAOP];
        DWORD th  = ctx->tss[s][D3DTSS_TEXTUREMAP];
        d3d_surf_t *ts = th ? find_surf_by_handle(ctx->dd_lcl, th) : NULL;

        if (cop == D3DTOP_DISABLE || cop == 0u) {
            pd->dwNumPasses = 1u;
            pd->ddrval = D3D_OK;
            return DDHAL_DRIVER_HANDLED;
        }
        if (aop == D3DTOP_BUMPENVMAP || aop == D3DTOP_BUMPENVMAPLUMINANCE) {
            pd->dwNumPasses = 0u;
            pd->ddrval = (HRESULT)0x8876081BL; /* D3DERR_UNSUPPORTEDALPHAOPERATION */
            return DDHAL_DRIVER_HANDLED;
        }
        if (cop == D3DTOP_BUMPENVMAP || cop == D3DTOP_BUMPENVMAPLUMINANCE) {
            DWORD ncop;
            if (s + 1u >= MAX_TEX_STAGES) {
                pd->dwNumPasses = 0u;
                pd->ddrval = (HRESULT)0x88760819L; /* D3DERR_UNSUPPORTEDCOLOROPERATION */
                return DDHAL_DRIVER_HANDLED;
            }
            ncop = ctx->tss[s + 1u][D3DTSS_COLOROP];
            if (ncop == D3DTOP_DISABLE || ncop == 0u ||
                ncop == D3DTOP_BUMPENVMAP || ncop == D3DTOP_BUMPENVMAPLUMINANCE) {
                pd->dwNumPasses = 0u;
                pd->ddrval = (HRESULT)0x88760819L; /* D3DERR_UNSUPPORTEDCOLOROPERATION */
                return DDHAL_DRIVER_HANDLED;
            }
            if (ts) {
                if (!(ts->ddpf.dwFlags & DDPF_BUMPDUDV) ||
                    (cop == D3DTOP_BUMPENVMAPLUMINANCE && !(ts->ddpf.dwFlags & DDPF_BUMPLUMINANCE))) {
                    pd->dwNumPasses = 0u;
                    pd->ddrval = (HRESULT)0x88760818L; /* D3DERR_WRONGTEXTUREFORMAT */
                    return DDHAL_DRIVER_HANDLED;
                }
            }
        } else {
            if (cop < D3DTOP_SELECTARG1 || cop == D3DTOP_PREMODULATE || cop > MY_D3DTOP_LERP) {
                pd->dwNumPasses = 0u;
                pd->ddrval = (HRESULT)0x88760819L; /* D3DERR_UNSUPPORTEDCOLOROPERATION */
                return DDHAL_DRIVER_HANDLED;
            }
            if (ts && (ts->ddpf.dwFlags & DDPF_BUMPDUDV)) {
                pd->dwNumPasses = 0u;
                pd->ddrval = (HRESULT)0x88760818L; /* D3DERR_WRONGTEXTUREFORMAT */
                return DDHAL_DRIVER_HANDLED;
            }
            if (!alpha_disabled) {
                if (aop == D3DTOP_DISABLE || aop == 0u) {
                    alpha_disabled = 1;
                } else if (aop < D3DTOP_SELECTARG1 ||
                           (aop >= D3DTOP_PREMODULATE && aop <= D3DTOP_BUMPENVMAPLUMINANCE) ||
                           aop > MY_D3DTOP_LERP) {
                    pd->dwNumPasses = 0u;
                    pd->ddrval = (HRESULT)0x8876081BL; /* D3DERR_UNSUPPORTEDALPHAOPERATION */
                    return DDHAL_DRIVER_HANDLED;
                }
            }
        }
    }
    pd->dwNumPasses = 1u;
    pd->ddrval = D3D_OK;
    return DDHAL_DRIVER_HANDLED;
}

static void apply_legacy_texmapblend(d3d_ctx_t *ctx, DWORD mode) {
    ctx->legacy_modulate_alpha = 0;
    switch (mode) {
    case D3DTBLEND_DECAL:
    case D3DTBLEND_COPY:
        ctx->tss[0][D3DTSS_COLOROP]   = D3DTOP_SELECTARG1;
        ctx->tss[0][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_ALPHAOP]   = D3DTOP_SELECTARG1;
        ctx->tss[0][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        break;
    case D3DTBLEND_MODULATE:
        /* [P1-22] DX5/DX6 D3DTBLEND_MODULATE: SELECTARG1(TEXTURE) when texture has alpha,
         * else diffuse alpha (resolved dynamically in bind_fragment_shader via legacy_modulate_alpha!) */
        ctx->tss[0][D3DTSS_COLOROP]   = D3DTOP_MODULATE;
        ctx->tss[0][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_COLORARG2] = D3DTA_DIFFUSE;
        ctx->tss[0][D3DTSS_ALPHAOP]   = D3DTOP_SELECTARG1;
        ctx->tss[0][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_ALPHAARG2] = D3DTA_DIFFUSE;
        ctx->legacy_modulate_alpha    = 1;
        break;
    case D3DTBLEND_MODULATEALPHA:
        ctx->tss[0][D3DTSS_COLOROP]   = D3DTOP_MODULATE;
        ctx->tss[0][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_COLORARG2] = D3DTA_DIFFUSE;
        ctx->tss[0][D3DTSS_ALPHAOP]   = D3DTOP_MODULATE;
        ctx->tss[0][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_ALPHAARG2] = D3DTA_DIFFUSE;
        break;
    case D3DTBLEND_DECALALPHA:
        ctx->tss[0][D3DTSS_COLOROP]   = D3DTOP_BLENDTEXTUREALPHA;
        ctx->tss[0][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_COLORARG2] = D3DTA_DIFFUSE;
        ctx->tss[0][D3DTSS_ALPHAOP]   = D3DTOP_SELECTARG2;
        ctx->tss[0][D3DTSS_ALPHAARG2] = D3DTA_DIFFUSE;
        break;
    case D3DTBLEND_ADD:
        ctx->tss[0][D3DTSS_COLOROP]   = D3DTOP_ADD;
        ctx->tss[0][D3DTSS_COLORARG1] = D3DTA_TEXTURE;
        ctx->tss[0][D3DTSS_COLORARG2] = D3DTA_DIFFUSE;
        ctx->tss[0][D3DTSS_ALPHAOP]   = D3DTOP_SELECTARG2;
        ctx->tss[0][D3DTSS_ALPHAARG2] = D3DTA_DIFFUSE;
        break;
    default:
        break;
    }
}

/* ============================================================================
 * DX7 StateBlock Recording, Execution, Capture & Typed Creation
 * ============================================================================ */
static d3d_stateblock_t *sb_ensure_pool(d3d_ctx_t *ctx) {
    if (!ctx->sbs) {
        ctx->sbs = (d3d_stateblock_t *)VirtualAlloc(NULL,
                                                    sizeof(d3d_stateblock_t) * MAX_STATEBLOCKS,
                                                    MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (ctx->sbs) d3d_zero(ctx->sbs, sizeof(d3d_stateblock_t) * MAX_STATEBLOCKS);
    }
    return ctx->sbs;
}

static d3d_stateblock_t *sb_find(d3d_ctx_t *ctx, DWORD handle) {
    int i;
    if (!ctx->sbs || !handle) return NULL;
    for (i = 0; i < MAX_STATEBLOCKS; i++) {
        if (ctx->sbs[i].used && ctx->sbs[i].handle == handle) return &ctx->sbs[i];
    }
    return NULL;
}

static d3d_stateblock_t *sb_alloc(d3d_ctx_t *ctx, DWORD handle) {
    int i, free_i = -1;
    if (!sb_ensure_pool(ctx) || !handle) return NULL;
    for (i = 0; i < MAX_STATEBLOCKS; i++) {
        if (ctx->sbs[i].used && ctx->sbs[i].handle == handle) {
            d3d_zero(&ctx->sbs[i], sizeof(d3d_stateblock_t));
            ctx->sbs[i].used   = 1;
            ctx->sbs[i].handle = handle;
            if (ctx->dx9) viogpu_dx9_sb_init(ctx, (uint32_t)i);
            return &ctx->sbs[i];
        }
        if (free_i < 0 && !ctx->sbs[i].used) free_i = i;
    }
    if (free_i < 0) return NULL;
    d3d_zero(&ctx->sbs[free_i], sizeof(d3d_stateblock_t));
    ctx->sbs[free_i].used   = 1;
    ctx->sbs[free_i].handle = handle;
    if (ctx->dx9) viogpu_dx9_sb_init(ctx, (uint32_t)free_i);
    return &ctx->sbs[free_i];
}

static int sb_is_pixel_rs(DWORD t) {
    switch (t) {
    case D3DRENDERSTATE_ZENABLE:
    case D3DRENDERSTATE_FILLMODE:
    case D3DRENDERSTATE_SHADEMODE:
    case D3DRENDERSTATE_LINEPATTERN:
    case D3DRENDERSTATE_ZWRITEENABLE:
    case D3DRENDERSTATE_ALPHATESTENABLE:
    case D3DRENDERSTATE_LASTPIXEL:
    case D3DRENDERSTATE_SRCBLEND:
    case D3DRENDERSTATE_DESTBLEND:
    case D3DRENDERSTATE_ZFUNC:
    case D3DRENDERSTATE_ALPHAREF:
    case D3DRENDERSTATE_ALPHAFUNC:
    case D3DRENDERSTATE_DITHERENABLE:
    case D3DRENDERSTATE_ALPHABLENDENABLE:
    case D3DRENDERSTATE_STIPPLEDALPHA:
    case D3DRENDERSTATE_FOGSTART:
    case D3DRENDERSTATE_FOGEND:
    case D3DRENDERSTATE_FOGDENSITY:
    case D3DRENDERSTATE_EDGEANTIALIAS:
    case D3DRENDERSTATE_COLORKEYENABLE:
    case D3DRENDERSTATE_ZBIAS:
    case D3DRENDERSTATE_STENCILENABLE:
    case D3DRENDERSTATE_STENCILFAIL:
    case D3DRENDERSTATE_STENCILZFAIL:
    case D3DRENDERSTATE_STENCILPASS:
    case D3DRENDERSTATE_STENCILFUNC:
    case D3DRENDERSTATE_STENCILREF:
    case D3DRENDERSTATE_STENCILMASK:
    case D3DRENDERSTATE_STENCILWRITEMASK:
    case D3DRENDERSTATE_TEXTUREFACTOR:
    case D3DRENDERSTATE_COLORKEYBLENDENABLE:
    case MY_D3DRS_COLORWRITEENABLE:
    case MY_D3DRS_BLENDOP:
    case MY_D3DRS_SCISSORTESTENABLE:
    case MY_D3DRS_SLOPESCALEDEPTHBIAS:
    case MY_D3DRS_ANTIALIASEDLINEENABLE:
    case MY_D3DRS_TWOSIDEDSTENCILMODE:
    case MY_D3DRS_CCW_STENCILFAIL:
    case MY_D3DRS_CCW_STENCILZFAIL:
    case MY_D3DRS_CCW_STENCILPASS:
    case MY_D3DRS_CCW_STENCILFUNC:
    case MY_D3DRS_COLORWRITEENABLE1:
    case MY_D3DRS_COLORWRITEENABLE2:
    case MY_D3DRS_COLORWRITEENABLE3:
    case MY_D3DRS_BLENDFACTOR:
    case MY_D3DRS_SRGBWRITEENABLE:
    case MY_D3DRS_DEPTHBIAS:
    case MY_D3DRS_SEPARATEALPHABLENDENABLE:
    case MY_D3DRS_SRCBLENDALPHA:
    case MY_D3DRS_DESTBLENDALPHA:
    case MY_D3DRS_BLENDOPALPHA:
        return 1;
    default:
        return ((t >= 128u && t <= 135u) || (t >= MY_D3DRS_WRAP8 && t <= MY_D3DRS_WRAP15)) ? 1 : 0; /* WRAP0..WRAP15 */
    }
}

static int sb_is_vertex_rs(DWORD t) {
    switch (t) {
    case D3DRENDERSTATE_SHADEMODE:
    case D3DRENDERSTATE_CULLMODE:
    case D3DRENDERSTATE_FOGENABLE:
    case D3DRENDERSTATE_SPECULARENABLE:
    case D3DRENDERSTATE_FOGCOLOR:
    case D3DRENDERSTATE_FOGTABLEMODE:
    case D3DRENDERSTATE_FOGSTART:
    case D3DRENDERSTATE_FOGEND:
    case D3DRENDERSTATE_FOGDENSITY:
    case D3DRENDERSTATE_RANGEFOGENABLE:
    case D3DRENDERSTATE_CLIPPING:
    case D3DRENDERSTATE_LIGHTING:
    case D3DRENDERSTATE_AMBIENT:
    case D3DRENDERSTATE_FOGVERTEXMODE:
    case D3DRENDERSTATE_COLORVERTEX:
    case D3DRENDERSTATE_LOCALVIEWER:
    case D3DRENDERSTATE_NORMALIZENORMALS:
    case D3DRENDERSTATE_DIFFUSEMATERIALSOURCE:
    case D3DRENDERSTATE_SPECULARMATERIALSOURCE:
    case D3DRENDERSTATE_AMBIENTMATERIALSOURCE:
    case D3DRENDERSTATE_EMISSIVEMATERIALSOURCE:
    case D3DRENDERSTATE_VERTEXBLEND:
    case D3DRENDERSTATE_CLIPPLANEENABLE:
    case 153u: /* D3DRS_SOFTWAREVERTEXPROCESSING */
    case MY_D3DRS_POINTSIZE:
    case MY_D3DRS_POINTSIZE_MIN:
    case MY_D3DRS_POINTSIZE_MAX:
    case MY_D3DRS_POINTSPRITEENABLE:
    case MY_D3DRS_POINTSCALEENABLE:
    case MY_D3DRS_POINTSCALE_A:
    case MY_D3DRS_POINTSCALE_B:
    case MY_D3DRS_POINTSCALE_C:
    case 161u: /* D3DRS_MULTISAMPLEANTIALIAS */
    case 162u: /* D3DRS_MULTISAMPLEMASK */
    case 163u: /* D3DRS_PATCHEDGESTYLE */
    case 164u: /* D3DRS_PATCHSEGMENTS */
    case MY_D3DRS_INDEXEDVERTEXBLENDENABLE:
    case MY_D3DRS_TWEENFACTOR:
    case 172u: /* D3DRS_POSITIONDEGREE */
    case 173u: /* D3DRS_NORMALDEGREE */
    case MY_D3DRS_MINTESSELLATIONLEVEL:
    case MY_D3DRS_MAXTESSELLATIONLEVEL:
    case MY_D3DRS_ADAPTIVETESS_X:
    case MY_D3DRS_ADAPTIVETESS_Y:
    case MY_D3DRS_ADAPTIVETESS_Z:
    case MY_D3DRS_ADAPTIVETESS_W:
    case MY_D3DRS_ENABLEADAPTIVETESSELLATION:
        return 1;
    default:
        return 0;
    }
}

/* [Wave C + Ring-3 Opt] RenderState -> pipeline dirty bitmask + flags LUT (O(1) per RS write) */
#define RS_FLAG_LEGACY_TSS (1u << 14)
#define RS_FLAG_SPECIAL    (1u << 15)
#define RS_DIRTY_MASK      0x3FFFu

static const uint16_t g_rs_dirty_lut[256] = {
    /* Legacy DX3/5/6 TSS aliases */
    [1u]  = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_TEX | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [3u]  = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,
    [5u]  = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL,
    [6u]  = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL,
    [17u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,
    [18u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP | CTX_DIRTY_FFP_FS,
    [21u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_FFP_FS | CTX_DIRTY_FFP_VS | CTX_DIRTY_TEX,
    [43u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,
    [44u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,
    [45u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,
    [46u] = RS_FLAG_LEGACY_TSS | RS_FLAG_SPECIAL | CTX_DIRTY_SAMP,

    /* Depth / Stencil / Alpha-Test -> CTX_DIRTY_DSA */
    [D3DRENDERSTATE_ZENABLE]               = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_ZWRITEENABLE]          = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_ALPHATESTENABLE]       = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_ZFUNC]                 = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_ALPHAREF]              = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_ALPHAFUNC]             = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILENABLE]         = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILFAIL]           = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILZFAIL]          = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILPASS]           = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILFUNC]           = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILREF]            = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILMASK]           = CTX_DIRTY_DSA,
    [D3DRENDERSTATE_STENCILWRITEMASK]      = CTX_DIRTY_DSA,

    /* Blend / ColorWrite / ColorKey -> CTX_DIRTY_BLEND (+ TEX/DSA for COLORKEYENABLE) */
    [D3DRENDERSTATE_SRCBLEND]              = CTX_DIRTY_BLEND,
    [D3DRENDERSTATE_DESTBLEND]             = CTX_DIRTY_BLEND,
    [D3DRENDERSTATE_DITHERENABLE]          = CTX_DIRTY_BLEND,
    [D3DRENDERSTATE_ALPHABLENDENABLE]      = CTX_DIRTY_BLEND,
    [D3DRENDERSTATE_COLORKEYENABLE]        = CTX_DIRTY_TEX | CTX_DIRTY_BLEND | CTX_DIRTY_DSA,
    [D3DRENDERSTATE_COLORKEYBLENDENABLE]   = CTX_DIRTY_BLEND,
    [MY_D3DRS_COLORWRITEENABLE]            = CTX_DIRTY_BLEND,
    [MY_D3DRS_BLENDOP]                     = CTX_DIRTY_BLEND,

    /* Rasterizer -> CTX_DIRTY_RS */
    [D3DRENDERSTATE_FILLMODE]              = CTX_DIRTY_RS | CTX_DIRTY_VS_PROG,
    [D3DRENDERSTATE_SHADEMODE]             = CTX_DIRTY_RS,
    [D3DRENDERSTATE_LASTPIXEL]             = CTX_DIRTY_RS,
    [D3DRENDERSTATE_CULLMODE]              = CTX_DIRTY_RS,
    [D3DRENDERSTATE_ZBIAS]                 = CTX_DIRTY_RS,

    /* Fog, Specular & TextureFactor */
    [D3DRENDERSTATE_FOGENABLE]             = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS | CTX_DIRTY_VS_PROG | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_SPECULARENABLE]        = CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS,
    [D3DRENDERSTATE_FOGCOLOR]              = CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_FOGTABLEMODE]          = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS | CTX_DIRTY_VS_PROG | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_FOGSTART]              = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_FOGEND]                = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_FOGDENSITY]            = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DRENDERSTATE_RANGEFOGENABLE]        = CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_TEXTUREFACTOR]         = CTX_DIRTY_FFP_FS,

    /* Lighting, Material Sources, Vertex Blending & Clipping */
    [D3DRENDERSTATE_CLIPPING]              = CTX_DIRTY_RS | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG,
    [D3DRENDERSTATE_LIGHTING]              = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_AMBIENT]               = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST,
    [D3DRENDERSTATE_FOGVERTEXMODE]         = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_COLORVERTEX]           = CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_LOCALVIEWER]           = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_NORMALIZENORMALS]      = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_DIFFUSEMATERIALSOURCE] = CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_SPECULARMATERIALSOURCE]= CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_AMBIENTMATERIALSOURCE] = CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_EMISSIVEMATERIALSOURCE]= CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_VERTEXBLEND]           = CTX_DIRTY_FFP_VS,
    [D3DRENDERSTATE_CLIPPLANEENABLE]       = CTX_DIRTY_RS | CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG,

    /* WRAP0..WRAP7 */
    [128u] = RS_FLAG_SPECIAL, [129u] = RS_FLAG_SPECIAL, [130u] = RS_FLAG_SPECIAL, [131u] = RS_FLAG_SPECIAL,
    [132u] = RS_FLAG_SPECIAL, [133u] = RS_FLAG_SPECIAL, [134u] = RS_FLAG_SPECIAL, [135u] = RS_FLAG_SPECIAL,

    /* DX8 Point Sprites, Indexed Vertex Blending & Tweening */
    [MY_D3DRS_POINTSIZE]                   = RS_FLAG_SPECIAL | CTX_DIRTY_RS | CTX_DIRTY_FFP_VS_CONST,
    [MY_D3DRS_POINTSIZE_MIN]               = RS_FLAG_SPECIAL | CTX_DIRTY_RS | CTX_DIRTY_FFP_VS_CONST | CTX_DIRTY_VS_PROG,
    [MY_D3DRS_POINTSIZE_MAX]               = RS_FLAG_SPECIAL | CTX_DIRTY_RS | CTX_DIRTY_FFP_VS_CONST | CTX_DIRTY_VS_PROG,
    [MY_D3DRS_POINTSPRITEENABLE]           = CTX_DIRTY_RS | CTX_DIRTY_FFP_VS | CTX_DIRTY_PS_PROG,
    [MY_D3DRS_POINTSCALEENABLE]            = RS_FLAG_SPECIAL | CTX_DIRTY_RS | CTX_DIRTY_FFP_VS,
    [MY_D3DRS_POINTSCALE_A]                = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST,
    [MY_D3DRS_POINTSCALE_B]                = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST,
    [MY_D3DRS_POINTSCALE_C]                = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST,
    [MY_D3DRS_INDEXEDVERTEXBLENDENABLE]    = RS_FLAG_SPECIAL | CTX_DIRTY_VE | CTX_DIRTY_FFP_VS,
    [MY_D3DRS_TWEENFACTOR]                 = RS_FLAG_SPECIAL | CTX_DIRTY_FFP_VS_CONST,

    /* DX9 Render States (174..209) */
    [MY_D3DRS_SCISSORTESTENABLE]           = RS_FLAG_SPECIAL,
    [MY_D3DRS_SLOPESCALEDEPTHBIAS]         = CTX_DIRTY_RS,
    [MY_D3DRS_ANTIALIASEDLINEENABLE]       = CTX_DIRTY_RS,
    [MY_D3DRS_TWOSIDEDSTENCILMODE]         = CTX_DIRTY_DSA,
    [MY_D3DRS_CCW_STENCILFAIL]             = CTX_DIRTY_DSA,
    [MY_D3DRS_CCW_STENCILZFAIL]            = CTX_DIRTY_DSA,
    [MY_D3DRS_CCW_STENCILPASS]             = CTX_DIRTY_DSA,
    [MY_D3DRS_CCW_STENCILFUNC]             = CTX_DIRTY_DSA,
    [MY_D3DRS_COLORWRITEENABLE1]           = CTX_DIRTY_BLEND,
    [MY_D3DRS_COLORWRITEENABLE2]           = CTX_DIRTY_BLEND,
    [MY_D3DRS_COLORWRITEENABLE3]           = CTX_DIRTY_BLEND,
    [MY_D3DRS_BLENDFACTOR]                 = CTX_DIRTY_BLEND,
    [MY_D3DRS_SRGBWRITEENABLE]             = RS_FLAG_SPECIAL,
    [MY_D3DRS_DEPTHBIAS]                   = CTX_DIRTY_RS,
    [MY_D3DRS_SEPARATEALPHABLENDENABLE]    = CTX_DIRTY_BLEND,
    [MY_D3DRS_SRCBLENDALPHA]               = CTX_DIRTY_BLEND,
    [MY_D3DRS_DESTBLENDALPHA]              = CTX_DIRTY_BLEND,
    [MY_D3DRS_BLENDOPALPHA]                = CTX_DIRTY_BLEND,
};

/* Narrow 32-entry TextureStageState dirty LUT (eliminates spurious FS/VS/TEX invalidations!) */
#define TSS_FLAG_BUMP  (1u << 14)
#define TSS_FLAG_SAMP  (1u << 15)
static const uint16_t g_tss_dirty_lut[32] = {
    [D3DTSS_TEXTUREMAP]            = CTX_DIRTY_TEX,
    [D3DTSS_COLOROP]               = CTX_DIRTY_FFP_FS,
    [D3DTSS_COLORARG1]             = CTX_DIRTY_FFP_FS,
    [D3DTSS_COLORARG2]             = CTX_DIRTY_FFP_FS,
    [D3DTSS_ALPHAOP]               = CTX_DIRTY_FFP_FS,
    [D3DTSS_ALPHAARG1]             = CTX_DIRTY_FFP_FS,
    [D3DTSS_ALPHAARG2]             = CTX_DIRTY_FFP_FS,
    [D3DTSS_BUMPENVMAT00]          = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_BUMPENVMAT01]          = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_BUMPENVMAT10]          = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_BUMPENVMAT11]          = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_TEXCOORDINDEX]         = CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS,
    [D3DTSS_ADDRESS]               = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_ADDRESSU]              = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_ADDRESSV]              = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_BORDERCOLOR]           = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_MAGFILTER]             = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_MINFILTER]             = TSS_FLAG_SAMP | CTX_DIRTY_SAMP | CTX_DIRTY_FFP_FS,
    [D3DTSS_MIPFILTER]             = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_MIPMAPLODBIAS]         = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [D3DTSS_MAXMIPLEVEL]           = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [MY_D3DTSS_MAXANISOTROPY]      = TSS_FLAG_SAMP | CTX_DIRTY_SAMP | CTX_DIRTY_FFP_FS,
    [D3DTSS_BUMPENVLSCALE]         = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_BUMPENVLOFFSET]        = TSS_FLAG_BUMP | CTX_DIRTY_FFP_FS | CTX_DIRTY_PS_PROG,
    [D3DTSS_TEXTURETRANSFORMFLAGS] = CTX_DIRTY_FFP_VS | CTX_DIRTY_FFP_FS,
    [MY_D3DTSS_ADDRESSW]           = TSS_FLAG_SAMP | CTX_DIRTY_SAMP,
    [MY_D3DTSS_COLORARG0]          = CTX_DIRTY_FFP_FS,
    [MY_D3DTSS_ALPHAARG0]          = CTX_DIRTY_FFP_FS,
    [MY_D3DTSS_RESULTARG]          = CTX_DIRTY_FFP_FS,
};

static __attribute__((noinline)) void sb_apply_rs_special(d3d_ctx_t *ctx, DWORD t, DWORD v, LPDWORD lpdwRStates) {
    if (t == 1u) {
        ctx->tss[0][D3DTSS_TEXTUREMAP] = v;
    } else if (t == 3u) {
        ctx->tss[0][D3DTSS_ADDRESS]  = v;
        ctx->tss[0][D3DTSS_ADDRESSU] = v;
        ctx->tss[0][D3DTSS_ADDRESSV] = v;
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 5u) {
        if (v) ctx->rs[D3DRENDERSTATE_WRAP0] |=  D3DWRAPCOORD_0;
        else   ctx->rs[D3DRENDERSTATE_WRAP0] &= ~D3DWRAPCOORD_0;
        if (lpdwRStates) lpdwRStates[D3DRENDERSTATE_WRAP0] = ctx->rs[D3DRENDERSTATE_WRAP0];
        if (ctx->rs[D3DRENDERSTATE_WRAP0] & 0x0Fu) ctx->wrap_active_mask |=  1u;
        else                                       ctx->wrap_active_mask &= ~1u;
    } else if (t == 6u) {
        if (v) ctx->rs[D3DRENDERSTATE_WRAP0] |=  D3DWRAPCOORD_1;
        else   ctx->rs[D3DRENDERSTATE_WRAP0] &= ~D3DWRAPCOORD_1;
        if (lpdwRStates) lpdwRStates[D3DRENDERSTATE_WRAP0] = ctx->rs[D3DRENDERSTATE_WRAP0];
        if (ctx->rs[D3DRENDERSTATE_WRAP0] & 0x0Fu) ctx->wrap_active_mask |=  1u;
        else                                       ctx->wrap_active_mask &= ~1u;
    } else if (t == 17u) {
        ctx->tss[0][D3DTSS_MAGFILTER] = (v == D3DFILTER_LINEAR || v == D3DFILTER_MIPLINEAR ||
                                         v == D3DFILTER_LINEARMIPNEAREST || v == D3DFILTER_LINEARMIPLINEAR)
                                        ? D3DTFG_LINEAR : D3DTFG_POINT;
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 18u) {
        switch (v) {
        case D3DFILTER_NEAREST:          ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_POINT;  ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_NONE;   break;
        case D3DFILTER_LINEAR:           ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_LINEAR; ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_NONE;   break;
        case D3DFILTER_MIPNEAREST:       ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_POINT;  ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_POINT;  break;
        case D3DFILTER_MIPLINEAR:        ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_LINEAR; ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_POINT;  break;
        case D3DFILTER_LINEARMIPNEAREST: ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_POINT;  ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_LINEAR; break;
        case D3DFILTER_LINEARMIPLINEAR:  ctx->tss[0][D3DTSS_MINFILTER] = D3DTFN_LINEAR; ctx->tss[0][D3DTSS_MIPFILTER] = D3DTFP_LINEAR; break;
        default: break;
        }
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 21u) {
        apply_legacy_texmapblend(ctx, v);
    } else if (t == 43u) {
        ctx->tss[0][D3DTSS_BORDERCOLOR] = v;
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 44u) {
        ctx->tss[0][D3DTSS_ADDRESSU] = v;
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 45u) {
        ctx->tss[0][D3DTSS_ADDRESSV] = v;
        ctx->samp_dirty_mask |= 1u;
    } else if (t == 46u) {
        ctx->tss[0][D3DTSS_MIPMAPLODBIAS] = v;
        ctx->samp_dirty_mask |= 1u;
    } else if (t >= 128u && t <= 135u) {
        uint32_t bit = 1u << (t - 128u);
        if (v & 0x0Fu) ctx->wrap_active_mask |=  bit;
        else           ctx->wrap_active_mask &= ~bit;
    } else if (t == D3DRENDERSTATE_AMBIENT) {
        ctx->vs_dirty_mask |= VS_DIRTY_MAT;
        ctx->vs_const_dirty = 1;
    } else if (t == D3DRENDERSTATE_FOGENABLE ||
               t == D3DRENDERSTATE_FOGTABLEMODE ||
               t == D3DRENDERSTATE_FOGVERTEXMODE ||
               t == D3DRENDERSTATE_FOGSTART ||
               t == D3DRENDERSTATE_FOGEND ||
               t == D3DRENDERSTATE_FOGDENSITY) {
        ctx->vs_dirty_mask |= VS_DIRTY_FOG;
        if (t == D3DRENDERSTATE_FOGENABLE || ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
            ctx->vs_const_dirty = 1;
        }
        if (t != D3DRENDERSTATE_FOGVERTEXMODE) {
            ctx->fs_fog_dirty = 1;
        }
    } else if (t == MY_D3DRS_POINTSIZE ||
               t == MY_D3DRS_POINTSIZE_MIN ||
               t == MY_D3DRS_POINTSIZE_MAX) {
        ctx->vs_dirty_mask |= VS_DIRTY_PTS0;
        ctx->vs_const_dirty = 1;
    } else if (t == MY_D3DRS_POINTSCALE_A ||
               t == MY_D3DRS_POINTSCALE_B ||
               t == MY_D3DRS_POINTSCALE_C ||
               t == MY_D3DRS_TWEENFACTOR) {
        ctx->vs_dirty_mask |= VS_DIRTY_PTS1;
        ctx->vs_const_dirty = 1;
    } else if (t == MY_D3DRS_POINTSCALEENABLE ||
               t == D3DRENDERSTATE_LIGHTING ||
               t == D3DRENDERSTATE_LOCALVIEWER ||
               t == D3DRENDERSTATE_NORMALIZENORMALS ||
               t == MY_D3DRS_INDEXEDVERTEXBLENDENABLE) {
        ctx->vs_const_dirty = 1;
    } else if (t == MY_D3DRS_SCISSORTESTENABLE) {
        ctx->vp_dirty = 1;
    } else if (t == MY_D3DRS_SRGBWRITEENABLE) {
        ctx->fb_dirty = 1;
    }
}

static inline void sb_apply_rs_live(d3d_ctx_t *ctx, DWORD t, DWORD v, LPDWORD lpdwRStates) {
    if (__builtin_expect(t < 256u, 1)) {
        uint16_t lut = g_rs_dirty_lut[t];
        uint32_t d;
        if (!(lut & RS_FLAG_LEGACY_TSS) && ctx->rs[t] == v) {
            if (lpdwRStates) lpdwRStates[t] = v;
            return;
        }
        ctx->rs[t] = v;
        if (lpdwRStates) lpdwRStates[t] = v;
        d = (uint32_t)(lut & RS_DIRTY_MASK);
        if (d & CTX_DIRTY_BLEND) {
            if (!ctx->rs[D3DRENDERSTATE_ALPHABLENDENABLE] &&
                (t == D3DRENDERSTATE_SRCBLEND || t == D3DRENDERSTATE_DESTBLEND ||
                 t == MY_D3DRS_BLENDOP || t == MY_D3DRS_SEPARATEALPHABLENDENABLE ||
                 t == MY_D3DRS_SRCBLENDALPHA || t == MY_D3DRS_DESTBLENDALPHA ||
                 t == MY_D3DRS_BLENDOPALPHA || t == MY_D3DRS_BLENDFACTOR)) {
                d &= ~CTX_DIRTY_BLEND;
            }
        }
        if (d & CTX_DIRTY_DSA) {
            if ((!ctx->rs[D3DRENDERSTATE_ZENABLE] &&
                 (t == D3DRENDERSTATE_ZWRITEENABLE || t == D3DRENDERSTATE_ZFUNC)) ||
                (!ctx->rs[D3DRENDERSTATE_ALPHATESTENABLE] &&
                 (t == D3DRENDERSTATE_ALPHAREF || t == D3DRENDERSTATE_ALPHAFUNC)) ||
                (!ctx->rs[D3DRENDERSTATE_STENCILENABLE] &&
                 ((t >= D3DRENDERSTATE_STENCILFAIL && t <= D3DRENDERSTATE_STENCILWRITEMASK) ||
                  (t >= MY_D3DRS_TWOSIDEDSTENCILMODE && t <= MY_D3DRS_CCW_STENCILFUNC)))) {
                d &= ~CTX_DIRTY_DSA;
            }
        }
        if ((d & (CTX_DIRTY_PS_PROG | CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_FS | CTX_DIRTY_FFP_VS)) &&
            !ctx->rs[D3DRENDERSTATE_FOGENABLE] &&
            (t == D3DRENDERSTATE_FOGCOLOR || t == D3DRENDERSTATE_FOGTABLEMODE ||
             t == D3DRENDERSTATE_FOGSTART || t == D3DRENDERSTATE_FOGEND ||
             t == D3DRENDERSTATE_FOGDENSITY || t == D3DRENDERSTATE_FOGVERTEXMODE ||
             t == D3DRENDERSTATE_RANGEFOGENABLE)) {
            d = 0u;
        }
        ctx->dirty |= d;
        if (__builtin_expect(lut & RS_FLAG_SPECIAL, 0)) {
            sb_apply_rs_special(ctx, t, v, lpdwRStates);
        }
    }
}

static sb_light_rec_t *sb_find_or_add_light(d3d_stateblock_t *sb, DWORD idx) {
    uint32_t k;
    for (k = 0u; k < (uint32_t)sb->n_lights; k++) {
        if (sb->lights[k].idx == idx) return &sb->lights[k];
    }
    if (sb->n_lights >= MAX_SB_LIGHTS) return NULL;
    k = (uint32_t)sb->n_lights++;
    d3d_zero(&sb->lights[k], sizeof(sb_light_rec_t));
    sb->lights[k].idx = idx;
    return &sb->lights[k];
}

static void sb_capture_existing(d3d_ctx_t *ctx, d3d_stateblock_t *sb) {
    uint32_t i, s;
    for (i = 0; i < 256u; i++) {
        if (sb->rs_mask[i >> 5] & (1u << (i & 31u))) sb->rs[i] = ctx->rs[i];
    }
    for (s = 0; s < 8u; s++) {
        uint32_t m = sb->tss_mask[s];
        if (!m) continue;
        for (i = 0; i < 32u; i++) {
            if (m & (1u << i)) sb->tss[s][i] = ctx->tss[s][i];
        }
    }
    for (i = 0u; i < MAX_WORLD_MATS; i++) {
        if (sb->xform_mask & (1u << i)) d3d_memcpy(sb->m_world[i], ctx->m_world[i], 64u);
    }
    if (sb->xform_mask & (1u << 16)) d3d_memcpy(sb->m_view, ctx->m_view, 64u);
    if (sb->xform_mask & (1u << 17)) d3d_memcpy(sb->m_proj, ctx->m_proj, 64u);
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if (sb->xform_mask & (1u << (18u + s))) d3d_memcpy(sb->m_tex[s], ctx->m_tex[s], 64u);
    }
    if (sb->has_material) sb->material = ctx->material;
    if (sb->capture_all_lights) {
        sb->n_lights = 0u;
        for (i = 0u; i < MAX_LIGHT_SLOTS && sb->n_lights < MAX_SB_LIGHTS; i++) {
            if (ctx->lights[i].used && (ctx->lights[i].defined || ctx->lights[i].enabled)) {
                sb_light_rec_t *r = &sb->lights[sb->n_lights++];
                r->idx      = ctx->lights[i].idx;
                r->has_en   = 1u;
                r->en_val   = ctx->lights[i].enabled ? 1u : 0u;
                r->has_data = ctx->lights[i].defined ? 1u : 0u;
                if (r->has_data) r->data = ctx->lights[i].data;
            }
        }
    } else {
        for (i = 0u; i < (uint32_t)sb->n_lights; i++) {
            sb_light_rec_t *r = &sb->lights[i];
            int sl = ctx_find_light_slot(ctx, r->idx, 0);
            if (r->has_en) r->en_val = (sl >= 0 && ctx->lights[sl].enabled) ? 1u : 0u;
            if (r->has_data && sl >= 0 && ctx->lights[sl].defined) r->data = ctx->lights[sl].data;
        }
    }
    if (sb->has_vp) {
        sb->vp_x = ctx->vp_x; sb->vp_y = ctx->vp_y;
        sb->vp_w = ctx->vp_w; sb->vp_h = ctx->vp_h;
    }
    if (sb->has_zrange) {
        sb->vp_minz = ctx->vp_minz; sb->vp_maxz = ctx->vp_maxz;
    }
    for (i = 0u; i < 6u; i++) {
        if (sb->clip_plane_mask & (1u << i)) {
            d3d_memcpy(sb->clip_planes[i], ctx->clip_planes[i], 16u);
        }
    }
    if (sb->has_vs) sb->vs_hdl = ctx->cur_vs_hdl;
    if (sb->has_ps) sb->ps_hdl = ctx->cur_ps_hdl;
    for (s = 0u; s < VS8_MAX_STREAMS; s++) {
        if (sb->stream_mask & (1u << s)) {
            sb->stream_vb_hdl[s] = ctx->streams[s].vb_hdl;
            sb->stream_stride[s] = ctx->streams[s].stride;
        }
    }
    if (sb->has_ib) {
        sb->ib_hdl    = ctx->ib_hdl;
        sb->ib_stride = ctx->ib_stride;
    }
    for (i = 0u; i < VS8_MAX_CONSTS; i++) {
        if (sb->vs8_const_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(sb->vs8_consts[i], ctx->vs8_consts[i], 16u);
        }
    }
    for (i = 0u; i < 8u; i++) {
        if (sb->ps8_const_mask & (1u << i)) {
            d3d_memcpy(sb->ps8_consts[i], ctx->ps8_consts[i], 16u);
        }
    }
    if (ctx->dx9 && ctx->sbs) {
        viogpu_dx9_sb_capture(ctx, (uint32_t)(sb - ctx->sbs));
    }
}

static void sb_create_typed(d3d_ctx_t *ctx, DWORD handle, D3DSTATEBLOCKTYPE sbType) {
    d3d_stateblock_t *sb = sb_alloc(ctx, handle);
    uint32_t i, s;
    if (!sb) return;
    if (sbType == D3DSBT_ALL) {
        for (i = 0; i < 256u; i++) {
            /* Skip legacy DX3/5/6 TSS/WRAP aliases and DEBUGMONITORTOKEN (165) */
            if (i == 1u || i == 3u || i == 5u || i == 6u ||
                i == 17u || i == 18u || i == 21u ||
                i == 43u || i == 44u || i == 45u || i == 46u || i == 165u) continue;
            sb->rs_mask[i >> 5] |= (1u << (i & 31u));
        }
        /* Bits 1..11, 13..28: exclude TEXTUREMAP(0) and legacy ADDRESS(12) */
        for (s = 0u; s < MAX_TEX_STAGES; s++) sb->tss_mask[s] = 0x1FFFEFFEu;
        sb->xform_mask      = (1u << (18u + MAX_TEX_STAGES)) - 1u;
        sb->has_material    = 1;
        sb->has_vp          = 1;
        sb->has_zrange      = 1;
        sb->clip_plane_mask = 0x3Fu;
        sb->has_vs          = 1;
        sb->has_ps          = 1;
        sb->stream_mask     = 0u;
        sb->has_ib          = 0;
        sb->vs8_const_mask[0] = 0xFFFFFFFFu;
        sb->vs8_const_mask[1] = 0xFFFFFFFFu;
        sb->vs8_const_mask[2] = 0xFFFFFFFFu;
        sb->ps8_const_mask    = 0xFFu;
        /* [P1-15] Capture enabled & defined state of ALL active light slots so lights added later are disabled! */
        sb->capture_all_lights = 1u;
    } else if (sbType == D3DSBT_PIXELSTATE) {
        for (i = 0; i < 256u; i++) {
            if (sb_is_pixel_rs(i)) sb->rs_mask[i >> 5] |= (1u << (i & 31u));
        }
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            /* Per DX8 spec: D3DSBT_PIXELSTATE captures TSS bits 1..11, 13..28 (including TCI & TTF) */
            sb->tss_mask[s] = 0x1FFFEFFEu;
        }
        sb->has_ps = 1;
        sb->ps8_const_mask = 0xFFu;
    } else if (sbType == D3DSBT_VERTEXSTATE) {
        for (i = 0; i < 256u; i++) {
            if (sb_is_vertex_rs(i)) sb->rs_mask[i >> 5] |= (1u << (i & 31u));
        }
        for (s = 0u; s < MAX_TEX_STAGES; s++) {
            sb->tss_mask[s] = (1u << D3DTSS_TEXCOORDINDEX) | (1u << D3DTSS_TEXTURETRANSFORMFLAGS);
        }
        sb->has_material    = 0;
        sb->has_vs          = 1;
        sb->vs8_const_mask[0] = 0xFFFFFFFFu;
        sb->vs8_const_mask[1] = 0xFFFFFFFFu;
        sb->vs8_const_mask[2] = 0xFFFFFFFFu;
        sb->clip_plane_mask = 0u;
        /* [P1-15] Capture enabled & defined state of ALL active light slots! */
        sb->capture_all_lights = 1u;
    }
    sb_capture_existing(ctx, sb);
    if (ctx->dx9 && ctx->sbs) {
        viogpu_dx9_sb_create_typed(ctx, (uint32_t)(sb - ctx->sbs), sbType);
    }
}

static void sb_execute(d3d_ctx_t *ctx, d3d_stateblock_t *sb, LPDWORD lpdwRStates) {
    uint32_t i, s;
    int light_changed = 0;
    for (i = 0; i < 256u; i++) {
        if (sb->rs_mask[i >> 5] & (1u << (i & 31u))) {
            sb_apply_rs_live(ctx, i, sb->rs[i], lpdwRStates);
        }
    }
    for (s = 0; s < 8u; s++) {
        uint32_t m = sb->tss_mask[s];
        if (!m) continue;
        if (m & 0x00C00780u) ctx->fs_bump_dirty = 1; /* BUMPENVMAT00..11 (7..10), LSCALE/LOFFSET (22..23) */
        for (i = 0; i < 32u; i++) {
            if (m & (1u << i)) {
                ctx->tss[s][i] = sb->tss[s][i];
                if (i == D3DTSS_ADDRESS) {
                    ctx->tss[s][D3DTSS_ADDRESSU] = sb->tss[s][i];
                    ctx->tss[s][D3DTSS_ADDRESSV] = sb->tss[s][i];
                }
                if (s == 0u && (i == D3DTSS_ALPHAOP || i == D3DTSS_ALPHAARG1 || i == D3DTSS_ALPHAARG2)) {
                    ctx->legacy_modulate_alpha = 0;
                }
            }
        }
    }
    for (i = 0u; i < MAX_WORLD_MATS; i++) {
        if (sb->xform_mask & (1u << i)) {
            d3d_memcpy(ctx->m_world[i], sb->m_world[i], 64u);
            if (i == 0u) {
                ctx->mat_world0_dirty = 1;
            } else if (i <= 3u) {
                ctx->vs_world1_dirty_mask    |= (uint8_t)(1u << (i - 1u));
                ctx->vs_world1_it_dirty_mask |= (uint8_t)(1u << (i - 1u));
            }
            ctx->vs_pal_dirty_mask    |= (1u << i);
            ctx->vs_pal_it_dirty_mask |= (1u << i);
            ctx->vs_dirty_mask        |= VS_DIRTY_PAL | VS_DIRTY_PAL_IT;
        }
    }
    if (sb->xform_mask & (1u << 16)) {
        d3d_memcpy(ctx->m_view, sb->m_view, 64u);
        ctx->mat_view_dirty = 1;
        ctx->mat_vp_dirty   = 1;
    }
    if (sb->xform_mask & (1u << 17)) {
        d3d_memcpy(ctx->m_proj, sb->m_proj, 64u);
        ctx->mat_vp_dirty = 1;
    }
    for (s = 0u; s < MAX_TEX_STAGES; s++) {
        if (sb->xform_mask & (1u << (18u + s))) {
            d3d_memcpy(ctx->m_tex[s], sb->m_tex[s], 64u);
            ctx->vs_texmat_dirty_mask |= (1u << s);
        }
    }
    if (sb->has_material) {
        ctx->material       = sb->material;
        ctx->vs_dirty_mask |= VS_DIRTY_MAT;
    }
    if (sb->capture_all_lights) {
        for (i = 0u; i < MAX_LIGHT_SLOTS; i++) {
            if (ctx->lights[i].used && ctx->lights[i].enabled) {
                ctx->lights[i].enabled = 0;
                light_changed = 1;
            }
        }
    }
    for (i = 0u; i < (uint32_t)sb->n_lights; i++) {
        const sb_light_rec_t *r = &sb->lights[i];
        if (r->has_data) {
            ctx_set_light_data(ctx, r->idx, &r->data);
            light_changed = 1;
        }
        if (r->has_en) {
            ctx_set_light_enable(ctx, r->idx, r->en_val ? 1 : 0);
            light_changed = 1;
        }
    }
    if (light_changed) ctx_rebuild_active_lights(ctx);
    if (sb->has_vp) {
        ctx->vp_x = sb->vp_x; ctx->vp_y = sb->vp_y;
        ctx->vp_w = sb->vp_w; ctx->vp_h = sb->vp_h;
        ctx->vp_dirty = 1;
    }
    if (sb->has_zrange) {
        ctx->vp_minz = sb->vp_minz; ctx->vp_maxz = sb->vp_maxz;
        ctx->vp_dirty = 1;
    }
    if (sb->clip_plane_mask != 0u) {
        for (i = 0u; i < 6u; i++) {
            if (sb->clip_plane_mask & (1u << i)) {
                d3d_memcpy(ctx->clip_planes[i], sb->clip_planes[i], 16u);
            }
        }
        ctx->clip_state_dirty = 1;
        if (sb->clip_plane_mask & 0x0Fu) ctx->vs_dirty_mask |= VS_DIRTY_CLIP03;
        if (sb->clip_plane_mask & 0x30u) ctx->vs_dirty_mask |= VS_DIRTY_CLIP45;
    }
    if (sb->has_vs) {
        ctx->cur_vs_hdl = sb->vs_hdl;
        ctx->cur_vs_obj = (sb->vs_hdl & 1u) ? dx8_vs_find(ctx, sb->vs_hdl) : NULL;
        dx8_apply_vs_decl_consts(ctx, sb->vs_hdl);
    }
    if (sb->has_ps) {
        ctx->cur_ps_hdl = sb->ps_hdl;
        ctx->cur_ps_obj = sb->ps_hdl ? dx8_ps_find(ctx, sb->ps_hdl) : NULL;
    }
    for (i = 0u; i < VS8_MAX_CONSTS; i++) {
        if (sb->vs8_const_mask[i >> 5] & (1u << (i & 31u))) {
            d3d_memcpy(ctx->vs8_consts[i], sb->vs8_consts[i], 16u);
            ctx->vs8_consts_dirty = 1;
            if (i < (uint32_t)ctx->vs8_dirty_min) ctx->vs8_dirty_min = (uint16_t)i;
            if (ctx->dx9) {
                d3d_memcpy(ctx->dx9->vs_constf[i], sb->vs8_consts[i], 16u);
                ctx->dx9->vs_constf_dirty = 1u;
                if (i < (uint32_t)ctx->dx9->vs_constf_dirty_min) ctx->dx9->vs_constf_dirty_min = (uint16_t)i;
            }
        }
    }
    for (i = 0u; i < 8u; i++) {
        if (sb->ps8_const_mask & (1u << i)) {
            d3d_memcpy(ctx->ps8_consts[i], sb->ps8_consts[i], 16u);
            ctx->ps8_consts_dirty = 1;
            if (ctx->dx9) {
                d3d_memcpy(ctx->dx9->ps_constf[i], sb->ps8_consts[i], 16u);
                ctx->dx9->ps_constf_dirty = 1u;
                if (i < (uint32_t)ctx->dx9->ps_constf_dirty_min) ctx->dx9->ps_constf_dirty_min = (uint16_t)i;
            }
        }
    }
    for (s = 0u; s < VS8_MAX_STREAMS; s++) {
        if (sb->stream_mask & (1u << s)) {
            ctx->streams[s].vb_hdl = sb->stream_vb_hdl[s];
            ctx->streams[s].stride = sb->stream_stride[s];
            ctx->streams[s].is_um  = 0;
        }
    }
    if (sb->has_ib) {
        ctx->ib_hdl    = sb->ib_hdl;
        ctx->ib_stride = sb->ib_stride;
    }
    ctx->wrap_active_mask = 0u;
    for (i = 0u; i < 8u; i++) {
        if (ctx->rs[128u + i] & 0x0Fu) ctx->wrap_active_mask |= (1u << i);
    }
    if (ctx->dx9 && ctx->sbs) {
        viogpu_dx9_sb_execute(ctx, (uint32_t)(sb - ctx->sbs));
    }
    ctx->fs_fog_dirty      = 1;
    ctx->vs_const_dirty    = 1;
    ctx->tex_dirty_mask    = 0xFFFFu;
    ctx->ffp_tex_dirty     = 1u;
    ctx->samp_dirty_mask   = 0xFFu;
    ctx->ffp_vs_meta_valid = 0u;
    ctx->dirty             = CTX_DIRTY_ALL;
}

int ddpf_compatible(const DDPIXELFORMAT *a, const DDPIXELFORMAT *b) {
    DWORD fmask = DDPF_FOURCC | DDPF_D3DFORMAT | DDPF_RGB | DDPF_PALETTEINDEXED8 | DDPF_LUMINANCE |
                  DDPF_ALPHA | DDPF_ALPHAPIXELS | DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
    if ((a->dwFlags & DDPF_D3DFORMAT) || (b->dwFlags & DDPF_D3DFORMAT)) {
        if ((a->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) &&
            (b->dwFlags & (DDPF_D3DFORMAT | DDPF_FOURCC)) &&
            a->dwFourCC == b->dwFourCC && a->dwFourCC != 0u) {
            return 1;
        }
        return 0;
    }
    if ((a->dwFlags & DDPF_FOURCC) || (b->dwFlags & DDPF_FOURCC)) {
        if (!(a->dwFlags & DDPF_FOURCC) || !(b->dwFlags & DDPF_FOURCC)) return 0;
        if (a->dwFourCC != b->dwFourCC) return 0;
        return is_bc_fourcc(a->dwFourCC);
    }
    /* Allow D3D8/9 UpdateTexture X8R8G8B8 <-> A8R8G8B8 (and X1/A1 1555, X4/A4 4444) */
    if ((a->dwFlags & (fmask & ~DDPF_ALPHAPIXELS)) == DDPF_RGB &&
        (b->dwFlags & (fmask & ~DDPF_ALPHAPIXELS)) == DDPF_RGB &&
        a->dwRGBBitCount == b->dwRGBBitCount &&
        a->dwRBitMask == b->dwRBitMask && a->dwGBitMask == b->dwGBitMask &&
        a->dwBBitMask == b->dwBBitMask) {
        return 1;
    }
    if ((a->dwFlags & fmask) != (b->dwFlags & fmask)) return 0;
    if (a->dwRGBBitCount != b->dwRGBBitCount) return 0;
    if (a->dwRBitMask != b->dwRBitMask || a->dwGBitMask != b->dwGBitMask ||
        a->dwBBitMask != b->dwBBitMask || a->dwRGBAlphaBitMask != b->dwRGBAlphaBitMask) return 0;
    return 1;
}

uint32_t surf_fill_mip_snaps(const d3d_surf_t *s, LPDDRAWI_DDRAWSURFACE_LCL fallback_lcl,
                             d3d_mip_snap_t out[12]) {
    if (s && s->is_dx8_snap) {
        if (s->snap_nmips > 0u) {
            uint32_t n = (s->snap_nmips <= 12u) ? (uint32_t)s->snap_nmips : 12u;
            d3d_memcpy(out, s->snap_mips, n * (uint32_t)sizeof(d3d_mip_snap_t));
            return n;
        }
        if (s->fp_vidmem != 0u && s->width > 0u && s->height > 0u) {
            out[0].fp          = s->fp_vidmem;
            out[0].pitch       = s->pitch;
            out[0].slice_pitch = s->slice_pitch ? s->slice_pitch : (s->pitch * s->height);
            out[0].w           = (uint16_t)s->width;
            out[0].h           = (uint16_t)s->height;
            out[0].d           = s->depth ? s->depth : 1u;
            return 1u;
        }
        return 0u;
    }
    {
        LPDDRAWI_DDRAWSURFACE_LCL top = fallback_lcl ? fallback_lcl : (s ? s->surf_lcl : NULL);
        LPDDRAWI_DDRAWSURFACE_LCL mips[12];
        uint32_t nm, lv, n = 0u;
        if (!top) return 0u;
        nm = collect_mip_chain(top, mips);
        for (lv = 0u; lv < nm && lv < 12u; lv++) {
            uint32_t sp;
            if (!mips[lv] || !mips[lv]->lpGbl) break;
            out[n].fp    = (uint32_t)mips[lv]->lpGbl->fpVidMem;
            out[n].pitch = (uint32_t)mips[lv]->lpGbl->lPitch;
            out[n].w     = (uint16_t)mips[lv]->lpGbl->wWidth;
            out[n].h     = (uint16_t)mips[lv]->lpGbl->wHeight;
            out[n].d     = lcl_vol_depth(mips[lv]);
            sp           = (uint32_t)mips[lv]->lpGbl->dwBlockSizeY;
            out[n].slice_pitch = sp ? sp : (out[n].pitch * (uint32_t)out[n].h);
            n++;
        }
        return n;
    }
}

static __attribute__((noinline)) void texblt_copy_surf_chain(const DDPIXELFORMAT *pf,
                                                             const d3d_surf_t *dst_s,
                                                             LPDDRAWI_DDRAWSURFACE_LCL dst_lcl,
                                                             const d3d_surf_t *src_s,
                                                             LPDDRAWI_DDRAWSURFACE_LCL src_lcl,
                                                             const D3DHAL_DP2TEXBLT *tb) {
    d3d_mip_snap_t dm[12], sm[12];
    uint32_t dn, sn, lv, n, src_skip = 0u;
    int full_rect, shift_src_rect;
    dn = surf_fill_mip_snaps(dst_s, dst_lcl, dm);
    sn = surf_fill_mip_snaps(src_s, src_lcl, sm);
    if (dn == 0u || sn == 0u) return;
    full_rect = (tb->rSrc.right <= tb->rSrc.left ||
                 tb->rSrc.bottom <= tb->rSrc.top) ? 1 : 0;
    if (sm[0].w > dm[0].w || sm[0].h > dm[0].h) {
        uint32_t k;
        for (k = 0u; k < sn; k++) {
            if (sm[k].w == dm[0].w && sm[k].h == dm[0].h) {
                src_skip = k;
                break;
            }
        }
    }
    shift_src_rect = (!full_rect && src_skip > 0u &&
                      ((int32_t)tb->rSrc.right > (int32_t)dm[0].w ||
                       (int32_t)tb->rSrc.bottom > (int32_t)dm[0].h)) ? 1 : 0;
    n = (dn < (sn - src_skip)) ? dn : (sn - src_skip);
    if (n == 0u) return;
    for (lv = 0; lv < n; lv++) {
        uint32_t slv = src_skip + lv;
        int32_t sx, sy, dx, dy, sw, sh;
        uint32_t sw_tot = (uint32_t)sm[slv].w, sh_tot = (uint32_t)sm[slv].h;
        uint32_t dw_tot = (uint32_t)dm[lv].w, dh_tot = (uint32_t)dm[lv].h;
        if (!dm[lv].fp || !sm[slv].fp || !sw_tot || !sh_tot || !dw_tot || !dh_tot) break;
        if (full_rect) {
            sx = 0; sy = 0; dx = 0; dy = 0;
            sw = (int32_t)sw_tot;
            sh = (int32_t)sh_tot;
        } else {
            /* [P0-9 / P1-20] Scale sub-rects by >> (lv + src_skip_shift) & clip negative coords properly! */
            int32_t rl = (int32_t)tb->rSrc.left;
            int32_t rt = (int32_t)tb->rSrc.top;
            int32_t rr = (int32_t)tb->rSrc.right;
            int32_t rb = (int32_t)tb->rSrc.bottom;
            int32_t px = (int32_t)tb->pDest.x;
            int32_t py = (int32_t)tb->pDest.y;
            uint32_t sh_lv = lv + (shift_src_rect ? src_skip : 0u);
            if (sh_lv > 0u) {
                int32_t rnd = (1 << sh_lv) - 1;
                rl >>= sh_lv;
                rt >>= sh_lv;
                rr = (rr + rnd) >> sh_lv;
                rb = (rb + rnd) >> sh_lv;
                px >>= sh_lv;
                py >>= sh_lv;
            }
            sx = rl; sy = rt;
            dx = px; dy = py;
            sw = rr - rl;
            sh = rb - rt;
        }
        if (sx < 0) { dx -= sx; sw += sx; sx = 0; }
        if (sy < 0) { dy -= sy; sh += sy; sy = 0; }
        if (dx < 0) { sx -= dx; sw += dx; dx = 0; }
        if (dy < 0) { sy -= dy; sh += dy; dy = 0; }
        if (sw <= 0 || sh <= 0) continue;
        if (sx >= (int32_t)sw_tot || sy >= (int32_t)sh_tot) continue;
        if (dx >= (int32_t)dw_tot || dy >= (int32_t)dh_tot) continue;
        if (sx + sw > (int32_t)sw_tot) sw = (int32_t)sw_tot - sx;
        if (sy + sh > (int32_t)sh_tot) sh = (int32_t)sh_tot - sy;
        if (dx + sw > (int32_t)dw_tot) sw = (int32_t)dw_tot - dx;
        if (dy + sh > (int32_t)dh_tot) sh = (int32_t)dh_tot - dy;
        if (sw <= 0 || sh <= 0) continue;

        if ((pf->dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(pf->dwFourCC)) {
            uint32_t sbw = (sw_tot + 3u) >> 2;
            uint32_t sbh = (sh_tot + 3u) >> 2;
            uint32_t dbw = (dw_tot + 3u) >> 2;
            uint32_t dbh = (dh_tot + 3u) >> 2;
            uint32_t bsz = bc_block_bytes(pf->dwFourCC);
            uint32_t bsx = (uint32_t)sx >> 2;
            uint32_t bsy = (uint32_t)sy >> 2;
            uint32_t bdx = (uint32_t)dx >> 2;
            uint32_t bdy = (uint32_t)dy >> 2;
            uint32_t bsr = ((uint32_t)(sx + sw) + 3u) >> 2;
            uint32_t bsb = ((uint32_t)(sy + sh) + 3u) >> 2;
            uint32_t bsw = (bsr > bsx) ? (bsr - bsx) : 0u;
            uint32_t bsh = (bsb > bsy) ? (bsb - bsy) : 0u;
            uint32_t by;
            int rev_y;
            if (bsx >= sbw || bsy >= sbh || bdx >= dbw || bdy >= dbh) continue;
            if (bsx + bsw > sbw) bsw = sbw - bsx;
            if (bsy + bsh > sbh) bsh = sbh - bsy;
            if (bdx + bsw > dbw) bsw = dbw - bdx;
            if (bdy + bsh > dbh) bsh = dbh - bdy;
            if (bsw == 0 || bsh == 0) continue;
            rev_y = (dm[lv].fp == sm[slv].fp && bdy > bsy) ? 1 : 0;
            for (by = 0; by < bsh; by++) {
                uint32_t rby = rev_y ? (bsh - 1u - by) : by;
                d3d_memmove((uint8_t *)(uintptr_t)dm[lv].fp + ((bdy + rby) * dbw + bdx) * bsz,
                            (const uint8_t *)(uintptr_t)sm[slv].fp + ((bsy + rby) * sbw + bsx) * bsz,
                            bsw * bsz);
            }
        } else {
            uint32_t bpp_bytes = ddpf_bytes_per_pixel(pf);
            uint32_t spitch = sm[slv].pitch;
            uint32_t dpitch = dm[lv].pitch;
            uint32_t y;
            int rev_y;
            if (bpp_bytes == 0u || bpp_bytes > 16u) continue;
            if (spitch < ((uint32_t)sx + (uint32_t)sw) * bpp_bytes) continue;
            if (dpitch < ((uint32_t)dx + (uint32_t)sw) * bpp_bytes) continue;
            rev_y = (dm[lv].fp == sm[slv].fp && dy > sy) ? 1 : 0;
            for (y = 0; y < (uint32_t)sh; y++) {
                uint32_t ry = rev_y ? ((uint32_t)sh - 1u - y) : y;
                d3d_memmove((uint8_t *)(uintptr_t)dm[lv].fp + ((uint32_t)dy + ry) * dpitch + (uint32_t)dx * bpp_bytes,
                            (const uint8_t *)(uintptr_t)sm[slv].fp + ((uint32_t)sy + ry) * spitch + (uint32_t)sx * bpp_bytes,
                            (uint32_t)sw * bpp_bytes);
            }
        }
    }
}

/* ============================================================================
 * [DX8] Phase 1 Fixed-Function Stream 0, 16/32-bit HW IB & DP2 Draw Helpers
 * ============================================================================ */
static inline int dx8_prim_to_pipe_and_vcount(DWORD primType, DWORD primCount,
                                              uint32_t *out_pipe, uint32_t *out_vcount) {
    if (primCount == 0u) return 0;
    switch (primType) {
    case D3DPT_POINTLIST:
        *out_pipe   = PIPE_PRIM_POINTS;
        *out_vcount = primCount;
        return 1;
    case D3DPT_LINELIST:
        if (primCount > 0x7FFFFFFFu) return 0;
        *out_pipe   = PIPE_PRIM_LINES;
        *out_vcount = primCount * 2u;
        return 1;
    case D3DPT_LINESTRIP:
        if (primCount >= 0xFFFFFFFFu) return 0;
        *out_pipe   = PIPE_PRIM_LINE_STRIP;
        *out_vcount = primCount + 1u;
        return 1;
    case D3DPT_TRIANGLELIST:
        if (primCount > 0x55555555u) return 0;
        *out_pipe   = PIPE_PRIM_TRIANGLES;
        *out_vcount = primCount * 3u;
        return 1;
    case D3DPT_TRIANGLESTRIP:
        if (primCount >= 0xFFFFFFFEu) return 0;
        *out_pipe   = PIPE_PRIM_TRIANGLE_STRIP;
        *out_vcount = primCount + 2u;
        return 1;
    case D3DPT_TRIANGLEFAN:
        if (primCount >= 0xFFFFFFFEu) return 0;
        *out_pipe   = PIPE_PRIM_TRIANGLE_FAN;
        *out_vcount = primCount + 2u;
        return 1;
    default:
        return 0;
    }
}

/* Fast SSE2-accelerated 16-bit / scalar 32-bit index min/max scanner with 64-entry static-IB range cache */
static inline void scan_ib_minmax_cached(d3d_ctx_t *ctx, uint32_t sib_res, uint32_t sib_ug,
                                         uint32_t start_idx_bytes, const uint8_t *ib_ptr,
                                         uint32_t icount, uint32_t ib_stride,
                                         uint32_t *out_min, uint32_t *out_max) {
    uint32_t min_i = 0xFFFFFFFFu, max_i = 0u, k = 0u;
    ctx_ib_range_t *rc = NULL;
    if (sib_res != 0u && sib_ug != 0u) {
        uint32_t slot = (sib_res ^ (start_idx_bytes >> 2) ^ (icount * 37u)) & IB_RANGE_CACHE_MASK;
        rc = &ctx->ib_range_cache[slot];
        if (__builtin_expect(rc->sib_res == sib_res && rc->uploaded_gen == sib_ug &&
                             rc->start_idx_bytes == start_idx_bytes &&
                             rc->icount == icount && rc->ib_stride == ib_stride, 1)) {
            *out_min = rc->min_i;
            *out_max = rc->max_i;
            return;
        }
    }
    if (ib_stride == 2u) {
        const uint16_t *p16 = (const uint16_t *)ib_ptr;
#ifdef __SSE2__
        if (icount >= 16u) {
            __m128i bias = _mm_set1_epi16((short)0x8000);
            __m128i vmin = _mm_set1_epi16((short)0x7FFF);
            __m128i vmax = _mm_set1_epi16((short)0x8000);
            for (; k + 8u <= icount; k += 8u) {
                __m128i v = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(p16 + k)), bias);
                vmin = _mm_min_epi16(vmin, v);
                vmax = _mm_max_epi16(vmax, v);
            }
            vmin = _mm_min_epi16(vmin, _mm_srli_si128(vmin, 8));
            vmin = _mm_min_epi16(vmin, _mm_srli_si128(vmin, 4));
            vmin = _mm_min_epi16(vmin, _mm_srli_si128(vmin, 2));
            vmax = _mm_max_epi16(vmax, _mm_srli_si128(vmax, 8));
            vmax = _mm_max_epi16(vmax, _mm_srli_si128(vmax, 4));
            vmax = _mm_max_epi16(vmax, _mm_srli_si128(vmax, 2));
            min_i = ((uint32_t)_mm_cvtsi128_si32(vmin) ^ 0x8000u) & 0xFFFFu;
            max_i = ((uint32_t)_mm_cvtsi128_si32(vmax) ^ 0x8000u) & 0xFFFFu;
        }
#endif
        for (; k < icount; k++) {
            uint32_t v = p16[k];
            if (v < min_i) min_i = v;
            if (v > max_i) max_i = v;
        }
    } else {
        const uint32_t *p32 = (const uint32_t *)ib_ptr;
        for (k = 0u; k < icount; k++) {
            uint32_t v = p32[k];
            if (v < min_i) min_i = v;
            if (v > max_i) max_i = v;
        }
    }
    if (rc) {
        rc->sib_res         = sib_res;
        rc->uploaded_gen    = sib_ug;
        rc->start_idx_bytes = start_idx_bytes;
        rc->icount          = icount;
        rc->ib_stride       = ib_stride;
        rc->min_i           = min_i;
        rc->max_i           = max_i;
    }
    *out_min = min_i;
    *out_max = max_i;
}

/* ============================================================================
 * [DX8 Ph2-4] Multi-Stream Vertex Draw Helpers + VolumeBlt + Phase 1 Fast Path
 * ============================================================================ */
int dx8_resolve_stream(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                       uint32_t s, uint32_t min_stride, const uint8_t **out_base,
                       uint32_t *out_stride, uint32_t *out_buf_sz,
                       uint32_t *out_svb_res, uint32_t *out_svb_sz,
                       uint32_t *out_fp, uint32_t *out_tgen) {
    uint32_t stride, eff_min;
    *out_base = NULL; *out_stride = 0u; *out_buf_sz = 0u;
    *out_svb_res = 0u; *out_svb_sz = 0u;
    *out_fp = 0u; *out_tgen = 0u;
    if (s >= VS8_MAX_STREAMS) return 0;
    stride  = ctx->streams[s].stride;
    eff_min = stride ? stride : (min_stride ? min_stride : 4u);

    if (ctx->streams[s].is_um && s == 0u) {
        const uint8_t *vbase = NULL;
        if ((pd->dwFlags & D3DHALDP2_USERMEMVERTICES) && pd->lpVertices) {
            vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
        } else if (!(pd->dwFlags & D3DHALDP2_USERMEMVERTICES) &&
                   pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
            vbase = (const uint8_t *)(uintptr_t)pd->lpDDVertex->lpGbl->fpVidMem + pd->dwVertexOffset;
        }
        if (!vbase) return 0;
        *out_base   = vbase;
        *out_stride = stride;
        return 1;
    }
    if (ctx->streams[s].vb_hdl != 0u) {
        d3d_surf_t *vs = ctx_get_stream_surf(ctx, s, ctx->streams[s].vb_hdl);
        const uint8_t *vbase;
        uint32_t buf_sz, svb_res = 0u, svb_sz = 0u, tgen = 0u;
        if (!vs || !vs->fp_vidmem) return 0;
        vbase  = (const uint8_t *)(uintptr_t)vs->fp_vidmem;
        buf_sz = vs->linear_size ? vs->linear_size : (vs->pitch ? vs->pitch : vs->width);
        *out_base   = vbase;
        *out_stride = stride;
        *out_buf_sz = buf_sz;
        *out_fp     = vs->fp_vidmem;
        if (ctx_try_get_static_buf_by_fp_cached(ctx, vs->fp_vidmem, NULL, vbase, 0,
                                                &ctx->stream_vb_cache[s],
                                                &svb_res, &svb_sz, &tgen, NULL) &&
            svb_sz >= eff_min) {
            *out_svb_res = svb_res;
            *out_svb_sz  = svb_sz;
        }
        *out_tgen = tgen;
        return 1;
    }
    if (s == 0u) {
        const uint8_t *vbase = NULL;
        if ((pd->dwFlags & D3DHALDP2_USERMEMVERTICES) && pd->lpVertices) {
            vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
        } else if (!(pd->dwFlags & D3DHALDP2_USERMEMVERTICES) &&
                   pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
            vbase = (const uint8_t *)(uintptr_t)pd->lpDDVertex->lpGbl->fpVidMem + pd->dwVertexOffset;
        }
        if (!vbase) return 0;
        *out_base   = vbase;
        *out_stride = stride;
        return 1;
    }
    return 0;
}

static __attribute__((noinline)) void dx8_draw_streams_nonindexed(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd, dx8_vs_t *vs,
    uint32_t pipe_prim, uint32_t vstart, uint32_t vcount, uint32_t s0_byte_off) {
    const uint8_t **s_base = ctx->ds_base;
    uint32_t *s_stride = ctx->ds_stride, *s_bufsz = ctx->ds_bufsz;
    uint32_t *s_res = ctx->ds_res, *s_off = ctx->ds_off;
    uint32_t *s_svb_res = ctx->ds_svb_res, *s_svb_sz = ctx->ds_svb_sz;
    uint32_t *s_blo = ctx->ds_blo, *s_vbytes = ctx->ds_vbytes;
    uint32_t *s_fp = ctx->ds_fp, *s_tgen = ctx->ds_tgen;
    uint32_t s, num_slots = 1u, start_vtx = 0u, vb_gen_before;
    uint64_t dyn_all_need64 = 0ULL, dyn_miss_need64 = 0ULL;
    uint16_t orig_mask = vs->decl.stream_used_mask;
    uint16_t mask, dyn_hit_mask = 0u;
    int all_static_strided = 1;

    if (!vcount || !ctx_has_fb_target(ctx) || !ctx->vb_res_id[ctx->vb_buf_idx]) return;
    if (ctx_should_skip_point_draw(ctx, pipe_prim, &vs->ff_layout, vs->has_code ? vs : NULL)) return;
    if (orig_mask == 0u) orig_mask = 1u;
    mask = ctx->streams[0].is_um ? (uint16_t)(orig_mask & 1u) : orig_mask;
    if (mask == 0u) return;
    vb_gen_before = ctx->vb_gen;
    num_slots = (orig_mask == 1u) ? 1u : (32u - (uint32_t)__builtin_clz((uint32_t)orig_mask));

    for (s = 0u; s < num_slots; s++) {
        s_base[s] = NULL; s_stride[s] = 0u; s_bufsz[s] = 0u;
        s_res[s] = 0u; s_off[s] = 0u; s_svb_res[s] = 0u; s_svb_sz[s] = 0u;
        s_blo[s] = 0u; s_vbytes[s] = 0u; s_fp[s] = 0u; s_tgen[s] = 0u;
        if (mask & (1u << s)) {
            uint32_t min_b = vs->decl.stream_min_stride[s] ? (uint32_t)vs->decl.stream_min_stride[s] : 16u;
            uint64_t boff, vb64, end_b;
            if (!dx8_resolve_stream(ctx, pd, s, min_b, &s_base[s], &s_stride[s], &s_bufsz[s],
                                    &s_svb_res[s], &s_svb_sz[s], &s_fp[s], &s_tgen[s])) return;
            if (s_stride[s] == 0u) {
                boff = (s == 0u) ? (uint64_t)s0_byte_off : 0ULL;
                vb64 = (uint64_t)min_b;
                all_static_strided = 0;
            } else {
                boff = ((s == 0u) ? (uint64_t)s0_byte_off : 0ULL) + (uint64_t)vstart * (uint64_t)s_stride[s];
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
                uint64_t need_s = vb64 + slack;
                all_static_strided = 0;
                dyn_all_need64 += need_s;
                /* [Wave C] Per-stream dynamic VB reuse cache check (tracked VBs only: s_tgen != 0) */
                if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    const ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[s];
                    if (dc->valid && dc->buf_idx == ctx->vb_buf_idx &&
                        dc->fp == s_fp[s] && dc->gen == s_tgen[s] &&
                        dc->stride == s_stride[s] &&
                        s_blo[s] >= dc->lo && (uint32_t)end_b <= dc->hi) {
                        s_res[s] = ctx->vb_res_id[ctx->vb_buf_idx];
                        s_off[s] = dc->ring_off + (s_blo[s] - dc->lo);
                        dyn_hit_mask |= (uint16_t)(1u << s);
                    }
                }
                if (s_res[s] == 0u) dyn_miss_need64 += need_s;
            }
        }
    }
    if (dyn_hit_mask != 0u && ctx->vb_gen != vb_gen_before) {
        for (s = 0u; s < num_slots; s++) {
            if (dyn_hit_mask & (1u << s)) s_res[s] = 0u;
        }
        dyn_hit_mask    = 0u;
        dyn_miss_need64 = dyn_all_need64;
    }

    if (!vs->has_code && mask == 1u && s_stride[0] > 0u && ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, &vs->ff_layout, uv_wrap)) {
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (vcount / 3u)
                          : ((vcount >= 3u) ? (vcount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, 0u, &vs->ff_layout, vs, s_stride[0],
                                  s_base[0] + s_blo[0], 0,
                                  pipe_prim, NULL, 0u, NULL, pc, uv_wrap);
            return;
        }
    }

    if (dyn_all_need64 > (uint64_t)DYN_VB_BYTES) {
        if (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_LINES ||
            pipe_prim == PIPE_PRIM_POINTS) {
            uint32_t sum_stride = 0u, fixed_dyn = 0u;
            uint32_t step = (pipe_prim == PIPE_PRIM_TRIANGLES) ? 3u
                            : ((pipe_prim == PIPE_PRIM_LINES) ? 2u : 1u);
            uint32_t budget, max_vc, done = 0u;
            for (s = 0u; s < num_slots; s++) {
                if ((mask & (1u << s)) && s_svb_res[s] == 0u) {
                    if (s_stride[s] > 0u) sum_stride += s_stride[s];
                    else                  fixed_dyn  += (s_vbytes[s] + 63u) & ~63u;
                }
            }
            budget = (DYN_VB_BYTES > fixed_dyn + 4096u) ? (DYN_VB_BYTES - fixed_dyn - 4096u) : 0u;
            max_vc = (sum_stride > 0u) ? (budget / sum_stride) : 0u;
            max_vc -= (max_vc % step);
            if (max_vc >= step && max_vc < vcount) {
                while (done < vcount) {
                    uint32_t chunk = (vcount - done > max_vc) ? max_vc : (vcount - done);
                    dx8_draw_streams_nonindexed(ctx, pd, vs, pipe_prim, vstart + done, chunk, s0_byte_off);
                    done += chunk;
                }
            }
        }
        return;
    }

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
            uint32_t vbytes = s_vbytes[s];
            uint32_t cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            uint32_t vb_off = (num_slots == 1u && s_stride[s] > 0u)
                              ? align_up_stride(ctx->vb_cursor, s_stride[s])
                              : ((ctx->vb_cursor + 15u) & ~15u);
            const uint8_t *src = s_base[s] + s_blo[s];
            if (vbytes > 0u) {
                ctx_dyn_vb_write(ctx, vb_off, src, vbytes);
                if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[s];
                    dc->fp       = s_fp[s];
                    dc->gen      = s_tgen[s];
                    dc->lo       = s_blo[s];
                    dc->hi       = s_blo[s] + vbytes;
                    dc->ring_off = vb_off;
                    dc->stride   = s_stride[s];
                    dc->buf_idx  = ctx->vb_buf_idx;
                    dc->valid    = 1u;
                    ctx->dyn_vb_cache_any = 1u;
                }
            }
            s_res[s] = cur_vb;
            s_off[s] = vb_off;
        }
    }

    /* [Wave C] Bind at offset=0 + pass vertex start in DRAW_VBO to eliminate host vbo_dirty stalls! */
    if (num_slots == 1u && s_stride[0] > 0u && stride_div_exact(s_off[0], s_stride[0], &start_vtx)) {
        s_off[0] = 0u;
    } else if (all_static_strided && s0_byte_off == 0u) {
        start_vtx = vstart;
        for (s = 0u; s < num_slots; s++) {
            if (mask & (1u << s)) s_off[s] = 0u;
        }
    }

    bind_pipeline_for_draw(ctx, 0u, &vs->ff_layout, pipe_prim,
                           vs->has_code ? vs : NULL, vs->has_code ? NULL : vs);

    if (num_slots == 1u) ctx_set_vertex_buffer1(ctx, s_res[0], s_stride[0], s_off[0]);
    else                 ctx_set_vertex_buffers(ctx, num_slots, s_res, s_stride, s_off);
    {
        uint32_t *p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = start_vtx; p[2] = vcount; p[3] = pipe_prim;
        p[4]  = 0u; p[5] = 0u; p[6] = 0u; p[7] = 0u;
        p[8]  = 0u; p[9] = 0u; p[10] = 0u; p[11] = vcount - 1u; p[12] = 0u;
    }
    record_draw_stats(ctx, pipe_prim, vcount);
}

static __attribute__((noinline)) void dx8_draw_streams_indexed(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd, dx8_vs_t *vs,
    uint32_t pipe_prim, INT base_vtx, int base_is_bytes,
    uint32_t min_idx_hint, uint32_t num_verts_hint,
    uint32_t start_idx_bytes, uint32_t icount) {
    d3d_surf_t *ibs;
    uint32_t ib_stride, ib_bytes, k, min_i = 0xFFFFFFFFu, max_i = 0u;
    uint32_t span_i, out_idx_sz, out_ibytes, ib_off, ndw = 0u;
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
    uint16_t orig_mask = vs->decl.stream_used_mask;
    uint16_t mask, dyn_hit_mask = 0u;

    if (!icount || !ctx_has_fb_target(ctx) || !ctx->ib_hdl ||
        !ctx->ib_res_id[ctx->ib_buf_idx] || !ctx->vb_res_id[ctx->vb_buf_idx]) return;
    if (ctx_should_skip_point_draw(ctx, pipe_prim, &vs->ff_layout, vs->has_code ? vs : NULL)) return;
    ib_stride = ctx->ib_stride;
    if (ib_stride != 2u && ib_stride != 4u) return;
    ibs = ctx_get_ib_surf(ctx, ctx->ib_hdl);
    if (!ibs || !ibs->fp_vidmem) return;
    ib_bytes = ibs->linear_size ? ibs->linear_size : (ibs->pitch ? ibs->pitch : ibs->width);
    if (ib_bytes == 0u) return;
    if ((uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride > (uint64_t)ib_bytes) return;

    if (orig_mask == 0u) orig_mask = 1u;
    mask = ctx->streams[0].is_um ? (uint16_t)(orig_mask & 1u) : orig_mask;
    if (mask == 0u) return;
    num_slots = (orig_mask == 1u) ? 1u : (32u - (uint32_t)__builtin_clz((uint32_t)orig_mask));

    ib_base = (const uint8_t *)(uintptr_t)ibs->fp_vidmem;
    ib_ptr  = ib_base + start_idx_bytes;
    ctx_try_get_static_buf_by_fp_cached(ctx, ibs->fp_vidmem, NULL, ib_base, 1,
                                        &ctx->ib_vb_cache, &sib_res, &sib_sz, NULL, &sib_ug);

    /* Resolve streams first so static VB(s) + static IB can skip CPU index scan completely! */
    for (s = 0u; s < num_slots; s++) {
        s_base[s] = NULL; s_stride[s] = 0u; s_bufsz[s] = 0u;
        s_res[s] = 0u; s_off[s] = 0u; s_svb_res[s] = 0u; s_svb_sz[s] = 0u;
        s_blo[s] = 0u; s_vbytes[s] = 0u; s_fp[s] = 0u; s_tgen[s] = 0u;
        if (mask & (1u << s)) {
            uint32_t min_b = vs->decl.stream_min_stride[s] ? (uint32_t)vs->decl.stream_min_stride[s] : 16u;
            if (!dx8_resolve_stream(ctx, pd, s, min_b, &s_base[s], &s_stride[s], &s_bufsz[s],
                                    &s_svb_res[s], &s_svb_sz[s], &s_fp[s], &s_tgen[s])) return;
            if (s_svb_res[s] == 0u || (s_bufsz[s] > 0u && s_svb_sz[s] < s_bufsz[s])) {
                all_static = 0;
                all_static_strided = 0;
            } else if (s_stride[s] == 0u) {
                all_static_strided = 0;
            }
        }
    }

    /* [Wave C + Wave 2] ZERO-SCAN FAST PATH: Static VB(s) + Promoted Static IB + Native signed DRAW_VBO index_bias! */
    if (all_static && sib_res != 0u && !base_is_bytes &&
        (base_vtx >= 0 || (num_verts_hint > 0u && (int64_t)base_vtx + (int64_t)min_idx_hint >= 0)) &&
        (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz) {
        int wrap_needed = 0;
        int bounds_ok = 1;
        if (!vs->has_code && mask == 1u && s_stride[0] > 0u && ctx->wrap_active_mask != 0u &&
            (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
             pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
            uint8_t uv_wrap[8];
            if (ctx_get_active_wrap_uv_mask(ctx, &vs->ff_layout, uv_wrap)) wrap_needed = 1;
        }
        if (!wrap_needed && num_verts_hint > 0u) {
            int64_t lo_v = (int64_t)base_vtx + (int64_t)min_idx_hint;
            int64_t hi_v = lo_v + (int64_t)num_verts_hint;
            if (lo_v < 0 || hi_v <= lo_v || hi_v > 0x7FFFFFFFLL) {
                bounds_ok = 0;
            } else {
                for (s = 0u; s < num_slots; s++) {
                    if ((mask & (1u << s)) && s_stride[s] > 0u) {
                        uint64_t hi_b = (uint64_t)hi_v * (uint64_t)s_stride[s];
                        if (hi_b > (uint64_t)s_svb_sz[s]) { bounds_ok = 0; break; }
                    }
                }
            }
        }
        if (!wrap_needed && bounds_ok) {
            uint32_t *p;
            for (s = 0u; s < num_slots; s++) {
                if (mask & (1u << s)) {
                    s_res[s] = s_svb_res[s];
                    s_off[s] = 0u;
                }
            }
            bind_pipeline_for_draw(ctx, 0u, &vs->ff_layout, pipe_prim,
                                   vs->has_code ? vs : NULL, vs->has_code ? NULL : vs);
            if (num_slots == 1u) ctx_set_vertex_buffer1(ctx, s_res[0], s_stride[0], 0u);
            else                 ctx_set_vertex_buffers(ctx, num_slots, s_res, s_stride, s_off);
            ctx_set_index_buffer(ctx, sib_res, ib_stride, start_idx_bytes);
            p = cb_alloc(ctx, 13u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
            p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
            p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)(int32_t)base_vtx;
            p[7]  = 0u; p[8] = 0u; p[9] = 0u;
            p[10] = 0u; p[11] = 0xFFFFFFFFu; p[12] = 0u;
            record_draw_stats(ctx, pipe_prim, icount);
            return;
        }
    }

    scan_ib_minmax_cached(ctx, sib_res, sib_ug, start_idx_bytes, ib_ptr, icount, ib_stride, &min_i, &max_i);

    span_i     = max_i - min_i;
    out_idx_sz = (span_i <= 0xFFFFu) ? 2u : 4u;

    for (s = 0u; s < num_slots; s++) {
        if (mask & (1u << s)) {
            uint32_t min_b = vs->decl.stream_min_stride[s] ? (uint32_t)vs->decl.stream_min_stride[s] : 16u;
            int64_t base_b, byte_lo, byte_hi;
            if (s_stride[s] == 0u) {
                base_b  = base_is_bytes ? ((s == 0u) ? (int64_t)base_vtx : 0) : 0;
                byte_lo = base_b;
                byte_hi = base_b + (int64_t)min_b;
            } else {
                base_b  = base_is_bytes ? ((s == 0u) ? (int64_t)base_vtx : 0)
                                        : ((int64_t)base_vtx * (int64_t)s_stride[s]);
                byte_lo = base_b + (int64_t)min_i * (int64_t)s_stride[s];
                byte_hi = base_b + ((int64_t)max_i + 1) * (int64_t)s_stride[s];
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
                if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    const ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[s];
                    if (dc->valid && dc->buf_idx == ctx->vb_buf_idx &&
                        dc->fp == s_fp[s] && dc->gen == s_tgen[s] &&
                        dc->stride == s_stride[s] &&
                        s_blo[s] >= dc->lo && (uint32_t)byte_hi <= dc->hi) {
                        s_res[s] = ctx->vb_res_id[ctx->vb_buf_idx];
                        s_off[s] = dc->ring_off + (s_blo[s] - dc->lo);
                        dyn_hit_mask |= (uint16_t)(1u << s);
                    }
                }
                if (s_res[s] == 0u) dyn_miss_need += need_s;
            }
        }
    }

    if (!vs->has_code && mask == 1u && s_stride[0] > 0u && ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, &vs->ff_layout, uv_wrap)) {
            int64_t base_b0 = base_is_bytes ? (int64_t)base_vtx
                                            : ((int64_t)base_vtx * (int64_t)s_stride[0]);
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (icount / 3u)
                          : ((icount >= 3u) ? (icount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, 0u, &vs->ff_layout, vs, s_stride[0],
                                  s_base[0], base_b0, pipe_prim,
                                  ib_ptr, ib_stride, NULL, pc, uv_wrap);
            return;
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
            uint32_t vbytes  = s_vbytes[s];
            uint32_t cur_vb  = ctx->vb_res_id[ctx->vb_buf_idx];
            uint32_t vb_off  = (num_slots == 1u && s_stride[s] > 0u)
                               ? align_up_stride(ctx->vb_cursor, s_stride[s])
                               : ((ctx->vb_cursor + 15u) & ~15u);
            const uint8_t *src = s_base[s] + s_blo[s];
            if (vbytes > 0u) {
                ctx_dyn_vb_write(ctx, vb_off, src, vbytes);
                if (s_fp[s] != 0u && s_tgen[s] != 0u && s_stride[s] > 0u) {
                    ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[s];
                    dc->fp       = s_fp[s];
                    dc->gen      = s_tgen[s];
                    dc->lo       = s_blo[s];
                    dc->hi       = s_blo[s] + vbytes;
                    dc->ring_off = vb_off;
                    dc->stride   = s_stride[s];
                    dc->buf_idx  = ctx->vb_buf_idx;
                    dc->valid    = 1u;
                    ctx->dyn_vb_cache_any = 1u;
                }
            }
            s_res[s] = cur_vb;
            s_off[s] = vb_off;
        }
    }

    /* [Wave C] Single-stream dynamic VB + Static IB shortcut: skip IB rebase/upload via index_bias! */
    {
        uint32_t s0_vtx = 0u;
        int s0_aligned = (num_slots == 1u && s_stride[0] > 0u && stride_div_exact(s_off[0], s_stride[0], &s0_vtx)) ? 1 : 0;
        if (sib_res != 0u && s0_aligned && min_i <= 0x7FFFFFFFu &&
            (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz) {
            int32_t eff_bias = (int32_t)s0_vtx - (int32_t)min_i;
            uint32_t *p;
            bind_pipeline_for_draw(ctx, 0u, &vs->ff_layout, pipe_prim,
                                   vs->has_code ? vs : NULL, vs->has_code ? NULL : vs);
            ctx_set_vertex_buffer1(ctx, s_res[0], s_stride[0], 0u);
            ctx_set_index_buffer(ctx, sib_res, ib_stride, start_idx_bytes);
            p = cb_alloc(ctx, 13u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
            p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
            p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)eff_bias;
            p[7]  = 0u; p[8] = 0u; p[9] = 0u;
            p[10] = min_i; p[11] = max_i; p[12] = 0u;
            record_draw_stats(ctx, pipe_prim, icount);
            return;
        }

        /* [Ring-3 Opt] Zero-rebase dynamic IB copy: copy verbatim + pass signed index_bias! */
        if (s0_aligned && min_i <= 0x7FFFFFFFu && ib_stride == out_idx_sz) {
            int32_t eff_bias = (int32_t)s0_vtx - (int32_t)min_i;
            uint32_t *p;
            if ((uint64_t)icount * (uint64_t)ib_stride > (uint64_t)DYN_IB_BYTES) return;
            out_ibytes = icount * ib_stride;
            if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);
            ib_off = ctx->ib_cursor;
            ib_dst = begin_ib_write(ctx, ib_off, out_ibytes, &is_inline, &ndw);
            d3d_memcpy(ib_dst, ib_ptr, out_ibytes);
            end_ib_write(ctx, ib_off, out_ibytes, is_inline, ndw);
            bind_pipeline_for_draw(ctx, 0u, &vs->ff_layout, pipe_prim,
                                   vs->has_code ? vs : NULL, vs->has_code ? NULL : vs);
            ctx_set_vertex_buffer1(ctx, s_res[0], s_stride[0], 0u);
            ctx_set_index_buffer(ctx, ctx->ib_res_id[ctx->ib_buf_idx], ib_stride, ib_off);
            p = cb_alloc(ctx, 13u);
            p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
            p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
            p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)eff_bias;
            p[7]  = 0u; p[8] = 0u; p[9] = 0u;
            p[10] = min_i; p[11] = max_i; p[12] = 0u;
            record_draw_stats(ctx, pipe_prim, icount);
            return;
        }
    }

    if ((uint64_t)icount * (uint64_t)out_idx_sz > (uint64_t)DYN_IB_BYTES) return;
    out_ibytes = icount * out_idx_sz;
    if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) {
        gpu_drain_and_reset_ib(ctx);
    }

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
        if (num_slots == 1u && s_stride[0] > 0u && stride_div_exact(s_off[0], s_stride[0], &q)) {
            eff_bias = (int32_t)q;
            s_off[0] = 0u;
        } else if (all_static_strided && !base_is_bytes) {
            eff_bias = (int32_t)base_vtx + (int32_t)min_i;
            for (s = 0u; s < num_slots; s++) {
                if (mask & (1u << s)) s_off[s] = 0u;
            }
        }
        bind_pipeline_for_draw(ctx, 0u, &vs->ff_layout, pipe_prim,
                               vs->has_code ? vs : NULL, vs->has_code ? NULL : vs);
        if (num_slots == 1u) ctx_set_vertex_buffer1(ctx, s_res[0], s_stride[0], s_off[0]);
        else                 ctx_set_vertex_buffers(ctx, num_slots, s_res, s_stride, s_off);
        ctx_set_index_buffer(ctx, ctx->ib_res_id[ctx->ib_buf_idx], out_idx_sz, ib_off);
        p = cb_alloc(ctx, 13u);
        p[0]  = VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u);
        p[1]  = 0u; p[2] = icount; p[3] = pipe_prim;
        p[4]  = 1u; p[5] = 0u; p[6] = (uint32_t)eff_bias;
        p[7]  = 0u; p[8] = 0u; p[9] = 0u;
        p[10] = 0u; p[11] = span_i; p[12] = 0u;
        record_draw_stats(ctx, pipe_prim, icount);
    }
}

static __attribute__((noinline)) void dx8_exec_volume_blt(d3d_ctx_t *ctx, const MY_DP2VOLUMEBLT *vb, WORD cnt) {
    WORD i;
    for (i = 0; i < cnt; i++) {
        d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, vb[i].dwDDDestSurface);
        d3d_surf_t *src = find_surf_by_handle(ctx->dd_lcl, vb[i].dwDDSrcSurface);
        d3d_mip_snap_t dm[12], sm[12];
        uint32_t dn, sn, n, lv, src_skip = 0u;
        int is_dxt, full_box, shift_src_box;
        if (!dst || !src) continue;
        if (!ddpf_compatible(&dst->ddpf, &src->ddpf)) continue;
        dn = surf_fill_mip_snaps(dst, NULL, dm);
        sn = surf_fill_mip_snaps(src, NULL, sm);
        if (dn == 0u || sn == 0u) continue;
        full_box = (vb[i].srcBox.Right <= vb[i].srcBox.Left ||
                    vb[i].srcBox.Bottom <= vb[i].srcBox.Top ||
                    vb[i].srcBox.Back <= vb[i].srcBox.Front) ? 1 : 0;
        if (sm[0].w > dm[0].w || sm[0].h > dm[0].h || sm[0].d > dm[0].d) {
            uint32_t k;
            for (k = 0u; k < sn; k++) {
                if (sm[k].w == dm[0].w && sm[k].h == dm[0].h && sm[k].d == dm[0].d) {
                    src_skip = k;
                    break;
                }
            }
        }
        shift_src_box = (!full_box && src_skip > 0u &&
                         (vb[i].srcBox.Right  > (uint32_t)dm[0].w ||
                          vb[i].srcBox.Bottom > (uint32_t)dm[0].h ||
                          vb[i].srcBox.Back   > (uint32_t)dm[0].d)) ? 1 : 0;
        n = (dn < (sn - src_skip)) ? dn : (sn - src_skip);
        if (n == 0u) continue;
        is_dxt = ((dst->ddpf.dwFlags & (DDPF_FOURCC | DDPF_D3DFORMAT)) && is_bc_fourcc(dst->ddpf.dwFourCC)) ? 1 : 0;
        for (lv = 0u; lv < n; lv++) {
            uint32_t slv = src_skip + lv;
            uint32_t sh_lv = lv + (shift_src_box ? src_skip : 0u);
            uint32_t rnd = (1u << sh_lv) - 1u;
            uint32_t sx = vb[i].srcBox.Left   >> sh_lv;
            uint32_t sy = vb[i].srcBox.Top    >> sh_lv;
            uint32_t sz = vb[i].srcBox.Front  >> sh_lv;
            uint32_t sr = (vb[i].srcBox.Right  + rnd) >> sh_lv;
            uint32_t sb = (vb[i].srcBox.Bottom + rnd) >> sh_lv;
            uint32_t sk = (vb[i].srcBox.Back   + rnd) >> sh_lv;
            uint32_t dx = vb[i].dwDestX >> sh_lv;
            uint32_t dy = vb[i].dwDestY >> sh_lv;
            uint32_t dz = vb[i].dwDestZ >> sh_lv;
            uint32_t sw, sh, sd, z;
            int rev_z;
            if (!dm[lv].fp || !sm[slv].fp || dm[lv].w == 0u || dm[lv].h == 0u || dm[lv].d == 0u) break;
            if (sr <= sx) sr = sx + 1u;
            if (sb <= sy) sb = sy + 1u;
            if (sk <= sz) sk = sz + 1u;
            if (full_box) {
                sx = sy = sz = dx = dy = dz = 0u;
                sw = sm[slv].w; sh = sm[slv].h; sd = sm[slv].d;
            } else {
                sw = sr - sx; sh = sb - sy; sd = sk - sz;
            }
            if (sx >= sm[slv].w || sy >= sm[slv].h || sz >= sm[slv].d) continue;
            if (dx >= dm[lv].w || dy >= dm[lv].h || dz >= dm[lv].d) continue;
            if (sx + sw > sm[slv].w) sw = sm[slv].w - sx;
            if (sy + sh > sm[slv].h) sh = sm[slv].h - sy;
            if (sz + sd > sm[slv].d) sd = sm[slv].d - sz;
            if (dx + sw > dm[lv].w) sw = dm[lv].w - dx;
            if (dy + sh > dm[lv].h) sh = dm[lv].h - dy;
            if (dz + sd > dm[lv].d) sd = dm[lv].d - dz;
            if (sw == 0u || sh == 0u || sd == 0u) continue;
            rev_z = (dm[lv].fp == sm[slv].fp && dz > sz) ? 1 : 0;
            for (z = 0u; z < sd; z++) {
                uint32_t rz = rev_z ? (sd - 1u - z) : z;
                const uint8_t *s_slice = (const uint8_t *)(uintptr_t)(sm[slv].fp + (sz + rz) * sm[slv].slice_pitch);
                uint8_t       *d_slice = (uint8_t *)(uintptr_t)(dm[lv].fp + (dz + rz) * dm[lv].slice_pitch);
                if (is_dxt) {
                    uint32_t bsz = bc_block_bytes(dst->ddpf.dwFourCC);
                    uint32_t sbw = (sm[slv].w + 3u) >> 2, sbh = (sm[slv].h + 3u) >> 2;
                    uint32_t dbw = (dm[lv].w + 3u) >> 2, dbh = (dm[lv].h + 3u) >> 2;
                    uint32_t bsx = sx >> 2, bsy = sy >> 2, bdx = dx >> 2, bdy = dy >> 2;
                    uint32_t bsr = ((sx + sw) + 3u) >> 2, bsb = ((sy + sh) + 3u) >> 2;
                    uint32_t bsw = (bsr > bsx) ? (bsr - bsx) : 0u;
                    uint32_t bsh = (bsb > bsy) ? (bsb - bsy) : 0u;
                    uint32_t by;
                    int rev_y;
                    if (sbw == 0u) sbw = 1u;
                    if (sbh == 0u) sbh = 1u;
                    if (dbw == 0u) dbw = 1u;
                    if (dbh == 0u) dbh = 1u;
                    if (bsx >= sbw || bsy >= sbh || bdx >= dbw || bdy >= dbh) break;
                    if (bsx + bsw > sbw) bsw = sbw - bsx;
                    if (bdx + bsw > dbw) bsw = dbw - bdx;
                    if (bsy + bsh > sbh) bsh = sbh - bsy;
                    if (bdy + bsh > dbh) bsh = dbh - bdy;
                    if (bsw == 0u || bsh == 0u) break;
                    rev_y = (d_slice == s_slice && bdy > bsy) ? 1 : 0;
                    for (by = 0u; by < bsh; by++) {
                        uint32_t rby = rev_y ? (bsh - 1u - by) : by;
                        d3d_memmove(d_slice + ((bdy + rby) * dbw + bdx) * bsz,
                                    s_slice + ((bsy + rby) * sbw + bsx) * bsz,
                                    bsw * bsz);
                    }
                } else {
                    uint32_t bpp_b = ddpf_bytes_per_pixel(&dst->ddpf);
                    uint32_t y;
                    int rev_y;
                    if (bpp_b == 0u || bpp_b > 16u) break;
                    if (sm[slv].pitch < (sx + sw) * bpp_b || dm[lv].pitch < (dx + sw) * bpp_b) break;
                    if (sm[slv].slice_pitch && sm[slv].slice_pitch < (sy + sh) * sm[slv].pitch) break;
                    if (dm[lv].slice_pitch && dm[lv].slice_pitch < (dy + sh) * dm[lv].pitch) break;
                    rev_y = (d_slice == s_slice && dy > sy) ? 1 : 0;
                    for (y = 0u; y < sh; y++) {
                        uint32_t ry = rev_y ? (sh - 1u - y) : y;
                        d3d_memmove(d_slice + (dy + ry) * dm[lv].pitch + dx * bpp_b,
                                    s_slice + (sy + ry) * sm[slv].pitch + sx * bpp_b,
                                    sw * bpp_b);
                    }
                }
            }
        }
        dst->tex_dirty      = 1;
        dst->dirty_has_rect = 0u;
        bump_tex_mod_gen();
        ctx->dirty |= CTX_DIRTY_TEX;
    }
}

static int dx8_prepare_stream0(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                               dp2_vb_state_t *out_vbs, uint32_t *out_buf_bytes,
                               int ignore_decl_vs) {
    DWORD dx9_fvf = (ctx->dx9 && ctx->dx9->cur_vdecl_hdl != 0u && !(ctx->dx9->cur_vdecl_hdl & 1u))
                    ? ctx->dx9->cur_vdecl_hdl
                    : ((ctx->cur_vs_hdl != 0u && !(ctx->cur_vs_hdl & 1u)) ? ctx->cur_vs_hdl : 0u);
    int has_decl_vs = ((ctx->cur_vs_hdl & 1u) ||
                       (ctx->dx9 && ((ctx->dx9->cur_vdecl_hdl & 1u) || ctx->dx9->cur_vsfunc_hdl != 0u))) ? 1 : 0;
    DWORD fvf = (!has_decl_vs && ctx->cur_vs_hdl != 0u)
                ? ctx->cur_vs_hdl
                : (pd->dwVertexType ? pd->dwVertexType : (ignore_decl_vs ? dx9_fvf : 0u));
    int pd_override = (ignore_decl_vs && has_decl_vs && pd->dwVertexType != 0u) ? 1 : 0;
    uint32_t stride;

    *out_buf_bytes = 0u;
    if (!ignore_decl_vs && has_decl_vs) return 0;
    if (fvf == 0u) return 0;
    stride = (!pd_override && ctx->streams[0].stride) ? ctx->streams[0].stride : fvf_stride(fvf);
    if (stride == 0u) return 0;

    out_vbs->vb_fp          = 0u;
    out_vbs->track_gen      = 0u;
    out_vbs->static_vb_size = 0u;
    out_vbs->uploaded       = 0;
    out_vbs->misses         = 0;
    out_vbs->u_first        = 0u;
    out_vbs->u_last         = 0u;
    out_vbs->u_vb_off       = 0u;
    out_vbs->u_gen          = 0u;

    /* Override stream 0 with runtime-provided pd vertices ONLY when a decl/prog VS is active
     * and the runtime supplied pre-clipped/transformed FVF vertices in pd->dwVertexType! */
    if (pd_override) {
        const uint8_t *vbase = NULL;
        uint32_t buf_sz = 0u;
        if ((pd->dwFlags & D3DHALDP2_USERMEMVERTICES) && pd->lpVertices) {
            vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
        } else if (!(pd->dwFlags & D3DHALDP2_USERMEMVERTICES) &&
                   pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
            LPDDRAWI_DDRAWSURFACE_GBL vg = pd->lpDDVertex->lpGbl;
            vbase = (const uint8_t *)(uintptr_t)vg->fpVidMem + pd->dwVertexOffset;
            if (vg->dwLinearSize > pd->dwVertexOffset) {
                buf_sz = vg->dwLinearSize - pd->dwVertexOffset;
            }
        }
        if (vbase) {
            out_vbs->vbase       = vbase;
            out_vbs->vtx_size    = stride;
            out_vbs->vcount_hint = buf_sz ? u32_div_stride(buf_sz, stride) : 0u;
            out_vbs->fvf         = fvf;
            out_vbs->layout      = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
            out_vbs->vb_res_id   = ctx->vb_res_id[ctx->vb_buf_idx];
            out_vbs->is_static   = 0;
            *out_buf_bytes       = buf_sz;
            return 1;
        }
    }

    if (ctx->streams[0].is_um) {
        const uint8_t *vbase = NULL;
        if ((pd->dwFlags & D3DHALDP2_USERMEMVERTICES) && pd->lpVertices) {
            vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
        } else if (!(pd->dwFlags & D3DHALDP2_USERMEMVERTICES) &&
                   pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
            vbase = (const uint8_t *)(uintptr_t)pd->lpDDVertex->lpGbl->fpVidMem + pd->dwVertexOffset;
        }
        if (!vbase) return 0;
        out_vbs->vbase       = vbase;
        out_vbs->vtx_size    = stride;
        out_vbs->vcount_hint = 0u;
        out_vbs->fvf         = fvf;
        out_vbs->layout      = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
        out_vbs->vb_res_id   = ctx->vb_res_id[ctx->vb_buf_idx];
        out_vbs->is_static   = 0;
        *out_buf_bytes       = 0u;
        return 1;
    }

    if (ctx->streams[0].vb_hdl != 0u) {
        d3d_surf_t *vs = ctx_get_stream_surf(ctx, 0u, ctx->streams[0].vb_hdl);
        const uint8_t *vbase;
        uint32_t buf_sz, svb_res_id = 0u, svb_size = 0u, tgen = 0u;
        if (!vs || !vs->fp_vidmem) return 0;
        vbase  = (const uint8_t *)(uintptr_t)vs->fp_vidmem;
        buf_sz = vs->linear_size ? vs->linear_size : (vs->pitch ? vs->pitch : vs->width);
        out_vbs->vbase       = vbase;
        out_vbs->vtx_size    = stride;
        out_vbs->vcount_hint = u32_div_stride(buf_sz, stride);
        out_vbs->fvf         = fvf;
        out_vbs->vb_fp       = vs->fp_vidmem;
        out_vbs->layout      = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
        if (ctx_try_get_static_buf_by_fp_cached(ctx, vs->fp_vidmem, NULL, vbase, 0,
                                                &ctx->stream_vb_cache[0],
                                                &svb_res_id, &svb_size, &tgen, NULL) &&
            svb_size >= stride) {
            uint32_t avail_v = u32_div_stride(svb_size, stride);
            out_vbs->vb_res_id      = svb_res_id;
            out_vbs->is_static      = 1;
            out_vbs->static_vb_size = svb_size;
            out_vbs->uploaded       = 1;
            out_vbs->u_first        = 0u;
            out_vbs->u_last         = (avail_v > 0u) ? (avail_v - 1u) : 0u;
            out_vbs->u_vb_off       = 0u;
            out_vbs->u_gen          = ctx->vb_gen;
        } else {
            out_vbs->vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
            out_vbs->is_static = 0;
        }
        out_vbs->track_gen = tgen;
        *out_buf_bytes     = buf_sz;
        return 1;
    }

    /* Fallback for DX8 runtime-internal buffers passed via pd without explicit stream0 handle */
    {
        const uint8_t *vbase = NULL;
        if ((pd->dwFlags & D3DHALDP2_USERMEMVERTICES) && pd->lpVertices) {
            vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
        } else if (!(pd->dwFlags & D3DHALDP2_USERMEMVERTICES) &&
                   pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
            vbase = (const uint8_t *)(uintptr_t)pd->lpDDVertex->lpGbl->fpVidMem + pd->dwVertexOffset;
        }
        if (!vbase) return 0;
        out_vbs->vbase       = vbase;
        out_vbs->vtx_size    = stride;
        out_vbs->vcount_hint = 0u;
        out_vbs->fvf         = fvf;
        out_vbs->layout      = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
        out_vbs->vb_res_id   = ctx->vb_res_id[ctx->vb_buf_idx];
        out_vbs->is_static   = 0;
        *out_buf_bytes       = 0u;
        return 1;
    }
}

static __attribute__((noinline)) void dx8_draw_indexed(d3d_ctx_t *ctx, dp2_vb_state_t *dvbs,
                                                       uint32_t stream_buf_bytes,
                                                       uint32_t pipe_prim,
                                                       INT base_vtx,
                                                       int base_is_bytes,
                                                       uint32_t min_idx_hint,
                                                       uint32_t num_verts_hint,
                                                       uint32_t start_idx_bytes,
                                                       uint32_t icount) {
    d3d_surf_t *ibs;
    uint32_t ib_stride, ib_bytes, k, min_i = 0xFFFFFFFFu, max_i = 0u;
    uint32_t span_i, vbytes, out_idx_sz, out_ibytes, vb_off, ib_off, ndw = 0u;
    uint32_t sib_res = 0u, sib_sz = 0u, sib_ug = 0u, vb_vtx = 0u;
    int64_t base_vertex_bytes, byte_lo, byte_hi;
    int is_inline = 0;
    const uint8_t *ib_base, *ib_ptr;
    void *ib_dst;

    if (!icount || !dvbs->vbase || !dvbs->vtx_size || !ctx_has_fb_target(ctx) || !ctx->ib_hdl) return;
    if (!ctx->ib_res_id[ctx->ib_buf_idx] || !ctx->vb_res_id[ctx->vb_buf_idx]) return;
    ib_stride = ctx->ib_stride;
    if (ib_stride != 2u && ib_stride != 4u) return;
    ibs = ctx_get_ib_surf(ctx, ctx->ib_hdl);
    if (!ibs || !ibs->fp_vidmem) return;
    ib_bytes = ibs->linear_size ? ibs->linear_size : (ibs->pitch ? ibs->pitch : ibs->width);
    if (ib_bytes == 0u) return;
    if ((uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride > (uint64_t)ib_bytes) return;

    ib_base = (const uint8_t *)(uintptr_t)ibs->fp_vidmem;
    ib_ptr  = ib_base + start_idx_bytes;
    ctx_try_get_static_buf_by_fp_cached(ctx, ibs->fp_vidmem, NULL, ib_base, 1,
                                        &ctx->ib_vb_cache, &sib_res, &sib_sz, NULL, &sib_ug);

    /* [Wave C + Wave 2] ZERO-SCAN FAST PATH: Static VB + Promoted Static IB + Native signed DRAW_VBO index_bias! */
    if (dvbs->is_static && sib_res != 0u && !base_is_bytes &&
        (base_vtx >= 0 || (num_verts_hint > 0u && (int64_t)base_vtx + (int64_t)min_idx_hint >= 0)) &&
        stride_div_exact(dvbs->u_vb_off, dvbs->vtx_size, &vb_vtx) &&
        (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz) {
        int wrap_needed = 0;
        int bounds_ok = 1;
        if (ctx->wrap_active_mask != 0u &&
            (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
             pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
            uint8_t uv_wrap[8];
            if (ctx_get_active_wrap_uv_mask(ctx, dvbs->layout, uv_wrap)) wrap_needed = 1;
        }
        if (!wrap_needed && num_verts_hint > 0u) {
            int64_t lo_v = (int64_t)base_vtx + (int64_t)min_idx_hint;
            int64_t hi_v = lo_v + (int64_t)num_verts_hint;
            if (lo_v < 0 || hi_v <= lo_v || hi_v > 0x7FFFFFFFLL) {
                bounds_ok = 0;
            } else {
                uint64_t hi_b = (uint64_t)hi_v * (uint64_t)dvbs->vtx_size + (uint64_t)dvbs->u_vb_off;
                if (hi_b > (uint64_t)dvbs->static_vb_size) bounds_ok = 0;
            }
        }
        if (!wrap_needed && bounds_ok) {
            emit_gpu_indexed_draw(ctx, dvbs, pipe_prim, dvbs->u_vb_off,
                                  sib_res, start_idx_bytes, icount,
                                  (int32_t)base_vtx, 0u, 0xFFFFFFFFu, ib_stride);
            return;
        }
    }

    scan_ib_minmax_cached(ctx, sib_res, sib_ug, start_idx_bytes, ib_ptr, icount, ib_stride, &min_i, &max_i);

    base_vertex_bytes = base_is_bytes ? (int64_t)base_vtx
                                      : ((int64_t)base_vtx * (int64_t)dvbs->vtx_size);
    byte_lo = base_vertex_bytes + (int64_t)min_i * (int64_t)dvbs->vtx_size;
    byte_hi = base_vertex_bytes + ((int64_t)max_i + 1) * (int64_t)dvbs->vtx_size;
    if (byte_lo < 0 || byte_hi <= byte_lo) return;
    if (stream_buf_bytes > 0u && byte_hi > (int64_t)stream_buf_bytes) return;
    if ((uint64_t)(byte_hi - byte_lo) > (uint64_t)0x7FFFFFFFu) return;

    /* [2.8 / Wave B] Handle D3DRS_WRAP0..7 shortest-path UV unwrapping (16/32-bit IB, signed base) */
    if (ctx->wrap_active_mask != 0u &&
        (pipe_prim == PIPE_PRIM_TRIANGLES || pipe_prim == PIPE_PRIM_TRIANGLE_STRIP ||
         pipe_prim == PIPE_PRIM_TRIANGLE_FAN)) {
        uint8_t uv_wrap[8];
        if (ctx_get_active_wrap_uv_mask(ctx, dvbs->layout, uv_wrap)) {
            uint32_t pc = (pipe_prim == PIPE_PRIM_TRIANGLES) ? (icount / 3u)
                          : ((icount >= 3u) ? (icount - 2u) : 0u);
            draw_gpu_wrapped_tris(ctx, dvbs->fvf, dvbs->layout, NULL, dvbs->vtx_size,
                                  dvbs->vbase, base_vertex_bytes,
                                  pipe_prim, ib_ptr, ib_stride, NULL, pc, uv_wrap);
            return;
        }
    }

    vbytes     = (uint32_t)(byte_hi - byte_lo);
    span_i     = max_i - min_i;
    out_idx_sz = (span_i <= 0xFFFFu) ? 2u : 4u;

    if (dvbs->is_static &&
        (uint64_t)dvbs->u_vb_off + (uint64_t)byte_hi <= (uint64_t)dvbs->static_vb_size) {
        vb_off = dvbs->u_vb_off + (uint32_t)byte_lo;
    } else {
        int hit = 0;
        const uint8_t *vsrc = dvbs->vbase + (uint32_t)byte_lo;
        uint32_t cur_vb;
        if (vbytes > DYN_VB_BYTES) return;
        dvbs->is_static = 0;
        /* [Wave C] Check dynamic VB reuse cache before uploading (tracked VBs only) */
        if (dvbs->vb_fp != 0u && dvbs->track_gen != 0u) {
            const ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[0];
            if (dc->valid && dc->buf_idx == ctx->vb_buf_idx &&
                dc->fp == dvbs->vb_fp && dc->gen == dvbs->track_gen &&
                dc->stride == dvbs->vtx_size &&
                (uint32_t)byte_lo >= dc->lo && (uint32_t)byte_hi <= dc->hi) {
                uint32_t cand = dc->ring_off + ((uint32_t)byte_lo - dc->lo);
                uint32_t dummy_q = 0u;
                if (stride_div_exact(cand, dvbs->vtx_size, &dummy_q)) {
                    vb_off          = cand;
                    dvbs->vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
                    hit             = 1;
                }
            }
        }
        if (!hit) {
            vb_off = align_up_stride(ctx->vb_cursor, dvbs->vtx_size);
            if (vb_off + vbytes > DYN_VB_BYTES) {
                gpu_drain_and_reset_vb(ctx);
                vb_off = 0u;
            }
            cur_vb = ctx->vb_res_id[ctx->vb_buf_idx];
            dvbs->vb_res_id = cur_vb;
            ctx_dyn_vb_write(ctx, vb_off, vsrc, vbytes);
            if (dvbs->vb_fp != 0u && dvbs->track_gen != 0u) {
                ctx_dyn_vb_cache_t *dc = &ctx->dyn_vb_cache[0];
                dc->fp       = dvbs->vb_fp;
                dc->gen      = dvbs->track_gen;
                dc->lo       = (uint32_t)byte_lo;
                dc->hi       = (uint32_t)byte_hi;
                dc->ring_off = vb_off;
                dc->stride   = dvbs->vtx_size;
                dc->buf_idx  = ctx->vb_buf_idx;
                dc->valid    = 1u;
                ctx->dyn_vb_cache_any = 1u;
            }
        }
    }

    /* [Wave C + Ring-3 Opt] Aligned VB shortcuts: Static IB OR Zero-Rebase Dynamic IB via index_bias! */
    if (min_i <= 0x7FFFFFFFu && stride_div_exact(vb_off, dvbs->vtx_size, &vb_vtx)) {
        int32_t eff_bias = (int32_t)vb_vtx - (int32_t)min_i;
        if (sib_res != 0u &&
            (uint64_t)start_idx_bytes + (uint64_t)icount * (uint64_t)ib_stride <= (uint64_t)sib_sz) {
            emit_gpu_indexed_draw(ctx, dvbs, pipe_prim, 0u, sib_res, start_idx_bytes, icount,
                                  eff_bias, min_i, max_i, ib_stride);
            return;
        }
        if (ib_stride == out_idx_sz) {
            if ((uint64_t)icount * (uint64_t)ib_stride > (uint64_t)DYN_IB_BYTES) return;
            out_ibytes = icount * ib_stride;
            if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) gpu_drain_and_reset_ib(ctx);
            ib_off = ctx->ib_cursor;
            ib_dst = begin_ib_write(ctx, ib_off, out_ibytes, &is_inline, &ndw);
            d3d_memcpy(ib_dst, ib_ptr, out_ibytes);
            end_ib_write(ctx, ib_off, out_ibytes, is_inline, ndw);
            emit_gpu_indexed_draw(ctx, dvbs, pipe_prim, 0u,
                                  ctx->ib_res_id[ctx->ib_buf_idx], ib_off, icount,
                                  eff_bias, min_i, max_i, ib_stride);
            return;
        }
    }

    if ((uint64_t)icount * (uint64_t)out_idx_sz > (uint64_t)DYN_IB_BYTES) return;
    out_ibytes = icount * out_idx_sz;
    if (ctx->ib_cursor + out_ibytes > DYN_IB_BYTES) {
        gpu_drain_and_reset_ib(ctx);
    }

    ib_off = ctx->ib_cursor;
    ib_dst = begin_ib_write(ctx, ib_off, out_ibytes, &is_inline, &ndw);
    if (out_idx_sz == 2u) {
        uint16_t *dst16 = (uint16_t *)ib_dst;
        if (ib_stride == 2u) {
            const uint16_t *p16 = (const uint16_t *)ib_ptr;
            if (min_i == 0u) {
                d3d_memcpy(dst16, p16, out_ibytes);
            } else {
                for (k = 0u; k < icount; k++) dst16[k] = (uint16_t)((uint32_t)p16[k] - min_i);
            }
        } else {
            const uint32_t *p32 = (const uint32_t *)ib_ptr;
            for (k = 0u; k < icount; k++) dst16[k] = (uint16_t)(p32[k] - min_i);
        }
    } else {
        uint32_t *dst32 = (uint32_t *)ib_dst;
        const uint32_t *p32 = (const uint32_t *)ib_ptr;
        if (min_i == 0u) {
            d3d_memcpy(dst32, p32, out_ibytes);
        } else {
            for (k = 0u; k < icount; k++) dst32[k] = p32[k] - min_i;
        }
    }
    end_ib_write(ctx, ib_off, out_ibytes, is_inline, ndw);
    emit_gpu_indexed_draw(ctx, dvbs, pipe_prim, vb_off,
                          ctx->ib_res_id[ctx->ib_buf_idx], ib_off, icount,
                          0, 0u, span_i, out_idx_sz);
}

static __attribute__((noinline)) void dx8_exec_draw_primitive(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    const MY_DP2DRAWPRIMITIVE *dp, WORD cnt) {
    dp2_vb_state_t dvbs;
    uint32_t buf_sz = 0u;
    WORD i;
#ifdef VIOGPU_PROF
    uint64_t pd0 = prof_rdtsc();
    g_prof.draws_nonidx += cnt;
    if (ctx->cur_vs_hdl & 1u) g_prof.draws_vs_prog += cnt;
#endif
    if (ctx->dx9 && viogpu_dx9_try_draw_primitive(ctx, pd, dp, cnt)) {
#ifdef VIOGPU_PROF
        g_prof.draw_non_cyc += prof_rdtsc() - pd0;
#endif
        return;
    }
    if (ctx->cur_vs_hdl & 1u) {
        dx8_vs_t *vs = ctx->cur_vs_obj;
        if (!vs) return;
        for (i = 0; i < cnt; i++) {
            uint32_t pipe_prim = 0u, vcount = 0u;
            if (!dx8_prim_to_pipe_and_vcount(dp[i].primType, dp[i].PrimitiveCount, &pipe_prim, &vcount)) continue;
            dx8_draw_streams_nonindexed(ctx, pd, vs, pipe_prim, dp[i].VStart, vcount, 0u);
        }
#ifdef VIOGPU_PROF
        g_prof.draw_non_cyc += prof_rdtsc() - pd0;
#endif
        return;
    }
    if (!dx8_prepare_stream0(ctx, pd, &dvbs, &buf_sz, 0)) return;
    for (i = 0; i < cnt; i++) {
        uint32_t pipe_prim = 0u, vcount = 0u;
        if (!dx8_prim_to_pipe_and_vcount(dp[i].primType, dp[i].PrimitiveCount, &pipe_prim, &vcount)) continue;
        if (buf_sz > 0u &&
            ((uint64_t)dp[i].VStart + (uint64_t)vcount) * (uint64_t)dvbs.vtx_size > (uint64_t)buf_sz) {
            continue;
        }
        draw_gpu_nonindexed(ctx, &dvbs, pipe_prim, dp[i].VStart, vcount);
    }
#ifdef VIOGPU_PROF
    g_prof.draw_non_cyc += prof_rdtsc() - pd0;
#endif
}

static __attribute__((noinline)) void dx8_exec_draw_indexed_primitive(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    const MY_DP2DRAWINDEXEDPRIMITIVE *dip, WORD cnt) {
    dp2_vb_state_t dvbs;
    uint32_t buf_sz = 0u;
    WORD i;
#ifdef VIOGPU_PROF
    uint64_t pd0 = prof_rdtsc();
    g_prof.draws_idx += cnt;
    if (ctx->cur_vs_hdl & 1u) g_prof.draws_vs_prog += cnt;
#endif
    if (ctx->dx9 && viogpu_dx9_try_draw_indexed_primitive(ctx, pd, dip, cnt)) {
#ifdef VIOGPU_PROF
        g_prof.draw_idx_cyc += prof_rdtsc() - pd0;
#endif
        return;
    }
    if (ctx->cur_vs_hdl & 1u) {
        dx8_vs_t *vs = ctx->cur_vs_obj;
        if (!vs) return;
        for (i = 0; i < cnt; i++) {
            uint32_t pipe_prim = 0u, icount = 0u;
            uint64_t start_idx_bytes64;
            if (!dx8_prim_to_pipe_and_vcount(dip[i].primType, dip[i].PrimitiveCount, &pipe_prim, &icount)) continue;
            start_idx_bytes64 = (uint64_t)dip[i].StartIndex * (uint64_t)ctx->ib_stride;
            if (start_idx_bytes64 > 0xFFFFFFFFULL) continue;
            dx8_draw_streams_indexed(ctx, pd, vs, pipe_prim, dip[i].BaseVertexIndex, 0,
                                     dip[i].MinIndex, dip[i].NumVertices,
                                     (uint32_t)start_idx_bytes64, icount);
        }
#ifdef VIOGPU_PROF
        g_prof.draw_idx_cyc += prof_rdtsc() - pd0;
#endif
        return;
    }
    if (!dx8_prepare_stream0(ctx, pd, &dvbs, &buf_sz, 0)) return;
    for (i = 0; i < cnt; i++) {
        uint32_t pipe_prim = 0u, icount = 0u;
        uint64_t start_idx_bytes64;
        if (!dx8_prim_to_pipe_and_vcount(dip[i].primType, dip[i].PrimitiveCount, &pipe_prim, &icount)) continue;
        start_idx_bytes64 = (uint64_t)dip[i].StartIndex * (uint64_t)ctx->ib_stride;
        if (start_idx_bytes64 > 0xFFFFFFFFULL) continue;
        dx8_draw_indexed(ctx, &dvbs, buf_sz, pipe_prim, dip[i].BaseVertexIndex, 0,
                         dip[i].MinIndex, dip[i].NumVertices,
                         (uint32_t)start_idx_bytes64, icount);
    }
#ifdef VIOGPU_PROF
    g_prof.draw_idx_cyc += prof_rdtsc() - pd0;
#endif
}

static __attribute__((noinline)) void dx8_exec_clipped_trifan(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    const MY_DP2CLIPPEDTRIANGLEFAN *ctf, WORD cnt) {
    dp2_vb_state_t dvbs;
    uint32_t buf_sz = 0u;
    const uint8_t *orig_vbase;
    int orig_is_static;
    uint32_t orig_vb_res_id, orig_vb_off, orig_static_sz;
    WORD i;
    /* Runtime software clipper passes pre-clipped FVF vertices in pd->dwVertexType even if a decl VS is active */
    if (!dx8_prepare_stream0(ctx, pd, &dvbs, &buf_sz, (pd->dwVertexType != 0u) ? 1 : 0)) return;
    orig_vbase     = dvbs.vbase;
    orig_is_static = dvbs.is_static;
    orig_vb_res_id = dvbs.vb_res_id;
    orig_vb_off    = dvbs.u_vb_off;
    orig_static_sz = dvbs.static_vb_size;
    for (i = 0; i < cnt; i++) {
        uint32_t vcount, foff;
        uint64_t end_bytes;
        if (ctf[i].PrimitiveCount == 0u || ctf[i].PrimitiveCount >= 0xFFFFFFFEu) continue;
        vcount    = ctf[i].PrimitiveCount + 2u;
        foff      = ctf[i].FirstVertexOffset;
        end_bytes = (uint64_t)foff + (uint64_t)vcount * (uint64_t)dvbs.vtx_size;
        if (buf_sz > 0u && end_bytes > (uint64_t)buf_sz) continue;
        dvbs.vbase       = orig_vbase + foff;
        dvbs.vcount_hint = (buf_sz > foff) ? ((buf_sz - foff) / dvbs.vtx_size) : 0u;
        if (orig_is_static && (uint64_t)orig_vb_off + end_bytes <= (uint64_t)orig_static_sz) {
            dvbs.is_static = 1;
            dvbs.vb_res_id = orig_vb_res_id;
            dvbs.u_vb_off  = orig_vb_off + foff;
            dvbs.u_first   = 0u;
            dvbs.u_last    = vcount - 1u;
            dvbs.uploaded  = 1;
        } else {
            dvbs.is_static = 0;
            dvbs.vb_fp     = 0u;
            dvbs.vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
            dvbs.uploaded  = 0;
            dvbs.misses    = 0;
        }
        draw_gpu_nonindexed(ctx, &dvbs, PIPE_PRIM_TRIANGLE_FAN, 0u, vcount);
    }
}

static __attribute__((noinline)) void dx8_exec_draw_primitive2(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    const MY_DP2DRAWPRIMITIVE2 *dp2, WORD cnt) {
    dp2_vb_state_t dvbs;
    uint32_t buf_sz = 0u;
    const uint8_t *orig_vbase;
    int orig_is_static;
    uint32_t orig_vb_res_id, orig_vb_off, orig_static_sz;
    WORD i;
    /* [Wave B] DRAWPRIMITIVE2 always delivers runtime-transformed TL FVF vertices in pd->dwVertexType */
#ifdef VIOGPU_PROF
    g_prof.draws_prim2 += cnt;
#endif
    if (!dx8_prepare_stream0(ctx, pd, &dvbs, &buf_sz, 1)) return;
    orig_vbase     = dvbs.vbase;
    orig_is_static = dvbs.is_static;
    orig_vb_res_id = dvbs.vb_res_id;
    orig_vb_off    = dvbs.u_vb_off;
    orig_static_sz = dvbs.static_vb_size;
    for (i = 0; i < cnt; i++) {
        uint32_t pipe_prim = 0u, vcount = 0u, foff;
        uint64_t end_bytes;
        if (!dx8_prim_to_pipe_and_vcount(dp2[i].primType, dp2[i].PrimitiveCount, &pipe_prim, &vcount)) continue;
        foff      = dp2[i].FirstVertexOffset;
        end_bytes = (uint64_t)foff + (uint64_t)vcount * (uint64_t)dvbs.vtx_size;
        if (buf_sz > 0u && end_bytes > (uint64_t)buf_sz) continue;
        dvbs.vbase       = orig_vbase + foff;
        dvbs.vcount_hint = (buf_sz > foff) ? ((buf_sz - foff) / dvbs.vtx_size) : 0u;
        if (orig_is_static && (uint64_t)orig_vb_off + end_bytes <= (uint64_t)orig_static_sz) {
            dvbs.is_static = 1;
            dvbs.vb_res_id = orig_vb_res_id;
            dvbs.u_vb_off  = orig_vb_off + foff;
            dvbs.u_first   = 0u;
            dvbs.u_last    = vcount - 1u;
            dvbs.uploaded  = 1;
        } else {
            dvbs.is_static = 0;
            dvbs.vb_fp     = 0u;
            dvbs.vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
            dvbs.uploaded  = 0;
            dvbs.misses    = 0;
        }
        draw_gpu_nonindexed(ctx, &dvbs, pipe_prim, 0u, vcount);
    }
}

static __attribute__((noinline)) void dx8_exec_draw_indexed_primitive2(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    const MY_DP2DRAWINDEXEDPRIMITIVE2 *dip2, WORD cnt) {
    dp2_vb_state_t dvbs;
    uint32_t buf_sz = 0u;
    WORD i;
    /* [Wave B] DRAWINDEXEDPRIMITIVE2 always delivers runtime-transformed TL FVF vertices in pd->dwVertexType */
#ifdef VIOGPU_PROF
    g_prof.draws_prim2 += cnt;
#endif
    if (!dx8_prepare_stream0(ctx, pd, &dvbs, &buf_sz, 1)) return;
    for (i = 0; i < cnt; i++) {
        uint32_t pipe_prim = 0u, icount = 0u;
        if (!dx8_prim_to_pipe_and_vcount(dip2[i].primType, dip2[i].PrimitiveCount, &pipe_prim, &icount)) continue;
        dx8_draw_indexed(ctx, &dvbs, buf_sz, pipe_prim,
                         dip2[i].BaseVertexOffset, 1,
                         dip2[i].MinIndex, dip2[i].NumVertices,
                         dip2[i].StartIndexOffset, icount);
    }
}

static __attribute__((noinline)) void dx8_exec_multiply_transform(
    d3d_ctx_t *ctx, const MY_DP2MULTIPLYTRANSFORM *mt, WORD cnt) {
    WORD i;
    for (i = 0; i < cnt; i++) {
        DWORD tt = mt[i].xfrmType;
        int widx = -1, is_tex = 0;
        uint32_t bit = 0u, ti = 0u;
        float *live_m = NULL, *sb_m = NULL;

        if (tt == D3DTRANSFORMSTATE_WORLD)                      widx = 0;
        else if (tt == D3DTRANSFORMSTATE_WORLD1)                widx = 1;
        else if (tt == D3DTRANSFORMSTATE_WORLD2)                widx = 2;
        else if (tt == D3DTRANSFORMSTATE_WORLD3)                widx = 3;
        else if (tt >= 256u && tt < 256u + MAX_WORLD_MATS)      widx = (int)(tt - 256u);

        if (widx >= 0) {
            bit    = (uint32_t)widx;
            live_m = ctx->m_world[widx];
            if (ctx->rec_sb) sb_m = ctx->rec_sb->m_world[widx];
        } else if (tt == D3DTRANSFORMSTATE_VIEW) {
            bit    = 16u;
            live_m = ctx->m_view;
            if (ctx->rec_sb) sb_m = ctx->rec_sb->m_view;
        } else if (tt == D3DTRANSFORMSTATE_PROJECTION) {
            bit    = 17u;
            live_m = ctx->m_proj;
            if (ctx->rec_sb) sb_m = ctx->rec_sb->m_proj;
        } else if (tt >= D3DTRANSFORMSTATE_TEXTURE0 &&
                   tt < D3DTRANSFORMSTATE_TEXTURE0 + MAX_TEX_STAGES) {
            ti     = tt - D3DTRANSFORMSTATE_TEXTURE0;
            bit    = 18u + ti;
            live_m = ctx->m_tex[ti];
            if (ctx->rec_sb) sb_m = ctx->rec_sb->m_tex[ti];
            is_tex = 1;
        }

        if (live_m) {
            if (ctx->rec_sb && sb_m) {
                const float *base = (ctx->rec_sb->xform_mask & (1u << bit)) ? sb_m : live_m;
                mat4_mul(sb_m, mt[i].matrix, base);
                ctx->rec_sb->xform_mask |= (1u << bit);
            } else if (!ctx->rec_sb_failed) {
                mat4_mul(live_m, mt[i].matrix, live_m);
                if (is_tex) {
                    ctx->vs_texmat_dirty_mask |= (1u << ti);
                    ctx->vs_const_dirty        = 1;
                    ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                } else if (widx == 0) {
                    ctx->mat_world0_dirty      = 1;
                    ctx->vs_pal_dirty_mask    |= 1u;
                    ctx->vs_pal_it_dirty_mask |= 1u;
                    ctx->vs_dirty_mask        |= VS_DIRTY_PAL | VS_DIRTY_PAL_IT;
                    ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                } else if (widx > 0) {
                    if (widx <= 3) {
                        ctx->vs_world1_dirty_mask    |= (uint8_t)(1u << (uint32_t)(widx - 1));
                        ctx->vs_world1_it_dirty_mask |= (uint8_t)(1u << (uint32_t)(widx - 1));
                    }
                    ctx->vs_pal_dirty_mask    |= (1u << (uint32_t)widx);
                    ctx->vs_pal_it_dirty_mask |= (1u << (uint32_t)widx);
                    ctx->vs_dirty_mask        |= VS_DIRTY_PAL | VS_DIRTY_PAL_IT;
                    ctx->vs_const_dirty        = 1;
                    ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                } else if (tt == D3DTRANSFORMSTATE_VIEW) {
                    ctx->mat_view_dirty        = 1;
                    ctx->mat_vp_dirty          = 1;
                    ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                } else if (tt == D3DTRANSFORMSTATE_PROJECTION) {
                    ctx->mat_vp_dirty          = 1;
                    ctx->dirty                |= CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
                }
            }
        }
    }
}

static __attribute__((noinline)) void dp2_init_legacy_vbs(
    d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
    DWORD fvf, DWORD vtx_size, dp2_vb_state_t *vbs) {
    const uint8_t *vbase = NULL;
    uint32_t vcount_hint = 0u, svb_res_id = 0u, svb_size = 0u, vb_fp = 0u, vb_tgen = 0u;
    int is_static_vb = 0;

    if (pd->dwFlags & D3DHALDP2_USERMEMVERTICES) {
        if (pd->lpVertices) vbase = (const uint8_t *)pd->lpVertices + pd->dwVertexOffset;
    } else if (pd->lpDDVertex && pd->lpDDVertex->lpGbl && pd->lpDDVertex->lpGbl->fpVidMem) {
        LPDDRAWI_DDRAWSURFACE_GBL vg = pd->lpDDVertex->lpGbl;
        const uint8_t *raw_vb = (const uint8_t *)(uintptr_t)vg->fpVidMem;
        vbase = raw_vb + pd->dwVertexOffset;
        vb_fp = (pd->dwVertexOffset == 0u) ? (uint32_t)vg->fpVidMem : 0u;
        if (pd->dwVertexLength > 0 && vtx_size > 0) {
            uint32_t max_v = pd->dwVertexLength;
            if (vg->dwLinearSize >= pd->dwVertexOffset + vtx_size) {
                uint32_t cap_v = u32_div_stride(vg->dwLinearSize - pd->dwVertexOffset, vtx_size);
                if (cap_v > 0 && max_v > cap_v) max_v = cap_v;
            }
            vcount_hint = max_v;
        }
        if (vtx_size > 0 &&
            ctx_try_get_static_vb(ctx, pd->lpDDVertex, raw_vb, &svb_res_id, &svb_size, &vb_tgen) &&
            pd->dwVertexOffset < svb_size) {
            is_static_vb = 1;
        }
    }

    vbs->vbase          = vbase;
    vbs->vb_fp          = vb_fp;
    vbs->track_gen      = vb_tgen;
    vbs->vtx_size       = vtx_size;
    vbs->vcount_hint    = vcount_hint;
    vbs->fvf            = fvf;
    vbs->layout         = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
    vbs->misses         = 0;
    if (is_static_vb) {
        uint32_t avail_v = u32_div_stride(svb_size - pd->dwVertexOffset, vtx_size);
        vbs->vb_res_id      = svb_res_id;
        vbs->is_static      = 1;
        vbs->static_vb_size = svb_size;
        vbs->uploaded       = 1;
        vbs->u_first        = 0u;
        vbs->u_last         = (avail_v > 0u) ? (avail_v - 1u) : 0u;
        vbs->u_vb_off       = pd->dwVertexOffset;
        vbs->u_gen          = ctx->vb_gen;
    } else {
        vbs->vb_res_id      = ctx->vb_res_id[ctx->vb_buf_idx];
        vbs->is_static      = 0;
        vbs->static_vb_size = 0u;
        vbs->uploaded       = 0;
        vbs->u_first        = 0u;
        vbs->u_last         = 0u;
        vbs->u_vb_off       = 0u;
        vbs->u_gen          = 0u;
    }
}

#define DP2_ENSURE_LEGACY_VBS() do { \
    if (__builtin_expect(!vbs_ready, 0)) { \
        dp2_init_legacy_vbs(ctx, pd, fvf, vtx_size, &vbs); \
        vbs_ready = 1; \
    } \
} while (0)

#define DP2_NEED(bytes_needed) do { \
    if ((uint32_t)(bytes_needed) > (uint32_t)(cmd_end - body)) goto dp2_overrun; \
} while (0)

static DWORD WINAPI DrawPrimitives2_32(LPD3DHAL_DRAWPRIMITIVES2DATA pd) {
    d3d_ctx_t *ctx = lookup_ctx(pd->dwhContext);
    DWORD vtx_size;
    DWORD fvf;
    const uint8_t *cmd_base, *cmd_end, *cur;
    dp2_vb_state_t vbs;
    int vbs_ready = 0;
    HRESULT hr = D3D_OK;
#ifdef VIOGPU_PROF
    uint64_t pdp2_0 = prof_rdtsc();
    g_prof.dp2_calls++;
#endif

    if (!ctx) {
        pd->ddrval = D3DHAL_CONTEXT_BAD;
        return DDHAL_DRIVER_HANDLED;
    }
    ctx->cur_pid = ctx->pid;

    /* CRITICAL: read dwVertexSize BEFORE overwriting union field ddrval! */
    vtx_size = pd->dwVertexSize;
    fvf      = pd->dwVertexType;
    if (vtx_size == 0 && fvf != 0u) vtx_size = fvf_stride(fvf);

    if (!pd->lpDDCommands || !pd->lpDDCommands->lpGbl || !pd->lpDDCommands->lpGbl->fpVidMem) {
        pd->ddrval = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    cmd_base = (const uint8_t *)(uintptr_t)pd->lpDDCommands->lpGbl->fpVidMem + pd->dwCommandOffset;
    cmd_end  = cmd_base + pd->dwCommandLength;
    /* [P0-8] Validate non-wrapping command buffer range */
    if (cmd_end < cmd_base) {
        pd->dwErrorOffset = pd->dwCommandOffset;
        pd->ddrval = DDERR_INVALIDPARAMS;
        return DDHAL_DRIVER_HANDLED;
    }
    cur = cmd_base;

    while (cur + sizeof(D3DHAL_DP2COMMAND) <= cmd_end) {
        const D3DHAL_DP2COMMAND *cmd = (const D3DHAL_DP2COMMAND *)cur;
        WORD cnt = cmd->wPrimitiveCount;
        const uint8_t *body = cur + sizeof(D3DHAL_DP2COMMAND);

        switch (cmd->bCommand) {
        case D3DDP2OP_RENDERSTATE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2RENDERSTATE);
            const D3DHAL_DP2RENDERSTATE *rs = (const D3DHAL_DP2RENDERSTATE *)body;
            WORD i;
            DP2_NEED(need);
#ifdef VIOGPU_PROF
            g_prof.op_rs += cnt;
#endif
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                LPDWORD rstates = pd->lpdwRStates;
                for (i = 0; i < cnt; i++) {
                    DWORD t = (DWORD)rs[i].RenderState;
                    DWORD v = rs[i].dwState;
                    sb_apply_rs_live(ctx, t, v, rstates);
                    if (__builtin_expect(vbs_ready && t == MY_D3DRS_INDEXEDVERTEXBLENDENABLE, 0)) {
                        vbs.layout = get_fvf_layout_cached(ctx, fvf, v ? 1 : 0);
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    DWORD t = (DWORD)rs[i].RenderState;
                    if (t < 256u) {
                        ctx->rec_sb->rs_mask[t >> 5] |= (1u << (t & 31u));
                        ctx->rec_sb->rs[t] = rs[i].dwState;
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_TEXTURESTAGESTATE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2TEXTURESTAGESTATE);
            const D3DHAL_DP2TEXTURESTAGESTATE *ts = (const D3DHAL_DP2TEXTURESTAGESTATE *)body;
            WORD i;
            DP2_NEED(need);
#ifdef VIOGPU_PROF
            g_prof.op_tss += cnt;
#endif
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    WORD st = ts[i].wStage;
                    WORD ss = ts[i].TSState;
                    if (__builtin_expect(st < 8u && ss < 29u, 1)) {
                        DWORD val = ts[i].dwValue;
                        if (ss == D3DTSS_ADDRESS) {
                            if (ctx->tss[st][D3DTSS_ADDRESSU] == val &&
                                ctx->tss[st][D3DTSS_ADDRESSV] == val &&
                                ctx->tss[st][D3DTSS_ADDRESS] == val) continue;
                            ctx->tss[st][D3DTSS_ADDRESS]  = val;
                            ctx->tss[st][D3DTSS_ADDRESSU] = val;
                            ctx->tss[st][D3DTSS_ADDRESSV] = val;
                            ctx->samp_dirty_mask |= (uint8_t)(1u << st);
                        } else {
                            DWORD prev = ctx->tss[st][ss];
                            uint16_t lut;
                            if (prev == val) continue;
                            ctx->tss[st][ss] = val;
                            lut = g_tss_dirty_lut[ss];
                            if (ss == D3DTSS_TEXTUREMAP) {
                                ctx->tex_dirty_mask |= (uint16_t)(1u << st);
                            } else if (lut & TSS_FLAG_SAMP) {
                                ctx->samp_dirty_mask |= (uint8_t)(1u << st);
                                if (lut & CTX_DIRTY_FFP_FS) ctx->dirty |= CTX_DIRTY_FFP_FS;
                            } else {
                                ctx->dirty |= (uint32_t)(lut & RS_DIRTY_MASK);
                                if (lut & TSS_FLAG_BUMP) {
                                    ctx->fs_bump_dirty = 1;
                                } else if (ss == D3DTSS_COLOROP) {
                                    int prev_dis = (prev == D3DTOP_DISABLE || prev == 0u) ? 1 : 0;
                                    int new_dis  = (val  == D3DTOP_DISABLE || val  == 0u) ? 1 : 0;
                                    if (prev_dis != new_dis) {
                                        ctx->dirty |= CTX_DIRTY_FFP_VS;
                                        ctx->ffp_tex_dirty   = 1u;
                                        ctx->tex_dirty_mask |= 0x00FFu;
                                    }
                                } else if (ss == D3DTSS_TEXTURETRANSFORMFLAGS) {
                                    if ((prev ^ val) & D3DTTFF_PROJECTED) {
                                        if (!ctx->cur_ps_obj) {
                                            ctx->dirty |= CTX_DIRTY_VS_PROG;
                                        } else if (!ctx->cur_ps_obj->is_sm2 &&
                                                   ctx->cur_ps_obj->version != MY_D3DPS_VERSION(1u, 4u) &&
                                                   st < 4u) {
                                            ctx->dirty |= CTX_DIRTY_PS_PROG;
                                        }
                                    }
                                }
                            }
                            if (st == 0u && (ss == D3DTSS_ALPHAOP || ss == D3DTSS_ALPHAARG1 || ss == D3DTSS_ALPHAARG2)) {
                                ctx->legacy_modulate_alpha = 0;
                            }
                        }
                    } else if (ctx->dx9 || ctx->dx_version >= 0x0900u) {
                        viogpu_dx9_handle_tss(ctx, st, ss, ts[i].dwValue);
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    WORD st = ts[i].wStage;
                    WORD ss = ts[i].TSState;
                    DWORD val = ts[i].dwValue;
                    if (st < 8u && ss < 29u) {
                        if (ss == D3DTSS_ADDRESS) {
                            ctx->rec_sb->tss_mask[st] |= (1u << D3DTSS_ADDRESSU) | (1u << D3DTSS_ADDRESSV);
                            ctx->rec_sb->tss[st][D3DTSS_ADDRESSU] = val;
                            ctx->rec_sb->tss[st][D3DTSS_ADDRESSV] = val;
                        } else {
                            ctx->rec_sb->tss_mask[st] |= (1u << ss);
                            ctx->rec_sb->tss[st][ss] = val;
                        }
                    } else if (ctx->dx9 || ctx->dx_version >= 0x0900u) {
                        viogpu_dx9_handle_tss(ctx, st, ss, val);
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_VIEWPORTINFO: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2VIEWPORTINFO);
            const D3DHAL_DP2VIEWPORTINFO *vp = (const D3DHAL_DP2VIEWPORTINFO *)body;
            DP2_NEED(need);
            if (cnt > 0) {
                const D3DHAL_DP2VIEWPORTINFO *lvp = &vp[cnt - 1];
                if (ctx->rec_sb) {
                    ctx->rec_sb->has_vp = 1;
                    ctx->rec_sb->vp_x   = lvp->dwX;
                    ctx->rec_sb->vp_y   = lvp->dwY;
                    ctx->rec_sb->vp_w   = lvp->dwWidth;
                    ctx->rec_sb->vp_h   = lvp->dwHeight;
                } else if (!ctx->rec_sb_failed) {
                    if (ctx->vp_x != lvp->dwX || ctx->vp_y != lvp->dwY ||
                        ctx->vp_w != lvp->dwWidth || ctx->vp_h != lvp->dwHeight) {
                        ctx->vp_x     = lvp->dwX;
                        ctx->vp_y     = lvp->dwY;
                        ctx->vp_w     = lvp->dwWidth;
                        ctx->vp_h     = lvp->dwHeight;
                        ctx->vp_dirty = 1;
                        ctx->dirty   |= CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_ZRANGE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2ZRANGE);
            const D3DHAL_DP2ZRANGE *zr = (const D3DHAL_DP2ZRANGE *)body;
            DP2_NEED(need);
            if (cnt > 0) {
                const D3DHAL_DP2ZRANGE *lzr = &zr[cnt - 1];
                if (ctx->rec_sb) {
                    ctx->rec_sb->has_zrange = 1;
                    ctx->rec_sb->vp_minz    = lzr->dvMinZ;
                    ctx->rec_sb->vp_maxz    = lzr->dvMaxZ;
                } else if (!ctx->rec_sb_failed) {
                    if (f2u(ctx->vp_minz) != f2u(lzr->dvMinZ) ||
                        f2u(ctx->vp_maxz) != f2u(lzr->dvMaxZ)) {
                        ctx->vp_minz  = lzr->dvMinZ;
                        ctx->vp_maxz  = lzr->dvMaxZ;
                        ctx->vp_dirty = 1;
                        ctx->dirty   |= CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_WINFO: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2WINFO);
            DP2_NEED(need);
            cur = body + need;
            break;
        }

        /* DX7/DX8 Hardware T&L Opcodes (World[0..15], View, Proj, Tex[0..7], Material, 64 Lights)! */
        case D3DDP2OP_SETTRANSFORM: {
#ifdef VIOGPU_PROF
            g_prof.op_xform += cnt;
#endif
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETTRANSFORM);
            const D3DHAL_DP2SETTRANSFORM *st = (const D3DHAL_DP2SETTRANSFORM *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    DWORD tt = (DWORD)st[i].xfrmType;
                    if (__builtin_expect(tt == D3DTRANSFORMSTATE_WORLD || tt == 256u, 1)) {
                        if (!d3d_memeq16_dw(ctx->m_world[0], &st[i].matrix)) {
                            d3d_copy64(ctx->m_world[0], &st[i].matrix);
                            ctx->mat_world0_dirty      = 1;
                            ctx->vs_pal_dirty_mask    |= 1u;
                            ctx->vs_pal_it_dirty_mask |= 1u;
                            ctx->vs_dirty_mask        |= VS_DIRTY_PAL | VS_DIRTY_PAL_IT;
                            ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                        }
                    } else if (tt == D3DTRANSFORMSTATE_VIEW) {
                        if (!d3d_memeq16_dw(ctx->m_view, &st[i].matrix)) {
                            d3d_copy64(ctx->m_view, &st[i].matrix);
                            ctx->mat_view_dirty = 1;
                            ctx->mat_vp_dirty   = 1;
                            ctx->dirty         |= CTX_DIRTY_FFP_VS_CONST;
                        }
                    } else if (tt == D3DTRANSFORMSTATE_PROJECTION) {
                        if (!d3d_memeq16_dw(ctx->m_proj, &st[i].matrix)) {
                            d3d_copy64(ctx->m_proj, &st[i].matrix);
                            ctx->mat_vp_dirty = 1;
                            if (ctx->rs[D3DRENDERSTATE_FOGENABLE]) {
                                ctx->dirty |= CTX_DIRTY_FFP_VS | CTX_DIRTY_VS_PROG;
                            } else {
                                ctx->dirty |= CTX_DIRTY_FFP_VS_CONST;
                            }
                        }
                    } else if (tt >= D3DTRANSFORMSTATE_TEXTURE0 &&
                               tt < D3DTRANSFORMSTATE_TEXTURE0 + MAX_TEX_STAGES) {
                        uint32_t ti = tt - D3DTRANSFORMSTATE_TEXTURE0;
                        if (!d3d_memeq16_dw(ctx->m_tex[ti], &st[i].matrix)) {
                            d3d_copy64(ctx->m_tex[ti], &st[i].matrix);
                            ctx->vs_texmat_dirty_mask |= (1u << ti);
                            ctx->vs_const_dirty        = 1;
                            ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                        }
                    } else {
                        int widx = -1;
                        if (tt == D3DTRANSFORMSTATE_WORLD1)                widx = 1;
                        else if (tt == D3DTRANSFORMSTATE_WORLD2)           widx = 2;
                        else if (tt == D3DTRANSFORMSTATE_WORLD3)           widx = 3;
                        else if (tt > 256u && tt < 256u + MAX_WORLD_MATS)  widx = (int)(tt - 256u);
                        if (widx > 0 && !d3d_memeq16_dw(ctx->m_world[widx], &st[i].matrix)) {
                            d3d_copy64(ctx->m_world[widx], &st[i].matrix);
                            if (widx <= 3) {
                                ctx->vs_world1_dirty_mask    |= (uint8_t)(1u << (uint32_t)(widx - 1));
                                ctx->vs_world1_it_dirty_mask |= (uint8_t)(1u << (uint32_t)(widx - 1));
                            }
                            ctx->vs_const_dirty        = 1;
                            ctx->vs_pal_dirty_mask    |= (1u << (uint32_t)widx);
                            ctx->vs_pal_it_dirty_mask |= (1u << (uint32_t)widx);
                            ctx->vs_dirty_mask        |= VS_DIRTY_PAL | VS_DIRTY_PAL_IT;
                            ctx->dirty                |= CTX_DIRTY_FFP_VS_CONST;
                        }
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    DWORD tt = (DWORD)st[i].xfrmType;
                    int widx = -1;
                    if (tt == D3DTRANSFORMSTATE_WORLD)                 widx = 0;
                    else if (tt == D3DTRANSFORMSTATE_WORLD1)           widx = 1;
                    else if (tt == D3DTRANSFORMSTATE_WORLD2)           widx = 2;
                    else if (tt == D3DTRANSFORMSTATE_WORLD3)           widx = 3;
                    else if (tt >= 256u && tt < 256u + MAX_WORLD_MATS) widx = (int)(tt - 256u);
                    if (widx >= 0) {
                        ctx->rec_sb->xform_mask |= (1u << (uint32_t)widx);
                        d3d_copy64(ctx->rec_sb->m_world[widx], &st[i].matrix);
                    } else if (tt == D3DTRANSFORMSTATE_VIEW) {
                        ctx->rec_sb->xform_mask |= (1u << 16);
                        d3d_copy64(ctx->rec_sb->m_view, &st[i].matrix);
                    } else if (tt == D3DTRANSFORMSTATE_PROJECTION) {
                        ctx->rec_sb->xform_mask |= (1u << 17);
                        d3d_copy64(ctx->rec_sb->m_proj, &st[i].matrix);
                    } else if (tt >= D3DTRANSFORMSTATE_TEXTURE0 &&
                               tt < D3DTRANSFORMSTATE_TEXTURE0 + MAX_TEX_STAGES) {
                        uint32_t ti = tt - D3DTRANSFORMSTATE_TEXTURE0;
                        ctx->rec_sb->xform_mask |= (1u << (18u + ti));
                        d3d_copy64(ctx->rec_sb->m_tex[ti], &st[i].matrix);
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETMATERIAL: {
#ifdef VIOGPU_PROF
            g_prof.op_mat += cnt;
#endif
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETMATERIAL);
            const D3DHAL_DP2SETMATERIAL *sm = (const D3DHAL_DP2SETMATERIAL *)body;
            DP2_NEED(need);
            if (cnt > 0) {
                if (ctx->rec_sb) {
                    ctx->rec_sb->has_material = 1;
                    ctx->rec_sb->material     = sm[cnt - 1];
                } else if (!ctx->rec_sb_failed) {
                    if (!d3d_memeq_dw(&ctx->material, &sm[cnt - 1], (uint32_t)(sizeof(D3DMATERIAL7) >> 2))) {
                        ctx->material       = sm[cnt - 1];
                        ctx->vs_dirty_mask |= VS_DIRTY_MAT;
                        ctx->vs_const_dirty = 1;
                        ctx->dirty         |= CTX_DIRTY_FFP_VS_CONST;
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_CREATELIGHT: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2CREATELIGHT);
            DP2_NEED(need);
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETLIGHT: {
#ifdef VIOGPU_PROF
            g_prof.op_light += cnt;
#endif
            const uint8_t *p = body;
            WORD i;
            for (i = 0; i < cnt; i++) {
                const D3DHAL_DP2SETLIGHT *sl;
                DWORD idx;
                if ((uint32_t)sizeof(D3DHAL_DP2SETLIGHT) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                sl = (const D3DHAL_DP2SETLIGHT *)p;
                idx = sl->dwIndex;
                p += sizeof(D3DHAL_DP2SETLIGHT);
                if (sl->dwDataType == D3DHAL_SETLIGHT_ENABLE) {
                    if (ctx->rec_sb) {
                        sb_light_rec_t *r = sb_find_or_add_light(ctx->rec_sb, idx);
                        if (r) { r->has_en = 1u; r->en_val = 1u; }
                    } else if (!ctx->rec_sb_failed) {
                        ctx_set_light_enable(ctx, idx, 1);
                    }
                } else if (sl->dwDataType == D3DHAL_SETLIGHT_DISABLE) {
                    if (ctx->rec_sb) {
                        sb_light_rec_t *r = sb_find_or_add_light(ctx->rec_sb, idx);
                        if (r) { r->has_en = 1u; r->en_val = 0u; }
                    } else if (!ctx->rec_sb_failed) {
                        ctx_set_light_enable(ctx, idx, 0);
                    }
                } else if (sl->dwDataType == D3DHAL_SETLIGHT_DATA) {
                    if ((uint32_t)sizeof(D3DLIGHT7) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                    if (ctx->rec_sb) {
                        sb_light_rec_t *r = sb_find_or_add_light(ctx->rec_sb, idx);
                        if (r) {
                            r->has_data = 1u;
                            d3d_memcpy(&r->data, p, sizeof(D3DLIGHT7));
                        }
                    } else if (!ctx->rec_sb_failed) {
                        ctx_set_light_data(ctx, idx, (const D3DLIGHT7 *)p);
                    }
                    p += sizeof(D3DLIGHT7);
                }
            }
            cur = p;
            break;
        }

        case D3DPP2OP_SETCLIPPLANE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2CLIPPLANE);
            const MY_DP2CLIPPLANE *cp = (const MY_DP2CLIPPLANE *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    if (cp[i].dwIndex < 6u) {
                        if (!d3d_memeq4_dw(ctx->clip_planes[cp[i].dwIndex], cp[i].plane)) {
                            d3d_copy16(ctx->clip_planes[cp[i].dwIndex], cp[i].plane);
                            ctx->vs_dirty_mask   |= (cp[i].dwIndex < 4u) ? VS_DIRTY_CLIP03 : VS_DIRTY_CLIP45;
                            ctx->vs_const_dirty   = 1;
                            ctx->clip_state_dirty = 1;
                            ctx->dirty           |= CTX_DIRTY_FFP_VS_CONST;
                            if (ctx_clip_planes_active(ctx)) ctx->dirty |= CTX_DIRTY_VS_PROG;
                        }
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    if (cp[i].dwIndex < 6u) {
                        ctx->rec_sb->clip_plane_mask |= (1u << cp[i].dwIndex);
                        d3d_copy16(ctx->rec_sb->clip_planes[cp[i].dwIndex], cp[i].plane);
                    }
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_CLEAR: {
            /* Per WDK D3DHAL_DP2CLEAR spec: body is 16 bytes + cnt * sizeof(RECT).
             * On D3DCREATE_PUREDEVICE, Clear(0, NULL, ...) emits cnt==0 with 0 RECTs (16 bytes total)! */
            uint32_t need = 16u + (uint32_t)cnt * (uint32_t)sizeof(RECT);
            const D3DHAL_DP2CLEAR *cl = (const D3DHAL_DP2CLEAR *)body;
            DP2_NEED(need);
            ctx_do_clear(ctx, cl->dwFlags, cl->dwFillColor, cl->dvFillDepth,
                         cl->dwFillStencil, (DWORD)cnt, (cnt > 0) ? &cl->Rects[0] : NULL);
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETRENDERTARGET: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETRENDERTARGET);
            const D3DHAL_DP2SETRENDERTARGET *srt = (const D3DHAL_DP2SETRENDERTARGET *)body;
            DP2_NEED(need);
            if (cnt > 0) {
                const D3DHAL_DP2SETRENDERTARGET *last = &srt[cnt - 1];
                d3d_surf_t *new_rt = find_surf_by_handle(ctx->dd_lcl, last->hRenderTarget);
                d3d_surf_t *new_zs = last->hZBuffer ? find_surf_by_handle(ctx->dd_lcl, last->hZBuffer) : NULL;
                /* Resync rotated DirectDraw 7 flip-chain handles on demand if Flip() permuted them
                 * (checking both active rt_surf and persistent bb_surf when switching back from RTT!) */
                if (new_rt && !new_rt->is_dx8_snap && (new_rt->caps & DDSCAPS_FLIP) && new_rt->surf_lcl &&
                    new_rt->surf_lcl->lpSurfMore &&
                    new_rt->surf_lcl->lpSurfMore->dwSurfaceHandle != last->hRenderTarget) {
                    sync_flip_chain_handles(ctx->dd_lcl, new_rt->surf_lcl);
                    new_rt = find_surf_by_handle(ctx->dd_lcl, last->hRenderTarget);
                } else if (!new_rt && last->hRenderTarget) {
                    d3d_surf_t *fseed = (ctx->rt_surf && !ctx->rt_surf->is_dx8_snap &&
                                         (ctx->rt_surf->caps & DDSCAPS_FLIP) && ctx->rt_surf->surf_lcl)
                                        ? ctx->rt_surf
                                        : ((ctx->bb_surf && !ctx->bb_surf->is_dx8_snap &&
                                            (ctx->bb_surf->caps & DDSCAPS_FLIP) && ctx->bb_surf->surf_lcl)
                                           ? ctx->bb_surf : NULL);
                    if (fseed) {
                        sync_flip_chain_handles(ctx->dd_lcl, fseed->surf_lcl);
                        new_rt = find_surf_by_handle(ctx->dd_lcl, last->hRenderTarget);
                    }
                }
                if (last->hRenderTarget && !new_rt) {
                    /* Preserve active RT rather than clobbering to NULL on unknown handle */
                    new_rt = ctx->rt_surf;
                }
                ctx_set_render_target(ctx, new_rt, new_zs);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_TEXBLT: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2TEXBLT);
            const D3DHAL_DP2TEXBLT *tb = (const D3DHAL_DP2TEXBLT *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, tb[i].dwDDDestSurface);
                d3d_surf_t *src = find_surf_by_handle(ctx->dd_lcl, tb[i].dwDDSrcSurface);
                if (dst && src && (dst->is_dx8_snap || dst->surf_lcl) && (src->is_dx8_snap || src->surf_lcl)) {
                    int is_full_dst;
                    /* [P0-9] Require matching pixel format / FourCC between src and dst! */
                    if (!ddpf_compatible(&dst->ddpf, &src->ddpf)) {
                        d3d_dbg_event("TEXBLT_FMT_MISMATCH", dst->ddpf.dwFlags, src->ddpf.dwFlags, dst->ddpf.dwRGBBitCount);
                        continue;
                    }
                    /* [P0-9 / P1-20 / 2.3 / Wave B] Sync GPU backbuffer, presented front buffer, OR GPU-dirty RTT/cubemap src! */
                    if (ctx->bb_dirty_3d && ctx->bb_surf && src == ctx->bb_surf) {
                        ctx_sync_bb_to_ddraw(ctx);
                    } else if (ctx->last_pres_valid && src->fp_vidmem && src->fp_vidmem == ctx->last_pres_fp) {
                        ctx_readback_pres_into(ctx, NULL, src, 0);
                        ctx->last_pres_valid = 0;
                    }
                    surf_readback_rtt_all_for_texblt(src);

                    is_full_dst = (tb[i].rSrc.right <= tb[i].rSrc.left ||
                                   tb[i].rSrc.bottom <= tb[i].rSrc.top) ||
                                  (tb[i].pDest.x <= 0 && tb[i].pDest.y <= 0 &&
                                   (tb[i].rSrc.right - tb[i].rSrc.left) >= (LONG)dst->width &&
                                   (tb[i].rSrc.bottom - tb[i].rSrc.top) >= (LONG)dst->height);
                    if (!is_full_dst) {
                        if (ctx->bb_dirty_3d && ctx->bb_surf && dst == ctx->bb_surf) {
                            ctx_sync_bb_to_ddraw(ctx);
                        } else if (ctx->last_pres_valid && dst->fp_vidmem && dst->fp_vidmem == ctx->last_pres_fp) {
                            ctx_readback_pres_into(ctx, NULL, dst, 0);
                            ctx->last_pres_valid = 0;
                        }
                        surf_readback_rtt_all_for_texblt(dst);
                    } else if (ctx->last_pres_valid && dst->fp_vidmem && dst->fp_vidmem == ctx->last_pres_fp) {
                        ctx->last_pres_valid = 0;
                    }

                    /* [2.4] Cubemap-to-cubemap 6-face copy vs single face / 2D copy */
                    if (dst->is_cubemap && src->is_cubemap) {
                        int f;
                        for (f = 0; f < 6; f++) {
                            d3d_surf_t *df = dst->cube_face_surfs[f];
                            d3d_surf_t *sf = src->cube_face_surfs[f];
                            LPDDRAWI_DDRAWSURFACE_LCL dfl = dst->is_dx8_snap ? NULL : dst->cube_faces[f];
                            LPDDRAWI_DDRAWSURFACE_LCL sfl = src->is_dx8_snap ? NULL : src->cube_faces[f];
                            if ((df || dfl) && (sf || sfl)) {
                                texblt_copy_surf_chain(&dst->ddpf, df, dfl, sf, sfl, &tb[i]);
                            }
                        }
                        dst->cube_dirty_mask = 0x3Fu;
                        dst->cube_gpu_dirty  = 0u;
                        dst->gpu_dirty       = 0u;
                        dst->tex_dirty       = 1;
                        dst->dirty_has_rect  = 0u;
                        dst->cpu_dirty_2d    = 1;
                    } else if (ctx->dx9 && (dst->dx9_flags & D3D_SURF_DX9_LIGHTMIP) &&
                               surf_ensure_gpu_tex(ctx, dst, 0, 0, NULL, NULL) && dst->tex_res_id) {
                        /* [DX9] LIGHTWEIGHTMIPMAP destination has no DDRAW CPU mip sublevels 1..N:
                         * upload all matching source mip levels directly to the GPU mip chain! */
                        d3d_mip_snap_t sm[12];
                        uint32_t sn = surf_fill_mip_snaps(src, src->is_dx8_snap ? NULL : src->surf_lcl, sm);
                        uint32_t src_skip = 0u, lv, n;
                        int flushed_dma = 0;
                        if (sn > 0u && (sm[0].w > dst->tex_w || sm[0].h > dst->tex_h)) {
                            uint32_t k;
                            for (k = 0u; k < sn; k++) {
                                if (sm[k].w == dst->tex_w && sm[k].h == dst->tex_h) { src_skip = k; break; }
                            }
                        }
                        n = (sn > src_skip) ? (sn - src_skip) : 0u;
                        if (n > dst->tex_levels) n = dst->tex_levels;
                        for (lv = 0u; lv < n; lv++) {
                            uint32_t slv = src_skip + lv;
                            if (!sm[slv].fp || !sm[slv].w || !sm[slv].h) break;
                            tex_upload_subbox(ctx, dst, lv, 0u, 0u, 0u,
                                              sm[slv].w, sm[slv].h, 1u, sm[slv].w, sm[slv].h,
                                              (const uint8_t *)(uintptr_t)sm[slv].fp, sm[slv].pitch, 0u,
                                              NULL, NULL, 0, 0, &flushed_dma);
                        }
                        dst->gpu_dirty         = 1u;
                        dst->tex_dirty         = 0;
                        dst->tex_uploaded_once = 1u;
                        dst->dirty_has_rect    = 0u;
                        dst->cpu_dirty_2d      = 0;
                    } else {
                        texblt_copy_surf_chain(&dst->ddpf,
                                               dst, dst->is_dx8_snap ? NULL : dst->surf_lcl,
                                               src, src->is_dx8_snap ? NULL : src->surf_lcl,
                                               &tb[i]);
                        dst->tex_dirty      = 1;
                        dst->dirty_has_rect = 0u;
                        dst->gpu_dirty      = 0u;
                        dst->cpu_dirty_2d   = 1;
                        if (dst->mip_level > 0u && dst->mip_root && dst->mip_root->used) {
                            dst->mip_root->tex_dirty      = 1;
                            dst->mip_root->dirty_has_rect = 0u;
                            dst->mip_root->gpu_dirty      = 0u;
                        }
                        if (dst->cube_root && dst->cube_root->used) {
                            if (dst->cube_face < 6u) {
                                dst->cube_root->cube_dirty_mask |= (uint8_t)(1u << dst->cube_face);
                                dst->cube_root->cube_gpu_dirty  &= (uint8_t)~(1u << dst->cube_face);
                            } else {
                                dst->cube_root->cube_dirty_mask = 0x3Fu;
                                dst->cube_root->cube_gpu_dirty  = 0u;
                            }
                            dst->cube_root->tex_dirty      = 1;
                            dst->cube_root->dirty_has_rect = 0u;
                        } else if (dst->is_cubemap) {
                            dst->cube_dirty_mask = 0x3Fu;
                            dst->cube_gpu_dirty  = 0u;
                        }
                    }
                    if (ctx->rt_surf &&
                        (ctx->rt_surf == dst || ctx->rt_surf->cube_root == dst || ctx->rt_surf->mip_root == dst)) {
                        ctx->rt_needs_upload = 1;
                    }
                    if (ctx->dx9 && (ctx->dx9->mrt_bound_mask & 0x0Eu)) {
                        uint32_t mi;
                        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
                            d3d_surf_t *ms = ctx->dx9->mrt_surf[mi];
                            if ((ctx->dx9->mrt_bound_mask & (1u << mi)) && ms &&
                                (ms == dst || ms->cube_root == dst || ms->mip_root == dst)) {
                                ctx->dx9->mrt_needs_upload_mask |= (uint8_t)(1u << mi);
                            }
                        }
                    }
                    bump_tex_mod_gen();
                    ctx->dirty |= CTX_DIRTY_TEX;
                } else {
                    d3d_dbg_event("TEXBLT_MISS", tb[i].dwDDDestSurface, tb[i].dwDDSrcSurface,
                                  (uint32_t)((dst ? 1u : 0u) | (src ? 2u : 0u)));
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_POINTS: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2POINTS);
            const D3DHAL_DP2POINTS *pts = (const D3DHAL_DP2POINTS *)body;
            WORD i;
            DP2_NEED(need);
            DP2_ENSURE_LEGACY_VBS();
            if (vbs.vbase && vtx_size) {
                for (i = 0; i < cnt; i++) {
                    draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_POINTS, pts[i].wVStart, pts[i].wCount);
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_LINELIST: {
            WORD vstart;
            DP2_NEED(sizeof(D3DHAL_DP2LINELIST));
            vstart = ((const D3DHAL_DP2LINELIST *)body)->wVStart;
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_LINES, vstart, (uint32_t)cnt * 2u);
            }
            cur = body + sizeof(D3DHAL_DP2LINELIST);
            break;
        }

        case D3DDP2OP_LINESTRIP: {
            WORD vstart;
            DP2_NEED(sizeof(D3DHAL_DP2LINESTRIP));
            vstart = ((const D3DHAL_DP2LINESTRIP *)body)->wVStart;
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_LINE_STRIP, vstart, (uint32_t)cnt + 1u);
            }
            cur = body + sizeof(D3DHAL_DP2LINESTRIP);
            break;
        }

        case D3DDP2OP_INDEXEDLINELIST: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2INDEXEDLINELIST);
            const WORD *idx = (const WORD *)body;
            DP2_NEED(need);
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_LINES, 0u, idx, (uint32_t)cnt * 2u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_INDEXEDLINELIST2: {
            uint32_t need = (uint32_t)sizeof(D3DHAL_DP2STARTVERTEX) + (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2INDEXEDLINELIST);
            WORD vstart;
            const WORD *idx;
            DP2_NEED(need);
            vstart = ((const D3DHAL_DP2STARTVERTEX *)body)->wVStart;
            idx    = (const WORD *)(body + sizeof(D3DHAL_DP2STARTVERTEX));
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_LINES, vstart, idx, (uint32_t)cnt * 2u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_INDEXEDLINESTRIP: {
            uint32_t need = (uint32_t)sizeof(D3DHAL_DP2STARTVERTEX) + ((uint32_t)cnt + 1u) * (uint32_t)sizeof(WORD);
            WORD vstart;
            const WORD *idx;
            DP2_NEED(need);
            vstart = ((const D3DHAL_DP2STARTVERTEX *)body)->wVStart;
            idx    = (const WORD *)(body + sizeof(D3DHAL_DP2STARTVERTEX));
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_LINE_STRIP, vstart, idx, (uint32_t)cnt + 1u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_TRIANGLELIST: {
            WORD vstart;
            DP2_NEED(sizeof(D3DHAL_DP2TRIANGLELIST));
            vstart = ((const D3DHAL_DP2TRIANGLELIST *)body)->wVStart;
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_TRIANGLES, vstart, (uint32_t)cnt * 3u);
            }
            cur = body + sizeof(D3DHAL_DP2TRIANGLELIST);
            break;
        }

        case D3DDP2OP_TRIANGLESTRIP: {
            WORD vstart;
            DP2_NEED(sizeof(D3DHAL_DP2TRIANGLESTRIP));
            vstart = ((const D3DHAL_DP2TRIANGLESTRIP *)body)->wVStart;
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_TRIANGLE_STRIP, vstart, (uint32_t)cnt + 2u);
            }
            cur = body + sizeof(D3DHAL_DP2TRIANGLESTRIP);
            break;
        }

        case D3DDP2OP_TRIANGLEFAN: {
            WORD vstart;
            DP2_NEED(sizeof(D3DHAL_DP2TRIANGLEFAN));
            vstart = ((const D3DHAL_DP2TRIANGLEFAN *)body)->wVStart;
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_nonindexed(ctx, &vbs, PIPE_PRIM_TRIANGLE_FAN, vstart, (uint32_t)cnt + 2u);
            }
            cur = body + sizeof(D3DHAL_DP2TRIANGLEFAN);
            break;
        }

        case D3DDP2OP_INDEXEDTRIANGLELIST: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2INDEXEDTRIANGLELIST);
            const D3DHAL_DP2INDEXEDTRIANGLELIST *it = (const D3DHAL_DP2INDEXEDTRIANGLELIST *)body;
            DP2_NEED(need);
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_trilist_flags(ctx, &vbs, it, (uint32_t)cnt);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_INDEXEDTRIANGLELIST2: {
            uint32_t need = (uint32_t)sizeof(D3DHAL_DP2STARTVERTEX) + (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2INDEXEDTRIANGLELIST2);
            WORD vstart;
            const WORD *idx;
            DP2_NEED(need);
            vstart = ((const D3DHAL_DP2STARTVERTEX *)body)->wVStart;
            idx    = (const WORD *)(body + sizeof(D3DHAL_DP2STARTVERTEX));
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_TRIANGLES, vstart, idx, (uint32_t)cnt * 3u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_INDEXEDTRIANGLESTRIP: {
            uint32_t need = (uint32_t)sizeof(D3DHAL_DP2STARTVERTEX) + ((uint32_t)cnt + 2u) * (uint32_t)sizeof(WORD);
            WORD vstart;
            const WORD *idx;
            DP2_NEED(need);
            vstart = ((const D3DHAL_DP2STARTVERTEX *)body)->wVStart;
            idx    = (const WORD *)(body + sizeof(D3DHAL_DP2STARTVERTEX));
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_TRIANGLE_STRIP, vstart, idx, (uint32_t)cnt + 2u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_INDEXEDTRIANGLEFAN: {
            uint32_t need = (uint32_t)sizeof(D3DHAL_DP2STARTVERTEX) + ((uint32_t)cnt + 2u) * (uint32_t)sizeof(WORD);
            WORD vstart;
            const WORD *idx;
            DP2_NEED(need);
            vstart = ((const D3DHAL_DP2STARTVERTEX *)body)->wVStart;
            idx    = (const WORD *)(body + sizeof(D3DHAL_DP2STARTVERTEX));
            if (vtx_size && cnt > 0) {
                DP2_ENSURE_LEGACY_VBS();
                if (vbs.vbase) draw_gpu_indexed_packed(ctx, &vbs, PIPE_PRIM_TRIANGLE_FAN, vstart, idx, (uint32_t)cnt + 2u);
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_TRIANGLEFAN_IMM: {
            const uint8_t *vimm;
            uintptr_t mis;
            uint64_t vbytes;
            DP2_NEED(sizeof(D3DHAL_DP2TRIANGLEFAN_IMM));
            vimm = body + sizeof(D3DHAL_DP2TRIANGLEFAN_IMM);
            mis  = ((uintptr_t)vimm) & 3u;
            if (mis) {
                uint32_t pad = (uint32_t)(4u - mis);
                if (pad > (uint32_t)(cmd_end - vimm)) goto dp2_overrun;
                vimm += pad;
            }
            vbytes = (uint64_t)((uint32_t)cnt + 2u) * (uint64_t)vtx_size;
            if (vbytes > (uint64_t)(cmd_end - vimm)) goto dp2_overrun;
            if (vtx_size && cnt > 0) {
                const fvf_layout_t *L = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
                draw_gpu_immediate(ctx, fvf, L, vtx_size, vimm, PIPE_PRIM_TRIANGLE_FAN, (uint32_t)cnt + 2u);
            }
            cur = vimm + (uint32_t)vbytes;
            break;
        }

        case D3DDP2OP_LINELIST_IMM: {
            const uint8_t *vimm = body;
            uintptr_t mis = ((uintptr_t)vimm) & 3u;
            uint64_t vbytes;
            if (mis) {
                uint32_t pad = (uint32_t)(4u - mis);
                if (pad > (uint32_t)(cmd_end - vimm)) goto dp2_overrun;
                vimm += pad;
            }
            vbytes = (uint64_t)((uint32_t)cnt * 2u) * (uint64_t)vtx_size;
            if (vbytes > (uint64_t)(cmd_end - vimm)) goto dp2_overrun;
            if (vtx_size && cnt > 0) {
                const fvf_layout_t *L = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
                draw_gpu_immediate(ctx, fvf, L, vtx_size, vimm, PIPE_PRIM_LINES, (uint32_t)cnt * 2u);
            }
            cur = vimm + (uint32_t)vbytes;
            break;
        }

        case D3DDP2OP_STATESET: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2STATESET);
            const D3DHAL_DP2STATESET *ss = (const D3DHAL_DP2STATESET *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                DWORD op  = ss[i].dwOperation;
                DWORD hdl = ss[i].dwParam;
                if (op == D3DHAL_STATESETBEGIN) {
                    ctx->rec_sb        = sb_alloc(ctx, hdl);
                    ctx->rec_sb_failed = (ctx->rec_sb == NULL) ? 1 : 0;
                } else if (op == D3DHAL_STATESETEND) {
                    ctx->rec_sb        = NULL;
                    ctx->rec_sb_failed = 0;
                } else if (op == D3DHAL_STATESETDELETE) {
                    d3d_stateblock_t *sb = sb_find(ctx, hdl);
                    if (sb) {
                        if (ctx->rec_sb == sb) { ctx->rec_sb = NULL; ctx->rec_sb_failed = 0; }
                        sb->used = 0;
                    }
                } else if (op == D3DHAL_STATESETEXECUTE) {
                    d3d_stateblock_t *sb = sb_find(ctx, hdl);
                    if (sb) {
                        sb_execute(ctx, sb, pd->lpdwRStates);
                        if (vbs_ready && fvf != 0u) {
                            vbs.layout = get_fvf_layout_cached(ctx, fvf, ctx->rs[MY_D3DRS_INDEXEDVERTEXBLENDENABLE] ? 1 : 0);
                        }
                    }
                } else if (op == D3DHAL_STATESETCAPTURE) {
                    d3d_stateblock_t *sb = sb_find(ctx, hdl);
                    if (sb) sb_capture_existing(ctx, sb);
                } else if (op == D3DHAL_STATESETCREATE) {
                    sb_create_typed(ctx, hdl, ss[i].sbType);
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETPRIORITY: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETPRIORITY);
            DP2_NEED(need);
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETTEXLOD: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETTEXLOD);
            DP2_NEED(need);
            cur = body + need;
            break;
        }

        case D3DDP2OP_SETPALETTE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(D3DHAL_DP2SETPALETTE);
            const D3DHAL_DP2SETPALETTE *sp = (const D3DHAL_DP2SETPALETTE *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                d3d_surf_t *s = find_surf_by_handle(ctx->dd_lcl, sp[i].dwSurfaceHandle);
                if (s) {
                    s->dp2_pal_hdl   = sp[i].dwPaletteHandle;
                    s->dp2_pal_flags = sp[i].dwPaletteFlags;
                    s->tex_dirty     = 1;
                    bump_tex_mod_gen();
                    ctx->dirty |= CTX_DIRTY_TEX;
                }
                if (sp[i].dwPaletteHandle) {
                    d3d_dp2_pal_t *dp = dp2_pal_get_or_alloc(ctx, sp[i].dwPaletteHandle);
                    if (dp) dp->flags = sp[i].dwPaletteFlags;
                }
            }
            cur = body + need;
            break;
        }

        case D3DDP2OP_UPDATEPALETTE: {
            /* [Wave B] Per WDK spec, UPDATEPALETTE always carries ONE header + wNumEntries*4 bytes */
            const uint8_t *p = body;
            const D3DHAL_DP2UPDATEPALETTE *up;
            uint32_t ebytes;
            d3d_dp2_pal_t *dp;
            if ((uint32_t)sizeof(D3DHAL_DP2UPDATEPALETTE) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
            up = (const D3DHAL_DP2UPDATEPALETTE *)p;
            p += sizeof(D3DHAL_DP2UPDATEPALETTE);
            ebytes = (uint32_t)up->wNumEntries * 4u;
            if (ebytes > (uint32_t)(cmd_end - p)) goto dp2_overrun;
            dp = dp2_pal_get_or_alloc(ctx, up->dwPaletteHandle);
            if (dp && up->wStartIndex < 256u) {
                uint32_t st = (uint32_t)up->wStartIndex;
                uint32_t ne = (uint32_t)up->wNumEntries;
                if (ne > 256u - st) ne = 256u - st;
                if (ne > 0u) {
                    d3d_memcpy(&dp->entries[st], p, ne * sizeof(PALETTEENTRY));
                    dp->gen++;
                    bump_tex_mod_gen();
                    ctx->dirty |= CTX_DIRTY_TEX;
                }
            }
            p += ebytes;
            cur = p;
            break;
        }

        /* ======================== DX8 DP2 Opcodes (45..67) ======================== */
        case MY_D3DDP2OP_CREATEVERTEXSHADER: {
            const uint8_t *p = body;
            WORD i;
            for (i = 0; i < cnt; i++) {
                const MY_DP2CREATEVERTEXSHADER *cvs;
                uint64_t payload;
                const uint32_t *decl_ptr, *code_ptr;
                HRESULT err;
                if ((uint32_t)sizeof(MY_DP2CREATEVERTEXSHADER) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                cvs = (const MY_DP2CREATEVERTEXSHADER *)p;
                p += sizeof(MY_DP2CREATEVERTEXSHADER);
                payload = (uint64_t)cvs->dwDeclSize + (uint64_t)cvs->dwCodeSize;
                if (payload > (uint64_t)(cmd_end - p)) goto dp2_overrun;
                decl_ptr = (const uint32_t *)p;
                code_ptr = (cvs->dwCodeSize > 0u) ? (const uint32_t *)(p + cvs->dwDeclSize) : NULL;
                err = dx8_vs_create(ctx, cvs->dwHandle, decl_ptr, cvs->dwDeclSize >> 2,
                                    code_ptr, cvs->dwCodeSize >> 2);
                if (err != D3D_OK) {
                    pd->dwErrorOffset = pd->dwCommandOffset + (DWORD)(cur - cmd_base);
                    hr = err;
                    goto dp2_done;
                }
                p += (uint32_t)payload;
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_DELETEVERTEXSHADER: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADER);
            const MY_DP2VERTEXSHADER *dvs = (const MY_DP2VERTEXSHADER *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                dx8_vs_delete(ctx, dvs[i].dwHandle);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETVERTEXSHADER: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VERTEXSHADER);
            const MY_DP2VERTEXSHADER *svs = (const MY_DP2VERTEXSHADER *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    DWORD hdl = svs[i].dwHandle;
                    if (ctx->cur_vs_hdl != hdl) {
                        ctx->cur_vs_hdl = hdl;
                        ctx->cur_vs_obj = (hdl & 1u) ? dx8_vs_find(ctx, hdl) : NULL;
                        ctx->dirty |= CTX_DIRTY_VS_PROG | CTX_DIRTY_FFP_VS | CTX_DIRTY_VE;
                        if (ctx->cur_vs_obj && ctx->cur_vs_obj->decl.num_const_defs > 0u) {
                            dx8_apply_vs_decl_consts(ctx, hdl);
                        }
                    } else if (ctx->cur_vs_obj && ctx->cur_vs_obj->decl.num_const_defs > 0u) {
                        dx8_apply_vs_decl_consts(ctx, hdl);
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    ctx->rec_sb->has_vs = 1;
                    ctx->rec_sb->vs_hdl = svs[i].dwHandle;
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETVERTEXSHADERCONST: {
#ifdef VIOGPU_PROF
            g_prof.op_vsc += cnt;
#endif
            const uint8_t *p = body;
            WORD i;
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    const MY_DP2SETVERTEXSHADERCONST *sc;
                    uint32_t payload;
                    if ((uint32_t)sizeof(MY_DP2SETVERTEXSHADERCONST) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                    sc = (const MY_DP2SETVERTEXSHADERCONST *)p;
                    p += sizeof(MY_DP2SETVERTEXSHADERCONST);
                    if (sc->dwCount > ((uint32_t)(cmd_end - p) >> 4)) goto dp2_overrun;
                    payload = sc->dwCount << 4;
                    if (sc->dwCount > 0u) {
                        if (sc->dwRegister < VS8_MAX_CONSTS) {
                            uint32_t ncpy = sc->dwCount;
                            uint32_t diff_i;
                            if (sc->dwRegister + ncpy > VS8_MAX_CONSTS) ncpy = VS8_MAX_CONSTS - sc->dwRegister;
                            diff_i = (ncpy == 1u)
                                     ? (d3d_memeq4_dw(ctx->vs8_consts[sc->dwRegister], p) ? 1u : 0u)
                                     : d3d_memdiff_vec4(ctx->vs8_consts[sc->dwRegister], p, ncpy);
                            if (diff_i < ncpy) {
                                uint32_t dst_r = sc->dwRegister + diff_i;
                                uint32_t rem_b = (ncpy - diff_i) << 4;
                                const uint8_t *src_p = p + (diff_i << 4);
                                if (rem_b == 16u) d3d_copy16(ctx->vs8_consts[dst_r], src_p);
                                else              d3d_memcpy(ctx->vs8_consts[dst_r], src_p, rem_b);
                                ctx->vs8_consts_dirty = 1;
                                if (dst_r < (uint32_t)ctx->vs8_dirty_min) ctx->vs8_dirty_min = (uint16_t)dst_r;
                                if (ctx->dx9) {
                                    if (rem_b == 16u) d3d_copy16(ctx->dx9->vs_constf[dst_r], src_p);
                                    else              d3d_memcpy(ctx->dx9->vs_constf[dst_r], src_p, rem_b);
                                    ctx->dx9->vs_constf_dirty = 1u;
                                    if (dst_r < (uint32_t)ctx->dx9->vs_constf_dirty_min) {
                                        ctx->dx9->vs_constf_dirty_min = (uint16_t)dst_r;
                                    }
                                }
                                ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
                            }
                        }
                        if (ctx->dx9 && sc->dwRegister + sc->dwCount > VS8_MAX_CONSTS && sc->dwRegister < DX9_MAX_VS_CONSTF) {
                            uint32_t hi_reg = (sc->dwRegister > VS8_MAX_CONSTS) ? sc->dwRegister : VS8_MAX_CONSTS;
                            uint32_t hi_end = sc->dwRegister + sc->dwCount;
                            uint32_t hi_cnt, diff_i;
                            const uint8_t *hi_p;
                            if (hi_end > DX9_MAX_VS_CONSTF) hi_end = DX9_MAX_VS_CONSTF;
                            hi_cnt = hi_end - hi_reg;
                            hi_p   = p + ((hi_reg - sc->dwRegister) << 4);
                            diff_i = (hi_cnt == 1u)
                                     ? (d3d_memeq4_dw(ctx->dx9->vs_constf[hi_reg], hi_p) ? 1u : 0u)
                                     : d3d_memdiff_vec4(ctx->dx9->vs_constf[hi_reg], hi_p, hi_cnt);
                            if (diff_i < hi_cnt) {
                                uint32_t dst_r = hi_reg + diff_i;
                                uint32_t rem_b = (hi_cnt - diff_i) << 4;
                                const uint8_t *src_p = hi_p + (diff_i << 4);
                                if (rem_b == 16u) d3d_copy16(ctx->dx9->vs_constf[dst_r], src_p);
                                else              d3d_memcpy(ctx->dx9->vs_constf[dst_r], src_p, rem_b);
                                ctx->dx9->vs_constf_dirty = 1u;
                                if (dst_r < (uint32_t)ctx->dx9->vs_constf_dirty_min) {
                                    ctx->dx9->vs_constf_dirty_min = (uint16_t)dst_r;
                                }
                                ctx->dirty |= CTX_DIRTY_VS_PROG_CONST;
                            }
                        }
                    }
                    p += payload;
                }
            } else {
                for (i = 0; i < cnt; i++) {
                    const MY_DP2SETVERTEXSHADERCONST *sc;
                    uint32_t payload;
                    if ((uint32_t)sizeof(MY_DP2SETVERTEXSHADERCONST) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                    sc = (const MY_DP2SETVERTEXSHADERCONST *)p;
                    p += sizeof(MY_DP2SETVERTEXSHADERCONST);
                    if (sc->dwCount > ((uint32_t)(cmd_end - p) >> 4)) goto dp2_overrun;
                    payload = sc->dwCount << 4;
                    if (ctx->rec_sb && sc->dwRegister < VS8_MAX_CONSTS && sc->dwCount > 0u) {
                        uint32_t ncpy = sc->dwCount, k;
                        if (sc->dwRegister + ncpy > VS8_MAX_CONSTS) ncpy = VS8_MAX_CONSTS - sc->dwRegister;
                        d3d_memcpy(ctx->rec_sb->vs8_consts[sc->dwRegister], p, ncpy << 4);
                        for (k = 0u; k < ncpy; k++) {
                            uint32_t r = sc->dwRegister + k;
                            ctx->rec_sb->vs8_const_mask[r >> 5] |= (1u << (r & 31u));
                        }
                    }
                    if (ctx->dx9 && ctx->rec_sb && sc->dwCount > 0u) {
                        viogpu_dx9_set_vs_constf(ctx, sc->dwRegister, sc->dwCount, (const float *)p);
                    }
                    p += payload;
                }
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_SETSTREAMSOURCE: {
#ifdef VIOGPU_PROF
            g_prof.op_stream += cnt;
#endif
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETSTREAMSOURCE);
            const MY_DP2SETSTREAMSOURCE *sss = (const MY_DP2SETSTREAMSOURCE *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    uint32_t st = sss[i].dwStream;
                    if (st < VS8_MAX_STREAMS) {
                        ctx->streams[st].vb_hdl = sss[i].dwVBHandle;
                        ctx->streams[st].stride = sss[i].dwStride;
                        ctx->streams[st].is_um  = 0;
                        if (ctx->dx9) {
                            ctx->dx9->stream_offset[st]        = 0u;
                            ctx->dx9->stream_off_nonzero_mask &= (uint16_t)~(1u << st);
                        }
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    uint32_t st = sss[i].dwStream;
                    if (st < VS8_MAX_STREAMS) {
                        ctx->rec_sb->stream_mask      |= (uint16_t)(1u << st);
                        ctx->rec_sb->stream_vb_hdl[st] = sss[i].dwVBHandle;
                        ctx->rec_sb->stream_stride[st] = sss[i].dwStride;
                        if (ctx->dx9) viogpu_dx9_sb_record_stream_off0(ctx, st);
                    }
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETSTREAMSOURCEUM: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETSTREAMSOURCEUM);
            const MY_DP2SETSTREAMSOURCEUM *sum = (const MY_DP2SETSTREAMSOURCEUM *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                uint32_t st = sum[i].dwStream;
                if (st < VS8_MAX_STREAMS) {
                    ctx->streams[st].vb_hdl = 0u;
                    ctx->streams[st].stride = sum[i].dwStride;
                    ctx->streams[st].is_um  = 1;
                    if (ctx->dx9) {
                        ctx->dx9->stream_offset[st]        = 0u;
                        ctx->dx9->stream_off_nonzero_mask &= (uint16_t)~(1u << st);
                    }
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETINDICES: {
#ifdef VIOGPU_PROF
            g_prof.op_ib += cnt;
#endif
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2SETINDICES);
            const MY_DP2SETINDICES *si = (const MY_DP2SETINDICES *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                if (cnt > 0u) {
                    ctx->ib_hdl    = si[cnt - 1u].dwVBHandle;
                    ctx->ib_stride = si[cnt - 1u].dwStride;
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    ctx->rec_sb->has_ib    = 1;
                    ctx->rec_sb->ib_hdl    = si[i].dwVBHandle;
                    ctx->rec_sb->ib_stride = si[i].dwStride;
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_DRAWPRIMITIVE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2DRAWPRIMITIVE);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_draw_primitive(ctx, pd, (const MY_DP2DRAWPRIMITIVE *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_DRAWINDEXEDPRIMITIVE: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2DRAWINDEXEDPRIMITIVE);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_draw_indexed_primitive(ctx, pd, (const MY_DP2DRAWINDEXEDPRIMITIVE *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_CREATEPIXELSHADER: {
            const uint8_t *p = body;
            WORD i;
            for (i = 0; i < cnt; i++) {
                const MY_DP2CREATEPIXELSHADER *cps;
                HRESULT err;
                if ((uint32_t)sizeof(MY_DP2CREATEPIXELSHADER) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                cps = (const MY_DP2CREATEPIXELSHADER *)p;
                p += sizeof(MY_DP2CREATEPIXELSHADER);
                if (cps->dwCodeSize > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                err = dx8_ps_create(ctx, cps->dwHandle, (const uint32_t *)p, cps->dwCodeSize >> 2);
                if (err != D3D_OK) {
                    pd->dwErrorOffset = pd->dwCommandOffset + (DWORD)(cur - cmd_base);
                    hr = err;
                    goto dp2_done;
                }
                p += cps->dwCodeSize;
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_DELETEPIXELSHADER: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2PIXELSHADER);
            const MY_DP2PIXELSHADER *dps = (const MY_DP2PIXELSHADER *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                dx8_ps_delete(ctx, dps[i].dwHandle);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETPIXELSHADER: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2PIXELSHADER);
            const MY_DP2PIXELSHADER *sps = (const MY_DP2PIXELSHADER *)body;
            WORD i;
            DP2_NEED(need);
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                if (cnt > 0u) {
                    DWORD hdl = sps[cnt - 1u].dwHandle;
                    if (ctx->cur_ps_hdl != hdl) {
                        ctx->cur_ps_hdl = hdl;
                        ctx->cur_ps_obj = hdl ? dx8_ps_find(ctx, hdl) : NULL;
                        ctx->dirty |= CTX_DIRTY_PS_PROG | CTX_DIRTY_FFP_FS;
                    }
                }
            } else if (ctx->rec_sb) {
                for (i = 0; i < cnt; i++) {
                    ctx->rec_sb->has_ps = 1;
                    ctx->rec_sb->ps_hdl = sps[i].dwHandle;
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_SETPIXELSHADERCONST: {
            const uint8_t *p = body;
            WORD i;
            if (__builtin_expect(!ctx->rec_sb && !ctx->rec_sb_failed, 1)) {
                for (i = 0; i < cnt; i++) {
                    const MY_DP2SETPIXELSHADERCONST *sc;
                    uint32_t payload;
                    if ((uint32_t)sizeof(MY_DP2SETPIXELSHADERCONST) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                    sc = (const MY_DP2SETPIXELSHADERCONST *)p;
                    p += sizeof(MY_DP2SETPIXELSHADERCONST);
                    if (sc->dwCount > ((uint32_t)(cmd_end - p) >> 4)) goto dp2_overrun;
                    payload = sc->dwCount << 4;
                    if (sc->dwCount > 0u) {
                        if (sc->dwRegister < 8u) {
                            uint32_t ncpy = sc->dwCount;
                            uint32_t diff_i;
                            if (sc->dwRegister + ncpy > 8u) ncpy = 8u - sc->dwRegister;
                            diff_i = (ncpy == 1u)
                                     ? (d3d_memeq4_dw(ctx->ps8_consts[sc->dwRegister], p) ? 1u : 0u)
                                     : d3d_memdiff_vec4(ctx->ps8_consts[sc->dwRegister], p, ncpy);
                            if (diff_i < ncpy) {
                                uint32_t dst_r = sc->dwRegister + diff_i;
                                uint32_t rem_b = (ncpy - diff_i) << 4;
                                const uint8_t *src_p = p + (diff_i << 4);
                                if (rem_b == 16u) d3d_copy16(ctx->ps8_consts[dst_r], src_p);
                                else              d3d_memcpy(ctx->ps8_consts[dst_r], src_p, rem_b);
                                ctx->ps8_consts_dirty = 1;
                                if (ctx->dx9) {
                                    if (rem_b == 16u) d3d_copy16(ctx->dx9->ps_constf[dst_r], src_p);
                                    else              d3d_memcpy(ctx->dx9->ps_constf[dst_r], src_p, rem_b);
                                    ctx->dx9->ps_constf_dirty = 1u;
                                    if (dst_r < (uint32_t)ctx->dx9->ps_constf_dirty_min) {
                                        ctx->dx9->ps_constf_dirty_min = (uint16_t)dst_r;
                                    }
                                }
                                ctx->dirty |= CTX_DIRTY_PS_PROG_CONST;
                            }
                        }
                        if (ctx->dx9 && sc->dwRegister + sc->dwCount > 8u && sc->dwRegister < DX9_MAX_PS_CONSTF) {
                            uint32_t hi_reg = (sc->dwRegister > 8u) ? sc->dwRegister : 8u;
                            uint32_t hi_end = sc->dwRegister + sc->dwCount;
                            uint32_t hi_cnt, diff_i;
                            const uint8_t *hi_p;
                            if (hi_end > DX9_MAX_PS_CONSTF) hi_end = DX9_MAX_PS_CONSTF;
                            hi_cnt = hi_end - hi_reg;
                            hi_p   = p + ((hi_reg - sc->dwRegister) << 4);
                            diff_i = (hi_cnt == 1u)
                                     ? (d3d_memeq4_dw(ctx->dx9->ps_constf[hi_reg], hi_p) ? 1u : 0u)
                                     : d3d_memdiff_vec4(ctx->dx9->ps_constf[hi_reg], hi_p, hi_cnt);
                            if (diff_i < hi_cnt) {
                                uint32_t dst_r = hi_reg + diff_i;
                                uint32_t rem_b = (hi_cnt - diff_i) << 4;
                                const uint8_t *src_p = hi_p + (diff_i << 4);
                                if (rem_b == 16u) d3d_copy16(ctx->dx9->ps_constf[dst_r], src_p);
                                else              d3d_memcpy(ctx->dx9->ps_constf[dst_r], src_p, rem_b);
                                ctx->dx9->ps_constf_dirty = 1u;
                                if (dst_r < (uint32_t)ctx->dx9->ps_constf_dirty_min) {
                                    ctx->dx9->ps_constf_dirty_min = (uint16_t)dst_r;
                                }
                                if (ctx->cur_ps_obj && ctx->cur_ps_obj->is_sm2) {
                                    ctx->dirty |= CTX_DIRTY_PS_PROG_CONST;
                                }
                            }
                        }
                    }
                    p += payload;
                }
            } else {
                for (i = 0; i < cnt; i++) {
                    const MY_DP2SETPIXELSHADERCONST *sc;
                    uint32_t payload;
                    if ((uint32_t)sizeof(MY_DP2SETPIXELSHADERCONST) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                    sc = (const MY_DP2SETPIXELSHADERCONST *)p;
                    p += sizeof(MY_DP2SETPIXELSHADERCONST);
                    if (sc->dwCount > ((uint32_t)(cmd_end - p) >> 4)) goto dp2_overrun;
                    payload = sc->dwCount << 4;
                    if (ctx->rec_sb && sc->dwRegister < 8u && sc->dwCount > 0u) {
                        uint32_t ncpy = sc->dwCount, k;
                        if (sc->dwRegister + ncpy > 8u) ncpy = 8u - sc->dwRegister;
                        d3d_memcpy(ctx->rec_sb->ps8_consts[sc->dwRegister], p, ncpy << 4);
                        for (k = 0u; k < ncpy; k++) {
                            ctx->rec_sb->ps8_const_mask |= (uint8_t)(1u << (sc->dwRegister + k));
                        }
                    }
                    if (ctx->dx9 && ctx->rec_sb && sc->dwCount > 0u) {
                        viogpu_dx9_set_ps_constf(ctx, sc->dwRegister, sc->dwCount, (const float *)p);
                    }
                    p += payload;
                }
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_CLIPPEDTRIANGLEFAN: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2CLIPPEDTRIANGLEFAN);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_clipped_trifan(ctx, pd, (const MY_DP2CLIPPEDTRIANGLEFAN *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_DRAWPRIMITIVE2: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2DRAWPRIMITIVE2);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_draw_primitive2(ctx, pd, (const MY_DP2DRAWPRIMITIVE2 *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_DRAWINDEXEDPRIMITIVE2: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2DRAWINDEXEDPRIMITIVE2);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_draw_indexed_primitive2(ctx, pd, (const MY_DP2DRAWINDEXEDPRIMITIVE2 *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_DRAWRECTPATCH: {
            const uint8_t *p = body;
            WORD i;
            for (i = 0; i < cnt; i++) {
                const MY_DP2DRAWRECTPATCH *rp;
                uint32_t extra = 0u;
                if ((uint32_t)sizeof(MY_DP2DRAWRECTPATCH) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                rp = (const MY_DP2DRAWRECTPATCH *)p;
                p += sizeof(MY_DP2DRAWRECTPATCH);
                if (rp->Flags & MY_RTPATCHFLAG_HASSEGS) extra += 4u * (uint32_t)sizeof(float);
                if (rp->Flags & MY_RTPATCHFLAG_HASINFO) extra += (uint32_t)sizeof(MY_D3DRECTPATCH_INFO);
                if (extra > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                p += extra;
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_DRAWTRIPATCH: {
            const uint8_t *p = body;
            WORD i;
            for (i = 0; i < cnt; i++) {
                const MY_DP2DRAWTRIPATCH *tp;
                uint32_t extra = 0u;
                if ((uint32_t)sizeof(MY_DP2DRAWTRIPATCH) > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                tp = (const MY_DP2DRAWTRIPATCH *)p;
                p += sizeof(MY_DP2DRAWTRIPATCH);
                if (tp->Flags & MY_RTPATCHFLAG_HASSEGS) extra += 3u * (uint32_t)sizeof(float);
                if (tp->Flags & MY_RTPATCHFLAG_HASINFO) extra += (uint32_t)sizeof(MY_D3DTRIPATCH_INFO);
                if (extra > (uint32_t)(cmd_end - p)) goto dp2_overrun;
                p += extra;
            }
            cur = p;
            break;
        }

        case MY_D3DDP2OP_VOLUMEBLT: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2VOLUMEBLT);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_volume_blt(ctx, (const MY_DP2VOLUMEBLT *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_BUFFERBLT: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2BUFFERBLT);
            const MY_DP2BUFFERBLT *bb = (const MY_DP2BUFFERBLT *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                d3d_surf_t *dst = find_surf_by_handle(ctx->dd_lcl, bb[i].dwDDDestSurface);
                d3d_surf_t *src = find_surf_by_handle(ctx->dd_lcl, bb[i].dwDDSrcSurface);
                if (dst && src && dst->fp_vidmem && src->fp_vidmem && bb[i].rSrc.Size > 0u) {
                    uint32_t dst_sz = dst->linear_size ? dst->linear_size : (dst->pitch ? dst->pitch : dst->width);
                    uint32_t src_sz = src->linear_size ? src->linear_size : (src->pitch ? src->pitch : src->width);
                    uint32_t csz    = bb[i].rSrc.Size;
                    if ((uint64_t)bb[i].dwOffset + (uint64_t)csz <= (uint64_t)dst_sz &&
                        (uint64_t)bb[i].rSrc.Offset + (uint64_t)csz <= (uint64_t)src_sz) {
                        d3d_memmove((uint8_t *)(uintptr_t)dst->fp_vidmem + bb[i].dwOffset,
                                    (const uint8_t *)(uintptr_t)src->fp_vidmem + bb[i].rSrc.Offset,
                                    csz);
                        vb_bump_gen_by_fp(ctx->pid, dst->fp_vidmem, bb[i].dwOffset, bb[i].dwOffset + csz);
                        if ((vbs.vb_fp != 0u && dst->fp_vidmem == vbs.vb_fp) ||
                            (vbs.is_static && pd->lpDDVertex && pd->lpDDVertex->lpGbl &&
                             dst->fp_vidmem == (uint32_t)pd->lpDDVertex->lpGbl->fpVidMem)) {
                            vbs.is_static = 0;
                            vbs.vb_res_id = ctx->vb_res_id[ctx->vb_buf_idx];
                            vbs.uploaded  = 0;
                            vbs.track_gen = 0u;
                        }
                    }
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_MULTIPLYTRANSFORM: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2MULTIPLYTRANSFORM);
            DP2_NEED(need);
            if (cnt > 0u) {
                dx8_exec_multiply_transform(ctx, (const MY_DP2MULTIPLYTRANSFORM *)body, cnt);
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_ADDDIRTYRECT: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2ADDDIRTYRECT);
            const MY_DP2ADDDIRTYRECT *dr = (const MY_DP2ADDDIRTYRECT *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                d3d_surf_t *s = find_surf_by_handle(ctx->dd_lcl, dr[i].dwSurface);
                if (s) {
                    int was_dirty = s->tex_dirty;
                    s->tex_dirty = 1;
                    s->gpu_dirty = 0u;
                    if (!s->is_cubemap && s->mip_level == 0u && s->width > 0u && s->height > 0u) {
                        int32_t rx0 = (int32_t)dr[i].rDirtyArea.left;
                        int32_t ry0 = (int32_t)dr[i].rDirtyArea.top;
                        int32_t rx1 = (int32_t)dr[i].rDirtyArea.right;
                        int32_t ry1 = (int32_t)dr[i].rDirtyArea.bottom;
                        uint32_t sd = s->depth ? (uint32_t)s->depth : 1u;
                        if (rx0 < 0) rx0 = 0;
                        if (ry0 < 0) ry0 = 0;
                        if (rx1 > (int32_t)s->width) rx1 = (int32_t)s->width;
                        if (ry1 > (int32_t)s->height) ry1 = (int32_t)s->height;
                        if (rx1 > rx0 && ry1 > ry0) {
                            if (!was_dirty) {
                                s->dirty_has_rect = 1u;
                                s->dirty_x0 = (uint16_t)rx0; s->dirty_y0 = (uint16_t)ry0;
                                s->dirty_x1 = (uint16_t)rx1; s->dirty_y1 = (uint16_t)ry1;
                                s->dirty_z0 = 0u;            s->dirty_z1 = (uint16_t)sd;
                            } else if (s->dirty_has_rect) {
                                if ((uint16_t)rx0 < s->dirty_x0) s->dirty_x0 = (uint16_t)rx0;
                                if ((uint16_t)ry0 < s->dirty_y0) s->dirty_y0 = (uint16_t)ry0;
                                if ((uint16_t)rx1 > s->dirty_x1) s->dirty_x1 = (uint16_t)rx1;
                                if ((uint16_t)ry1 > s->dirty_y1) s->dirty_y1 = (uint16_t)ry1;
                            }
                        } else {
                            s->dirty_has_rect = 0u;
                        }
                    } else {
                        s->dirty_has_rect = 0u;
                    }
                    if (s->mip_level > 0u && s->mip_root && s->mip_root->used) {
                        s->mip_root->tex_dirty      = 1;
                        s->mip_root->dirty_has_rect = 0u;
                        s->mip_root->gpu_dirty      = 0u;
                    }
                    if (s->is_cubemap) {
                        s->cube_dirty_mask = 0x3Fu;
                        s->cube_gpu_dirty  = 0u;
                    } else if (s->cube_root && s->cube_root->used) {
                        if (s->cube_face < 6u) {
                            s->cube_root->cube_dirty_mask |= (uint8_t)(1u << s->cube_face);
                            s->cube_root->cube_gpu_dirty  &= (uint8_t)~(1u << s->cube_face);
                        } else {
                            s->cube_root->cube_dirty_mask = 0x3Fu;
                            s->cube_root->cube_gpu_dirty  = 0u;
                        }
                        s->cube_root->tex_dirty      = 1;
                        s->cube_root->dirty_has_rect = 0u;
                    }
                    if (ctx->rt_surf == s) {
                        ctx->rt_needs_upload = 1;
                    }
                    if (ctx->dx9 && (ctx->dx9->mrt_bound_mask & 0x0Eu)) {
                        uint32_t mi;
                        for (mi = 1u; mi < DX9_MAX_MRTS; mi++) {
                            d3d_surf_t *ms = ctx->dx9->mrt_surf[mi];
                            if ((ctx->dx9->mrt_bound_mask & (1u << mi)) && ms &&
                                (ms == s || ms->cube_root == s || ms->mip_root == s)) {
                                ctx->dx9->mrt_needs_upload_mask |= (uint8_t)(1u << mi);
                            }
                        }
                    }
                    bump_tex_mod_gen();
                    ctx->dirty |= CTX_DIRTY_TEX;
                }
            }
            cur = body + need;
            break;
        }

        case MY_D3DDP2OP_ADDDIRTYBOX: {
            uint32_t need = (uint32_t)cnt * (uint32_t)sizeof(MY_DP2ADDDIRTYBOX);
            const MY_DP2ADDDIRTYBOX *db = (const MY_DP2ADDDIRTYBOX *)body;
            WORD i;
            DP2_NEED(need);
            for (i = 0; i < cnt; i++) {
                d3d_surf_t *s = find_surf_by_handle(ctx->dd_lcl, db[i].dwSurface);
                if (s) {
                    int was_dirty = s->tex_dirty;
                    s->tex_dirty = 1;
                    if (s->mip_level == 0u && s->width > 0u && s->height > 0u) {
                        uint32_t bx0 = db[i].DirtyBox.Left,   by0 = db[i].DirtyBox.Top,    bz0 = db[i].DirtyBox.Front;
                        uint32_t bx1 = db[i].DirtyBox.Right,  by1 = db[i].DirtyBox.Bottom, bz1 = db[i].DirtyBox.Back;
                        uint32_t sd = s->depth ? (uint32_t)s->depth : 1u;
                        if (bx1 > s->width)  bx1 = s->width;
                        if (by1 > s->height) by1 = s->height;
                        if (bz1 > sd)        bz1 = sd;
                        if (bx1 > bx0 && by1 > by0 && bz1 > bz0) {
                            if (!was_dirty) {
                                s->dirty_has_rect = 1u;
                                s->dirty_x0 = (uint16_t)bx0; s->dirty_y0 = (uint16_t)by0;
                                s->dirty_x1 = (uint16_t)bx1; s->dirty_y1 = (uint16_t)by1;
                                s->dirty_z0 = (uint16_t)bz0; s->dirty_z1 = (uint16_t)bz1;
                            } else if (s->dirty_has_rect) {
                                if ((uint16_t)bx0 < s->dirty_x0) s->dirty_x0 = (uint16_t)bx0;
                                if ((uint16_t)by0 < s->dirty_y0) s->dirty_y0 = (uint16_t)by0;
                                if ((uint16_t)bx1 > s->dirty_x1) s->dirty_x1 = (uint16_t)bx1;
                                if ((uint16_t)by1 > s->dirty_y1) s->dirty_y1 = (uint16_t)by1;
                                if ((uint16_t)bz0 < s->dirty_z0) s->dirty_z0 = (uint16_t)bz0;
                                if ((uint16_t)bz1 > s->dirty_z1) s->dirty_z1 = (uint16_t)bz1;
                            }
                        } else {
                            s->dirty_has_rect = 0u;
                        }
                    } else {
                        s->dirty_has_rect = 0u;
                    }
                    if (s->mip_level > 0u && s->mip_root && s->mip_root->used) {
                        s->mip_root->tex_dirty      = 1;
                        s->mip_root->dirty_has_rect = 0u;
                    }
                    bump_tex_mod_gen();
                    ctx->dirty |= CTX_DIRTY_TEX;
                }
            }
            cur = body + need;
            break;
        }

        default: {
            if (cmd->bCommand >= MY_D3DDP2OP_CREATEVERTEXSHADERDECL &&
                cmd->bCommand <= MY_D3DDP2OP_SURFACEBLT) {
                uint32_t consumed = 0u;
                HRESULT err = viogpu_dx9_exec_dp2_op(ctx, pd, cmd->bCommand, cnt,
                                                     body, (uint32_t)(cmd_end - body), &consumed);
                if (err == D3D_OK) {
                    cur = body + consumed;
                    break;
                }
                if (err != (HRESULT)D3DERR_COMMAND_UNPARSED) {
                    pd->dwErrorOffset = pd->dwCommandOffset + (DWORD)(cur - cmd_base);
                    hr = err;
                    goto dp2_done;
                }
            }
            {
                PFN_D3DPARSEUNKNOWNCOMMAND pfn = parse_tbl_get(ctx->pid);
                d3d_dbg_event("UNK_DP2_OP", (uint32_t)cmd->bCommand, (uint32_t)cnt, (uint32_t)(cur - cmd_base));
                if (pfn) {
                    LPVOID next_cmd = NULL;
                    hr = pfn((LPVOID)cmd, &next_cmd);
                    if (hr == D3D_OK && next_cmd &&
                        (const uint8_t *)next_cmd > cur &&
                        (const uint8_t *)next_cmd <= cmd_end) {
                        cur = (const uint8_t *)next_cmd;
                        break;
                    }
                }
                pd->dwErrorOffset = pd->dwCommandOffset + (DWORD)(cur - cmd_base);
                hr = D3DERR_COMMAND_UNPARSED;
                cur = cmd_end;
                break;
            }
        }
        }
    }

dp2_done:
    if (hr == D3D_OK && ctx->dx9) {
        pd->dwErrorOffset = (ctx->dx9->pending_resp_count > 0u)
                            ? viogpu_dx9_flush_query_responses(ctx, pd) : 0u;
    }
#ifdef VIOGPU_PROF
    g_prof.dp2_cyc += prof_rdtsc() - pdp2_0;
#endif
    pd->ddrval = hr;
    return DDHAL_DRIVER_HANDLED;

dp2_overrun:
    d3d_dbg_event("DP2_OVERRUN", (uint32_t)(cur - cmd_base), (uint32_t)(cmd_end - cur), 0u);
    pd->dwErrorOffset = pd->dwCommandOffset + (DWORD)(cur - cmd_base);
    pd->ddrval = DDERR_INVALIDPARAMS;
    return DDHAL_DRIVER_HANDLED;
}
#undef DP2_NEED

/* ============================================================================
 * DirectDraw Miscellaneous & Miscellaneous2 Callbacks (CreateSurfaceEx!)
 * ============================================================================ */
static DWORD WINAPI GetAvailDriverMemory32(LPDDHAL_GETAVAILDRIVERMEMORYDATA pd) {
    /* Let DDRAW.DLL compute exact live total & free bytes from our 96 MB VIDMEM heap! */
    (void)pd;
    return DDHAL_DRIVER_NOTHANDLED;
}

static DWORD WINAPI CreateSurfaceEx32(LPDDHAL_CREATESURFACEEXDATA pd) {
    viogpu_dd_ensure_pid_fresh();
    if (pd->lpDDSLcl) {
        register_surface_tree(pd->lpDDLcl, pd->lpDDSLcl, 0);
    }
    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI GetDriverState32(LPDDHAL_GETDRIVERSTATEDATA pd) {
    /* D3DDEVINFOID_VCACHE (4): returning S_FALSE informs D3D8.DLL & apps (e.g. Chessmaster 9000)
     * that vertex-cache query info is not populated without raising an unexpected E_FAIL. */
    if (pd->dwFlags == 4u) {
        pd->ddRVal = S_FALSE;
        return DDHAL_DRIVER_HANDLED;
    }
    pd->ddRVal = DDERR_UNSUPPORTED;
    return DDHAL_DRIVER_HANDLED;
}

static DWORD WINAPI DestroyDDLocal32(LPDDHAL_DESTROYDDLOCALDATA pd) {
    DWORD cur_pid = GetCurrentProcessId();
    DWORD target_pid = (pd->pDDLcl && pd->pDDLcl->dwProcessId) ? pd->pDDLcl->dwProcessId : cur_pid;
    int i, hi, start = 0;
    int still_has_ctx = 0, still_has_surf = 0, still_has_vb = 0;

    if (target_pid != cur_pid) {
        /* [P0-12] Called from DDHELP.EXE for crashed/exited PID: reap shared descriptors safely! */
        reap_dead_pid_shared(target_pid, pd->pDDLcl);
        for (i = 0; i < MAX_D3D_CTXS; i++) {
            if (g_ctx_pids[i] == (LONG)target_pid) { still_has_ctx = 1; break; }
        }
        surf_lock();
        hi = g_surf_hi;
        for (i = 0; i < hi; i++) {
            if (g_surfs[i].used && g_surfs[i].pid == target_pid) { still_has_surf = 1; break; }
        }
        hi = g_vb_hi;
        for (i = 0; i < hi; i++) {
            if (g_vb_tracks[i].used && g_vb_tracks[i].pid == target_pid) { still_has_vb = 1; break; }
        }
        if (!still_has_ctx && !still_has_surf) {
            parse_tbl_clear_pid_locked(target_pid);
        }
        surf_unlock();
        if (!still_has_ctx && !still_has_surf && !still_has_vb) {
            viogpu_dd_purge_exebuf_pid(target_pid);
        }
        if (!still_has_ctx && !still_has_surf) {
            viogpu_dd_release_pid_vxd(target_pid, 0);
        }
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    for (i = 0; i < MAX_D3D_CTXS; i++) {
        if (g_ctx_pids[i] == (LONG)cur_pid && g_ctxs[i] &&
            (!pd->pDDLcl || g_ctx_ddlcls[i] == pd->pDDLcl)) {
            destroy_ctx_slot(i);
        }
    }

    for (;;) {
        surf_gpu_trash_t trash[16];
        int nt = 0;
        surf_lock();
        hi = g_surf_hi;
        for (i = start; i < hi && nt < 16; i++) {
            if (g_surfs[i].used && g_surfs[i].pid == cur_pid &&
                (!pd->pDDLcl || g_surfs[i].dd_lcl == pd->pDDLcl)) {
                surf_detach_from_ctxs(&g_surfs[i]);
                surf_evict_slot_locked(i, &trash[nt++]);
            }
        }
        start = i;
        surf_unlock();
        for (i = 0; i < nt; i++) surf_release_gpu_trash(&trash[i]);
        if (start >= hi) break;
    }

    for (i = 0; i < MAX_D3D_CTXS; i++) {
        if (g_ctx_pids[i] == (LONG)cur_pid && g_ctxs[i]) { still_has_ctx = 1; break; }
    }

    surf_lock();
    hi = g_vb_hi;
    for (i = 0; i < hi; i++) {
        if (g_vb_tracks[i].used && g_vb_tracks[i].pid == cur_pid) {
            if (!pd->pDDLcl || g_vb_tracks[i].dd_lcl == pd->pDDLcl) {
                vb_evict_slot_locked(i);
            } else {
                still_has_vb = 1;
            }
        }
    }
    hi = g_surf_hi;
    for (i = 0; i < hi; i++) {
        if (g_surfs[i].used && g_surfs[i].pid == cur_pid) { still_has_surf = 1; break; }
    }
    if (!still_has_ctx && !still_has_surf) {
        parse_tbl_clear_pid_locked(cur_pid);
    }
    surf_unlock();

    if (!still_has_ctx && !still_has_surf && !still_has_vb) {
        viogpu_dd_purge_exebuf_pid(cur_pid);
    }
    if (!still_has_ctx && !still_has_surf) {
        viogpu_dd_release_pid_vxd(cur_pid, 1);
    }

    pd->ddRVal = DD_OK;
    return DDHAL_DRIVER_HANDLED;
}

/* ============================================================================
 * GetDriverInfo2 (DX8.0/8.1 DDI Caps, Format Table & DXVERSION Handshake)
 * ============================================================================ */
typedef struct {
    DWORD fmt;
    DWORD ops;
} dx8_fmt_entry_t;

static const dx8_fmt_entry_t g_dx8_formats[] = {
    { MY_D3DFMT_X8R8G8B8,    MY_D3DFORMAT_OP_DISPLAYMODE | MY_D3DFORMAT_OP_3DACCELERATION |
                             MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE |
                             MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET | MY_D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET },
    { MY_D3DFMT_A8R8G8B8,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE |
                             MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET |
                             MY_D3DFORMAT_OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET },
    { MY_D3DFMT_R5G6B5,      MY_D3DFORMAT_OP_DISPLAYMODE | MY_D3DFORMAT_OP_3DACCELERATION |
                             MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE |
                             MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET | MY_D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET },
    { MY_D3DFMT_X1R5G5B5,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE |
                             MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET },
    { MY_D3DFMT_A1R5G5B5,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A4R4G4B4,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_X4R4G4B4,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_R8G8B8,      MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_R3G3B2,      MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A8R3G3B2,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A2B10G10R10, MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_G16R16,      MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A8,          MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_P8,          MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A8P8,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_L8,          MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A8L8,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_A4L4,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_V8U8,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_L6V5U5,      MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_X8L8V8U8,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_Q8W8V8U8,    MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_V16U16,      MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_W11V11U10,   MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_A2W10V10U10, MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE | MY_D3DFORMAT_OP_BUMPMAP },
    { MY_D3DFMT_DXT1,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_DXT2,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_DXT3,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_DXT4,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_DXT5,        MY_D3DFORMAT_OP_TEXTURE | MY_D3DFORMAT_OP_CUBETEXTURE | MY_D3DFORMAT_OP_VOLUMETEXTURE },
    { MY_D3DFMT_D16,         MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH },
    { MY_D3DFMT_D15S1,       MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH },
    { MY_D3DFMT_D24X8,       MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH },
    { MY_D3DFMT_D24S8,       MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH },
    { MY_D3DFMT_D24X4S4,     MY_D3DFORMAT_OP_ZSTENCIL | MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH },
};

static void fill_d3dcaps8(MY_D3DCAPS8 *c) {
    d3d_zero(c, sizeof(*c));
    c->DeviceType            = 0u;
    c->AdapterOrdinal        = 0u;
    c->Caps                  = MY_D3DCAPS_READ_SCANLINE;
    /* Microsoft's D3D8.DLL ignores driver PresentationIntervals and derives it from
     * driver Caps2: DDCAPS2_FLIPNOVSYNC (0x00400000) -> D3DPRESENT_INTERVAL_IMMEDIATE,
     * while masking DDCAPS2_FLIPNOVSYNC out of the app-visible D3DCAPS8.Caps2. */
    c->Caps2                 = MY_D3DCAPS2_FULLSCREENGAMMA | MY_D3DCAPS2_CANRENDERWINDOWED |
                               MY_D3DCAPS2_DYNAMICTEXTURES | MY_DDCAPS2_FLIPNOVSYNC;
    c->Caps3                 = MY_D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD;
    c->PresentationIntervals = MY_D3DPRESENT_INTERVAL_ONE | MY_D3DPRESENT_INTERVAL_IMMEDIATE;
    c->CursorCaps            = MY_D3DCURSORCAPS_COLOR;
    c->DevCaps               = D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                               D3DDEVCAPS_TLVERTEXSYSTEMMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                               D3DDEVCAPS_TEXTURESYSTEMMEMORY | D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                               D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_CANRENDERAFTERFLIP |
                               D3DDEVCAPS_DRAWPRIMITIVES2 | D3DDEVCAPS_DRAWPRIMITIVES2EX |
                               D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_HWRASTERIZATION |
                               MY_D3DDEVCAPS_PUREDEVICE |
                               MY_D3DDEVCAPS_HWVERTEXBUFFER | MY_D3DDEVCAPS_HWINDEXBUFFER |
                               MY_D3DDEVCAPS_SUBVOLUMELOCK;
    c->PrimitiveMiscCaps     = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE |
                               D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW |
                               MY_D3DPMISCCAPS_COLORWRITEENABLE | MY_D3DPMISCCAPS_BLENDOP |
                               MY_D3DPMISCCAPS_TSSARGTEMP;
    c->RasterCaps            = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST |
                               D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE |
                               D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ZBIAS |
                               D3DPRASTERCAPS_FOGRANGE | D3DPRASTERCAPS_WFOG |
                               D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_ANISOTROPY |
                               MY_D3DPRASTERCAPS_COLORPERSPECTIVE;
    c->ZCmpCaps              = 0xFFu;
    c->SrcBlendCaps          = 0x1FFFu;
    c->DestBlendCaps         = 0x07FFu; /* ZERO..SRCALPHASAT (BOTHSRCALPHA/BOTHINVSRCALPHA are src-only) */
    c->AlphaCmpCaps          = 0xFFu;
    c->ShadeCaps             = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                               D3DPSHADECAPS_ALPHAGOURAUDBLEND | D3DPSHADECAPS_FOGGOURAUD;
    c->TextureCaps           = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_POW2 |
                               D3DPTEXTURECAPS_NONPOW2CONDITIONAL | D3DPTEXTURECAPS_ALPHA |
                               D3DPTEXTURECAPS_ALPHAPALETTE | D3DPTEXTURECAPS_PROJECTED |
                               D3DPTEXTURECAPS_CUBEMAP | MY_D3DPTEXTURECAPS_VOLUMEMAP |
                               MY_D3DPTEXTURECAPS_MIPMAP | MY_D3DPTEXTURECAPS_MIPVOLUMEMAP |
                               MY_D3DPTEXTURECAPS_MIPCUBEMAP | MY_D3DPTEXTURECAPS_CUBEMAP_POW2 |
                               MY_D3DPTEXTURECAPS_VOLUMEMAP_POW2 |
                               D3DPTEXTURECAPS_TEXREPEATNOTSCALEDBYSIZE;
    c->TextureFilterCaps     = MY_D3DPTFILTERCAPS_MINFPOINT | MY_D3DPTFILTERCAPS_MINFLINEAR |
                               MY_D3DPTFILTERCAPS_MINFANISOTROPIC |
                               MY_D3DPTFILTERCAPS_MIPFPOINT | MY_D3DPTFILTERCAPS_MIPFLINEAR |
                               MY_D3DPTFILTERCAPS_MAGFPOINT | MY_D3DPTFILTERCAPS_MAGFLINEAR |
                               MY_D3DPTFILTERCAPS_MAGFANISOTROPIC;
    c->CubeTextureFilterCaps = MY_D3DPTFILTERCAPS_MINFPOINT | MY_D3DPTFILTERCAPS_MINFLINEAR |
                               MY_D3DPTFILTERCAPS_MIPFPOINT | MY_D3DPTFILTERCAPS_MIPFLINEAR |
                               MY_D3DPTFILTERCAPS_MAGFPOINT | MY_D3DPTFILTERCAPS_MAGFLINEAR;
    c->VolumeTextureFilterCaps  = c->CubeTextureFilterCaps;
    c->TextureAddressCaps       = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
                                  D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                                  D3DPTADDRESSCAPS_INDEPENDENTUV | MY_D3DPTADDRESSCAPS_MIRRORONCE;
    c->VolumeTextureAddressCaps = c->TextureAddressCaps;
    c->LineCaps              = MY_D3DLINECAPS_TEXTURE | MY_D3DLINECAPS_ZTEST |
                               MY_D3DLINECAPS_BLEND | MY_D3DLINECAPS_ALPHACMP |
                               MY_D3DLINECAPS_FOG;
    c->MaxTextureWidth       = 2048u;
    c->MaxTextureHeight      = 2048u;
    c->MaxVolumeExtent       = 512u;
    c->MaxTextureRepeat      = 2048u;
    c->MaxTextureAspectRatio = 2048u;
    c->MaxAnisotropy         = 16u;
    c->MaxVertexW            = 1.0e10f;
    c->GuardBandLeft         = -32768.0f;
    c->GuardBandTop          = -32768.0f;
    c->GuardBandRight        =  32767.0f;
    c->GuardBandBottom       =  32767.0f;
    c->ExtentsAdjust         = 0.0f;
    c->StencilCaps           = 0xFFu;
    c->FVFCaps               = 8u | MY_D3DFVFCAPS_DONOTSTRIPELEMENTS | MY_D3DFVFCAPS_PSIZE;
    c->TextureOpCaps         = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 |
                               D3DTEXOPCAPS_SELECTARG2 | D3DTEXOPCAPS_MODULATE |
                               D3DTEXOPCAPS_MODULATE2X | D3DTEXOPCAPS_MODULATE4X |
                               D3DTEXOPCAPS_ADD | D3DTEXOPCAPS_ADDSIGNED |
                               D3DTEXOPCAPS_ADDSIGNED2X | D3DTEXOPCAPS_SUBTRACT |
                               D3DTEXOPCAPS_ADDSMOOTH |
                               D3DTEXOPCAPS_BLENDDIFFUSEALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHA |
                               D3DTEXOPCAPS_BLENDFACTORALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHAPM |
                               D3DTEXOPCAPS_BLENDCURRENTALPHA |
                               D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR | D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA |
                               D3DTEXOPCAPS_MODULATEINVALPHA_ADDCOLOR | D3DTEXOPCAPS_MODULATEINVCOLOR_ADDALPHA |
                               D3DTEXOPCAPS_BUMPENVMAP | D3DTEXOPCAPS_BUMPENVMAPLUMINANCE |
                               D3DTEXOPCAPS_DOTPRODUCT3 |
                               MY_D3DPTEXOPCAPS_MULTIPLYADD | MY_D3DPTEXOPCAPS_LERP;
    c->MaxTextureBlendStages   = MAX_TEX_STAGES;
    c->MaxSimultaneousTextures = MAX_TEX_STAGES;
    c->VertexProcessingCaps    = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 |
                                 MY_D3DVTXPCAPS_VERTEXFOG |
                                 D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_POSITIONALLIGHTS |
                                 D3DVTXPCAPS_LOCALVIEWER | MY_D3DVTXPCAPS_TWEENING;
    c->MaxActiveLights         = MAX_LIGHTS;
    c->MaxUserClipPlanes       = 6u;
    c->MaxVertexBlendMatrices  = 4u;
    c->MaxVertexBlendMatrixIndex = MAX_WORLD_MATS - 1u;
    c->MaxPointSize            = 64.0f;
    c->MaxPrimitiveCount       = 0x000FFFFFu;
    c->MaxVertexIndex          = 0x00FFFFFFu;
    c->MaxStreams              = VS8_MAX_STREAMS;
    c->MaxStreamStride         = 4096u;
    c->VertexShaderVersion     = MY_D3DVS_VERSION(1u, 1u);
    c->MaxVertexShaderConst    = VS8_MAX_CONSTS;
    c->PixelShaderVersion      = MY_D3DPS_VERSION(1u, 4u);
    c->MaxPixelShaderValue     = 8.0f;
}

static __attribute__((noinline)) DWORD handle_get_driver_info2(LPDDHAL_GETDRIVERINFODATA pd) {
    const MY_DD_GETDRIVERINFO2DATA *pgdi2 = (const MY_DD_GETDRIVERINFO2DATA *)pd->lpvData;
    DWORD nfmt = (DWORD)(sizeof(g_dx8_formats) / sizeof(g_dx8_formats[0]));
    DWORD exp;

    /* Per WDK DD_GETDRIVERINFO2DATA spec: outer pd->dwExpectedSize is undefined/unused
     * for GUID_GetDriverInfo2; ONLY pgdi2->dwExpectedSize is valid! */
    if (!pgdi2 || pgdi2->dwMagic != MY_D3DGDI2_MAGIC) {
        pd->ddRVal = DDERR_CURRENTLYNOTAVAIL;
        return DDHAL_DRIVER_HANDLED;
    }

    {
        DWORD ret9 = 0u;
        if (viogpu_dx9_handle_gdi2(pd, pgdi2, &ret9)) {
            return ret9;
        }
    }

    exp = pgdi2->dwExpectedSize ? pgdi2->dwExpectedSize : pd->dwExpectedSize;

    switch (pgdi2->dwType) {
    case MY_D3DGDI2_TYPE_DXVERSION: {
        DWORD ver, pid = GetCurrentProcessId();
        if (exp < (DWORD)sizeof(MY_DD_DXVERSION)) {
            pd->dwActualSize = (DWORD)sizeof(MY_DD_DXVERSION);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        ver = ((const MY_DD_DXVERSION *)pd->lpvData)->dwDXVersion;
        dxver_tbl_set(pid, ver);
        if (ver < 0x0900u) viogpu_dx9_note_non_dx9_gdi2(pid);
        pd->dwActualSize = (DWORD)sizeof(MY_DD_DXVERSION);
        pd->ddRVal       = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    case MY_D3DGDI2_TYPE_GETD3DCAPS8: {
        MY_D3DCAPS8 caps8;
        DWORD cpy = (exp < (DWORD)sizeof(caps8)) ? exp : (DWORD)sizeof(caps8);
        DWORD pid = GetCurrentProcessId();
        /* [DX8 P1-7] Latch DX8 version if runtime queried CAPS8 before DXVERSION */
        if (dxver_tbl_get(pid) < 0x0800u) dxver_tbl_set(pid, 0x0800u);
        viogpu_dx9_note_non_dx9_gdi2(pid);
        fill_d3dcaps8(&caps8);
        if (cpy > 0u) d3d_memcpy(pd->lpvData, &caps8, cpy);
        pd->dwActualSize = cpy;
        pd->ddRVal       = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    case MY_D3DGDI2_TYPE_GETFORMATCOUNT: {
        MY_DD_GETFORMATCOUNTDATA *pfc = (MY_DD_GETFORMATCOUNTDATA *)pd->lpvData;
        if (exp < (DWORD)sizeof(MY_DD_GETFORMATCOUNTDATA)) {
            pd->dwActualSize = (DWORD)sizeof(MY_DD_GETFORMATCOUNTDATA);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        viogpu_dx9_note_non_dx9_gdi2(GetCurrentProcessId());
        pfc->dwFormatCount = nfmt;
        pd->dwActualSize   = (DWORD)sizeof(MY_DD_GETFORMATCOUNTDATA);
        pd->ddRVal         = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    case MY_D3DGDI2_TYPE_GETFORMAT: {
        MY_DD_GETFORMATDATA *pfd = (MY_DD_GETFORMATDATA *)pd->lpvData;
        DWORD idx;
        if (exp < (DWORD)sizeof(MY_DD_GETFORMATDATA)) {
            pd->dwActualSize = (DWORD)sizeof(MY_DD_GETFORMATDATA);
            pd->ddRVal       = DDERR_INVALIDPARAMS;
            return DDHAL_DRIVER_HANDLED;
        }
        idx = pfd->dwFormatIndex;
        if (idx < nfmt) {
            d3d_zero(&pfd->format, sizeof(pfd->format));
            pfd->format.dwSize     = sizeof(DDPIXELFORMAT);
            pfd->format.dwFlags    = DDPF_D3DFORMAT;
            pfd->format.dwFourCC   = g_dx8_formats[idx].fmt;
            pfd->format.dwRBitMask = g_dx8_formats[idx].ops; /* dwOperations union slot */
            pfd->format.dwGBitMask = 0u;                     /* MultiSampleCaps */
            pd->dwActualSize       = (DWORD)sizeof(MY_DD_GETFORMATDATA);
            pd->ddRVal             = DD_OK;
        } else {
            pd->dwActualSize = 0u;
            pd->ddRVal       = DDERR_INVALIDPARAMS;
        }
        return DDHAL_DRIVER_HANDLED;
    }

    default:
        pd->dwActualSize = 0u;
        pd->ddRVal       = DDERR_CURRENTLYNOTAVAIL;
        return DDHAL_DRIVER_HANDLED;
    }
}

/* ============================================================================
 * GetDriverInfo32 (DX7/DX8 DDI Capability & Callback Discovery)
 * ============================================================================ */
static void copy_driver_info(LPDDHAL_GETDRIVERINFODATA pd, const void *src, DWORD sz) {
    DWORD cpy = (pd->dwExpectedSize < sz) ? pd->dwExpectedSize : sz;
    if (pd->lpvData && cpy > 0) {
        d3d_memcpy(pd->lpvData, src, cpy);
    }
    pd->dwActualSize = sz;
    pd->ddRVal       = DD_OK;
}

DWORD WINAPI viogpu_d3d_get_driver_info(LPDDHAL_GETDRIVERINFODATA pd) {
    viogpu_dd_ensure_pid_fresh();
    pd->ddRVal = DDERR_CURRENTLYNOTAVAIL;

    if (guid_eq(&pd->guidInfo, &MY_GUID_GetDriverInfo2)) {
        return handle_get_driver_info2(pd);
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_D3DCallbacks2)) {
        D3DHAL_CALLBACKS2 cb2;
        d3d_zero(&cb2, sizeof(cb2));
        cb2.dwSize          = sizeof(cb2);
        cb2.dwFlags         = D3DHAL2_CB32_SETRENDERTARGET;
        cb2.SetRenderTarget = SetRenderTarget32;
        copy_driver_info(pd, &cb2, sizeof(cb2));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_D3DCallbacks3)) {
        D3DHAL_CALLBACKS3 cb3;
        d3d_zero(&cb3, sizeof(cb3));
        cb3.dwSize                    = sizeof(cb3);
        cb3.dwFlags                   = D3DHAL3_CB32_CLEAR2 |
                                        D3DHAL3_CB32_VALIDATETEXTURESTAGESTATE |
                                        D3DHAL3_CB32_DRAWPRIMITIVES2;
        cb3.Clear2                    = Clear2_32;
        cb3.ValidateTextureStageState = ValidateTextureStageState32;
        cb3.DrawPrimitives2           = DrawPrimitives2_32;
        copy_driver_info(pd, &cb3, sizeof(cb3));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_MiscellaneousCallbacks)) {
        DDHAL_DDMISCELLANEOUSCALLBACKS misc;
        d3d_zero(&misc, sizeof(misc));
        misc.dwSize               = sizeof(misc);
        misc.dwFlags              = DDHAL_MISCCB32_GETAVAILDRIVERMEMORY | DDHAL_MISCCB32_GETSYSMEMBLTSTATUS;
        misc.GetAvailDriverMemory = GetAvailDriverMemory32;
        misc.GetSysmemBltStatus   = viogpu_dd_get_blt_status;
        copy_driver_info(pd, &misc, sizeof(misc));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_Miscellaneous2Callbacks)) {
        DDHAL_DDMISCELLANEOUS2CALLBACKS misc2;
        d3d_zero(&misc2, sizeof(misc2));
        misc2.dwSize          = sizeof(misc2);
        misc2.dwFlags         = DDHAL_MISC2CB32_CREATESURFACEEX |
                                DDHAL_MISC2CB32_GETDRIVERSTATE |
                                DDHAL_MISC2CB32_DESTROYDDLOCAL;
        misc2.CreateSurfaceEx = CreateSurfaceEx32;
        misc2.GetDriverState  = GetDriverState32;
        misc2.DestroyDDLocal  = DestroyDDLocal32;
        copy_driver_info(pd, &misc2, sizeof(misc2));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_D3DExtendedCaps)) {
        D3DHAL_D3DEXTENDEDCAPS ec;
        DWORD want;
        d3d_zero(&ec, sizeof(ec));
        ec.dwMinTextureWidth        = 1u;
        ec.dwMinTextureHeight       = 1u;
        ec.dwMaxTextureWidth        = 2048u;
        ec.dwMaxTextureHeight       = 2048u;
        ec.dwMinStippleWidth        = 32u;
        ec.dwMinStippleHeight       = 32u;
        ec.dwMaxStippleWidth        = 32u;
        ec.dwMaxStippleHeight       = 32u;
        ec.dwMaxTextureRepeat       = 2048u;
        ec.dwMaxTextureAspectRatio  = 2048u;
        ec.dwMaxAnisotropy          = 16u;
        ec.dvGuardBandLeft          = -32768.0f;
        ec.dvGuardBandTop           = -32768.0f;
        ec.dvGuardBandRight         =  32767.0f;
        ec.dvGuardBandBottom        =  32767.0f;
        ec.dvExtentsAdjust          = 0.0f;
        ec.dwStencilCaps            = D3DSTENCILCAPS_KEEP | D3DSTENCILCAPS_ZERO |
                                      D3DSTENCILCAPS_REPLACE | D3DSTENCILCAPS_INCRSAT |
                                      D3DSTENCILCAPS_DECRSAT | D3DSTENCILCAPS_INVERT |
                                      D3DSTENCILCAPS_INCR | D3DSTENCILCAPS_DECR;
        ec.dwFVFCaps                = 8u; /* FVF-aware, up to 8 texcoord sets */
        ec.dwTextureOpCaps          = D3DTEXOPCAPS_DISABLE | D3DTEXOPCAPS_SELECTARG1 |
                                      D3DTEXOPCAPS_SELECTARG2 | D3DTEXOPCAPS_MODULATE |
                                      D3DTEXOPCAPS_MODULATE2X | D3DTEXOPCAPS_MODULATE4X |
                                      D3DTEXOPCAPS_ADD | D3DTEXOPCAPS_ADDSIGNED |
                                      D3DTEXOPCAPS_ADDSIGNED2X | D3DTEXOPCAPS_SUBTRACT |
                                      D3DTEXOPCAPS_ADDSMOOTH |
                                      D3DTEXOPCAPS_BLENDDIFFUSEALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHA |
                                      D3DTEXOPCAPS_BLENDFACTORALPHA | D3DTEXOPCAPS_BLENDTEXTUREALPHAPM |
                                      D3DTEXOPCAPS_BLENDCURRENTALPHA |
                                      D3DTEXOPCAPS_MODULATEALPHA_ADDCOLOR | D3DTEXOPCAPS_MODULATECOLOR_ADDALPHA |
                                      D3DTEXOPCAPS_MODULATEINVALPHA_ADDCOLOR | D3DTEXOPCAPS_MODULATEINVCOLOR_ADDALPHA |
                                      D3DTEXOPCAPS_BUMPENVMAP | D3DTEXOPCAPS_BUMPENVMAPLUMINANCE |
                                      D3DTEXOPCAPS_DOTPRODUCT3;
        ec.wMaxTextureBlendStages   = MAX_TEX_STAGES;
        ec.wMaxSimultaneousTextures = MAX_TEX_STAGES;
        ec.dwMaxActiveLights        = MAX_LIGHTS;
        ec.dvMaxVertexW             = 1.0e10f;
        ec.wMaxUserClipPlanes       = 6u;
        ec.wMaxVertexBlendMatrices  = 4u;
        ec.dwVertexProcessingCaps   = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 |
                                      D3DVTXPCAPS_VERTEXFOG | D3DVTXPCAPS_DIRECTIONALLIGHTS |
                                      D3DVTXPCAPS_POSITIONALLIGHTS | D3DVTXPCAPS_LOCALVIEWER;
        want = (pd->dwExpectedSize > 0 && pd->dwExpectedSize <= sizeof(ec))
               ? pd->dwExpectedSize : (DWORD)sizeof(ec);
        ec.dwSize = want;
        copy_driver_info(pd, &ec, want);
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_ZPixelFormats)) {
#pragma pack(push, 1)
        struct {
            DWORD         dwCount;
            DDPIXELFORMAT fmt[3];
        } zf;
#pragma pack(pop)
        d3d_zero(&zf, sizeof(zf));
        zf.dwCount = 3u;
        zf.fmt[0].dwSize            = sizeof(DDPIXELFORMAT);
        zf.fmt[0].dwFlags           = DDPF_ZBUFFER;
        zf.fmt[0].dwZBufferBitDepth = 16u;
        zf.fmt[0].dwZBitMask        = 0x0000FFFFu;

        zf.fmt[1].dwSize            = sizeof(DDPIXELFORMAT);
        zf.fmt[1].dwFlags           = DDPF_ZBUFFER;
        zf.fmt[1].dwZBufferBitDepth = 32u;
        zf.fmt[1].dwZBitMask        = 0x00FFFFFFu;

        zf.fmt[2].dwSize            = sizeof(DDPIXELFORMAT);
        zf.fmt[2].dwFlags           = DDPF_ZBUFFER | DDPF_STENCILBUFFER;
        zf.fmt[2].dwZBufferBitDepth = 32u;
        zf.fmt[2].dwStencilBitDepth = 8u;
        zf.fmt[2].dwZBitMask        = 0x00FFFFFFu;
        zf.fmt[2].dwStencilBitMask  = 0xFF000000u;
        copy_driver_info(pd, &zf, sizeof(zf));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_DDMoreSurfaceCaps)) {
        DDMORESURFACECAPS_1 mc;
        d3d_zero(&mc, sizeof(mc));
        mc.dwSize = sizeof(mc);
        mc.ddsCapsMore.dwCaps2 = DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_ALLFACES | MY_DDSCAPS2_VOLUME;
        copy_driver_info(pd, &mc, sizeof(mc));
        return DDHAL_DRIVER_HANDLED;
    }

    if (guid_eq(&pd->guidInfo, &MY_GUID_D3DParseUnknownCommandCallback)) {
        if (pd->lpvData) {
            parse_tbl_set(GetCurrentProcessId(), (PFN_D3DPARSEUNKNOWNCOMMAND)pd->lpvData);
        }
        pd->ddRVal = DD_OK;
        return DDHAL_DRIVER_HANDLED;
    }

    return DDHAL_DRIVER_HANDLED;
}

/* ============================================================================
 * Initialization & Cleanup (Populates Global DX7 D3DHAL Descriptors)
 * ============================================================================ */
static void fill_prim_caps(D3DPRIMCAPS *pc) {
    d3d_zero(pc, sizeof(*pc));
    pc->dwSize         = sizeof(*pc);
    pc->dwMiscCaps     = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE |
                         D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
    pc->dwRasterCaps   = D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_SUBPIXEL | D3DPRASTERCAPS_DITHER |
                         D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE |
                         D3DPRASTERCAPS_FOGRANGE | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_WFOG |
                         D3DPRASTERCAPS_ZBIAS | D3DPRASTERCAPS_MIPMAPLODBIAS |
                         D3DPRASTERCAPS_ANISOTROPY;
    pc->dwZCmpCaps     = D3DPCMPCAPS_NEVER | D3DPCMPCAPS_LESS | D3DPCMPCAPS_EQUAL |
                         D3DPCMPCAPS_LESSEQUAL | D3DPCMPCAPS_GREATER | D3DPCMPCAPS_NOTEQUAL |
                         D3DPCMPCAPS_GREATEREQUAL | D3DPCMPCAPS_ALWAYS;
    pc->dwSrcBlendCaps = D3DPBLENDCAPS_ZERO | D3DPBLENDCAPS_ONE | D3DPBLENDCAPS_SRCCOLOR |
                         D3DPBLENDCAPS_INVSRCCOLOR | D3DPBLENDCAPS_SRCALPHA |
                         D3DPBLENDCAPS_INVSRCALPHA | D3DPBLENDCAPS_DESTALPHA |
                         D3DPBLENDCAPS_INVDESTALPHA | D3DPBLENDCAPS_DESTCOLOR |
                         D3DPBLENDCAPS_INVDESTCOLOR | D3DPBLENDCAPS_SRCALPHASAT;
    pc->dwDestBlendCaps = pc->dwSrcBlendCaps;
    pc->dwAlphaCmpCaps  = pc->dwZCmpCaps;
    pc->dwShadeCaps     = D3DPSHADECAPS_COLORFLATRGB | D3DPSHADECAPS_COLORGOURAUDRGB |
                          D3DPSHADECAPS_SPECULARFLATRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB |
                          D3DPSHADECAPS_ALPHAFLATBLEND | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                          D3DPSHADECAPS_FOGFLAT | D3DPSHADECAPS_FOGGOURAUD;
    pc->dwTextureCaps   = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA |
                          D3DPTEXTURECAPS_ALPHAPALETTE | D3DPTEXTURECAPS_TRANSPARENCY |
                          D3DPTEXTURECAPS_CUBEMAP;
    pc->dwTextureFilterCaps = D3DPTFILTERCAPS_NEAREST | D3DPTFILTERCAPS_LINEAR |
                              D3DPTFILTERCAPS_MIPNEAREST | D3DPTFILTERCAPS_MIPLINEAR |
                              D3DPTFILTERCAPS_LINEARMIPNEAREST | D3DPTFILTERCAPS_LINEARMIPLINEAR |
                              D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR |
                              D3DPTFILTERCAPS_MINFANISOTROPIC |
                              D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR |
                              D3DPTFILTERCAPS_MAGFPOINT | D3DPTFILTERCAPS_MAGFLINEAR |
                              D3DPTFILTERCAPS_MAGFANISOTROPIC;
    pc->dwTextureBlendCaps  = D3DPTBLENDCAPS_DECAL | D3DPTBLENDCAPS_MODULATE |
                              D3DPTBLENDCAPS_DECALALPHA | D3DPTBLENDCAPS_MODULATEALPHA |
                              D3DPTBLENDCAPS_ADD | D3DPTBLENDCAPS_COPY;
    pc->dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR |
                               D3DPTADDRESSCAPS_CLAMP | D3DPTADDRESSCAPS_BORDER |
                               D3DPTADDRESSCAPS_INDEPENDENTUV;
}

void viogpu_d3d_init(viogpu_ddhal_shm_t *shm) {
    HANDLE hGpu = viogpu_dd_get_vxd();
    viogpu_info_t info;
    DWORD br = 0;

    d3d_zero(&info, sizeof(info));
    if (hGpu == INVALID_HANDLE_VALUE ||
        !DeviceIoControl(hGpu, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) ||
        !(info.flags & VIOGPU_FLAG_VIRGL)) {
        shm->has_3d            = 0u;
        shm->cb_GetDriverInfo  = 0u;
        shm->d3d_global_ptr    = 0u;
        shm->d3d_callbacks_ptr = 0u;
        return;
    }

    /* 8 Supported Hardware Texture Formats (16/32-bpp + DXT1/DXT3/DXT5 S3TC!) */
    d3d_zero(g_tex_formats, sizeof(g_tex_formats));
    /* 0: 32-bit ARGB8888 */
    g_tex_formats[0].dwSize = sizeof(DDSURFACEDESC);
    g_tex_formats[0].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[0].ddpfPixelFormat.dwSize            = sizeof(DDPIXELFORMAT);
    g_tex_formats[0].ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_tex_formats[0].ddpfPixelFormat.dwRGBBitCount     = 32u;
    g_tex_formats[0].ddpfPixelFormat.dwRBitMask        = 0x00FF0000u;
    g_tex_formats[0].ddpfPixelFormat.dwGBitMask        = 0x0000FF00u;
    g_tex_formats[0].ddpfPixelFormat.dwBBitMask        = 0x000000FFu;
    g_tex_formats[0].ddpfPixelFormat.dwRGBAlphaBitMask = 0xFF000000u;
    /* 1: 32-bit XRGB8888 */
    g_tex_formats[1] = g_tex_formats[0];
    g_tex_formats[1].ddpfPixelFormat.dwFlags           = DDPF_RGB;
    g_tex_formats[1].ddpfPixelFormat.dwRGBAlphaBitMask = 0u;
    /* 2: 16-bit RGB565 */
    g_tex_formats[2].dwSize = sizeof(DDSURFACEDESC);
    g_tex_formats[2].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[2].ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    g_tex_formats[2].ddpfPixelFormat.dwFlags       = DDPF_RGB;
    g_tex_formats[2].ddpfPixelFormat.dwRGBBitCount = 16u;
    g_tex_formats[2].ddpfPixelFormat.dwRBitMask    = 0xF800u;
    g_tex_formats[2].ddpfPixelFormat.dwGBitMask    = 0x07E0u;
    g_tex_formats[2].ddpfPixelFormat.dwBBitMask    = 0x001Fu;
    /* 3: 16-bit ARGB1555 */
    g_tex_formats[3].dwSize = sizeof(DDSURFACEDESC);
    g_tex_formats[3].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[3].ddpfPixelFormat.dwSize            = sizeof(DDPIXELFORMAT);
    g_tex_formats[3].ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_tex_formats[3].ddpfPixelFormat.dwRGBBitCount     = 16u;
    g_tex_formats[3].ddpfPixelFormat.dwRBitMask        = 0x7C00u;
    g_tex_formats[3].ddpfPixelFormat.dwGBitMask        = 0x03E0u;
    g_tex_formats[3].ddpfPixelFormat.dwBBitMask        = 0x001Fu;
    g_tex_formats[3].ddpfPixelFormat.dwRGBAlphaBitMask = 0x8000u;
    /* 4: 16-bit ARGB4444 */
    g_tex_formats[4].dwSize = sizeof(DDSURFACEDESC);
    g_tex_formats[4].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[4].ddpfPixelFormat.dwSize            = sizeof(DDPIXELFORMAT);
    g_tex_formats[4].ddpfPixelFormat.dwFlags           = DDPF_RGB | DDPF_ALPHAPIXELS;
    g_tex_formats[4].ddpfPixelFormat.dwRGBBitCount     = 16u;
    g_tex_formats[4].ddpfPixelFormat.dwRBitMask        = 0x0F00u;
    g_tex_formats[4].ddpfPixelFormat.dwGBitMask        = 0x00F0u;
    g_tex_formats[4].ddpfPixelFormat.dwBBitMask        = 0x000Fu;
    g_tex_formats[4].ddpfPixelFormat.dwRGBAlphaBitMask = 0xF000u;
    /* 5: DXT1 */
    g_tex_formats[5].dwSize = sizeof(DDSURFACEDESC);
    g_tex_formats[5].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[5].ddpfPixelFormat.dwSize   = sizeof(DDPIXELFORMAT);
    g_tex_formats[5].ddpfPixelFormat.dwFlags  = DDPF_FOURCC;
    g_tex_formats[5].ddpfPixelFormat.dwFourCC = FOURCC_DXT1;
    /* 6: DXT3 */
    g_tex_formats[6] = g_tex_formats[5];
    g_tex_formats[6].ddpfPixelFormat.dwFourCC = FOURCC_DXT3;
    /* 7: DXT5 */
    g_tex_formats[7] = g_tex_formats[5];
    g_tex_formats[7].ddpfPixelFormat.dwFourCC = FOURCC_DXT5;
    /* [2.1 + 2.6] Append 7 legacy formats ([0..7] order untouched!): */
    /* 8: 8-bit Palettized (PAL8) */
    g_tex_formats[8].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[8].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[8].ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    g_tex_formats[8].ddpfPixelFormat.dwFlags       = DDPF_RGB | DDPF_PALETTEINDEXED8;
    g_tex_formats[8].ddpfPixelFormat.dwRGBBitCount = 8u;
    /* 9: 16-bit X1R5G5B5 */
    g_tex_formats[9].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[9].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[9].ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    g_tex_formats[9].ddpfPixelFormat.dwFlags       = DDPF_RGB;
    g_tex_formats[9].ddpfPixelFormat.dwRGBBitCount = 16u;
    g_tex_formats[9].ddpfPixelFormat.dwRBitMask    = 0x7C00u;
    g_tex_formats[9].ddpfPixelFormat.dwGBitMask    = 0x03E0u;
    g_tex_formats[9].ddpfPixelFormat.dwBBitMask    = 0x001Fu;
    /* 10: 16-bit X4R4G4B4 */
    g_tex_formats[10].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[10].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[10].ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    g_tex_formats[10].ddpfPixelFormat.dwFlags       = DDPF_RGB;
    g_tex_formats[10].ddpfPixelFormat.dwRGBBitCount = 16u;
    g_tex_formats[10].ddpfPixelFormat.dwRBitMask    = 0x0F00u;
    g_tex_formats[10].ddpfPixelFormat.dwGBitMask    = 0x00F0u;
    g_tex_formats[10].ddpfPixelFormat.dwBBitMask    = 0x000Fu;
    /* 11: 24-bit RGB888 */
    g_tex_formats[11].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[11].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[11].ddpfPixelFormat.dwSize        = sizeof(DDPIXELFORMAT);
    g_tex_formats[11].ddpfPixelFormat.dwFlags       = DDPF_RGB;
    g_tex_formats[11].ddpfPixelFormat.dwRGBBitCount = 24u;
    g_tex_formats[11].ddpfPixelFormat.dwRBitMask    = 0x00FF0000u;
    g_tex_formats[11].ddpfPixelFormat.dwGBitMask    = 0x0000FF00u;
    g_tex_formats[11].ddpfPixelFormat.dwBBitMask    = 0x000000FFu;
    /* 12: 8-bit L8 (Luminance) */
    g_tex_formats[12].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[12].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[12].ddpfPixelFormat.dwSize              = sizeof(DDPIXELFORMAT);
    g_tex_formats[12].ddpfPixelFormat.dwFlags             = DDPF_LUMINANCE;
    g_tex_formats[12].ddpfPixelFormat.dwLuminanceBitCount = 8u;
    g_tex_formats[12].ddpfPixelFormat.dwLuminanceBitMask  = 0x000000FFu;
    /* 13: 16-bit A8L8 (Alpha + Luminance) */
    g_tex_formats[13].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[13].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[13].ddpfPixelFormat.dwSize                  = sizeof(DDPIXELFORMAT);
    g_tex_formats[13].ddpfPixelFormat.dwFlags                 = DDPF_LUMINANCE | DDPF_ALPHAPIXELS;
    g_tex_formats[13].ddpfPixelFormat.dwLuminanceBitCount     = 16u;
    g_tex_formats[13].ddpfPixelFormat.dwLuminanceBitMask      = 0x000000FFu;
    g_tex_formats[13].ddpfPixelFormat.dwLuminanceAlphaBitMask = 0x0000FF00u;
    /* 14: 8-bit A8 (Alpha-only) */
    g_tex_formats[14].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[14].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[14].ddpfPixelFormat.dwSize          = sizeof(DDPIXELFORMAT);
    g_tex_formats[14].ddpfPixelFormat.dwFlags         = DDPF_ALPHA;
    g_tex_formats[14].ddpfPixelFormat.dwAlphaBitDepth = 8u;
    /* [2.5] Append 3 EMBM Bump formats ([0..14] Track A order untouched!): */
    /* 15: 16-bit V8U8 (Signed dU, dV) */
    g_tex_formats[15].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[15].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[15].ddpfPixelFormat.dwSize                 = sizeof(DDPIXELFORMAT);
    g_tex_formats[15].ddpfPixelFormat.dwFlags                = DDPF_BUMPDUDV;
    g_tex_formats[15].ddpfPixelFormat.dwBumpBitCount         = 16u;
    g_tex_formats[15].ddpfPixelFormat.dwBumpDuBitMask        = 0x000000FFu;
    g_tex_formats[15].ddpfPixelFormat.dwBumpDvBitMask        = 0x0000FF00u;
    g_tex_formats[15].ddpfPixelFormat.dwBumpLuminanceBitMask = 0u;
    /* 16: 16-bit L6V5U5 (Signed dU, dV + Unsigned 6-bit Luminance) */
    g_tex_formats[16].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[16].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[16].ddpfPixelFormat.dwSize                 = sizeof(DDPIXELFORMAT);
    g_tex_formats[16].ddpfPixelFormat.dwFlags                = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
    g_tex_formats[16].ddpfPixelFormat.dwBumpBitCount         = 16u;
    g_tex_formats[16].ddpfPixelFormat.dwBumpDuBitMask        = 0x0000001Fu;
    g_tex_formats[16].ddpfPixelFormat.dwBumpDvBitMask        = 0x000003E0u;
    g_tex_formats[16].ddpfPixelFormat.dwBumpLuminanceBitMask = 0x0000FC00u;
    /* 17: 32-bit X8L8V8U8 (Signed dU, dV + Unsigned 8-bit Luminance) */
    g_tex_formats[17].dwSize  = sizeof(DDSURFACEDESC);
    g_tex_formats[17].dwFlags = DDSD_PIXELFORMAT;
    g_tex_formats[17].ddpfPixelFormat.dwSize                 = sizeof(DDPIXELFORMAT);
    g_tex_formats[17].ddpfPixelFormat.dwFlags                = DDPF_BUMPDUDV | DDPF_BUMPLUMINANCE;
    g_tex_formats[17].ddpfPixelFormat.dwBumpBitCount         = 32u;
    g_tex_formats[17].ddpfPixelFormat.dwBumpDuBitMask        = 0x000000FFu;
    g_tex_formats[17].ddpfPixelFormat.dwBumpDvBitMask        = 0x0000FF00u;
    g_tex_formats[17].ddpfPixelFormat.dwBumpLuminanceBitMask = 0x00FF0000u;
    /* 18: DXT2 & 19: DXT4 (appended so [0..17] order is untouched, matching CanCreateSurface32!) */
    g_tex_formats[18] = g_tex_formats[5];
    g_tex_formats[18].ddpfPixelFormat.dwFourCC = FOURCC_DXT2;
    g_tex_formats[19] = g_tex_formats[5];
    g_tex_formats[19].ddpfPixelFormat.dwFourCC = FOURCC_DXT4;

    /* Populate D3DHAL_GLOBALDRIVERDATA (HAL + Hardware T&L!) */
    d3d_zero(&g_d3d_global, sizeof(g_d3d_global));
    g_d3d_global.dwSize                  = sizeof(g_d3d_global);
    g_d3d_global.hwCaps.dwSize           = sizeof(D3DDEVICEDESC_V1);
    g_d3d_global.hwCaps.dwFlags          = D3DDD_COLORMODEL | D3DDD_DEVCAPS | D3DDD_TRICAPS |
                                           D3DDD_LINECAPS | D3DDD_DEVICERENDERBITDEPTH |
                                           D3DDD_DEVICEZBUFFERBITDEPTH | D3DDD_TRANSFORMCAPS |
                                           D3DDD_LIGHTINGCAPS | D3DDD_BCLIPPING;
    g_d3d_global.hwCaps.dcmColorModel    = D3DCOLOR_RGB;
    g_d3d_global.hwCaps.dwDevCaps        = D3DDEVCAPS_FLOATTLVERTEX |
                                           D3DDEVCAPS_EXECUTESYSTEMMEMORY |
                                           D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                                           D3DDEVCAPS_TEXTUREVIDEOMEMORY |
                                           D3DDEVCAPS_TEXTURESYSTEMMEMORY |
                                           D3DDEVCAPS_DRAWPRIMTLVERTEX |
                                           D3DDEVCAPS_DRAWPRIMITIVES2 |
                                           D3DDEVCAPS_DRAWPRIMITIVES2EX |
                                           D3DDEVCAPS_HWTRANSFORMANDLIGHT |
                                           D3DDEVCAPS_HWRASTERIZATION;
    g_d3d_global.hwCaps.dtcTransformCaps.dwSize = sizeof(D3DTRANSFORMCAPS);
    g_d3d_global.hwCaps.dtcTransformCaps.dwCaps = D3DTRANSFORMCAPS_CLIP;
    g_d3d_global.hwCaps.bClipping        = TRUE;
    g_d3d_global.hwCaps.dlcLightingCaps.dwSize         = sizeof(D3DLIGHTINGCAPS);
    g_d3d_global.hwCaps.dlcLightingCaps.dwCaps         = D3DLIGHTCAPS_POINT | D3DLIGHTCAPS_SPOT | D3DLIGHTCAPS_DIRECTIONAL;
    g_d3d_global.hwCaps.dlcLightingCaps.dwLightingModel = D3DLIGHTINGMODEL_RGB;
    g_d3d_global.hwCaps.dlcLightingCaps.dwNumLights    = MAX_LIGHTS;
    fill_prim_caps(&g_d3d_global.hwCaps.dpcLineCaps);
    fill_prim_caps(&g_d3d_global.hwCaps.dpcTriCaps);
    g_d3d_global.hwCaps.dwDeviceRenderBitDepth  = DDBD_16 | DDBD_32;
    g_d3d_global.hwCaps.dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
    g_d3d_global.dwNumTextureFormats     = 20u;
    g_d3d_global.lpTextureFormats        = g_tex_formats;

    /* Populate D3DHAL_CALLBACKS */
    d3d_zero(&g_d3d_callbacks, sizeof(g_d3d_callbacks));
    g_d3d_callbacks.dwSize            = sizeof(g_d3d_callbacks);
    g_d3d_callbacks.ContextCreate     = ContextCreate32;
    g_d3d_callbacks.ContextDestroy    = ContextDestroy32;
    g_d3d_callbacks.ContextDestroyAll = ContextDestroyAll32;
    g_d3d_callbacks.SceneCapture      = SceneCapture32;

    shm->has_3d            = 1u;
    shm->cb_GetDriverInfo  = (u32)(uintptr_t)viogpu_d3d_get_driver_info;
    shm->d3d_global_ptr    = (u32)(uintptr_t)&g_d3d_global;
    shm->d3d_callbacks_ptr = (u32)(uintptr_t)&g_d3d_callbacks;
}

void viogpu_d3d_on_process_detach(DWORD pid) {
    DWORD cur_pid = GetCurrentProcessId();
    int i;
    if (pid == cur_pid) {
        for (i = 0; i < MAX_D3D_CTXS; i++) {
            if (g_ctx_pids[i] == (LONG)pid && g_ctxs[i]) {
                destroy_ctx_slot(i);
            }
        }
    }
    reap_dead_pid_shared(pid, NULL);
}

void viogpu_d3d_on_pid_reuse(DWORD pid) {
    reap_dead_pid_shared(pid, NULL);
}

/* ============================================================================
 * Thin Exported Wrappers for viogpu_dx9.c (keeps hot DX1-8 inlines intact!)
 * ============================================================================ */
void viogpu_d3d_fill_caps8(MY_D3DCAPS8 *c) {
    fill_d3dcaps8(c);
}

void viogpu_d3d_mark_rt_dirty(d3d_ctx_t *ctx) {
    ctx_mark_rt_dirty_3d(ctx);
}

void viogpu_d3d_mark_zs_dirty(d3d_ctx_t *ctx) {
    ctx_mark_zs_dirty_3d(ctx);
}

int dx8_prim_to_pipe_vcount_ext(DWORD primType, DWORD primCount,
                                uint32_t *out_pipe, uint32_t *out_vcount) {
    return dx8_prim_to_pipe_and_vcount(primType, primCount, out_pipe, out_vcount);
}

void viogpu_d3d_scan_ib_minmax(d3d_ctx_t *ctx, uint32_t sib_res, uint32_t sib_ug,
                               uint32_t start_idx_bytes, const uint8_t *ib_ptr,
                               uint32_t icount, uint32_t ib_stride,
                               uint32_t *out_min, uint32_t *out_max) {
    scan_ib_minmax_cached(ctx, sib_res, sib_ug, start_idx_bytes, ib_ptr, icount, ib_stride, out_min, out_max);
}

void viogpu_d3d_dyn_vb_write(d3d_ctx_t *ctx, uint32_t vb_off, const void *src, uint32_t bytes) {
    ctx_dyn_vb_write(ctx, vb_off, src, bytes);
}

void viogpu_d3d_set_vertex_buffer1(d3d_ctx_t *ctx, uint32_t res_id, uint32_t stride, uint32_t off) {
    ctx_set_vertex_buffer1(ctx, res_id, stride, off);
}

void viogpu_d3d_set_index_buffer(d3d_ctx_t *ctx, uint32_t res_id, uint32_t stride, uint32_t off) {
    ctx_set_index_buffer(ctx, res_id, stride, off);
}

void viogpu_d3d_bind_pipeline_ext(d3d_ctx_t *ctx, DWORD fvf, const fvf_layout_t *L,
                                  uint32_t pipe_prim, dx8_vs_t *prog_vs, dx8_vs_t *decl_vs) {
    bind_pipeline_for_draw(ctx, fvf, L, pipe_prim, prog_vs, decl_vs);
}

void viogpu_d3d_record_draw_stats(d3d_ctx_t *ctx, uint32_t pipe_prim, uint32_t count) {
    record_draw_stats(ctx, pipe_prim, count);
}

d3d_surf_t *viogpu_d3d_get_ib_surf(d3d_ctx_t *ctx, DWORD handle) {
    return ctx_get_ib_surf(ctx, handle);
}

uint32_t viogpu_d3d_blend_to_pipe(DWORD b) {
    return d3d_blend_to_pipe(b);
}

uint32_t viogpu_d3d_blendop_to_pipe(DWORD op) {
    return d3d_blendop_to_pipe(op);
}

uint32_t viogpu_d3d_cmp_to_pipe(DWORD c) {
    return d3d_cmp_to_pipe(c);
}

uint32_t viogpu_d3d_stencil_op_to_pipe(DWORD op) {
    return d3d_stencil_op_to_pipe(op);
}

uint32_t viogpu_d3d_zs_stencil_mask(const d3d_ctx_t *ctx) {
    return ctx_zs_stencil_mask(ctx);
}

uint32_t viogpu_d3d_sync_tex_stage(d3d_ctx_t *ctx, int stage, uint32_t *out_sv, int *out_is_sysmem) {
    return sync_tex_stage(ctx, stage, out_sv, NULL, NULL, NULL, out_is_sysmem);
}

uint32_t viogpu_d3d_get_sampler_handle(d3d_ctx_t *ctx, int stage, uint32_t tk_s,
                                       const uint32_t *protect_hs, uint32_t n_protect) {
    return get_sampler_handle(ctx, stage, tk_s, protect_hs, n_protect);
}
