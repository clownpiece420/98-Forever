/*
 * viogpu_ps8.c - DirectX 8.0/8.1 Pixel Shader (ps_1_0..ps_1_4) -> Gallium TGSI FRAG Compiler
 *
 * Self-contained, zero-CRT, Win98SE stack-safe (<512B max stack frame) compiler
 * producing VirGL 1.2.0 / Gallium TGSI FRAG shader text matching the exact varying
 * and constant ABI of viogpud3d.c & viogpu_vs8.c.
 *
 * Unified VS <-> FS Varying ABI:
 *   COLOR[0], COLOR            : v0 (diffuse RGBA, honors flatshade)
 *   COLOR[1], COLOR            : v1 (specular RGBA, full 4 channels, honors flatshade)
 *   GENERIC[0], PERSPECTIVE    : oFog (.w) / FF VS W-fog (.w)
 *   GENERIC[1..6], PERSPECTIVE : t0..t5 (6 texture coordinates for ps_1_0..1_4)
 *   POSITION, LINEAR           : gl_FragCoord (table Z/W fog)
 *
 * TEMP register allocation:
 *   TEMP[0..5]   : DX8 r0..r5 (r0..r1 in ps_1_0..1_3; r0..r5 in ps_1_4)
 *   TEMP[6..9]   : DX8 t0..t3 writable texture registers (ps_1_0..1_3 only)
 *   TEMP[10..12] : source operand 0..2 scratch registers
 *   TEMP[13]     : ALU / texture op result & math scratch
 *   TEMP[14]     : co-issue deferred result / texm3x3vspec eye vector E
 *   TEMP[15]     : texm3x2* / texm3x3* matrix row accumulator (row0, row1, row2, 1)
 *
 * IMM register allocation:
 *   IMM[0] = { 1.0, 2.0, 0.5, 0.0 }
 *   IMM[1] = { 4.0, 8.0, 0.25, 0.125 }
 *   IMM[2] = { -1.0, -2.0, 1.0e-12, -1.44269504 }
 *   IMM[3] = { 100.0, 1.9921875, -8.0, 0.0 }
 *   IMM[4+] = inline `def cN, x, y, z, w` constants (clamped [-1, 1], phase-tracked for ps_1_4)
 *
 * CONST register layout:
 *   CONST[0..7]   : runtime c0..c7
 *   If uses_bump_mask != 0 (fog_const_base = 20):
 *     CONST[8..13]  : stage 0..5 bump env matrix (M00, M01, M10, M11)
 *     CONST[14..19] : stage 0..5 bump luminance (lscale, loffset, 0, 0)
 *     CONST[20]     : fog color (r, g, b, 1.0)
 *     CONST[21]     : fog params (fog_end, inv_range, density, 0.0)
 *   If uses_bump_mask == 0 (fog_const_base = 8):
 *     CONST[8]      : fog color (r, g, b, 1.0)
 *     CONST[9]      : fog params (fog_end, inv_range, density, 0.0)
 */

#include <stdint.h>
#include "viogpu_ps8.h"

/* ============================================================================
 * DX8 Pixel Shader Bytecode Token Constants (exact match to viogpu_d3d8_ddi.h)
 * Defined locally so this translation unit compiles standalone on MinGW & Linux
 * with zero dependency on <windows.h> / <ddrawi.h>.
 * ============================================================================ */
#define PS8_VER_1_0                 0xFFFF0100UL
#define PS8_VER_1_1                 0xFFFF0101UL
#define PS8_VER_1_2                 0xFFFF0102UL
#define PS8_VER_1_3                 0xFFFF0103UL
#define PS8_VER_1_4                 0xFFFF0104UL

#define PS8_D3DSI_OPCODE_MASK       0x0000FFFFUL
#define PS8_D3DSI_COISSUE           0x40000000UL
#define PS8_D3DSI_COMMENTSIZE_SHIFT 16u
#define PS8_D3DSI_COMMENTSIZE_MASK  (0x7FFFUL << 16)

#define PS8_D3DSIO_NOP              0u
#define PS8_D3DSIO_MOV              1u
#define PS8_D3DSIO_ADD              2u
#define PS8_D3DSIO_SUB              3u
#define PS8_D3DSIO_MAD              4u
#define PS8_D3DSIO_MUL              5u
#define PS8_D3DSIO_DP3              8u
#define PS8_D3DSIO_DP4              9u
#define PS8_D3DSIO_LRP              18u
#define PS8_D3DSIO_TEXCOORD         64u
#define PS8_D3DSIO_TEXKILL          65u
#define PS8_D3DSIO_TEX              66u
#define PS8_D3DSIO_TEXBEM           67u
#define PS8_D3DSIO_TEXBEML          68u
#define PS8_D3DSIO_TEXREG2AR        69u
#define PS8_D3DSIO_TEXREG2GB        70u
#define PS8_D3DSIO_TEXM3x2PAD       71u
#define PS8_D3DSIO_TEXM3x2TEX       72u
#define PS8_D3DSIO_TEXM3x3PAD       73u
#define PS8_D3DSIO_TEXM3x3TEX       74u
#define PS8_D3DSIO_TEXM3x3DIFF      75u
#define PS8_D3DSIO_TEXM3x3SPEC      76u
#define PS8_D3DSIO_TEXM3x3VSPEC     77u
#define PS8_D3DSIO_CND              80u
#define PS8_D3DSIO_DEF              81u
#define PS8_D3DSIO_TEXREG2RGB       82u
#define PS8_D3DSIO_TEXDP3TEX        83u
#define PS8_D3DSIO_TEXM3x2DEPTH     84u
#define PS8_D3DSIO_TEXDP3           85u
#define PS8_D3DSIO_TEXM3x3          86u
#define PS8_D3DSIO_TEXDEPTH         87u
#define PS8_D3DSIO_CMP              88u
#define PS8_D3DSIO_BEM              89u
#define PS8_D3DSIO_PHASE            0xFFFDu
#define PS8_D3DSIO_COMMENT          0xFFFEu
#define PS8_D3DSIO_END              0xFFFFu

#define PS8_D3DSP_REGNUM_MASK       0x000007FFUL
#define PS8_D3DSP_REGTYPE_SHIFT     28u
#define PS8_D3DSP_REGTYPE_MASK      (0x7UL << 28)
#define PS8_D3DSPR_TEMP             0u
#define PS8_D3DSPR_INPUT            1u
#define PS8_D3DSPR_CONST            2u
#define PS8_D3DSPR_TEXTURE          3u

#define PS8_D3DSP_WRITEMASK_SHIFT   16u
#define PS8_D3DSP_WRITEMASK_MASK    0x000F0000UL
#define PS8_D3DSPDM_SATURATE        (1UL << 20)
#define PS8_D3DSP_DSTSHIFT_SHIFT    24u
#define PS8_D3DSP_DSTSHIFT_MASK     (0xFUL << 24)

#define PS8_D3DSP_SWIZZLE_SHIFT     16u
#define PS8_D3DSP_SWIZZLE_MASK      (0xFFUL << 16)
#define PS8_D3DSP_SRCMOD_SHIFT      24u
#define PS8_D3DSP_SRCMOD_MASK       (0xFUL << 24)

#define PS8_D3DSPSM_NONE            0u
#define PS8_D3DSPSM_NEG             1u
#define PS8_D3DSPSM_BIAS            2u
#define PS8_D3DSPSM_BIASNEG         3u
#define PS8_D3DSPSM_SIGN            4u
#define PS8_D3DSPSM_SIGNNEG         5u
#define PS8_D3DSPSM_COMP            6u
#define PS8_D3DSPSM_X2              7u
#define PS8_D3DSPSM_X2NEG           8u
#define PS8_D3DSPSM_DZ              9u
#define PS8_D3DSPSM_DW              10u

#define PS8_MAX_DEFS                32u
#define PS8_DEF_IMM_BASE            4u

/* Scratch TEMP indices */
#define PS8_T_SRC0                  10u
#define PS8_T_SRC1                  11u
#define PS8_T_SRC2                  12u
#define PS8_T_RES                   13u
#define PS8_T_DEFER                 14u
#define PS8_T_M3                    15u

/* ============================================================================
 * Zero-CRT String / TGSI Buffer Helpers
 * ============================================================================ */
typedef struct {
    char    *buf;
    uint32_t len;
    uint32_t cap;
    int      overflow;
} ps8_buf_t;

static void pb_init(ps8_buf_t *pb, char *buf, uint32_t cap) {
    pb->buf = buf;
    pb->len = 0u;
    pb->cap = cap;
    pb->overflow = 0;
    if (cap > 0u) buf[0] = '\0';
}

static void pb_putc(ps8_buf_t *pb, char ch) {
    if (pb->len + 1u < pb->cap) {
        pb->buf[pb->len++] = ch;
        pb->buf[pb->len] = '\0';
    } else {
        pb->overflow = 1;
    }
}

static void pb_puts(ps8_buf_t *pb, const char *s) {
    while (*s) {
        if (pb->len + 1u < pb->cap) {
            pb->buf[pb->len++] = *s++;
        } else {
            pb->overflow = 1;
            break;
        }
    }
    if (pb->cap > 0u) pb->buf[pb->len] = '\0';
}

static void pb_putu(ps8_buf_t *pb, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) {
        pb_putc(pb, '0');
        return;
    }
    while (v > 0u && n < 11u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) {
        pb_putc(pb, tmp[--n]);
    }
}

static void pb_reg(ps8_buf_t *pb, const char *pfx, uint32_t idx, const char *sfx) {
    pb_puts(pb, pfx);
    pb_putu(pb, idx);
    pb_puts(pb, sfx);
}

static float ps8_u2f(uint32_t u) {
    union { uint32_t u; float f; } x;
    x.u = u;
    return x.f;
}

