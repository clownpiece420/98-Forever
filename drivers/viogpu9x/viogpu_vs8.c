/*
 * viogpu_vs8.c - DirectX 8.0/8.1 Vertex Declaration (D3DVSD_*) Parser &
 *                vs_1_0 / vs_1_1 Bytecode -> Gallium TGSI VERT Compiler
 *
 * Standalone, zero-CRT (-nostdlib / -fno-builtin), Win98 SE stack-safe
 * (< 2000 B per frame) implementation.
 *
 * Unified TGSI Varying & Constant ABI (matches viogpud3d.c & viogpu_ps8.c):
 *   IN[0..N-1]  : Vertex attributes matching vs8_decl_t element indices
 *   OUT[0]      : POSITION   (oPos: D3D->GL z=2*z-w, half-pixel MAD, zero-pt cull)
 *   OUT[1]      : COLOR[0]   (oD0, full RGBA, MOV_SAT [0,1], default (1,1,1,1))
 *   OUT[2]      : COLOR[1]   (oD1, full RGBA, MOV_SAT [0,1], default (0,0,0,1))
 *   OUT[3]      : GENERIC[0] (oFog replicated scalar MOV_SAT [0,1]; when !writes_fog,
 *                             falls back to oD1.a if writes_od1_a else 0.0)
 *   OUT[4..11]  : GENERIC[1..8] (oT0..oT7, always declared, default (0,0,0,1))
 *   OUT[next]   : PSIZE      (declared ONLY if writes_pts; clamped to CONST[aux].zw)
 *   OUT[next]   : CLIPVERTEX (always declared; receives pre-remap D3D clip-space oPos)
 *
 *   CONST[0..aux-1] : DX8 c0..cN (aux = uses_addr ? 96 : max_const_used)
 *   CONST[aux]      : { +1.0f/vw, -1.0f/vh, pt_min, pt_max }
 *
 * Internal TEMP register layout:
 *   TEMP[0..11] : DX8 r0..r11
 *   TEMP[12]    : oPos shadow
 *   TEMP[13]    : oD0 shadow
 *   TEMP[14]    : oD1 shadow (full RGBA)
 *   TEMP[15]    : oFog shadow (.x)
 *   TEMP[16]    : oPts shadow (.x)
 *   TEMP[17]    : a0.x float floor shadow (.x)
 *   TEMP[18]    : SCR0 (macro / matrix / scalar staging)
 *   TEMP[19]    : SCR1 (math scratch 1)
 *   TEMP[20]    : SCR2 (math scratch 2 / relative index bounds)
 *   TEMP[21..23]: REL0..REL2 (materialized c[a0.x + off] when has_rel != 0)
 *
 * Fixed IMM register layout:
 *   IMM[0] = { 1.0, 2.0, 0.5, 0.0 }
 *   IMM[1] = { 95.0, 96.0, 0.0, 0.0 }
 *   IMM[2] = { 3.4e+38, 127.9961, 1.2e-38, 127.0 }
 *   IMM[3..] = packed non-zero relative offset floats (4/IMM), then D3DSIO_DEF IMMs
 */

#include "viogpu_vs8.h"
#include "virgl_gl.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ddraw.h>
#include "viogpu_d3d8_ddi.h"
#else
/* Minimal type stubs so viogpu_d3d8_ddi.h compiles cleanly on Linux host */
typedef uint32_t DWORD;
typedef uint32_t UINT;
typedef int32_t  INT;
typedef struct { uint32_t _d[8]; } DDPIXELFORMAT;
typedef struct { int32_t left, top, right, bottom; } RECTL;
#include "viogpu_d3d8_ddi.h"
#endif

/* D3DSIO_DCL (0x1F) - accepted in vs_1_1 streams emitted by D3DX assemblers */
#define VS8_D3DSIO_DCL      31u

/* Internal TEMP slot indices */
#define VS8_TEMP_OPOS       12u
#define VS8_TEMP_OD0        13u
#define VS8_TEMP_OD1        14u
#define VS8_TEMP_OFOG       15u
#define VS8_TEMP_OPTS       16u
#define VS8_TEMP_ADDR       17u
#define VS8_TEMP_SCR0       18u
#define VS8_TEMP_SCR1       19u
#define VS8_TEMP_SCR2       20u
#define VS8_TEMP_REL0       21u
#define VS8_TEMP_REL1       22u
#define VS8_TEMP_REL2       23u

#define VS8_IMM_DYNAMIC_BASE 3u

/* Decoded destination classification */
#define VS8_DST_REG         0
#define VS8_DST_FOG         1
#define VS8_DST_PTS         2
#define VS8_DST_ADDR        3
#define VS8_DST_DROP        4

/* Source scalar replication mode */
#define VS8_SCALAR_NONE     0
#define VS8_SCALAR_X        1
#define VS8_SCALAR_W        2

typedef struct vs8_buf_t {
    char    *buf;
    uint32_t pos;
    uint32_t cap;
    int      overflow;
} vs8_buf_t;

typedef struct vs8_dst_t {
    int      kind;
    int      is_out;
    uint32_t idx;
    uint8_t  wmask;
} vs8_dst_t;

/* Compact compile context (~600 B on stack, strictly < 2000 B Win98 limit) */
typedef struct vs8_compile_ctx_t {
    const uint32_t   *code;
    uint32_t          code_dwords;
    const vs8_decl_t *decl;
    vs8_buf_t         b;
    vs8_info_t        info;
    uint32_t          const_direct_mask[3];
    uint32_t          def_mask[3];
    uint32_t          rel_off_mask[3];
    uint32_t          def_pc[VS8_MAX_CONSTS];
    uint8_t           def_imm[VS8_MAX_CONSTS];
    uint8_t           temp_written_ch[12];
    uint8_t           ot_written_ch[8];
    uint16_t          temp_needs_init;
    uint8_t           opos_written_ch;
    uint8_t           od0_written_ch;
    uint8_t           od1_written_ch;
    uint8_t           has_rel;
    uint8_t           rel_imm_base;
    uint8_t           num_tex_outs;
    uint8_t           psize_out_idx;
    uint8_t           clipv_out_idx;
} vs8_compile_ctx_t;

/* ============================================================================
 * Zero-CRT Utility Helpers
 * ============================================================================ */

static void vs8_zero(void *ptr, uint32_t n)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    uint32_t i;
    for (i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

static float vs8_u32_to_f32(uint32_t u)
{
    union {
        uint32_t u;
        float    f;
    } conv;
    conv.u = u;
    return conv.f;
}

static void vs8_buf_init(vs8_buf_t *b, char *buf, uint32_t cap)
{
    b->buf = buf;
    b->pos = 0u;
    b->cap = cap;
    b->overflow = 0;
    if (buf && cap > 0u) {
        buf[0] = '\0';
    }
}

static void vs8_putc(vs8_buf_t *b, char c)
{
    if (b->pos + 1u < b->cap) {
        b->buf[b->pos++] = c;
    } else {
        b->overflow = 1;
    }
}

static void vs8_puts(vs8_buf_t *b, const char *s)
{
    while (*s != '\0') {
        vs8_putc(b, *s++);
    }
}

static void vs8_putu(vs8_buf_t *b, uint32_t v)
{
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) {
        vs8_putc(b, '0');
        return;
    }
    while (v > 0u && n < (uint32_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        vs8_putc(b, tmp[--n]);
    }
}

/* Format raw IEEE-754 float32 bits as decimal TGSI FLT32 literal (zero CRT) */
static void vs8_putf(vs8_buf_t *b, uint32_t fbits)
{
    uint32_t exp_bits = (fbits >> 23) & 0xFFu;
    uint32_t mag_bits = fbits & 0x7FFFFFFFu;
    double   d;
    int      e10 = 0;
    int32_t  sig;
    char     dig[10];
    int      n, i;

    if (exp_bits == 0xFFu || mag_bits == 0u) {
        vs8_puts(b, "0.0");
        return;
    }

    d = (double)vs8_u32_to_f32(mag_bits);
    if (d <= 0.0) {
        vs8_puts(b, "0.0");
        return;
    }
    if (fbits & 0x80000000u) {
        vs8_putc(b, '-');
    }

    while (d >= 1.0e8)  { d *= 1.0e-8; e10 += 8; }
    while (d >= 10.0)   { d *= 0.1;    e10 += 1; }
    while (d < 1.0e-7)  { d *= 1.0e8;  e10 -= 8; }
    while (d < 1.0)     { d *= 10.0;   e10 -= 1; }

    sig = (int32_t)(d * 1.0e8 + 0.5);
    if (sig >= 1000000000) {
        sig /= 10;
        e10 += 1;
    }
    if (sig < 100000000) {
        sig = 100000000;
    }

    for (i = 8; i >= 0; i--) {
        dig[i] = (char)('0' + (sig % 10));
        sig /= 10;
    }
    n = 9;
    while (n > 1 && dig[n - 1] == '0') {
        n--;
    }

    if (e10 >= -4 && e10 <= 6) {
        if (e10 >= 0) {
            for (i = 0; i <= e10; i++) {
                vs8_putc(b, (i < n) ? dig[i] : '0');
            }
            vs8_putc(b, '.');
            if (e10 + 1 >= n) {
                vs8_putc(b, '0');
            } else {
                for (i = e10 + 1; i < n; i++) {
                    vs8_putc(b, dig[i]);
                }
            }
        } else {
            vs8_puts(b, "0.");
            for (i = 0; i < (-e10 - 1); i++) {
                vs8_putc(b, '0');
            }
            for (i = 0; i < n; i++) {
                vs8_putc(b, dig[i]);
            }
        }
    } else {
        vs8_putc(b, dig[0]);
        vs8_putc(b, '.');
        if (n == 1) {
            vs8_putc(b, '0');
        } else {
            for (i = 1; i < n; i++) {
                vs8_putc(b, dig[i]);
            }
        }
        vs8_putc(b, 'e');
        if (e10 >= 0) {
            vs8_putc(b, '+');
            vs8_putu(b, (uint32_t)e10);
        } else {
            vs8_putc(b, '-');
            vs8_putu(b, (uint32_t)(-e10));
        }
    }
}

static void vs8_put_wmask(vs8_buf_t *b, uint8_t wmask)
{
    if ((wmask & 0xFu) == 0xFu) {
        return;
    }
    vs8_putc(b, '.');
    if (wmask & 0x1u) vs8_putc(b, 'x');
    if (wmask & 0x2u) vs8_putc(b, 'y');
    if (wmask & 0x4u) vs8_putc(b, 'z');
    if (wmask & 0x8u) vs8_putc(b, 'w');
}

static void vs8_emit_dst_raw(vs8_buf_t *b, int is_out, uint32_t idx, uint8_t wmask)
{
    vs8_puts(b, is_out ? "OUT[" : "TEMP[");
    vs8_putu(b, idx);
    vs8_putc(b, ']');
    vs8_put_wmask(b, wmask);
}

static void vs8_emit_dst(vs8_buf_t *b, const vs8_dst_t *d, uint8_t mask_override)
{
    uint8_t m = (mask_override != 0u) ? mask_override : d->wmask;
    vs8_emit_dst_raw(b, d->is_out, d->idx, m);
}

/* ============================================================================
 * DX8 D3DVSD_* Vertex Declaration Parser & Fixed-Function Decl Validator
 * ============================================================================ */

static int vs8_dtype_info(uint32_t dtype, uint32_t *out_fmt, uint16_t *out_bytes)
{
    switch (dtype) {
    case MY_D3DVSDT_FLOAT1:
        *out_fmt = PIPE_FORMAT_R32_FLOAT;
        *out_bytes = 4u;
        return 1;
    case MY_D3DVSDT_FLOAT2:
        *out_fmt = PIPE_FORMAT_R32G32_FLOAT;
        *out_bytes = 8u;
        return 1;
    case MY_D3DVSDT_FLOAT3:
        *out_fmt = PIPE_FORMAT_R32G32B32_FLOAT;
        *out_bytes = 12u;
        return 1;
    case MY_D3DVSDT_FLOAT4:
        *out_fmt = PIPE_FORMAT_R32G32B32A32_FLOAT;
        *out_bytes = 16u;
        return 1;
    case MY_D3DVSDT_D3DCOLOR:
        *out_fmt = PIPE_FORMAT_B8G8R8A8_UNORM;
        *out_bytes = 4u;
        return 1;
    case MY_D3DVSDT_UBYTE4:
        *out_fmt = PIPE_FORMAT_R8G8B8A8_USCALED;
        *out_bytes = 4u;
        return 1;
    case MY_D3DVSDT_SHORT2:
        *out_fmt = PIPE_FORMAT_R16G16_SSCALED;
        *out_bytes = 4u;
        return 1;
    case MY_D3DVSDT_SHORT4:
        *out_fmt = PIPE_FORMAT_R16G16B16A16_SSCALED;
        *out_bytes = 8u;
        return 1;
    default:
        return 0;
    }
}

int viogpu_vs8_parse_decl(const uint32_t *decl, uint32_t decl_dwords,
                          vs8_decl_t *out, vs8_decl_consts_t *out_consts)
{
    uint32_t i;
    int      cur_stream = -1;
    uint16_t cur_off = 0u;
    uint32_t seen_const_mask[3] = { 0u, 0u, 0u };

    if (!decl || !out || decl_dwords == 0u) {
        return 0;
    }

    vs8_zero(out, (uint32_t)sizeof(*out));
    for (i = 0u; i < VS8_MAX_VREGS; i++) {
        out->vreg_to_in[i] = -1;
    }
    if (out_consts) {
        vs8_zero(out_consts, (uint32_t)sizeof(*out_consts));
    }

    i = 0u;
    while (i < decl_dwords) {
        uint32_t tok   = decl[i];
        uint32_t ttype = (tok & MY_D3DVSD_TOKENTYPEMASK) >> MY_D3DVSD_TOKENTYPESHIFT;

        switch (ttype) {
        case MY_D3DVSD_TOKEN_NOP:
            i++;
            break;

        case MY_D3DVSD_TOKEN_STREAM:
            if ((tok & MY_D3DVSD_STREAMTESSMASK) != 0u) {
                /* Tessellator stream: skip cleanly, disallow STREAMDATA until next stream */
                cur_stream = -1;
                cur_off = 0u;
            } else {
                uint32_t s = tok & MY_D3DVSD_STREAMNUMBERMASK;
                if (s >= VS8_MAX_STREAMS) {
                    return 0;
                }
                cur_stream = (int)s;
                cur_off = 0u;
                out->stream_used_mask |= (uint16_t)(1u << s);
            }
            i++;
            break;

        case MY_D3DVSD_TOKEN_STREAMDATA:
            if (cur_stream < 0) {
                return 0;
            }
            if ((tok & MY_D3DVSD_DATALOADTYPEMASK) != 0u) {
                /* D3DVSD_SKIP(dwCount): advance by dwCount * 4 bytes */
                uint32_t skip_dw  = (tok & MY_D3DVSD_SKIPCOUNTMASK) >> MY_D3DVSD_SKIPCOUNTSHIFT;
                uint32_t next_off = (uint32_t)cur_off + skip_dw * 4u;
                if (next_off > 0xFFFFu) {
                    return 0;
                }
                cur_off = (uint16_t)next_off;
                if (cur_off > out->stream_min_stride[cur_stream]) {
                    out->stream_min_stride[cur_stream] = cur_off;
                }
            } else {
                /* D3DVSD_REG(reg, type) */
                uint32_t vreg  = tok & MY_D3DVSD_VERTEXREGMASK;
                uint32_t dtype = (tok & MY_D3DVSD_DATATYPEMASK) >> MY_D3DVSD_DATATYPESHIFT;
                uint32_t pfmt  = 0u;
                uint16_t bsz   = 0u;
                uint32_t next_off;
                uint32_t idx;

                if (vreg >= VS8_MAX_VREGS) {
                    return 0;
                }
                if (out->num_elems >= VS8_MAX_ELEMS) {
                    return 0;
                }
                if (!vs8_dtype_info(dtype, &pfmt, &bsz)) {
                    return 0;
                }
                next_off = (uint32_t)cur_off + (uint32_t)bsz;
                if (next_off > 0xFFFFu) {
                    return 0;
                }

                idx = out->num_elems++;
                out->elem_stream[idx]   = (uint8_t)cur_stream;
                out->elem_offset[idx]   = cur_off;
                out->elem_pipe_fmt[idx] = pfmt;
                out->elem_vreg[idx]     = (uint8_t)vreg;
                out->elem_dtype[idx]    = (uint8_t)dtype;
                out->vreg_to_in[vreg]   = (int8_t)idx;

                cur_off = (uint16_t)next_off;
                if (cur_off > out->stream_min_stride[cur_stream]) {
                    out->stream_min_stride[cur_stream] = cur_off;
                }
            }
            i++;
            break;

        case MY_D3DVSD_TOKEN_TESSELLATOR:
            /* Single-DWORD tessellator token (TESSNORMAL/TESSUV): skip cleanly */
            i++;
            break;

        case MY_D3DVSD_TOKEN_CONSTMEM: {
            uint32_t caddr  = tok & MY_D3DVSD_CONSTADDRESSMASK;
            uint32_t ccount = (tok & MY_D3DVSD_CONSTCOUNTMASK) >> MY_D3DVSD_CONSTCOUNTSHIFT;
            uint32_t rem    = decl_dwords - (i + 1u);
            uint32_t k;

            if (ccount * 4u > rem) {
                return 0;
            }
            for (k = 0u; k < ccount; k++) {
                uint32_t reg = caddr + k;
                if (reg < VS8_MAX_CONSTS) {
                    uint32_t widx = reg >> 5;
                    uint32_t wbit = 1u << (reg & 31u);
                    if ((seen_const_mask[widx] & wbit) == 0u) {
                        seen_const_mask[widx] |= wbit;
                        out->num_const_defs++;
                    }
                    if (out_consts) {
                        uint32_t base = i + 1u + k * 4u;
                        out_consts->const_mask[widx]    |= wbit;
                        out_consts->const_vals[reg][0]   = vs8_u32_to_f32(decl[base + 0u]);
                        out_consts->const_vals[reg][1]   = vs8_u32_to_f32(decl[base + 1u]);
                        out_consts->const_vals[reg][2]   = vs8_u32_to_f32(decl[base + 2u]);
                        out_consts->const_vals[reg][3]   = vs8_u32_to_f32(decl[base + 3u]);
                    }
                }
            }
            i += 1u + ccount * 4u;
            break;
        }

        case MY_D3DVSD_TOKEN_EXT: {
            uint32_t ext_cnt = (tok & MY_D3DVSD_EXTCOUNTMASK) >> MY_D3DVSD_EXTCOUNTSHIFT;
            uint32_t rem     = decl_dwords - (i + 1u);
            if (ext_cnt > rem) {
                return 0;
            }
            i += 1u + ext_cnt;
            break;
        }

        case MY_D3DVSD_TOKEN_END:
            return 1;

        default:
            return 0;
        }
    }

    /* Reached end of buffer without D3DVSD_TOKEN_END */
    return 0;
}

int viogpu_vs8_validate_ff_decl(const vs8_decl_t *decl)
{
    uint32_t i;

    if (!decl || decl->num_elems > VS8_MAX_ELEMS) {
        return 0;
    }

    for (i = 0u; i < decl->num_elems; i++) {
        uint8_t vreg  = decl->elem_vreg[i];
        uint8_t dtype = decl->elem_dtype[i];

        switch (vreg) {
        case MY_D3DVSDE_POSITION:
        case MY_D3DVSDE_POSITION2:
            if (dtype != MY_D3DVSDT_FLOAT3 && dtype != MY_D3DVSDT_FLOAT4) {
                return 0;
            }
            break;

        case MY_D3DVSDE_BLENDWEIGHT:
            if (dtype != MY_D3DVSDT_FLOAT1 && dtype != MY_D3DVSDT_FLOAT2 &&
                dtype != MY_D3DVSDT_FLOAT3 && dtype != MY_D3DVSDT_FLOAT4) {
                return 0;
            }
            break;

        case MY_D3DVSDE_BLENDINDICES:
            if (dtype != MY_D3DVSDT_UBYTE4 && dtype != MY_D3DVSDT_D3DCOLOR) {
                return 0;
            }
            break;

        case MY_D3DVSDE_NORMAL:
        case MY_D3DVSDE_NORMAL2:
            if (dtype != MY_D3DVSDT_FLOAT3) {
                return 0;
            }
            break;

        case MY_D3DVSDE_PSIZE:
            if (dtype != MY_D3DVSDT_FLOAT1) {
                return 0;
            }
            break;

        case MY_D3DVSDE_DIFFUSE:
        case MY_D3DVSDE_SPECULAR:
            if (dtype != MY_D3DVSDT_D3DCOLOR) {
                return 0;
            }
            break;

        case MY_D3DVSDE_TEXCOORD0:
        case MY_D3DVSDE_TEXCOORD1:
        case MY_D3DVSDE_TEXCOORD2:
        case MY_D3DVSDE_TEXCOORD3:
        case MY_D3DVSDE_TEXCOORD4:
        case MY_D3DVSDE_TEXCOORD5:
        case MY_D3DVSDE_TEXCOORD6:
        case MY_D3DVSDE_TEXCOORD7:
            if (dtype != MY_D3DVSDT_FLOAT1 && dtype != MY_D3DVSDT_FLOAT2 &&
                dtype != MY_D3DVSDT_FLOAT3 && dtype != MY_D3DVSDT_FLOAT4 &&
                dtype != MY_D3DVSDT_SHORT2 && dtype != MY_D3DVSDT_SHORT4) {
                return 0;
            }
            break;

        default:
            return 0;
        }
    }

    return 1;
}

/* ============================================================================
 * DX8 vs_1_0 / vs_1_1 Bytecode Decoding & Validation Helpers
 * ============================================================================ */

static int vs8_opcode_srcs(uint32_t op)
{
    switch (op) {
    case MY_D3DSIO_MOV:
    case MY_D3DSIO_RCP:
    case MY_D3DSIO_RSQ:
    case MY_D3DSIO_EXP:
    case MY_D3DSIO_LOG:
    case MY_D3DSIO_LIT:
    case MY_D3DSIO_FRC:
    case MY_D3DSIO_EXPP:
    case MY_D3DSIO_LOGP:
        return 1;

    case MY_D3DSIO_ADD:
    case MY_D3DSIO_SUB:
    case MY_D3DSIO_MUL:
    case MY_D3DSIO_DP3:
    case MY_D3DSIO_DP4:
    case MY_D3DSIO_MIN:
    case MY_D3DSIO_MAX:
    case MY_D3DSIO_SLT:
    case MY_D3DSIO_SGE:
    case MY_D3DSIO_DST:
    case MY_D3DSIO_M4x4:
    case MY_D3DSIO_M4x3:
    case MY_D3DSIO_M3x4:
    case MY_D3DSIO_M3x3:
    case MY_D3DSIO_M3x2:
        return 2;

    case MY_D3DSIO_MAD:
    case MY_D3DSIO_LRP:
        return 3;

    default:
        return -1;
    }
}

static int vs8_matrix_info(uint32_t op, uint32_t *out_rows, int *out_is_dp4)
{
    switch (op) {
    case MY_D3DSIO_M4x4: *out_rows = 4u; *out_is_dp4 = 1; return 1;
    case MY_D3DSIO_M4x3: *out_rows = 3u; *out_is_dp4 = 1; return 1;
    case MY_D3DSIO_M3x4: *out_rows = 4u; *out_is_dp4 = 0; return 1;
    case MY_D3DSIO_M3x3: *out_rows = 3u; *out_is_dp4 = 0; return 1;
    case MY_D3DSIO_M3x2: *out_rows = 2u; *out_is_dp4 = 0; return 1;
    default:
        return 0;
    }
}

static int vs8_is_scalar_w_op(uint32_t op)
{
    return (op == MY_D3DSIO_RCP  || op == MY_D3DSIO_RSQ  ||
            op == MY_D3DSIO_EXP  || op == MY_D3DSIO_EXPP ||
            op == MY_D3DSIO_LOG  || op == MY_D3DSIO_LOGP);
}

static int vs8_is_rel_const(uint32_t tok)
{
    uint32_t rtype = (tok & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
    return (rtype == MY_D3DSPR_CONST) && ((tok & MY_D3DVS_ADDRESSMODE_RELATIVE) != 0u);
}

static int vs8_decode_dst(uint32_t tok, uint32_t op, vs8_dst_t *d)
{
    uint32_t rtype = (tok & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
    uint32_t rnum  = tok & MY_D3DSP_REGNUM_MASK;
    uint8_t  wmask = (uint8_t)((tok >> 16) & 0xFu);

    d->kind   = VS8_DST_DROP;
    d->is_out = 0;
    d->idx    = 0u;
    d->wmask  = 0u;

    switch (rtype) {
    case MY_D3DSPR_TEMP:
        if (rnum >= 12u) {
            return 0;
        }
        if (wmask == 0u) {
            d->kind = VS8_DST_DROP;
        } else {
            d->kind   = VS8_DST_REG;
            d->is_out = 0;
            d->idx    = rnum;
            d->wmask  = wmask;
        }
        return 1;

    case MY_D3DSPR_ADDR:
        if (rnum != 0u || op != MY_D3DSIO_MOV) {
            return 0;
        }
        if (wmask == 0u) {
            d->kind = VS8_DST_DROP;
        } else {
            d->kind   = VS8_DST_ADDR;
            d->is_out = 0;
            d->idx    = VS8_TEMP_ADDR;
            d->wmask  = 0x1u;
        }
        return 1;

    case MY_D3DSPR_RASTOUT:
        if (rnum == MY_D3DSRO_POSITION) {
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_REG;
                d->is_out = 0;
                d->idx    = VS8_TEMP_OPOS;
                d->wmask  = wmask;
            }
            return 1;
        }
        if (rnum == MY_D3DSRO_FOG) {
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_FOG;
                d->is_out = 0;
                d->idx    = VS8_TEMP_OFOG;
                d->wmask  = 0x1u;
            }
            return 1;
        }
        if (rnum == MY_D3DSRO_POINT_SIZE) {
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_PTS;
                d->is_out = 0;
                d->idx    = VS8_TEMP_OPTS;
                d->wmask  = 0x1u;
            }
            return 1;
        }
        return 0;

    case MY_D3DSPR_ATTROUT:
        if (rnum == 0u) {
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_REG;
                d->is_out = 0;
                d->idx    = VS8_TEMP_OD0;
                d->wmask  = wmask;
            }
            return 1;
        }
        if (rnum == 1u) {
            /* Full RGBA oD1 (.xyzw preserved; oFog lives in dedicated TEMP[15]) */
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_REG;
                d->is_out = 0;
                d->idx    = VS8_TEMP_OD1;
                d->wmask  = wmask;
            }
            return 1;
        }
        return 0;

    case MY_D3DSPR_TEXCRDOUT:
        if (rnum < 8u) {
            if (wmask == 0u) {
                d->kind = VS8_DST_DROP;
            } else {
                d->kind   = VS8_DST_REG;
                d->is_out = 1;
                d->idx    = 4u + rnum;
                d->wmask  = wmask;
            }
            return 1;
        }
        return 0;

    default:
        return 0;
    }
}