/* Clamp DX8 ps_1_0..1_4 inline DEF float32 bits to [-1.0f, +1.0f] (NaN -> 0.0f, zero CRT) */
static uint32_t ps8_clamp_def_bits(uint32_t fbits) {
    uint32_t mag = fbits & 0x7FFFFFFFu;
    if (mag > 0x7F800000u) {
        return 0u; /* NaN -> 0.0f */
    }
    if (mag > 0x3F800000u) {
        return (fbits & 0x80000000u) | 0x3F800000u; /* +/-1.0f (covers +/-Inf and |x| > 1.0f) */
    }
    return fbits;
}

/* Format raw IEEE-754 float32 bits as decimal TGSI FLT32 literal (exact 9-digit round-trip, zero CRT) */
static void pb_putf(ps8_buf_t *pb, uint32_t fbits) {
    uint32_t exp_bits = (fbits >> 23) & 0xFFu;
    uint32_t mag_bits = fbits & 0x7FFFFFFFu;
    double d;
    int e10 = 0;
    int32_t sig;
    char dig[10];
    int n, i;

    /* TGSI text parser rejects Inf/NaN; flush zero/subnormals to 0.0 (FTZ-safe) */
    if (exp_bits == 0xFFu || exp_bits == 0u || mag_bits == 0u) {
        pb_puts(pb, "0.0");
        return;
    }

    d = (double)ps8_u2f(mag_bits);
    if (d <= 0.0) {
        pb_puts(pb, "0.0");
        return;
    }
    if (fbits & 0x80000000u) {
        pb_putc(pb, '-');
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
    if (sig < 100000000) sig = 100000000;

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
                pb_putc(pb, (i < n) ? dig[i] : '0');
            }
            pb_putc(pb, '.');
            if (e10 + 1 >= n) {
                pb_putc(pb, '0');
            } else {
                for (i = e10 + 1; i < n; i++) {
                    pb_putc(pb, dig[i]);
                }
            }
        } else {
            pb_puts(pb, "0.");
            for (i = 0; i < (-e10 - 1); i++) {
                pb_putc(pb, '0');
            }
            for (i = 0; i < n; i++) {
                pb_putc(pb, dig[i]);
            }
        }
    } else {
        pb_putc(pb, dig[0]);
        pb_putc(pb, '.');
        if (n == 1) {
            pb_putc(pb, '0');
        } else {
            for (i = 1; i < n; i++) {
                pb_putc(pb, dig[i]);
            }
        }
        pb_putc(pb, 'e');
        if (e10 >= 0) {
            pb_putc(pb, '+');
            pb_putu(pb, (uint32_t)e10);
        } else {
            pb_putc(pb, '-');
            pb_putu(pb, (uint32_t)(-e10));
        }
    }
}

/* ============================================================================
 * Compiler Context (compact ~360B struct for Win98SE stack safety)
 * ============================================================================ */
typedef struct {
    uint32_t pc;      /* dword index of D3DSIO_DEF opcode in bytecode */
    uint8_t  reg;     /* 0..7 */
    uint8_t  imm_idx; /* PS8_DEF_IMM_BASE + index */
    uint8_t  pad[2];
} ps8_def_t;

typedef struct {
    const uint32_t *code;
    uint32_t        code_dwords;
    uint32_t        fog_mode;
    uint32_t        fog_use_z;
    ps8_buf_t       tb;
    ps8_info_t      info;
    uint32_t        deferred_dst_tok;
    ps8_def_t       defs[PS8_MAX_DEFS];
    int8_t          in_v0;
    int8_t          in_v1;
    int8_t          in_gen0;
    int8_t          in_pos;
    int8_t          in_tc[PS8_MAX_STAGES];
    int8_t          active_def_imm[8];
    uint8_t         tex_targets[PS8_MAX_STAGES];
    uint8_t         num_defs;
    uint8_t         is_ps14;
    uint8_t         m3_row;
    uint8_t         has_deferred;
    uint8_t         tex_inited_mask;
    uint8_t         tex_arith_mask;
    uint8_t         proj_mask;
    uint8_t         def_mask;
    uint8_t         const_read_mask;
    uint16_t        bump_signed_modes;
} ps8_ctx_t;

static void ps8_zero(void *dst, uint32_t n) {
    uint8_t *p = (uint8_t *)dst;
    while (n--) *p++ = 0u;
}

/* ============================================================================
 * Bytecode Decoding Helpers
 * ============================================================================ */
static uint32_t tok_reg_type(uint32_t tok) {
    return (tok & PS8_D3DSP_REGTYPE_MASK) >> PS8_D3DSP_REGTYPE_SHIFT;
}

static uint32_t tok_reg_num(uint32_t tok) {
    return tok & PS8_D3DSP_REGNUM_MASK;
}

static uint32_t tok_wmask(uint32_t tok) {
    return (tok & PS8_D3DSP_WRITEMASK_MASK) >> PS8_D3DSP_WRITEMASK_SHIFT;
}

static uint32_t tok_dst_shift(uint32_t tok) {
    return (tok & PS8_D3DSP_DSTSHIFT_MASK) >> PS8_D3DSP_DSTSHIFT_SHIFT;
}

static uint32_t tok_swiz(uint32_t tok) {
    return (tok & PS8_D3DSP_SWIZZLE_MASK) >> PS8_D3DSP_SWIZZLE_SHIFT;
}

static uint32_t tok_src_mod(uint32_t tok) {
    return (tok & PS8_D3DSP_SRCMOD_MASK) >> PS8_D3DSP_SRCMOD_SHIFT;
}

static int is_arith_op(uint32_t op) {
    switch (op) {
    case PS8_D3DSIO_MOV:
    case PS8_D3DSIO_ADD:
    case PS8_D3DSIO_SUB:
    case PS8_D3DSIO_MAD:
    case PS8_D3DSIO_MUL:
    case PS8_D3DSIO_DP3:
    case PS8_D3DSIO_DP4:
    case PS8_D3DSIO_LRP:
    case PS8_D3DSIO_CND:
    case PS8_D3DSIO_CMP:
    case PS8_D3DSIO_BEM:
        return 1;
    default:
        return 0;
    }
}

/* Returns fixed parameter count (excluding opcode token), or -1 if unknown/unsupported.
 * COMMENT and END are handled separately. */
static int opcode_param_count(uint32_t op, int is_ps14) {
    switch (op) {
    case PS8_D3DSIO_NOP:
    case PS8_D3DSIO_PHASE:
        return 0;
    case PS8_D3DSIO_DEF:
        return 5; /* dst cN + 4 float32 dwords */
    case PS8_D3DSIO_MOV:
        return 2;
    case PS8_D3DSIO_ADD:
    case PS8_D3DSIO_SUB:
    case PS8_D3DSIO_MUL:
    case PS8_D3DSIO_DP3:
    case PS8_D3DSIO_DP4:
    case PS8_D3DSIO_BEM:
        return 3;
    case PS8_D3DSIO_MAD:
    case PS8_D3DSIO_LRP:
    case PS8_D3DSIO_CND:
    case PS8_D3DSIO_CMP:
        return 4;
    case PS8_D3DSIO_TEX:
    case PS8_D3DSIO_TEXCOORD:
        return is_ps14 ? 2 : 1;
    case PS8_D3DSIO_TEXKILL:
    case PS8_D3DSIO_TEXDEPTH:
        return 1;
    case PS8_D3DSIO_TEXBEM:
    case PS8_D3DSIO_TEXBEML:
    case PS8_D3DSIO_TEXREG2AR:
    case PS8_D3DSIO_TEXREG2GB:
    case PS8_D3DSIO_TEXREG2RGB:
    case PS8_D3DSIO_TEXDP3:
    case PS8_D3DSIO_TEXDP3TEX:
    case PS8_D3DSIO_TEXM3x2PAD:
    case PS8_D3DSIO_TEXM3x2TEX:
    case PS8_D3DSIO_TEXM3x2DEPTH:
    case PS8_D3DSIO_TEXM3x3PAD:
    case PS8_D3DSIO_TEXM3x3:
    case PS8_D3DSIO_TEXM3x3TEX:
    case PS8_D3DSIO_TEXM3x3DIFF:
    case PS8_D3DSIO_TEXM3x3VSPEC:
        return 2;
    case PS8_D3DSIO_TEXM3x3SPEC:
        return 3;
    default:
        return -1;
    }
}

static int validate_src_reg(ps8_ctx_t *c, uint32_t tok, int mark_coord) {
    uint32_t rt = tok_reg_type(tok);
    uint32_t rn = tok_reg_num(tok);
    if (tok_src_mod(tok) > PS8_D3DSPSM_DW) {
        return -1;
    }
    switch (rt) {
    case PS8_D3DSPR_TEMP:
        return (rn < (c->is_ps14 ? 6u : 2u)) ? 0 : -1;
    case PS8_D3DSPR_INPUT:
        if (rn == 0u) { c->info.uses_v0 = 1u; return 0; }
        if (rn == 1u) { c->info.uses_v1 = 1u; return 0; }
        return -1;
    case PS8_D3DSPR_CONST:
        if (rn >= 8u) return -1;
        if (!(c->def_mask & (1u << rn))) c->const_read_mask |= (uint8_t)(1u << rn);
        return 0;
    case PS8_D3DSPR_TEXTURE:
        if (rn >= (c->is_ps14 ? 6u : 4u)) return -1;
        if (mark_coord) {
            c->info.coord_used_mask |= (uint8_t)(1u << rn);
        }
        return 0;
    default:
        return -1;
    }
}

static int validate_arith_dst_reg(const ps8_ctx_t *c, uint32_t tok) {
    uint32_t rt = tok_reg_type(tok);
    uint32_t rn = tok_reg_num(tok);
    if (rt == PS8_D3DSPR_TEMP) {
        return (rn < (c->is_ps14 ? 6u : 2u)) ? 0 : -1;
    }
    if (!c->is_ps14 && rt == PS8_D3DSPR_TEXTURE) {
        return (rn < 4u) ? 0 : -1;
    }
    return -1;
}

/* ============================================================================
 * Pass 1: Validate bytecode, collect DEF constants & resource usage masks
 * ============================================================================ */
static int ps8_pass1_scan(ps8_ctx_t *c) {
    uint32_t pos = 1u;
    int saw_end = 0;

    while (pos < c->code_dwords) {
        uint32_t tok = c->code[pos];
        uint32_t op = tok & PS8_D3DSI_OPCODE_MASK;
        int nparams;

        if (op == PS8_D3DSIO_END) {
            saw_end = 1;
            break;
        }
        if (op == PS8_D3DSIO_COMMENT) {
            uint32_t csz = (tok & PS8_D3DSI_COMMENTSIZE_MASK) >> PS8_D3DSI_COMMENTSIZE_SHIFT;
            if (csz >= c->code_dwords - pos) return PS8_ERR_BYTECODE;
            pos += 1u + csz;
            continue;
        }

        nparams = opcode_param_count(op, (int)c->is_ps14);
        if (nparams < 0) return PS8_ERR_BYTECODE;
        if ((uint32_t)nparams >= c->code_dwords - pos) return PS8_ERR_BYTECODE;

        if (op == PS8_D3DSIO_DEF) {
            uint32_t dst = c->code[pos + 1u];
            uint32_t rn = tok_reg_num(dst);
            if (tok_reg_type(dst) != PS8_D3DSPR_CONST || rn >= 8u) return PS8_ERR_BYTECODE;
            if (c->num_defs >= PS8_MAX_DEFS) return PS8_ERR_BYTECODE;
            c->defs[c->num_defs].pc = pos;
            c->defs[c->num_defs].reg = (uint8_t)rn;
            c->defs[c->num_defs].imm_idx = (uint8_t)(PS8_DEF_IMM_BASE + c->num_defs);
            c->num_defs++;
            c->def_mask |= (uint8_t)(1u << rn);
        } else if (op == PS8_D3DSIO_NOP) {
            /* No operands */
        } else if (op == PS8_D3DSIO_PHASE) {
            if (!c->is_ps14) return PS8_ERR_BYTECODE;
        } else if (is_arith_op(op)) {
            uint32_t dst = c->code[pos + 1u];
            int p;
            if (validate_arith_dst_reg(c, dst) != 0) return PS8_ERR_BYTECODE;
            if (!c->is_ps14 && tok_reg_type(dst) == PS8_D3DSPR_TEXTURE) {
                c->tex_arith_mask |= (uint8_t)(1u << tok_reg_num(dst));
            }
            if (op == PS8_D3DSIO_BEM) {
                uint32_t rn = tok_reg_num(dst);
                if (!c->is_ps14 || tok_reg_type(dst) != PS8_D3DSPR_TEMP || rn >= PS8_MAX_STAGES) {
                    return PS8_ERR_BYTECODE;
                }
                c->info.uses_bump_mask |= (uint8_t)(1u << rn);
            }
            for (p = 2; p <= nparams; p++) {
                /* In ps_1_4 arithmetic ops cannot read t0..t5 */
                uint32_t st = c->code[pos + (uint32_t)p];
                if (c->is_ps14 && tok_reg_type(st) == PS8_D3DSPR_TEXTURE) return PS8_ERR_BYTECODE;
                if (validate_src_reg(c, st, 0) != 0) return PS8_ERR_BYTECODE;
                if (!c->is_ps14 && tok_reg_type(st) == PS8_D3DSPR_TEXTURE) {
                    c->tex_arith_mask |= (uint8_t)(1u << tok_reg_num(st));
                }
            }
        } else if (c->is_ps14) {
            /* ps_1_4 texture / depth ops */
            uint32_t dst = c->code[pos + 1u];
            uint32_t drt = tok_reg_type(dst);
            uint32_t drn = tok_reg_num(dst);
            switch (op) {
            case PS8_D3DSIO_TEX: { /* texld rN, tM/rM */
                uint32_t src = c->code[pos + 2u];
                if (drt != PS8_D3DSPR_TEMP || drn >= PS8_MAX_STAGES) return PS8_ERR_BYTECODE;
                if (validate_src_reg(c, src, 1) != 0) return PS8_ERR_BYTECODE;
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                break;
            }
            case PS8_D3DSIO_TEXCOORD: { /* texcrd rN, tM */
                uint32_t src = c->code[pos + 2u];
                if (drt != PS8_D3DSPR_TEMP || drn >= PS8_MAX_STAGES) return PS8_ERR_BYTECODE;
                if (validate_src_reg(c, src, 1) != 0) return PS8_ERR_BYTECODE;
                break;
            }
            case PS8_D3DSIO_TEXKILL:
                if (drt == PS8_D3DSPR_TEXTURE) {
                    if (drn >= PS8_MAX_STAGES) return PS8_ERR_BYTECODE;
                    c->info.coord_used_mask |= (uint8_t)(1u << drn);
                } else if (drt == PS8_D3DSPR_TEMP) {
                    if (drn >= PS8_MAX_STAGES) return PS8_ERR_BYTECODE;
                } else {
                    return PS8_ERR_BYTECODE;
                }
                break;
            case PS8_D3DSIO_TEXDEPTH:
                if (drt != PS8_D3DSPR_TEMP || drn >= PS8_MAX_STAGES) return PS8_ERR_BYTECODE;
                c->info.writes_depth = 1u;
                break;
            default:
                return PS8_ERR_BYTECODE;
            }
        } else {
            /* ps_1_1..1_3 texture address ops */
            uint32_t dst = c->code[pos + 1u];
            uint32_t drt = tok_reg_type(dst);
            uint32_t drn = tok_reg_num(dst);
            if (drt != PS8_D3DSPR_TEXTURE || drn >= 4u) return PS8_ERR_BYTECODE;

            switch (op) {
            case PS8_D3DSIO_TEX:
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXCOORD:
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXKILL:
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXBEM:
            case PS8_D3DSIO_TEXBEML:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->info.uses_bump_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXREG2AR:
            case PS8_D3DSIO_TEXREG2GB:
            case PS8_D3DSIO_TEXREG2RGB:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXDP3:
            case PS8_D3DSIO_TEXM3x3:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXM3x2PAD:
            case PS8_D3DSIO_TEXM3x3PAD:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXM3x2DEPTH:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->info.writes_depth = 1u;
                break;
            case PS8_D3DSIO_TEXDP3TEX:
            case PS8_D3DSIO_TEXM3x2TEX:
            case PS8_D3DSIO_TEXM3x3TEX:
            case PS8_D3DSIO_TEXM3x3DIFF:
            case PS8_D3DSIO_TEXM3x3VSPEC:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            case PS8_D3DSIO_TEXM3x3SPEC:
                if (validate_src_reg(c, c->code[pos + 2u], 0) != 0) return PS8_ERR_BYTECODE;
                if (validate_src_reg(c, c->code[pos + 3u], 0) != 0) return PS8_ERR_BYTECODE;
                c->info.tex_used_mask |= (uint8_t)(1u << drn);
                c->info.coord_used_mask |= (uint8_t)(1u << drn);
                c->tex_inited_mask |= (uint8_t)(1u << drn);
                break;
            default:
                return PS8_ERR_BYTECODE;
            }
        }

        pos += 1u + (uint32_t)nparams;
    }

    if (!saw_end) return PS8_ERR_BYTECODE;

    if (c->info.uses_bump_mask != 0u) {
        c->info.fog_const_base = 20u;
        c->info.num_consts_needed = (c->fog_mode != PS8_FOG_NONE) ? 22u : 20u;
    } else if (c->fog_mode != PS8_FOG_NONE) {
        c->info.fog_const_base = 8u;
        c->info.num_consts_needed = 10u;
    } else {
        uint8_t max_c = 0u, ci;
        for (ci = 0u; ci < 8u; ci++) {
            if (c->const_read_mask & (1u << ci)) max_c = (uint8_t)(ci + 1u);
        }
        c->info.fog_const_base = 8u;
        c->info.num_consts_needed = max_c;
    }
    return PS8_OK;
}

/* ============================================================================
 * TGSI Header & Declaration Emission
 * ============================================================================ */