static uint8_t vs8_src_read_ch(uint32_t tok, uint32_t op, const vs8_dst_t *dst)
{
    uint32_t swiz = (tok & MY_D3DSP_SWIZZLE_MASK) >> MY_D3DSP_SWIZZLE_SHIFT;
    uint32_t sx   = (swiz >> 0) & 3u;
    uint32_t sy   = (swiz >> 2) & 3u;
    uint32_t sz   = (swiz >> 4) & 3u;
    uint32_t sw   = (swiz >> 6) & 3u;

    if (vs8_is_scalar_w_op(op)) {
        return (uint8_t)(1u << sw);
    }
    if (dst->kind == VS8_DST_ADDR ||
        ((op == MY_D3DSIO_MOV || op == MY_D3DSIO_FRC) &&
         (dst->kind == VS8_DST_FOG || dst->kind == VS8_DST_PTS))) {
        return (uint8_t)(1u << sx);
    }
    if (op == MY_D3DSIO_DP3 || op == MY_D3DSIO_M3x4 ||
        op == MY_D3DSIO_M3x3 || op == MY_D3DSIO_M3x2) {
        return (uint8_t)((1u << sx) | (1u << sy) | (1u << sz));
    }
    if (op == MY_D3DSIO_LIT) {
        return (uint8_t)((1u << sx) | (1u << sy) | (1u << sw));
    }
    if (op == MY_D3DSIO_DP4 || op == MY_D3DSIO_M4x4 ||
        op == MY_D3DSIO_M4x3 || op == MY_D3DSIO_DST) {
        return (uint8_t)((1u << sx) | (1u << sy) | (1u << sz) | (1u << sw));
    }
    /* Component-wise ops only read lanes matching dst->wmask */
    {
        uint8_t m = dst->wmask;
        uint8_t r = 0u;
        if (m & 0x1u) r |= (uint8_t)(1u << sx);
        if (m & 0x2u) r |= (uint8_t)(1u << sy);
        if (m & 0x4u) r |= (uint8_t)(1u << sz);
        if (m & 0x8u) r |= (uint8_t)(1u << sw);
        return r;
    }
}