static void ps8_emit_header(ps8_ctx_t *c) {
    uint32_t next_in = 0u;
    uint32_t s, i;
    int need_gen0 = 0;
    int need_pos = 0;

    c->in_v0 = -1;
    c->in_v1 = -1;
    c->in_gen0 = -1;
    c->in_pos = -1;
    for (s = 0u; s < PS8_MAX_STAGES; s++) c->in_tc[s] = -1;

    if (c->fog_mode == PS8_FOG_VERTEX ||
        (c->fog_mode >= PS8_FOG_LINEAR && c->fog_mode <= PS8_FOG_EXP2 && c->fog_use_z == 0u)) {
        need_gen0 = 1;
    }
    if (c->fog_mode >= PS8_FOG_LINEAR && c->fog_mode <= PS8_FOG_EXP2 && c->fog_use_z != 0u) {
        need_pos = 1;
    }

    pb_puts(&c->tb, "FRAG\n");

    if (c->info.uses_v0) {
        c->in_v0 = (int8_t)next_in;
        pb_reg(&c->tb, "DCL IN[", next_in++, "], COLOR[0], COLOR\n");
    }
    if (c->info.uses_v1) {
        c->in_v1 = (int8_t)next_in;
        pb_reg(&c->tb, "DCL IN[", next_in++, "], COLOR[1], COLOR\n");
    }
    if (need_gen0) {
        c->in_gen0 = (int8_t)next_in;
        pb_reg(&c->tb, "DCL IN[", next_in++, "], GENERIC[0], PERSPECTIVE\n");
    }
    for (s = 0u; s < PS8_MAX_STAGES; s++) {
        if (c->info.coord_used_mask & (1u << s)) {
            c->in_tc[s] = (int8_t)next_in;
            pb_reg(&c->tb, "DCL IN[", next_in++, "], GENERIC[");
            pb_putu(&c->tb, 1u + s);
            pb_puts(&c->tb, "], PERSPECTIVE\n");
        }
    }
    if (need_pos) {
        c->in_pos = (int8_t)next_in;
        pb_reg(&c->tb, "DCL IN[", next_in++, "], POSITION, LINEAR\n");
    }

    pb_puts(&c->tb, "DCL OUT[0], COLOR\n");
    if (c->info.writes_depth) {
        /* Gallium TGSI fragment depth output is semantic POSITION (.z -> gl_FragDepth) */
        pb_puts(&c->tb, "DCL OUT[1], POSITION\n");
    }

    for (s = 0u; s < PS8_MAX_STAGES; s++) {
        if (c->info.tex_used_mask & (1u << s)) {
            pb_reg(&c->tb, "DCL SAMP[", s, "]\n");
        }
    }

    if (c->info.num_consts_needed > 0u) {
        pb_reg(&c->tb, "DCL CONST[0..", (uint32_t)c->info.num_consts_needed - 1u, "]\n");
    }
    pb_puts(&c->tb, "DCL TEMP[0..15]\n");

    pb_puts(&c->tb,
            "IMM[0] FLT32 { 1.0, 2.0, 0.5, 0.0 }\n"
            "IMM[1] FLT32 { 4.0, 8.0, 0.25, 0.125 }\n"
            "IMM[2] FLT32 { -1.0, -2.0, 1.0e-12, -1.44269504 }\n"
            "IMM[3] FLT32 { 100.0, 1.9921875, -8.0, 0.0 }\n");

    for (i = 0u; i < (uint32_t)c->num_defs; i++) {
        uint32_t pc = c->defs[i].pc;
        pb_reg(&c->tb, "IMM[", (uint32_t)c->defs[i].imm_idx, "] FLT32 { ");
        pb_putf(&c->tb, ps8_clamp_def_bits(c->code[pc + 2u]));
        pb_puts(&c->tb, ", ");
        pb_putf(&c->tb, ps8_clamp_def_bits(c->code[pc + 3u]));
        pb_puts(&c->tb, ", ");
        pb_putf(&c->tb, ps8_clamp_def_bits(c->code[pc + 4u]));
        pb_puts(&c->tb, ", ");
        pb_putf(&c->tb, ps8_clamp_def_bits(c->code[pc + 5u]));
        pb_puts(&c->tb, " }\n");
    }

    /* Zero-initialize user r0..r1 (ps_1_0..1_3) or r0..r5 (ps_1_4), plus any ps_1_0..1_3 tN
     * touched in arithmetic without a prior texture-address op, to avoid GLSL undefs on partial writes */
    {
        uint32_t nregs = c->is_ps14 ? 6u : 2u;
        for (i = 0u; i < nregs; i++) {
            pb_reg(&c->tb, "MOV TEMP[", i, "], IMM[0].wwww\n");
        }
        if (!c->is_ps14) {
            uint8_t need_t = (uint8_t)(c->tex_arith_mask & (uint8_t)~c->tex_inited_mask);
            for (i = 0u; i < 4u; i++) {
                if (need_t & (1u << i)) {
                    pb_reg(&c->tb, "MOV TEMP[", 6u + i, "], IMM[0].wwww\n");
                }
            }
        }
    }
}

/* ============================================================================
 * Operand Formatting, Source Modifiers, Destination Commit & Co-Issue Helpers
 * ============================================================================ */
static void fmt_wmask(char out[6], uint32_t mask) {
    uint32_t p = 0u;
    if ((mask & 0xFu) == 0xFu) {
        out[0] = '\0';
        return;
    }
    out[p++] = '.';
    if (mask & 1u) out[p++] = 'x';
    if (mask & 2u) out[p++] = 'y';
    if (mask & 4u) out[p++] = 'z';
    if (mask & 8u) out[p++] = 'w';
    out[p] = '\0';
}

static void fmt_swiz(char out[6], uint32_t swiz) {
    static const char ch[4] = { 'x', 'y', 'z', 'w' };
    uint32_t sx = (swiz >> 0) & 3u;
    uint32_t sy = (swiz >> 2) & 3u;
    uint32_t sz = (swiz >> 4) & 3u;
    uint32_t sw = (swiz >> 6) & 3u;
    if (sx == 0u && sy == 1u && sz == 2u && sw == 3u) {
        out[0] = '\0';
        return;
    }
    out[0] = '.';
    out[1] = ch[sx];
    out[2] = ch[sy];
    out[3] = ch[sz];
    out[4] = ch[sw];
    out[5] = '\0';
}

static uint32_t dst_temp_index(const ps8_ctx_t *c, uint32_t dst_tok) {
    uint32_t rt = tok_reg_type(dst_tok);
    uint32_t rn = tok_reg_num(dst_tok);
    if (!c->is_ps14 && rt == PS8_D3DSPR_TEXTURE) {
        return 6u + rn;
    }
    return rn;
}

static void fmt_raw_base(const ps8_ctx_t *c, uint32_t src_tok, char out[28]) {
    ps8_buf_t lb;
    uint32_t rt = tok_reg_type(src_tok);
    uint32_t rn = tok_reg_num(src_tok);

    pb_init(&lb, out, 28u);
    switch (rt) {
    case PS8_D3DSPR_TEMP:
        pb_reg(&lb, "TEMP[", rn, "]");
        break;
    case PS8_D3DSPR_INPUT:
        if (rn == 0u) {
            pb_reg(&lb, "IN[", (uint32_t)c->in_v0, "]");
        } else {
            pb_reg(&lb, "IN[", (uint32_t)c->in_v1, "]");
        }
        break;
    case PS8_D3DSPR_CONST:
        if (c->active_def_imm[rn] >= 0) {
            pb_reg(&lb, "IMM[", (uint32_t)c->active_def_imm[rn], "]");
        } else {
            pb_reg(&lb, "CONST[", rn, "]");
        }
        break;
    case PS8_D3DSPR_TEXTURE:
    default:
        if (c->is_ps14) {
            pb_reg(&lb, "IN[", (uint32_t)c->in_tc[rn], "]");
        } else {
            pb_reg(&lb, "TEMP[", 6u + rn, "]");
        }
        break;
    }
}

static void fmt_raw_src(const ps8_ctx_t *c, uint32_t src_tok, char out[28]) {
    ps8_buf_t lb;
    char base[28];
    char sw[6];

    fmt_raw_base(c, src_tok, base);
    fmt_swiz(sw, tok_swiz(src_tok));
    pb_init(&lb, out, 28u);
    pb_puts(&lb, base);
    pb_puts(&lb, sw);
}

/* Load a source operand into TEMP[slot] (applying swizzle + ALL DX8 source modifiers).
 * If force_temp == 0 and mod == NONE or NEG, writes the direct register ref (with native
 * TGSI unary '-' for NEG) into out_ref without emitting any instruction. */
static void load_src(ps8_ctx_t *c, uint32_t src_tok, uint32_t slot, int force_temp, char out_ref[28]) {
    char raw[28];
    uint32_t mod = tok_src_mod(src_tok);
    ps8_buf_t lb;

    if (mod == PS8_D3DSPSM_DZ || mod == PS8_D3DSPSM_DW) {
        /* ps_1_4 projective modifiers divide UNSWIZZLED base register by .z/.w FIRST,
         * selecting 1.0 for the quotient when |denom| <= 1e-12, then apply swizzle. */
        uint32_t swiz = tok_swiz(src_tok);
        fmt_raw_base(c, src_tok, raw);
        pb_init(&lb, out_ref, 28u);
        pb_reg(&lb, "TEMP[", slot, "]");

        pb_reg(&c->tb, "MOV TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');

        if (mod == PS8_D3DSPSM_DZ) {
            pb_reg(&c->tb, "ABS TEMP[13].x, TEMP[", slot, "].zzzz\n");
            pb_puts(&c->tb, "SLT TEMP[13].x, IMM[2].zzzz, TEMP[13].xxxx\n");
            pb_reg(&c->tb, "LRP TEMP[13].y, TEMP[13].xxxx, TEMP[", slot, "].zzzz, IMM[0].xxxx\n");
            pb_puts(&c->tb, "RCP TEMP[13].y, TEMP[13].yyyy\n");
            pb_reg(&c->tb, "MUL TEMP[", slot, "].xy, TEMP[");
            pb_putu(&c->tb, slot);
            pb_puts(&c->tb, "].xyyy, TEMP[13].yyyy\n");
            pb_reg(&c->tb, "LRP TEMP[", slot, "].xy, TEMP[13].xxxx, TEMP[");
            pb_putu(&c->tb, slot);
            pb_puts(&c->tb, "].xyyy, IMM[0].xxxx\n");
            pb_reg(&c->tb, "MOV TEMP[", slot, "].zw, IMM[0].xxxx\n");
        } else {
            pb_reg(&c->tb, "ABS TEMP[13].x, TEMP[", slot, "].wwww\n");
            pb_puts(&c->tb, "SLT TEMP[13].x, IMM[2].zzzz, TEMP[13].xxxx\n");
            pb_reg(&c->tb, "LRP TEMP[13].y, TEMP[13].xxxx, TEMP[", slot, "].wwww, IMM[0].xxxx\n");
            pb_puts(&c->tb, "RCP TEMP[13].y, TEMP[13].yyyy\n");
            pb_reg(&c->tb, "MUL TEMP[", slot, "].xyz, TEMP[");
            pb_putu(&c->tb, slot);
            pb_puts(&c->tb, "].xyzz, TEMP[13].yyyy\n");
            pb_reg(&c->tb, "LRP TEMP[", slot, "].xyz, TEMP[13].xxxx, TEMP[");
            pb_putu(&c->tb, slot);
            pb_puts(&c->tb, "].xyzz, IMM[0].xxxx\n");
            pb_reg(&c->tb, "MOV TEMP[", slot, "].w, IMM[0].xxxx\n");
        }

        if (swiz != 0xE4u) {
            char sw[6];
            fmt_swiz(sw, swiz);
            pb_reg(&c->tb, "MOV TEMP[", slot, "], TEMP[");
            pb_putu(&c->tb, slot);
            pb_putc(&c->tb, ']');
            pb_puts(&c->tb, sw);
            pb_putc(&c->tb, '\n');
        }
        return;
    }

    fmt_raw_src(c, src_tok, raw);

    if (mod == PS8_D3DSPSM_NONE && !force_temp) {
        pb_init(&lb, out_ref, 28u);
        pb_puts(&lb, raw);
        return;
    }
    if (mod == PS8_D3DSPSM_NEG && !force_temp) {
        pb_init(&lb, out_ref, 28u);
        pb_putc(&lb, '-');
        pb_puts(&lb, raw);
        return;
    }

    pb_init(&lb, out_ref, 28u);
    pb_reg(&lb, "TEMP[", slot, "]");

    switch (mod) {
    case PS8_D3DSPSM_NONE:
        pb_reg(&c->tb, "MOV TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');
        break;
    case PS8_D3DSPSM_NEG:
        pb_reg(&c->tb, "MOV TEMP[", slot, "], -");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');
        break;
    case PS8_D3DSPSM_BIAS:
        pb_reg(&c->tb, "SUB TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_puts(&c->tb, ", IMM[0].zzzz\n");
        break;
    case PS8_D3DSPSM_BIASNEG:
        pb_reg(&c->tb, "SUB TEMP[", slot, "], IMM[0].zzzz, ");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');
        break;
    case PS8_D3DSPSM_SIGN: /* _bx2: 2*x - 1 */
        pb_reg(&c->tb, "MAD TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_puts(&c->tb, ", IMM[0].yyyy, IMM[2].xxxx\n");
        break;
    case PS8_D3DSPSM_SIGNNEG: /* -_bx2: -2*x + 1 */
        pb_reg(&c->tb, "MAD TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_puts(&c->tb, ", IMM[2].yyyy, IMM[0].xxxx\n");
        break;
    case PS8_D3DSPSM_COMP: /* 1 - x (unclamped) */
        pb_reg(&c->tb, "SUB TEMP[", slot, "], IMM[0].xxxx, ");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');
        break;
    case PS8_D3DSPSM_X2:
        pb_reg(&c->tb, "MUL TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_puts(&c->tb, ", IMM[0].yyyy\n");
        break;
    case PS8_D3DSPSM_X2NEG:
        pb_reg(&c->tb, "MUL TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_puts(&c->tb, ", IMM[2].yyyy\n");
        break;
    default:
        pb_reg(&c->tb, "MOV TEMP[", slot, "], ");
        pb_puts(&c->tb, raw);
        pb_putc(&c->tb, '\n');
        break;
    }
}

static const char *dst_shift_imm(uint32_t shift) {
    switch (shift) {
    case 1u:  return "IMM[0].yyyy"; /* _x2 = 2.0 */
    case 2u:  return "IMM[1].xxxx"; /* _x4 = 4.0 */
    case 3u:  return "IMM[1].yyyy"; /* _x8 = 8.0 */
    case 15u: return "IMM[0].zzzz"; /* _d2 = 0.5 */
    case 14u: return "IMM[1].zzzz"; /* _d4 = 0.25 */
    case 13u: return "IMM[1].wwww"; /* _d8 = 0.125 */
    default:  return 0;
    }
}

/* Commit raw result from src_ref (usually "TEMP[13]") applying dst_shift + saturate (or [-8,+8]
 * MaxPixelShaderValue clamp when !sat) + writemask.
 * If defer_coissue != 0, writes to TEMP[PS8_T_DEFER] instead of final destination. */
static void emit_commit_dst(ps8_ctx_t *c, uint32_t dst_tok, const char *src_ref, int defer_coissue) {
    uint32_t wmask = tok_wmask(dst_tok);
    uint32_t sat = (dst_tok & PS8_D3DSPDM_SATURATE) ? 1u : 0u;
    const char *scale = dst_shift_imm(tok_dst_shift(dst_tok));
    uint32_t target_idx = defer_coissue ? PS8_T_DEFER : dst_temp_index(c, dst_tok);
    char wm[6];

    if (wmask == 0u) return;
    fmt_wmask(wm, wmask);

    if (sat) {
        if (scale) {
            pb_reg(&c->tb, "MUL_SAT TEMP[", target_idx, "]");
            pb_puts(&c->tb, wm);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, src_ref);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, scale);
            pb_putc(&c->tb, '\n');
        } else {
            pb_reg(&c->tb, "MOV_SAT TEMP[", target_idx, "]");
            pb_puts(&c->tb, wm);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, src_ref);
            pb_putc(&c->tb, '\n');
        }
    } else {
        /* Clamp intermediate ps_1_0..1_4 values to [-8.0, +8.0] (+/-MaxPixelShaderValue) */
        if (scale) {
            pb_puts(&c->tb, "MUL TEMP[13]");
            pb_puts(&c->tb, wm);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, src_ref);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, scale);
            pb_putc(&c->tb, '\n');
            pb_puts(&c->tb, "MAX TEMP[13]");
            pb_puts(&c->tb, wm);
            pb_puts(&c->tb, ", TEMP[13], IMM[3].zzzz\n");
        } else {
            pb_puts(&c->tb, "MAX TEMP[13]");
            pb_puts(&c->tb, wm);
            pb_puts(&c->tb, ", ");
            pb_puts(&c->tb, src_ref);
            pb_puts(&c->tb, ", IMM[3].zzzz\n");
        }
        pb_reg(&c->tb, "MIN TEMP[", target_idx, "]");
        pb_puts(&c->tb, wm);
        pb_puts(&c->tb, ", TEMP[13], IMM[1].yyyy\n");
    }
}

static void emit_flush_deferred(ps8_ctx_t *c) {
    uint32_t wmask;
    uint32_t dst_idx;
    char wm[6];

    if (!c->has_deferred) return;
    wmask = tok_wmask(c->deferred_dst_tok);
    if (wmask != 0u) {
        dst_idx = dst_temp_index(c, c->deferred_dst_tok);
        fmt_wmask(wm, wmask);
        pb_reg(&c->tb, "MOV TEMP[", dst_idx, "]");
        pb_puts(&c->tb, wm);
        pb_puts(&c->tb, ", TEMP[14]\n");
    }
    c->has_deferred = 0u;
    c->deferred_dst_tok = 0u;
}

static int next_is_coissue(const ps8_ctx_t *c, uint32_t pos) {
    while (pos < c->code_dwords) {
        uint32_t tok = c->code[pos];
        uint32_t op = tok & PS8_D3DSI_OPCODE_MASK;
        if (op == PS8_D3DSIO_COMMENT) {
            uint32_t csz = (tok & PS8_D3DSI_COMMENTSIZE_MASK) >> PS8_D3DSI_COMMENTSIZE_SHIFT;
            if (csz >= c->code_dwords - pos) return 0;
            pos += 1u + csz;
            continue;
        }
        if (op == PS8_D3DSIO_NOP) {
            pos += 1u;
            continue;
        }
        if (op == PS8_D3DSIO_END || op == PS8_D3DSIO_PHASE) {
            return 0;
        }
        return (tok & PS8_D3DSI_COISSUE) ? 1 : 0;
    }
    return 0;
}

/* ============================================================================
 * Texture Sampling, Depth Output & Reflection Helpers
 * ============================================================================ */
static const char *tex_target_str(const ps8_ctx_t *c, uint32_t stage) {
    uint8_t t = (stage < PS8_MAX_STAGES) ? c->tex_targets[stage] : PS8_TEX_2D;
    if (t == PS8_TEX_CUBE) return "CUBE";
    if (t == PS8_TEX_3D)   return "3D";
    return "2D";
}

static const char *tex_coord_swiz(const ps8_ctx_t *c, uint32_t stage) {
    uint8_t t = (stage < PS8_MAX_STAGES) ? c->tex_targets[stage] : PS8_TEX_2D;
    if (t == PS8_TEX_CUBE || t == PS8_TEX_3D) return ".xyzz";
    return ".xyyy";
}

/* Emit TEX/TXP TEMP[dst_t], <coord>, SAMP[stage], <target> + signed bump decode if bound */
static void emit_tex_sample(ps8_ctx_t *c, uint32_t dst_t, const char *coord_base,
                            uint32_t stage, int allow_proj) {
    uint8_t t = (stage < PS8_MAX_STAGES) ? c->tex_targets[stage] : PS8_TEX_2D;
    int use_txp = (allow_proj && !c->is_ps14 && (t == PS8_TEX_2D || t == PS8_TEX_3D) &&
                   stage < 4u && (c->proj_mask & (1u << stage))) ? 1 : 0;
    pb_reg(&c->tb, use_txp ? "TXP TEMP[" : "TEX TEMP[", dst_t, "], ");
    pb_puts(&c->tb, coord_base);
    if (!use_txp) {
        pb_puts(&c->tb, tex_coord_swiz(c, stage));
    }
    pb_reg(&c->tb, ", SAMP[", stage, "], ");
    pb_puts(&c->tb, tex_target_str(c, stage));
    pb_putc(&c->tb, '\n');
    /* Decode +128-biased UNORM signed bump/normal map channels back into [-1, +1]:
     * mode 1 = .xy (V8U8/L6V5U5/X8L8V8U8/V16U16), mode 2 = .xyz (W11V11U10), mode 3 = .xyzw (Q8W8V8U8) */
    if (stage < PS8_MAX_STAGES) {
        uint32_t bmode = ((uint32_t)c->bump_signed_modes >> (stage * 2u)) & 3u;
        if (bmode == 1u) {
            pb_reg(&c->tb, "MAD TEMP[", dst_t, "].xy, TEMP[");
            pb_putu(&c->tb, dst_t);
            pb_puts(&c->tb, "].xyyy, IMM[3].yyyy, IMM[2].xxxx\n");
        } else if (bmode == 2u) {
            pb_reg(&c->tb, "MAD TEMP[", dst_t, "].xyz, TEMP[");
            pb_putu(&c->tb, dst_t);
            pb_puts(&c->tb, "].xyzz, IMM[3].yyyy, IMM[2].xxxx\n");
        } else if (bmode == 3u) {
            pb_reg(&c->tb, "MAD TEMP[", dst_t, "], TEMP[");
            pb_putu(&c->tb, dst_t);
            pb_puts(&c->tb, "], IMM[3].yyyy, IMM[2].xxxx\n");
        }
    }
}

/* Emit guarded depth write: OUT[1].z = (|denom| <= 1e-12) ? 1.0 : saturate(num / denom) */
static void emit_depth_div(ps8_ctx_t *c, uint32_t reg_idx) {
    pb_reg(&c->tb, "ABS TEMP[13].x, TEMP[", reg_idx, "].yyyy\n");
    pb_puts(&c->tb, "SLT TEMP[13].x, IMM[2].zzzz, TEMP[13].xxxx\n");
    pb_reg(&c->tb, "LRP TEMP[13].y, TEMP[13].xxxx, TEMP[", reg_idx, "].yyyy, IMM[0].xxxx\n");
    pb_puts(&c->tb, "RCP TEMP[13].y, TEMP[13].yyyy\n");
    pb_reg(&c->tb, "MUL_SAT TEMP[13].z, TEMP[", reg_idx, "].xxxx, TEMP[13].yyyy\n");
    pb_puts(&c->tb,
            "LRP TEMP[13].z, TEMP[13].xxxx, TEMP[13].zzzz, IMM[0].xxxx\n"
            "MOV OUT[1].z, TEMP[13].zzzz\n");
}

/* Emit reflection R = 2*(dot(N,E)/dot(N,N))*N - E into TEMP[12], where N=TEMP[15].xyz, E=TEMP[14].xyz */
static void emit_m3x3_reflect_sample(ps8_ctx_t *c, uint32_t stage) {
    pb_puts(&c->tb,
            "DP3 TEMP[10].x, TEMP[15], TEMP[14]\n"
            "DP3 TEMP[10].y, TEMP[15], TEMP[15]\n"
            "ABS TEMP[11].x, TEMP[10].yyyy\n"
            "SLT TEMP[11].x, IMM[2].zzzz, TEMP[11].xxxx\n"
            "LRP TEMP[11].y, TEMP[11].xxxx, TEMP[10].yyyy, IMM[0].xxxx\n"
            "RCP TEMP[11].y, TEMP[11].yyyy\n"
            "MUL TEMP[11].y, TEMP[11].yyyy, TEMP[11].xxxx\n"
            "MUL TEMP[10].z, TEMP[10].xxxx, TEMP[11].yyyy\n"
            "MUL TEMP[10].z, TEMP[10].zzzz, IMM[0].yyyy\n"
            "MUL TEMP[12].xyz, TEMP[10].zzzz, TEMP[15]\n"
            "SUB TEMP[12].xyz, TEMP[12], TEMP[14]\n"
            "MOV TEMP[12].w, IMM[0].xxxx\n");
    emit_tex_sample(c, 6u + stage, "TEMP[12]", stage, 0);
}

/* ============================================================================
 * Pass 2: Emit TGSI Instructions
 * ============================================================================ */
static void emit_alu2(ps8_ctx_t *c, const char *opname, uint32_t dst_tok,
                      const char *s0, const char *s1, int defer) {
    uint32_t wmask = tok_wmask(dst_tok);
    int sat = (dst_tok & PS8_D3DSPDM_SATURATE) ? 1 : 0;
    const char *scale = dst_shift_imm(tok_dst_shift(dst_tok));

    if (wmask == 0u) return;
    if (sat && !scale) {
        uint32_t target_idx = defer ? PS8_T_DEFER : dst_temp_index(c, dst_tok);
        char wm[6];
        fmt_wmask(wm, wmask);
        pb_puts(&c->tb, opname);
        pb_reg(&c->tb, "_SAT TEMP[", target_idx, "]");
        pb_puts(&c->tb, wm);
        pb_puts(&c->tb, ", ");
        pb_puts(&c->tb, s0);
        pb_puts(&c->tb, ", ");
        pb_puts(&c->tb, s1);
        pb_putc(&c->tb, '\n');
        return;
    }
    pb_puts(&c->tb, opname);
    pb_puts(&c->tb, " TEMP[13], ");
    pb_puts(&c->tb, s0);
    pb_puts(&c->tb, ", ");
    pb_puts(&c->tb, s1);
    pb_putc(&c->tb, '\n');
    emit_commit_dst(c, dst_tok, "TEMP[13]", defer);
}

static void emit_alu3(ps8_ctx_t *c, const char *opname, uint32_t dst_tok,
                      const char *s0, const char *s1, const char *s2, int defer) {
    uint32_t wmask = tok_wmask(dst_tok);
    int sat = (dst_tok & PS8_D3DSPDM_SATURATE) ? 1 : 0;
    const char *scale = dst_shift_imm(tok_dst_shift(dst_tok));

    if (wmask == 0u) return;
    if (sat && !scale) {
        uint32_t target_idx = defer ? PS8_T_DEFER : dst_temp_index(c, dst_tok);
        char wm[6];
        fmt_wmask(wm, wmask);
        pb_puts(&c->tb, opname);
        pb_reg(&c->tb, "_SAT TEMP[", target_idx, "]");
        pb_puts(&c->tb, wm);
        pb_puts(&c->tb, ", ");
        pb_puts(&c->tb, s0);
        pb_puts(&c->tb, ", ");
        pb_puts(&c->tb, s1);
        pb_puts(&c->tb, ", ");
        pb_puts(&c->tb, s2);
        pb_putc(&c->tb, '\n');
        return;
    }
    pb_puts(&c->tb, opname);
    pb_puts(&c->tb, " TEMP[13], ");
    pb_puts(&c->tb, s0);
    pb_puts(&c->tb, ", ");
    pb_puts(&c->tb, s1);
    pb_puts(&c->tb, ", ");
    pb_puts(&c->tb, s2);
    pb_putc(&c->tb, '\n');
    emit_commit_dst(c, dst_tok, "TEMP[13]", defer);
}

static void emit_arith(ps8_ctx_t *c, uint32_t op, uint32_t pos, int defer) {
    uint32_t dst_tok = c->code[pos + 1u];
    char s0[28], s1[28], s2[28];

    if (op != PS8_D3DSIO_BEM && tok_wmask(dst_tok) == 0u) {
        return;
    }

    switch (op) {
    case PS8_D3DSIO_MOV:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        emit_commit_dst(c, dst_tok, s0, defer);
        break;
    case PS8_D3DSIO_ADD:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        emit_alu2(c, "ADD", dst_tok, s0, s1, defer);
        break;
    case PS8_D3DSIO_SUB:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        emit_alu2(c, "SUB", dst_tok, s0, s1, defer);
        break;
    case PS8_D3DSIO_MUL:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        emit_alu2(c, "MUL", dst_tok, s0, s1, defer);
        break;
    case PS8_D3DSIO_MAD:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        load_src(c, c->code[pos + 4u], PS8_T_SRC2, 0, s2);
        emit_alu3(c, "MAD", dst_tok, s0, s1, s2, defer);
        break;
    case PS8_D3DSIO_DP3:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        emit_alu2(c, "DP3", dst_tok, s0, s1, defer);
        break;
    case PS8_D3DSIO_DP4:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        emit_alu2(c, "DP4", dst_tok, s0, s1, defer);
        break;
    case PS8_D3DSIO_LRP:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        load_src(c, c->code[pos + 4u], PS8_T_SRC2, 0, s2);
        emit_alu3(c, "LRP", dst_tok, s0, s1, s2, defer);
        break;
    case PS8_D3DSIO_CND: { /* (s0 > 0.5) ? s1 : s2 */
        uint32_t wmask = tok_wmask(dst_tok);
        int is_co = (c->code[pos] & PS8_D3DSI_COISSUE) ? 1 : 0;
        if (!c->is_ps14 && is_co && (wmask & 0x7u) && !(wmask & 0x8u)) {
            /* DX8 REF / Mesa Nine / Wine: co-issued color-pipe cnd in ps_1_0..1_3 selects s1 directly */
            load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
            emit_commit_dst(c, dst_tok, s1, defer);
        } else {
            uint32_t s0_tok = c->code[pos + 2u];
            if (!c->is_ps14) {
                s0_tok = (s0_tok & ~PS8_D3DSP_SWIZZLE_MASK) | (0xFFUL << PS8_D3DSP_SWIZZLE_SHIFT);
            }
            load_src(c, s0_tok, PS8_T_SRC0, 0, s0);
            load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
            load_src(c, c->code[pos + 4u], PS8_T_SRC2, 0, s2);
            pb_puts(&c->tb, "SLT TEMP[13], IMM[0].zzzz, ");
            pb_puts(&c->tb, s0); pb_putc(&c->tb, '\n');
            emit_alu3(c, "LRP", dst_tok, "TEMP[13]", s1, s2, defer);
        }
        break;
    }
    case PS8_D3DSIO_CMP: /* DX8 (s0 >= 0.0) ? s1 : s2 -> native TGSI CMP(s0, s2, s1) */
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 0, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 0, s1);
        load_src(c, c->code[pos + 4u], PS8_T_SRC2, 0, s2);
        emit_alu3(c, "CMP", dst_tok, s0, s2, s1, defer);
        break;
    case PS8_D3DSIO_BEM: { /* ps_1_4: rN.rg = s0.rg + M00/M01*s1.r + M10/M11*s1.g */
        uint32_t rn = tok_reg_num(dst_tok);
        uint32_t bconst = 8u + rn;
        uint32_t bmask = tok_wmask(dst_tok) & 0x3u;
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        load_src(c, c->code[pos + 3u], PS8_T_SRC1, 1, s1);
        pb_reg(&c->tb, "MAD TEMP[13].xy, TEMP[11].xxxx, CONST[", bconst, "].xyyy, TEMP[10].xyyy\n");
        pb_reg(&c->tb, "MAD TEMP[13].xy, TEMP[11].yyyy, CONST[", bconst, "].zwww, TEMP[13].xyyy\n");
        if (bmask == 0u) bmask = 0x3u;
        dst_tok = (dst_tok & ~PS8_D3DSP_WRITEMASK_MASK) | (bmask << PS8_D3DSP_WRITEMASK_SHIFT);
        emit_commit_dst(c, dst_tok, "TEMP[13]", defer);
        break;
    }
    default:
        break;
    }
}

static void emit_tex_ps14(ps8_ctx_t *c, uint32_t op, uint32_t pos) {
    uint32_t dst_tok = c->code[pos + 1u];
    uint32_t drt = tok_reg_type(dst_tok);
    uint32_t drn = tok_reg_num(dst_tok);
    char s0[28];

    switch (op) {
    case PS8_D3DSIO_TEX: /* texld rN, tM/rM */
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        emit_tex_sample(c, drn, "TEMP[10]", drn, 0);
        break;
    case PS8_D3DSIO_TEXCOORD: { /* texcrd rN.rgb/.rg, tM (unclamped in ps_1_4) */
        uint32_t wmask = tok_wmask(dst_tok) & 0x7u;
        char wm[6];
        if (wmask == 0u) wmask = 0x7u;
        fmt_wmask(wm, wmask);
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, (dst_tok & PS8_D3DSPDM_SATURATE) ? "MOV_SAT TEMP[" : "MOV TEMP[");
        pb_putu(&c->tb, drn);
        pb_puts(&c->tb, "]");
        pb_puts(&c->tb, wm);
        pb_puts(&c->tb, ", TEMP[10]\n");
        break;
    }
    case PS8_D3DSIO_TEXKILL:
        if (drt == PS8_D3DSPR_TEXTURE) {
            pb_reg(&c->tb, "KILL_IF IN[", (uint32_t)c->in_tc[drn], "].xyzz\n");
        } else {
            pb_reg(&c->tb, "KILL_IF TEMP[", drn, "].xyzz\n");
        }
        break;
    case PS8_D3DSIO_TEXDEPTH:
        emit_depth_div(c, drn);
        break;
    default:
        break;
    }
}