static int vs8_validate_src(vs8_compile_ctx_t *c, uint32_t tok, uint32_t rows,
                            uint32_t op, const vs8_dst_t *dst)
{
    uint32_t rtype  = (tok & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
    uint32_t rnum   = tok & MY_D3DSP_REGNUM_MASK;
    uint32_t smod   = (tok & MY_D3DSP_SRCMOD_MASK) >> MY_D3DSP_SRCMOD_SHIFT;
    int      is_rel = (tok & MY_D3DVS_ADDRESSMODE_RELATIVE) != 0u;
    uint32_t k;

    if (smod != MY_D3DSPSM_NONE && smod != MY_D3DSPSM_NEG) {
        return 0;
    }

    switch (rtype) {
    case MY_D3DSPR_TEMP: {
        uint8_t read_ch;
        if (is_rel || rnum + rows > 12u) {
            return 0;
        }
        read_ch = vs8_src_read_ch(tok, op, dst);
        for (k = 0u; k < rows; k++) {
            uint32_t r = rnum + k;
            if ((read_ch & (uint8_t)(~c->temp_written_ch[r])) != 0u) {
                c->temp_needs_init |= (uint16_t)(1u << r);
            }
        }
        return 1;
    }

    case MY_D3DSPR_INPUT:
        if (is_rel || rnum + rows > VS8_MAX_VREGS) {
            return 0;
        }
        if (c->decl) {
            for (k = 0u; k < rows; k++) {
                if (c->decl->vreg_to_in[rnum + k] < 0) {
                    return 0;
                }
            }
        }
        return 1;

    case MY_D3DSPR_CONST:
        if (rnum + rows > VS8_MAX_CONSTS) {
            return 0;
        }
        if (is_rel) {
            c->has_rel = 1u;
            c->info.uses_addr = 1u;
            for (k = 0u; k < rows; k++) {
                uint32_t off = rnum + k;
                if (off > 0u) {
                    c->rel_off_mask[off >> 5] |= (1u << (off & 31u));
                }
            }
        } else {
            for (k = 0u; k < rows; k++) {
                uint32_t reg = rnum + k;
                c->const_direct_mask[reg >> 5] |= (1u << (reg & 31u));
            }
        }
        return 1;

    default:
        return 0;
    }
}

/* ============================================================================
 * Relative Constant Offset Mapping & Materialization Helpers
 * ============================================================================ */

static void vs8_find_rel_off_imm(const vs8_compile_ctx_t *c, uint32_t off,
                                 uint32_t *out_imm, uint32_t *out_lane)
{
    uint32_t k = 0u;
    uint32_t r;

    for (r = 1u; r < off; r++) {
        if ((c->rel_off_mask[r >> 5] & (1u << (r & 31u))) != 0u) {
            k++;
        }
    }
    *out_imm  = (uint32_t)c->rel_imm_base + (k >> 2);
    *out_lane = k & 3u;
}

/*
 * Materialize c[a0.x + off] into TEMP[rel_tmp] with full per-read OOB guard:
 *   idx       = TEMP[17].x + (float)off
 *   in_bounds = (idx >= 0.0) * (idx < 96.0)
 *   clamped   = clamp(idx, 0.0, 95.0)
 *   ARL ADDR[0].x, clamped
 *   TEMP[rel_tmp] = CONST[ADDR[0].x] * in_bounds
 */
static void vs8_emit_load_rel(vs8_compile_ctx_t *c, uint32_t off, uint32_t rel_tmp)
{
    static const char ch[4] = { 'x', 'y', 'z', 'w' };
    vs8_buf_t *b = &c->b;
    int has_off = (off > 0u);

    if (has_off) {
        uint32_t imm_idx = 0u, lane = 0u;
        vs8_find_rel_off_imm(c, off, &imm_idx, &lane);
        vs8_puts(b, "ADD TEMP[20].x, TEMP[17].xxxx, IMM[");
        vs8_putu(b, imm_idx);
        vs8_puts(b, "].");
        vs8_putc(b, ch[lane]);
        vs8_putc(b, ch[lane]);
        vs8_putc(b, ch[lane]);
        vs8_putc(b, ch[lane]);
        vs8_putc(b, '\n');
    }

    vs8_puts(b, "SGE TEMP[20].y, ");
    vs8_puts(b, has_off ? "TEMP[20].xxxx" : "TEMP[17].xxxx");
    vs8_puts(b, ", IMM[0].wwww\nSLT TEMP[20].z, ");
    vs8_puts(b, has_off ? "TEMP[20].xxxx" : "TEMP[17].xxxx");
    vs8_puts(b, ", IMM[1].yyyy\nMUL TEMP[20].y, TEMP[20].yyyy, TEMP[20].zzzz\n"
                "MAX TEMP[20].x, IMM[0].wwww, ");
    vs8_puts(b, has_off ? "TEMP[20].xxxx" : "TEMP[17].xxxx");
    vs8_puts(b, "\nMIN TEMP[20].x, IMM[1].xxxx, TEMP[20].xxxx\n"
                "ARL ADDR[0].x, TEMP[20].xxxx\n"
                "MUL TEMP[");
    vs8_putu(b, rel_tmp);
    vs8_puts(b, "], CONST[1][ADDR[0].x], TEMP[20].yyyy\n");
}

static void vs8_emit_src(const vs8_compile_ctx_t *c, vs8_buf_t *b, uint32_t tok,
                         uint32_t row_off, int scalar_mode, int force_no_neg,
                         int rel_tmp)
{
    static const char swiz_ch[4] = { 'x', 'y', 'z', 'w' };
    uint32_t rtype = (tok & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
    uint32_t rnum  = (tok & MY_D3DSP_REGNUM_MASK) + row_off;
    uint32_t swiz  = (tok & MY_D3DSP_SWIZZLE_MASK) >> MY_D3DSP_SWIZZLE_SHIFT;
    uint32_t smod  = (tok & MY_D3DSP_SRCMOD_MASK) >> MY_D3DSP_SRCMOD_SHIFT;
    uint32_t sx    = (swiz >> 0) & 3u;
    uint32_t sy    = (swiz >> 2) & 3u;
    uint32_t sz    = (swiz >> 4) & 3u;
    uint32_t sw    = (swiz >> 6) & 3u;

    if (scalar_mode == VS8_SCALAR_X) {
        sy = sx;
        sz = sx;
        sw = sx;
    } else if (scalar_mode == VS8_SCALAR_W) {
        sx = sw;
        sy = sw;
        sz = sw;
    }

    if (!force_no_neg && smod == MY_D3DSPSM_NEG) {
        vs8_putc(b, '-');
    }

    if (rel_tmp >= 0) {
        vs8_puts(b, "TEMP[");
        vs8_putu(b, (uint32_t)rel_tmp);
        vs8_putc(b, ']');
    } else if (rtype == MY_D3DSPR_INPUT) {
        if (c->decl && rnum < VS8_MAX_VREGS && c->decl->vreg_to_in[rnum] >= 0) {
            vs8_puts(b, "IN[");
            vs8_putu(b, (uint32_t)c->decl->vreg_to_in[rnum]);
            vs8_putc(b, ']');
        } else {
            /* Only reachable when decl == NULL: default (0,0,0,1) = IMM[0].wwwx */
            vs8_puts(b, "IMM[0].");
            vs8_putc(b, (sx == 3u) ? 'x' : 'w');
            vs8_putc(b, (sy == 3u) ? 'x' : 'w');
            vs8_putc(b, (sz == 3u) ? 'x' : 'w');
            vs8_putc(b, (sw == 3u) ? 'x' : 'w');
            return;
        }
    } else if (rtype == MY_D3DSPR_TEMP) {
        vs8_puts(b, "TEMP[");
        vs8_putu(b, rnum);
        vs8_putc(b, ']');
    } else {
        /* MY_D3DSPR_CONST (direct) */
        if (rnum < VS8_MAX_CONSTS && c->def_imm[rnum] != 0u) {
            vs8_puts(b, "IMM[");
            vs8_putu(b, (uint32_t)c->def_imm[rnum]);
            vs8_putc(b, ']');
        } else {
            vs8_puts(b, "CONST[1][");
            vs8_putu(b, rnum);
            vs8_putc(b, ']');
        }
    }

    if (!(sx == 0u && sy == 1u && sz == 2u && sw == 3u)) {
        vs8_putc(b, '.');
        vs8_putc(b, swiz_ch[sx]);
        vs8_putc(b, swiz_ch[sy]);
        vs8_putc(b, swiz_ch[sz]);
        vs8_putc(b, swiz_ch[sw]);
    }
}

/* Store staged TEMP[18] (SCR0) vector result to destination d */
static void vs8_store_scr0(vs8_buf_t *b, const vs8_dst_t *d, uint8_t eff_mask)
{
    if (d->kind == VS8_DST_FOG) {
        vs8_puts(b, "MOV TEMP[15].x, TEMP[18].xxxx\n");
    } else if (d->kind == VS8_DST_PTS) {
        vs8_puts(b, "MOV TEMP[16].x, TEMP[18].xxxx\n");
    } else if (d->kind == VS8_DST_REG && eff_mask != 0u) {
        vs8_puts(b, "MOV ");
        vs8_emit_dst(b, d, eff_mask);
        vs8_puts(b, ", TEMP[18]\n");
    }
}

/* ============================================================================
 * Pass 1: Bytecode Validation & Metadata Scan
 * ============================================================================ */

static int vs8_prescan(vs8_compile_ctx_t *c)
{
    uint32_t pc = 1u;
    int      found_end = 0;
    uint32_t r;

    while (pc < c->code_dwords) {
        uint32_t  op_tok = c->code[pc++];
        uint32_t  op     = op_tok & MY_D3DSI_OPCODE_MASK;
        int       nsrcs;
        uint32_t  mrows  = 1u;
        int       is_dp4 = 0;
        int       is_mat;
        uint32_t  dst_tok;
        vs8_dst_t dst;
        uint8_t   eff_mask;
        int       s;

        if (op == MY_D3DSIO_END) {
            found_end = 1;
            break;
        }
        if (op == MY_D3DSIO_NOP) {
            continue;
        }
        if (op == MY_D3DSIO_COMMENT) {
            uint32_t csize = (op_tok & MY_D3DSI_COMMENTSIZE_MASK) >> MY_D3DSI_COMMENTSIZE_SHIFT;
            if (csize > c->code_dwords - pc) {
                return 0;
            }
            pc += csize;
            continue;
        }
        if (op == VS8_D3DSIO_DCL) {
            if (2u > c->code_dwords - pc) {
                return 0;
            }
            pc += 2u;
            continue;
        }
        if (op == MY_D3DSIO_DEF) {
            uint32_t def_dst, drtype, drnum;
            if (5u > c->code_dwords - pc) {
                return 0;
            }
            def_dst = c->code[pc];
            drtype  = (def_dst & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
            drnum   = def_dst & MY_D3DSP_REGNUM_MASK;
            if (drtype != MY_D3DSPR_CONST || drnum >= VS8_MAX_CONSTS) {
                return 0;
            }
            c->def_mask[drnum >> 5] |= (1u << (drnum & 31u));
            c->def_pc[drnum]         = pc + 1u;
            c->info.has_def_consts   = 1u;
            pc += 5u;
            continue;
        }

        nsrcs = vs8_opcode_srcs(op);
        if (nsrcs < 0) {
            return 0;
        }
        if ((uint32_t)(1 + nsrcs) > c->code_dwords - pc) {
            return 0;
        }

        dst_tok = c->code[pc++];
        if (!vs8_decode_dst(dst_tok, op, &dst)) {
            return 0;
        }

        is_mat = vs8_matrix_info(op, &mrows, &is_dp4);

        /* Validate sources BEFORE updating temp_written_ch (self-read safety!) */
        for (s = 0; s < nsrcs; s++) {
            uint32_t src_tok = c->code[pc++];
            uint32_t rows    = (is_mat && s == 1) ? mrows : 1u;
            if (!vs8_validate_src(c, src_tok, rows, op, &dst)) {
                return 0;
            }
        }

        if (dst.kind == VS8_DST_DROP) {
            continue;
        }

        if (is_mat) {
            uint8_t row_mask = (uint8_t)((1u << mrows) - 1u);
            eff_mask = (dst.kind == VS8_DST_FOG || dst.kind == VS8_DST_PTS)
                       ? 0x1u : (uint8_t)(dst.wmask & row_mask);
            if (eff_mask == 0u) {
                continue;
            }
        } else {
            eff_mask = dst.wmask;
        }

        if (dst.kind == VS8_DST_ADDR) {
            c->info.uses_addr = 1u;
        } else if (dst.kind == VS8_DST_FOG) {
            c->info.writes_fog = 1u;
        } else if (dst.kind == VS8_DST_PTS) {
            c->info.writes_pts = 1u;
        } else if (dst.kind == VS8_DST_REG) {
            if (!dst.is_out) {
                if (dst.idx < 12u) {
                    c->temp_written_ch[dst.idx] |= eff_mask;
                } else if (dst.idx == VS8_TEMP_OPOS) {
                    c->opos_written_ch |= eff_mask;
                } else if (dst.idx == VS8_TEMP_OD0) {
                    c->info.writes_od0 = 1u;
                    c->od0_written_ch |= eff_mask;
                } else if (dst.idx == VS8_TEMP_OD1) {
                    c->info.writes_od1 = 1u;
                    c->od1_written_ch |= eff_mask;
                    if ((eff_mask & 0x8u) != 0u) {
                        c->info.writes_od1_a = 1u;
                    }
                }
            } else if (dst.idx >= 4u && dst.idx < 12u) {
                uint32_t t = dst.idx - 4u;
                c->info.tex_out_mask |= (uint8_t)(1u << t);
                c->ot_written_ch[t]  |= eff_mask;
            }
        }
    }

    if (!found_end) {
        return 0;
    }

    /* Compute max_const_used (UBO CONST[1][0..max_c-1]) and aux_const_slot (CONST[0]) */
    if (c->info.uses_addr) {
        c->info.max_const_used = (uint8_t)VS8_MAX_CONSTS;
    } else {
        uint32_t max_c = 0u;
        for (r = 0u; r < VS8_MAX_CONSTS; r++) {
            uint32_t widx = r >> 5;
            uint32_t wbit = 1u << (r & 31u);
            if (((c->const_direct_mask[widx] & ~c->def_mask[widx]) & wbit) != 0u) {
                max_c = r + 1u;
            }
        }
        c->info.max_const_used = (uint8_t)max_c;
    }
    c->info.aux_const_slot = 0u;

    return 1;
}

/* ============================================================================
 * TGSI Header & Prologue Emission
 * ============================================================================ */

static void vs8_emit_header_and_prologue(vs8_compile_ctx_t *c)
{
    vs8_buf_t *b = &c->b;
    uint32_t   num_in;
    uint32_t   next_out;
    uint32_t   next_imm;
    uint32_t   i;

    num_in = (c->decl && c->decl->num_elems > 0u) ? c->decl->num_elems : 1u;

    /*
     * Always emit oT0..oT7 (GENERIC[1..8]) initialized to (0,0,0,1) unless
     * full-mask written, so pairing vs_1_0/vs_1_1 with 7/8-stage FFP FS or
     * ps_1_4 never links against uninitialized VirGL emit_match_interfaces outs.
     */
    c->num_tex_outs = 8u;

    next_out = 4u + (uint32_t)c->num_tex_outs;
    if (c->info.writes_pts) {
        c->psize_out_idx = (uint8_t)(next_out++);
    }
    c->clipv_out_idx = (uint8_t)(next_out++);

    vs8_puts(b, "VERT\n");

    for (i = 0u; i < num_in; i++) {
        vs8_puts(b, "DCL IN[");
        vs8_putu(b, i);
        vs8_puts(b, "]\n");
    }

    vs8_puts(b, "DCL OUT[0], POSITION\n"
                "DCL OUT[1], COLOR[0]\n"
                "DCL OUT[2], COLOR[1]\n"
                "DCL OUT[3], GENERIC[0]\n");

    for (i = 0u; i < (uint32_t)c->num_tex_outs; i++) {
        vs8_puts(b, "DCL OUT[");
        vs8_putu(b, 4u + i);
        vs8_puts(b, "], GENERIC[");
        vs8_putu(b, 1u + i);
        vs8_puts(b, "]\n");
    }

    if (c->info.writes_pts) {
        vs8_puts(b, "DCL OUT[");
        vs8_putu(b, (uint32_t)c->psize_out_idx);
        vs8_puts(b, "], PSIZE\n");
    }

    vs8_puts(b, "DCL OUT[");
    vs8_putu(b, (uint32_t)c->clipv_out_idx);
    vs8_puts(b, "], CLIPVERTEX\n");

    vs8_puts(b, "DCL CONST[0]\n");
    if (c->info.max_const_used == 1u) {
        vs8_puts(b, "DCL CONST[1][0]\n");
    } else if (c->info.max_const_used > 1u) {
        vs8_puts(b, "DCL CONST[1][0..");
        vs8_putu(b, (uint32_t)c->info.max_const_used - 1u);
        vs8_puts(b, "]\n");
    }

    if (c->has_rel) {
        vs8_puts(b, "DCL ADDR[0]\n");
        vs8_puts(b, "DCL TEMP[0..23]\n");
    } else {
        vs8_puts(b, "DCL TEMP[0..20]\n");
    }

    /* Fixed immediates */
    vs8_puts(b, "IMM[0] FLT32 { 1.0, 2.0, 0.5, 0.0 }\n"
                "IMM[1] FLT32 { 95.0, 96.0, 0.0, 0.0 }\n"
                "IMM[2] FLT32 { 3.4e+38, 127.9961, 1.2e-38, 127.0 }\n");

    next_imm = VS8_IMM_DYNAMIC_BASE;
    c->rel_imm_base = (uint8_t)next_imm;

    /* Packed non-zero relative constant offsets (4 float offsets per IMM) */
    if (c->has_rel) {
        uint32_t pack[4] = { 0u, 0u, 0u, 0u };
        uint32_t pcnt = 0u;
        for (i = 1u; i < VS8_MAX_CONSTS; i++) {
            if ((c->rel_off_mask[i >> 5] & (1u << (i & 31u))) != 0u) {
                pack[pcnt++] = i;
                if (pcnt == 4u) {
                    vs8_puts(b, "IMM[");
                    vs8_putu(b, next_imm++);
                    vs8_puts(b, "] FLT32 { ");
                    vs8_putu(b, pack[0]); vs8_puts(b, ".0, ");
                    vs8_putu(b, pack[1]); vs8_puts(b, ".0, ");
                    vs8_putu(b, pack[2]); vs8_puts(b, ".0, ");
                    vs8_putu(b, pack[3]); vs8_puts(b, ".0 }\n");
                    pcnt = 0u;
                }
            }
        }
        if (pcnt > 0u) {
            uint32_t j;
            vs8_puts(b, "IMM[");
            vs8_putu(b, next_imm++);
            vs8_puts(b, "] FLT32 { ");
            for (j = 0u; j < 4u; j++) {
                if (j > 0u) {
                    vs8_puts(b, ", ");
                }
                vs8_putu(b, (j < pcnt) ? pack[j] : 0u);
                vs8_puts(b, ".0");
            }
            vs8_puts(b, " }\n");
        }
    }

    /* Inline D3DSIO_DEF constant overrides -> IMM[next_imm++] */
    if (c->info.has_def_consts) {
        for (i = 0u; i < VS8_MAX_CONSTS; i++) {
            if ((c->def_mask[i >> 5] & (1u << (i & 31u))) != 0u) {
                uint32_t fpc = c->def_pc[i];
                c->def_imm[i] = (uint8_t)next_imm;
                vs8_puts(b, "IMM[");
                vs8_putu(b, next_imm++);
                vs8_puts(b, "] FLT32 { ");
                vs8_putf(b, c->code[fpc + 0u]); vs8_puts(b, ", ");
                vs8_putf(b, c->code[fpc + 1u]); vs8_puts(b, ", ");
                vs8_putf(b, c->code[fpc + 2u]); vs8_puts(b, ", ");
                vs8_putf(b, c->code[fpc + 3u]); vs8_puts(b, " }\n");
            }
        }
    }

    /* ---- Prologue: initialize only temps/outputs that can be read or partially unwritten ---- */
    for (i = 0u; i < 12u; i++) {
        if ((c->temp_needs_init & (uint16_t)(1u << i)) != 0u) {
            vs8_puts(b, "MOV TEMP[");
            vs8_putu(b, i);
            vs8_puts(b, "], IMM[0].wwww\n");
        }
    }
    if (c->info.uses_addr) {
        vs8_puts(b, "MOV TEMP[17].x, IMM[0].wwww\n");
    }
    if (c->opos_written_ch != 0xFu) {
        vs8_puts(b, "MOV TEMP[12], IMM[0].wwwx\n");
    }
    if (c->info.writes_od0 && c->od0_written_ch != 0xFu) {
        vs8_puts(b, "MOV TEMP[13], IMM[0].xxxx\n");
    }
    if (c->info.writes_od1 && c->od1_written_ch != 0xFu) {
        vs8_puts(b, "MOV TEMP[14], IMM[0].wwwx\n");
    }
    for (i = 0u; i < (uint32_t)c->num_tex_outs; i++) {
        if (c->ot_written_ch[i] != 0xFu) {
            vs8_puts(b, "MOV OUT[");
            vs8_putu(b, 4u + i);
            vs8_puts(b, "], IMM[0].wwwx\n");
        }
    }
}

/* ============================================================================
 * Pass 2: Instruction Emission
 * ============================================================================ */

static const char *vs8_binop_name(uint32_t op)
{
    switch (op) {
    case MY_D3DSIO_ADD: return "ADD";
    case MY_D3DSIO_SUB: return "SUB";
    case MY_D3DSIO_MUL: return "MUL";
    case MY_D3DSIO_DP3: return "DP3";
    case MY_D3DSIO_DP4: return "DP4";
    case MY_D3DSIO_MIN: return "MIN";
    case MY_D3DSIO_MAX: return "MAX";
    case MY_D3DSIO_SLT: return "SLT";
    case MY_D3DSIO_SGE: return "SGE";
    default:            return "";
    }
}

static void vs8_emit_inst(vs8_compile_ctx_t *c, uint32_t op, const vs8_dst_t *d,
                          const uint32_t *srcs, int nsrcs)
{
    vs8_buf_t *b = &c->b;
    uint32_t   mrows  = 0u;
    int        is_dp4 = 0;
    int        rel_tmp[3] = { -1, -1, -1 };
    int        s;

    if (d->kind == VS8_DST_DROP) {
        return;
    }

    /* Matrix macros (m4x4, m4x3, m3x4, m3x3, m3x2) */
    if (vs8_matrix_info(op, &mrows, &is_dp4)) {
        static const char ch_row[4] = { 'x', 'y', 'z', 'w' };
        uint8_t  row_mask = (uint8_t)((1u << mrows) - 1u);
        uint8_t  eff_mask = (d->kind == VS8_DST_FOG || d->kind == VS8_DST_PTS)
                            ? 0x1u : (uint8_t)(d->wmask & row_mask);
        int      s0_rel   = vs8_is_rel_const(srcs[0]);
        int      s1_rel   = vs8_is_rel_const(srcs[1]);
        uint32_t s1_base  = srcs[1] & MY_D3DSP_REGNUM_MASK;
        int      can_direct = 0;
        uint32_t target_tmp;
        uint32_t r;

        if (eff_mask == 0u) {
            return;
        }

        /* Skip SCR0 staging when dst is a TEMP that does not alias src0 or src1 */
        if (d->kind == VS8_DST_FOG || d->kind == VS8_DST_PTS) {
            can_direct = 1;
        } else if (d->kind == VS8_DST_REG && !d->is_out) {
            uint32_t rt0 = (srcs[0] & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
            uint32_t rn0 = srcs[0] & MY_D3DSP_REGNUM_MASK;
            uint32_t rt1 = (srcs[1] & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
            int alias0   = (rt0 == MY_D3DSPR_TEMP && rn0 == d->idx);
            int alias1   = (rt1 == MY_D3DSPR_TEMP && d->idx >= s1_base && d->idx < s1_base + mrows);
            if (!alias0 && !alias1) {
                can_direct = 1;
            }
        }

        if (s0_rel) {
            vs8_emit_load_rel(c, srcs[0] & MY_D3DSP_REGNUM_MASK, VS8_TEMP_REL0);
        }

        target_tmp = can_direct ? d->idx : VS8_TEMP_SCR0;
        for (r = 0u; r < mrows; r++) {
            if ((eff_mask & (uint8_t)(1u << r)) == 0u) {
                continue;
            }
            if (s1_rel) {
                vs8_emit_load_rel(c, s1_base + r, VS8_TEMP_REL1);
            }
            vs8_puts(b, is_dp4 ? "DP4 TEMP[" : "DP3 TEMP[");
            vs8_putu(b, target_tmp);
            vs8_puts(b, "].");
            vs8_putc(b, ch_row[r]);
            vs8_puts(b, ", ");
            vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, s0_rel ? (int)VS8_TEMP_REL0 : -1);
            vs8_puts(b, ", ");
            vs8_emit_src(c, b, srcs[1], r, VS8_SCALAR_NONE, 0, s1_rel ? (int)VS8_TEMP_REL1 : -1);
            vs8_putc(b, '\n');
        }
        if (!can_direct) {
            vs8_store_scr0(b, d, eff_mask);
        }
        return;
    }

    /* Stage any relative constant sources into REL0..REL2 before emitting the op */
    for (s = 0; s < nsrcs; s++) {
        if (vs8_is_rel_const(srcs[s])) {
            uint32_t rt = VS8_TEMP_REL0 + (uint32_t)s;
            vs8_emit_load_rel(c, srcs[s] & MY_D3DSP_REGNUM_MASK, rt);
            rel_tmp[s] = (int)rt;
        }
    }

    /* Address register load: mov a0.x, src -> exact floor(src.x) in TEMP[17].x */
    if (d->kind == VS8_DST_ADDR) {
        vs8_puts(b, "FLR TEMP[17].x, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_X, 0, rel_tmp[0]);
        vs8_putc(b, '\n');
        return;
    }

    switch (op) {
    case MY_D3DSIO_MOV:
        vs8_puts(b, "MOV ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[0], 0u,
                     (d->kind == VS8_DST_FOG || d->kind == VS8_DST_PTS)
                     ? VS8_SCALAR_X : VS8_SCALAR_NONE,
                     0, rel_tmp[0]);
        vs8_putc(b, '\n');
        break;

    case MY_D3DSIO_FRC:
        vs8_puts(b, "FRC ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[0], 0u,
                     (d->kind == VS8_DST_FOG || d->kind == VS8_DST_PTS)
                     ? VS8_SCALAR_X : VS8_SCALAR_NONE,
                     0, rel_tmp[0]);
        vs8_putc(b, '\n');
        break;

    case MY_D3DSIO_RCP:
        /* Guard |s| < 1.2e-38 -> +/-3.4e38 (+3.4e38 when s >= 0) using boolean CMP
         * (avoids GLSL LRP(a, +3.4e38, -3.4e38) float subtraction overflow -> +INF -> 0*INF = NaN!) */
        vs8_puts(b, "MOV TEMP[19].x, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_W, 0, rel_tmp[0]);
        vs8_puts(b, "\nABS TEMP[19].y, TEMP[19].xxxx\n"
                    "SUB TEMP[19].z, TEMP[19].yyyy, IMM[2].zzzz\n"
                    "CMP TEMP[19].w, TEMP[19].zzzz, IMM[0].xxxx, TEMP[19].xxxx\n"
                    "RCP TEMP[18].x, TEMP[19].wwww\n"
                    "CMP TEMP[19].y, TEMP[19].xxxx, -IMM[2].xxxx, IMM[2].xxxx\n"
                    "CMP ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", TEMP[19].zzzz, TEMP[19].yyyy, TEMP[18].xxxx\n");
        break;

    case MY_D3DSIO_RSQ:
        /* 1/sqrt(|s|) with |s| < 1.2e-38 -> +3.4e38 using boolean CMP (no LRP overflow/NaN) */
        vs8_puts(b, "ABS TEMP[19].x, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_W, 1, rel_tmp[0]);
        vs8_puts(b, "\nSUB TEMP[19].y, TEMP[19].xxxx, IMM[2].zzzz\n"
                    "CMP TEMP[19].z, TEMP[19].yyyy, IMM[0].xxxx, TEMP[19].xxxx\n"
                    "RSQ TEMP[18].x, TEMP[19].zzzz\n"
                    "CMP ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", TEMP[19].yyyy, IMM[2].xxxx, TEMP[18].xxxx\n");
        break;

    case MY_D3DSIO_EXP:
        /* Full-precision vs_1_1 EXP: replicated scalar 2^s across all written channels */
        vs8_puts(b, "EX2 ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_W, 0, rel_tmp[0]);
        vs8_putc(b, '\n');
        break;

    case MY_D3DSIO_EXPP:
        /* Partial-precision vs_1_1 EXPP: { 2^floor(s), s - floor(s), 2^s, 1.0 } */
        vs8_puts(b, "MOV TEMP[19].x, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_W, 0, rel_tmp[0]);
        vs8_puts(b, "\nFLR TEMP[19].y, TEMP[19].xxxx\n"
                    "EX2 TEMP[18].x, TEMP[19].yyyy\n"
                    "SUB TEMP[18].y, TEMP[19].xxxx, TEMP[19].yyyy\n"
                    "EX2 TEMP[18].z, TEMP[19].xxxx\n"
                    "MOV TEMP[18].w, IMM[0].xxxx\n");
        vs8_store_scr0(b, d, d->wmask);
        break;

    case MY_D3DSIO_LOG:
    case MY_D3DSIO_LOGP:
        /* Replicated scalar log2(|s|) with |s| < 1.2e-38 -> -3.4e38 using boolean CMP */
        vs8_puts(b, "ABS TEMP[19].x, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_W, 1, rel_tmp[0]);
        vs8_puts(b, "\nSUB TEMP[19].y, TEMP[19].xxxx, IMM[2].zzzz\n"
                    "CMP TEMP[19].z, TEMP[19].yyyy, IMM[0].xxxx, TEMP[19].xxxx\n"
                    "LG2 TEMP[18].x, TEMP[19].zzzz\n"
                    "CMP ");
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", TEMP[19].yyyy, -IMM[2].xxxx, TEMP[18].xxxx\n");
        break;

    case MY_D3DSIO_LIT:
        /*
         * Safe lowered LIT (avoids GLSL pow(0, <=0) NaN & raw TGSI LIT step(0,0) bug):
         *   dest = (1.0, max(s.x, 0.0), (s.x > 0 && s.y > 0) ? exp2(min(log2(max(s.y, 1.2e-38)) * clamp(s.w, -127.9961, 127.9961), 127.0)) : 0.0, 1.0)
         */
        vs8_puts(b, "MOV TEMP[19].xyw, ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, rel_tmp[0]);
        vs8_puts(b, "\nMOV TEMP[18], IMM[0].xwwx\n"
                    "MAX TEMP[18].y, TEMP[19].xxxx, IMM[0].wwww\n"
                    "MAX TEMP[19].w, TEMP[19].wwww, -IMM[2].yyyy\n"
                    "MIN TEMP[19].w, TEMP[19].wwww, IMM[2].yyyy\n"
                    "SLT TEMP[20].x, IMM[0].wwww, TEMP[19].xxxx\n"
                    "SLT TEMP[20].y, IMM[0].wwww, TEMP[19].yyyy\n"
                    "MUL TEMP[20].x, TEMP[20].xxxx, TEMP[20].yyyy\n"
                    "MAX TEMP[20].y, TEMP[19].yyyy, IMM[2].zzzz\n"
                    "LG2 TEMP[20].y, TEMP[20].yyyy\n"
                    "MUL TEMP[20].y, TEMP[20].yyyy, TEMP[19].wwww\n"
                    "MIN TEMP[20].y, TEMP[20].yyyy, IMM[2].wwww\n"
                    "EX2 TEMP[20].y, TEMP[20].yyyy\n"
                    "MUL TEMP[18].z, TEMP[20].xxxx, TEMP[20].yyyy\n");
        vs8_store_scr0(b, d, d->wmask);
        break;

    case MY_D3DSIO_DST:
        /* VirGL TGSI_OPCODE_DST lacks writemask handling -> stage unless full TEMP */
        if (d->kind == VS8_DST_REG && !d->is_out && d->wmask == 0xFu) {
            vs8_puts(b, "DST ");
            vs8_emit_dst(b, d, 0u);
            vs8_puts(b, ", ");
            vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, rel_tmp[0]);
            vs8_puts(b, ", ");
            vs8_emit_src(c, b, srcs[1], 0u, VS8_SCALAR_NONE, 0, rel_tmp[1]);
            vs8_putc(b, '\n');
        } else {
            vs8_puts(b, "DST TEMP[18], ");
            vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, rel_tmp[0]);
            vs8_puts(b, ", ");
            vs8_emit_src(c, b, srcs[1], 0u, VS8_SCALAR_NONE, 0, rel_tmp[1]);
            vs8_putc(b, '\n');
            vs8_store_scr0(b, d, d->wmask);
        }
        break;

    case MY_D3DSIO_ADD:
    case MY_D3DSIO_SUB:
    case MY_D3DSIO_MUL:
    case MY_D3DSIO_DP3:
    case MY_D3DSIO_DP4:
    case MY_D3DSIO_MIN:
    case MY_D3DSIO_MAX:
    case MY_D3DSIO_SLT:
    case MY_D3DSIO_SGE: {
        const char *mnem = vs8_binop_name(op);
        vs8_puts(b, mnem);
        vs8_putc(b, ' ');
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, rel_tmp[0]);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[1], 0u, VS8_SCALAR_NONE, 0, rel_tmp[1]);
        vs8_putc(b, '\n');
        break;
    }

    case MY_D3DSIO_MAD:
    case MY_D3DSIO_LRP: {
        const char *mnem = (op == MY_D3DSIO_MAD) ? "MAD" : "LRP";
        vs8_puts(b, mnem);
        vs8_putc(b, ' ');
        vs8_emit_dst(b, d, 0u);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[0], 0u, VS8_SCALAR_NONE, 0, rel_tmp[0]);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[1], 0u, VS8_SCALAR_NONE, 0, rel_tmp[1]);
        vs8_puts(b, ", ");
        vs8_emit_src(c, b, srcs[2], 0u, VS8_SCALAR_NONE, 0, rel_tmp[2]);
        vs8_putc(b, '\n');
        break;
    }

    default:
        break;
    }
}

/* ============================================================================
 * Epilogue Emission
 * ============================================================================ */

static void vs8_emit_epilogue(vs8_compile_ctx_t *c)
{
    vs8_buf_t *b   = &c->b;
    uint32_t   aux = (uint32_t)c->info.aux_const_slot;

    /* 1. CLIPVERTEX receives exact D3D clip-space oPos BEFORE Z remap & half-pixel shift */
    vs8_puts(b, "MOV OUT[");
    vs8_putu(b, (uint32_t)c->clipv_out_idx);
    vs8_puts(b, "], TEMP[12]\n");

    /* 2. D3D->GL Z remap (z_gl = 2*z - w) + half-pixel center fix (xy += w * CONST[aux].xy) */
    vs8_puts(b, "MAD TEMP[12].z, TEMP[12].zzzz, IMM[0].yyyy, -TEMP[12].wwww\n"
                "MAD TEMP[12].xy, TEMP[12].wwww, CONST[");
    vs8_putu(b, aux);
    vs8_puts(b, "].xyyy, TEMP[12].xyyy\n");

    /* 3. PSIZE clamp to [CONST[aux].z, CONST[aux].w] + zero-size particle off-clip cull */
    if (c->info.writes_pts) {
        vs8_puts(b, "MAX TEMP[16].x, TEMP[16].xxxx, CONST[");
        vs8_putu(b, aux);
        vs8_puts(b, "].zzzz\nMIN TEMP[16].x, TEMP[16].xxxx, CONST[");
        vs8_putu(b, aux);
        vs8_puts(b, "].wwww\nMOV OUT[");
        vs8_putu(b, (uint32_t)c->psize_out_idx);
        vs8_puts(b, "].x, TEMP[16].xxxx\n"
                    "CMP TEMP[12], -TEMP[16].xxxx, TEMP[12], IMM[0].yyyx\n");
    }

    /* 4. Final POSITION output */
    vs8_puts(b, "MOV OUT[0], TEMP[12]\n");

    /* 5. oD0 -> OUT[1] COLOR[0] */
    if (c->info.writes_od0) {
        vs8_puts(b, "MOV_SAT OUT[1], TEMP[13]\n");
    } else {
        vs8_puts(b, "MOV OUT[1], IMM[0].xxxx\n");
    }

    /* 6. oD1 -> OUT[2] COLOR[1] (full RGBA) */
    if (c->info.writes_od1) {
        vs8_puts(b, "MOV_SAT OUT[2], TEMP[14]\n");
    } else {
        vs8_puts(b, "MOV OUT[2], IMM[0].wwwx\n");
    }

    /* 7. oFog -> OUT[3] GENERIC[0] (replicated scalar; fallback to oD1.a if written, else 0.0) */
    if (c->info.writes_fog) {
        vs8_puts(b, "MOV_SAT OUT[3], TEMP[15].xxxx\n");
    } else if (c->info.writes_od1_a) {
        vs8_puts(b, "MOV_SAT OUT[3], TEMP[14].wwww\n");
    } else {
        vs8_puts(b, "MOV OUT[3], IMM[0].wwww\n");
    }

    vs8_puts(b, "END\n");
}

/* ============================================================================
 * Public Entry Point: vs_1_0 / vs_1_1 -> TGSI VERT Compiler
 * ============================================================================ */

int viogpu_vs8_compile(const uint32_t *code, uint32_t code_dwords,
                       const vs8_decl_t *decl, int emit_psize_out,
                       char *out_tgsi, uint32_t out_cap, vs8_info_t *info)
{
    vs8_compile_ctx_t ctx;
    uint32_t          ver, maj, min;
    uint32_t          pc;

    (void)emit_psize_out;

    if (!code || code_dwords < 2u || !out_tgsi || out_cap < 16u) {
        return 0;
    }
    if (decl && decl->num_elems > VS8_MAX_ELEMS) {
        return 0;
    }

    ver = code[0];
    if ((ver & 0xFFFF0000UL) != 0xFFFE0000UL) {
        return 0;
    }
    maj = (ver >> 8) & 0xFFu;
    min = ver & 0xFFu;
    if (maj != 1u || min > 1u) {
        return 0;
    }

    vs8_zero(&ctx, (uint32_t)sizeof(ctx));
    ctx.code         = code;
    ctx.code_dwords  = code_dwords;
    ctx.decl         = decl;
    ctx.info.version = ver;

    /* Pass 1: Validate bytecode, collect DEF/rel_off/output/temp metadata */
    if (!vs8_prescan(&ctx)) {
        return 0;
    }

    vs8_buf_init(&ctx.b, out_tgsi, out_cap);

    /* Header & Prologue */
    vs8_emit_header_and_prologue(&ctx);

    /* Pass 2: Translate vs_1_0 / vs_1_1 instructions */
    pc = 1u;
    while (pc < code_dwords && !ctx.b.overflow) {
        uint32_t  op_tok = code[pc++];
        uint32_t  op     = op_tok & MY_D3DSI_OPCODE_MASK;
        int       nsrcs;
        uint32_t  dst_tok;
        uint32_t  srcs[3];
        vs8_dst_t dst;
        int       s;

        if (op == MY_D3DSIO_END) {
            break;
        }
        if (op == MY_D3DSIO_NOP) {
            continue;
        }
        if (op == MY_D3DSIO_COMMENT) {
            uint32_t csize = (op_tok & MY_D3DSI_COMMENTSIZE_MASK) >> MY_D3DSI_COMMENTSIZE_SHIFT;
            pc += csize;
            continue;
        }
        if (op == VS8_D3DSIO_DCL) {
            pc += 2u;
            continue;
        }
        if (op == MY_D3DSIO_DEF) {
            pc += 5u;
            continue;
        }

        nsrcs   = vs8_opcode_srcs(op);
        dst_tok = code[pc++];
        vs8_decode_dst(dst_tok, op, &dst);
        for (s = 0; s < nsrcs; s++) {
            srcs[s] = code[pc++];
        }

        vs8_emit_inst(&ctx, op, &dst, srcs, nsrcs);
    }

    /* Epilogue */
    vs8_emit_epilogue(&ctx);

    if (ctx.b.overflow) {
        out_tgsi[0] = '\0';
        return 0;
    }

    out_tgsi[ctx.b.pos] = '\0';
    ctx.info.out_len    = ctx.b.pos;
    if (info) {
        *info = ctx.info;
    }
    return 1;
}

uint32_t viogpu_vs8_extract_defs(const uint32_t *code, uint32_t code_dwords,
                                 vs8_decl_consts_t *out_defs)
{
    uint32_t ver, maj, min;
    uint32_t pc;
    uint32_t count = 0u;

    if (!out_defs) {
        return 0u;
    }
    out_defs->const_mask[0] = 0u;
    out_defs->const_mask[1] = 0u;
    out_defs->const_mask[2] = 0u;

    if (!code || code_dwords < 2u) {
        return 0u;
    }

    ver = code[0];
    if ((ver & 0xFFFF0000UL) != 0xFFFE0000UL) {
        return 0u;
    }
    maj = (ver >> 8) & 0xFFu;
    min = ver & 0xFFu;
    if (maj != 1u || min > 1u) {
        return 0u;
    }

    pc = 1u;
    while (pc < code_dwords) {
        uint32_t op_tok = code[pc++];
        uint32_t op     = op_tok & MY_D3DSI_OPCODE_MASK;
        int      nsrcs;

        if (op == MY_D3DSIO_END) {
            break;
        }
        if (op == MY_D3DSIO_NOP) {
            continue;
        }
        if (op == MY_D3DSIO_COMMENT) {
            uint32_t csize = (op_tok & MY_D3DSI_COMMENTSIZE_MASK) >> MY_D3DSI_COMMENTSIZE_SHIFT;
            if (csize > code_dwords - pc) {
                break;
            }
            pc += csize;
            continue;
        }
        if (op == VS8_D3DSIO_DCL) {
            if (2u > code_dwords - pc) {
                break;
            }
            pc += 2u;
            continue;
        }
        if (op == MY_D3DSIO_DEF) {
            uint32_t def_dst, drtype, drnum;
            if (5u > code_dwords - pc) {
                break;
            }
            def_dst = code[pc];
            drtype  = (def_dst & MY_D3DSP_REGTYPE_MASK) >> MY_D3DSP_REGTYPE_SHIFT;
            drnum   = def_dst & MY_D3DSP_REGNUM_MASK;
            if (drtype == MY_D3DSPR_CONST && drnum < VS8_MAX_CONSTS) {
                uint32_t widx = drnum >> 5;
                uint32_t wbit = 1u << (drnum & 31u);
                if ((out_defs->const_mask[widx] & wbit) == 0u) {
                    out_defs->const_mask[widx] |= wbit;
                    count++;
                }
                out_defs->const_vals[drnum][0] = vs8_u32_to_f32(code[pc + 1u]);
                out_defs->const_vals[drnum][1] = vs8_u32_to_f32(code[pc + 2u]);
                out_defs->const_vals[drnum][2] = vs8_u32_to_f32(code[pc + 3u]);
                out_defs->const_vals[drnum][3] = vs8_u32_to_f32(code[pc + 4u]);
            }
            pc += 5u;
            continue;
        }

        nsrcs = vs8_opcode_srcs(op);
        if (nsrcs < 0 || (uint32_t)(1 + nsrcs) > code_dwords - pc) {
            break;
        }
        pc += (uint32_t)(1 + nsrcs);
    }

    return count;
}