static void emit_tex_ps11(ps8_ctx_t *c, uint32_t op, uint32_t pos) {
    uint32_t dst_tok = c->code[pos + 1u];
    uint32_t n = tok_reg_num(dst_tok);
    uint32_t dst_t = 6u + n;
    char s0[28];
    char tc_ref[16];
    ps8_buf_t lb;

    if (c->in_tc[n] >= 0) {
        pb_init(&lb, tc_ref, 16u);
        pb_reg(&lb, "IN[", (uint32_t)c->in_tc[n], "]");
    } else {
        tc_ref[0] = '\0';
    }

    switch (op) {
    case PS8_D3DSIO_TEX:
        emit_tex_sample(c, dst_t, tc_ref, n, 1);
        break;
    case PS8_D3DSIO_TEXCOORD:
        pb_reg(&c->tb, "MOV_SAT TEMP[", dst_t, "].xyz, ");
        pb_puts(&c->tb, tc_ref); pb_putc(&c->tb, '\n');
        pb_reg(&c->tb, "MOV TEMP[", dst_t, "].w, IMM[0].xxxx\n");
        break;
    case PS8_D3DSIO_TEXKILL:
        pb_puts(&c->tb, "KILL_IF ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ".xyzz\n");
        break;
    case PS8_D3DSIO_TEXBEM:
    case PS8_D3DSIO_TEXBEML:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "MOV TEMP[13], ");
        pb_puts(&c->tb, tc_ref); pb_putc(&c->tb, '\n');
        if (!c->is_ps14 && n < 4u && (c->proj_mask & (1u << n))) {
            /* Projective divide on static texcoord BEFORE bump displacement (non-projected sample) */
            pb_puts(&c->tb,
                    "ABS TEMP[11].x, TEMP[13].wwww\n"
                    "SLT TEMP[11].x, IMM[2].zzzz, TEMP[11].xxxx\n"
                    "LRP TEMP[11].y, TEMP[11].xxxx, TEMP[13].wwww, IMM[0].xxxx\n"
                    "RCP TEMP[11].y, TEMP[11].yyyy\n"
                    "MUL TEMP[13].xy, TEMP[13].xyyy, TEMP[11].yyyy\n");
        }
        pb_reg(&c->tb, "MAD TEMP[13].xy, TEMP[10].xxxx, CONST[", 8u + n, "].xyyy, TEMP[13].xyyy\n");
        pb_reg(&c->tb, "MAD TEMP[13].xy, TEMP[10].yyyy, CONST[", 8u + n, "].zwww, TEMP[13].xyyy\n");
        emit_tex_sample(c, dst_t, "TEMP[13]", n, 0);
        if (op == PS8_D3DSIO_TEXBEML) {
            pb_reg(&c->tb, "MAD_SAT TEMP[13].x, TEMP[10].zzzz, CONST[", 14u + n, "].xxxx, CONST[");
            pb_putu(&c->tb, 14u + n);
            pb_puts(&c->tb, "].yyyy\n");
            pb_reg(&c->tb, "MUL TEMP[", dst_t, "], TEMP[");
            pb_putu(&c->tb, dst_t);
            pb_puts(&c->tb, "], TEMP[13].xxxx\n");
        }
        break;
    case PS8_D3DSIO_TEXREG2AR:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb,
                "MOV TEMP[13].xy, TEMP[10].wxww\n"
                "MOV TEMP[13].zw, IMM[0].wwwx\n");
        emit_tex_sample(c, dst_t, "TEMP[13]", n, 0);
        break;
    case PS8_D3DSIO_TEXREG2GB:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb,
                "MOV TEMP[13].xy, TEMP[10].yzyy\n"
                "MOV TEMP[13].zw, IMM[0].wwwx\n");
        emit_tex_sample(c, dst_t, "TEMP[13]", n, 0);
        break;
    case PS8_D3DSIO_TEXREG2RGB:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb,
                "MOV TEMP[13].xyz, TEMP[10]\n"
                "MOV TEMP[13].w, IMM[0].xxxx\n");
        emit_tex_sample(c, dst_t, "TEMP[13]", n, 0);
        break;
    case PS8_D3DSIO_TEXDP3:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_reg(&c->tb, "DP3 TEMP[", dst_t, "], ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n");
        break;
    case PS8_D3DSIO_TEXDP3TEX:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[13].x, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n"
                        "MOV TEMP[13].yzw, IMM[0].wwwx\n");
        emit_tex_sample(c, dst_t, "TEMP[13]", n, 0);
        break;
    case PS8_D3DSIO_TEXM3x2PAD:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].x, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n");
        c->m3_row = 1u;
        break;
    case PS8_D3DSIO_TEXM3x2TEX:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].y, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n"
                        "MOV TEMP[15].zw, IMM[0].wwwx\n");
        emit_tex_sample(c, dst_t, "TEMP[15]", n, 0);
        c->m3_row = 0u;
        break;
    case PS8_D3DSIO_TEXM3x2DEPTH:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].y, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n");
        emit_depth_div(c, PS8_T_M3);
        c->m3_row = 0u;
        break;
    case PS8_D3DSIO_TEXM3x3PAD:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        if (c->m3_row == 0u) {
            pb_puts(&c->tb, "DP3 TEMP[15].x, ");
            pb_puts(&c->tb, tc_ref);
            pb_puts(&c->tb, ", TEMP[10]\n");
            pb_puts(&c->tb, "MOV TEMP[14].x, ");
            pb_puts(&c->tb, tc_ref);
            pb_puts(&c->tb, ".wwww\n");
            c->m3_row = 1u;
        } else {
            pb_puts(&c->tb, "DP3 TEMP[15].y, ");
            pb_puts(&c->tb, tc_ref);
            pb_puts(&c->tb, ", TEMP[10]\n");
            pb_puts(&c->tb, "MOV TEMP[14].y, ");
            pb_puts(&c->tb, tc_ref);
            pb_puts(&c->tb, ".wwww\n");
            c->m3_row = 2u;
        }
        break;
    case PS8_D3DSIO_TEXM3x3:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].z, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n"
                        "MOV TEMP[15].w, IMM[0].xxxx\n");
        pb_reg(&c->tb, "MOV TEMP[", dst_t, "], TEMP[15]\n");
        c->m3_row = 0u;
        break;
    case PS8_D3DSIO_TEXM3x3TEX:
    case PS8_D3DSIO_TEXM3x3DIFF:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].z, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n"
                        "MOV TEMP[15].w, IMM[0].xxxx\n");
        emit_tex_sample(c, dst_t, "TEMP[15]", n, 0);
        c->m3_row = 0u;
        break;
    case PS8_D3DSIO_TEXM3x3SPEC:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].z, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n");
        load_src(c, c->code[pos + 3u], PS8_T_DEFER, 1, s0);
        emit_m3x3_reflect_sample(c, n);
        c->m3_row = 0u;
        break;
    case PS8_D3DSIO_TEXM3x3VSPEC:
        load_src(c, c->code[pos + 2u], PS8_T_SRC0, 1, s0);
        pb_puts(&c->tb, "DP3 TEMP[15].z, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ", TEMP[10]\n");
        pb_puts(&c->tb, "MOV TEMP[14].z, ");
        pb_puts(&c->tb, tc_ref);
        pb_puts(&c->tb, ".wwww\n");
        emit_m3x3_reflect_sample(c, n);
        c->m3_row = 0u;
        break;
    default:
        break;
    }
}

static void emit_fog_and_output(ps8_ctx_t *c) {
    uint32_t fog_col = (uint32_t)c->info.fog_const_base;
    uint32_t fog_prm = fog_col + 1u;

    if (c->fog_mode == PS8_FOG_NONE) {
        pb_puts(&c->tb, "MOV_SAT OUT[0], TEMP[0]\nEND\n");
        return;
    }

    /* DX8 clamps r0 to [0, 1] before fixed-function fog blend */
    pb_puts(&c->tb, "MOV_SAT TEMP[0], TEMP[0]\n");

    if (c->fog_mode == PS8_FOG_VERTEX) {
        pb_reg(&c->tb, "MOV_SAT TEMP[13].w, IN[", (uint32_t)c->in_gen0, "].wwww\n");
    } else {
        if (c->fog_use_z == 1u) {
            pb_reg(&c->tb, "MOV TEMP[13].w, IN[", (uint32_t)c->in_pos, "].zzzz\n");
        } else if (c->fog_use_z == 2u) {
            pb_reg(&c->tb, "ABS TEMP[13].w, IN[", (uint32_t)c->in_pos, "].wwww\n");
            pb_puts(&c->tb, "MAX TEMP[13].w, TEMP[13].wwww, IMM[2].zzzz\n"
                            "RCP TEMP[13].w, TEMP[13].wwww\n");
        } else {
            pb_reg(&c->tb, "ABS TEMP[13].w, IN[", (uint32_t)c->in_gen0, "].wwww\n");
        }
        if (c->fog_mode == PS8_FOG_LINEAR) {
            pb_reg(&c->tb, "SUB TEMP[13].w, CONST[", fog_prm, "].xxxx, TEMP[13].wwww\n");
            pb_reg(&c->tb, "MUL_SAT TEMP[13].w, TEMP[13].wwww, CONST[", fog_prm, "].yyyy\n");
        } else if (c->fog_mode == PS8_FOG_EXP) {
            pb_reg(&c->tb, "MUL TEMP[13].w, TEMP[13].wwww, CONST[", fog_prm, "].zzzz\n");
            pb_puts(&c->tb,
                    "MIN TEMP[13].w, TEMP[13].wwww, IMM[3].xxxx\n"
                    "MUL TEMP[13].w, TEMP[13].wwww, IMM[2].wwww\n"
                    "EX2 TEMP[13].w, TEMP[13].wwww\n"
                    "MOV_SAT TEMP[13].w, TEMP[13].wwww\n");
        } else { /* PS8_FOG_EXP2 */
            pb_reg(&c->tb, "MUL TEMP[13].w, TEMP[13].wwww, CONST[", fog_prm, "].zzzz\n");
            pb_puts(&c->tb,
                    "MIN TEMP[13].w, TEMP[13].wwww, IMM[3].xxxx\n"
                    "MUL TEMP[13].w, TEMP[13].wwww, TEMP[13].wwww\n"
                    "MUL TEMP[13].w, TEMP[13].wwww, IMM[2].wwww\n"
                    "EX2 TEMP[13].w, TEMP[13].wwww\n"
                    "MOV_SAT TEMP[13].w, TEMP[13].wwww\n");
        }
    }

    pb_reg(&c->tb, "LRP TEMP[0].xyz, TEMP[13].wwww, TEMP[0], CONST[", fog_col, "]\n");
    pb_puts(&c->tb,
            "MOV OUT[0], TEMP[0]\n"
            "END\n");
}

static void ps8_pass2_emit(ps8_ctx_t *c) {
    uint32_t pos = 1u;
    uint32_t def_cursor = 0u;
    uint32_t i;

    for (i = 0u; i < 8u; i++) c->active_def_imm[i] = -1;
    c->m3_row = 0u;
    c->has_deferred = 0u;
    c->deferred_dst_tok = 0u;

    while (pos < c->code_dwords) {
        uint32_t tok = c->code[pos];
        uint32_t op = tok & PS8_D3DSI_OPCODE_MASK;
        int nparams;
        uint32_t next_pos;

        if (op == PS8_D3DSIO_END) {
            emit_flush_deferred(c);
            break;
        }
        if (op == PS8_D3DSIO_COMMENT) {
            uint32_t csz = (tok & PS8_D3DSI_COMMENTSIZE_MASK) >> PS8_D3DSI_COMMENTSIZE_SHIFT;
            pos += 1u + csz;
            continue;
        }

        nparams = opcode_param_count(op, (int)c->is_ps14);
        next_pos = pos + 1u + (uint32_t)nparams;

        if (op == PS8_D3DSIO_NOP) {
            /* Nothing */
        } else if (op == PS8_D3DSIO_DEF) {
            if (def_cursor < (uint32_t)c->num_defs && c->defs[def_cursor].pc == pos) {
                c->active_def_imm[c->defs[def_cursor].reg] = (int8_t)c->defs[def_cursor].imm_idx;
                def_cursor++;
            }
        } else if (op == PS8_D3DSIO_PHASE) {
            emit_flush_deferred(c);
            c->m3_row = 0u;
        } else if (is_arith_op(op)) {
            int is_co = (tok & PS8_D3DSI_COISSUE) ? 1 : 0;
            if (!is_co) {
                int defer;
                emit_flush_deferred(c);
                defer = next_is_coissue(c, next_pos);
                emit_arith(c, op, pos, defer);
                if (defer) {
                    uint32_t dtok = c->code[pos + 1u];
                    if (op == PS8_D3DSIO_BEM) {
                        uint32_t bmask = tok_wmask(dtok) & 0x3u;
                        if (bmask == 0u) bmask = 0x3u;
                        dtok = (dtok & ~PS8_D3DSP_WRITEMASK_MASK) |
                               (bmask << PS8_D3DSP_WRITEMASK_SHIFT);
                    }
                    c->has_deferred = 1u;
                    c->deferred_dst_tok = dtok;
                }
            } else {
                /* Co-issued partner executes reading unmodified pre-pair registers */
                uint32_t partner_dst_tok = c->code[pos + 1u];
                emit_arith(c, op, pos, 0);
                /* Prevent co-issue write-mask overlap from clobbering partner's written lanes */
                if (c->has_deferred &&
                    dst_temp_index(c, partner_dst_tok) == dst_temp_index(c, c->deferred_dst_tok)) {
                    uint32_t pmask = tok_wmask(partner_dst_tok);
                    uint32_t dmask;
                    if (op == PS8_D3DSIO_BEM) {
                        pmask &= 0x3u;
                        if (pmask == 0u) pmask = 0x3u;
                    }
                    dmask = tok_wmask(c->deferred_dst_tok) & ~pmask;
                    c->deferred_dst_tok = (c->deferred_dst_tok & ~PS8_D3DSP_WRITEMASK_MASK) |
                                          ((dmask & 0xFu) << PS8_D3DSP_WRITEMASK_SHIFT);
                }
                if (!next_is_coissue(c, next_pos)) {
                    emit_flush_deferred(c);
                }
            }
        } else {
            emit_flush_deferred(c);
            if (c->is_ps14) {
                emit_tex_ps14(c, op, pos);
            } else {
                emit_tex_ps11(c, op, pos);
            }
        }

        pos = next_pos;
    }

    emit_fog_and_output(c);
}

/* ============================================================================
 * Public Entry Points
 * ============================================================================ */
int viogpu_ps8_prescan(const uint32_t *code, uint32_t code_dwords,
                       uint32_t *out_version, uint8_t *out_tex_used_mask,
                       uint8_t *out_uses_bump_mask) {
    ps8_ctx_t ctx;

    if (out_version) *out_version = 0u;
    if (out_tex_used_mask) *out_tex_used_mask = 0u;
    if (out_uses_bump_mask) *out_uses_bump_mask = 0u;

    if (!code || code_dwords < 2u) {
        return 0;
    }

    if (code[0] != PS8_VER_1_0 && code[0] != PS8_VER_1_1 && code[0] != PS8_VER_1_2 &&
        code[0] != PS8_VER_1_3 && code[0] != PS8_VER_1_4) {
        return 0;
    }

    ps8_zero(&ctx, (uint32_t)sizeof(ctx));
    ctx.code = code;
    ctx.code_dwords = code_dwords;
    ctx.info.version = code[0];
    ctx.is_ps14 = (code[0] == PS8_VER_1_4) ? 1u : 0u;

    if (ps8_pass1_scan(&ctx) != PS8_OK) {
        return 0;
    }

    if (out_version) *out_version = ctx.info.version;
    if (out_tex_used_mask) *out_tex_used_mask = ctx.info.tex_used_mask;
    if (out_uses_bump_mask) *out_uses_bump_mask = ctx.info.uses_bump_mask;
    return 1;
}

int viogpu_ps8_compile(const uint32_t *code, uint32_t code_dwords,
                       const uint8_t tex_targets[PS8_MAX_STAGES],
                       uint32_t fog_mode, uint32_t fog_use_z,
                       uint16_t bump_signed_modes, uint8_t proj_mask,
                       char *out_tgsi, uint32_t out_cap,
                       ps8_info_t *info) {
    ps8_ctx_t ctx;
    uint32_t s;
    int rc;

    if (!code || code_dwords < 2u || !out_tgsi || out_cap == 0u || fog_mode > PS8_FOG_VERTEX) {
        return PS8_ERR_INVALID;
    }

    if (code[0] != PS8_VER_1_0 && code[0] != PS8_VER_1_1 && code[0] != PS8_VER_1_2 &&
        code[0] != PS8_VER_1_3 && code[0] != PS8_VER_1_4) {
        return PS8_ERR_INVALID;
    }

    ps8_zero(&ctx, (uint32_t)sizeof(ctx));
    ctx.code = code;
    ctx.code_dwords = code_dwords;
    ctx.fog_mode = fog_mode;
    ctx.fog_use_z = (fog_use_z <= 2u) ? fog_use_z : 1u;
    ctx.bump_signed_modes = bump_signed_modes & 0x0FFFu;
    ctx.proj_mask = proj_mask & 0x0Fu;
    ctx.info.version = code[0];
    ctx.is_ps14 = (code[0] == PS8_VER_1_4) ? 1u : 0u;

    for (s = 0u; s < PS8_MAX_STAGES; s++) {
        uint8_t t = tex_targets ? tex_targets[s] : PS8_TEX_2D;
        ctx.tex_targets[s] = (t <= PS8_TEX_3D) ? t : PS8_TEX_2D;
    }

    pb_init(&ctx.tb, out_tgsi, out_cap);

    rc = ps8_pass1_scan(&ctx);
    if (rc != PS8_OK) {
        return rc;
    }

    ps8_emit_header(&ctx);
    ps8_pass2_emit(&ctx);

    if (ctx.tb.overflow) {
        return PS8_ERR_OVERFLOW;
    }

    ctx.info.out_len = ctx.tb.len;
    if (info) {
        *info = ctx.info;
    }
    return PS8_OK;
}
