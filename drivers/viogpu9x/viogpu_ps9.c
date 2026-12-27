/*
 * viogpu_ps9.c - DirectX 9.0c Pixel Shader (ps_2_0 / ps_2_a / ps_2_b / ps_3_0) ->
 *                Gallium TGSI FRAG Compiler
 *
 * Standalone, zero-CRT, Win98 SE stack-safe (< 2000 B/frame) compiler targeting
 * VirGLRenderer 1.1.0 / Gallium TGSI FRAG shaders.
 *
 * Key VirGL 1.1.0 TGSI invariants enforced:
 *  - Individual DCL SAMP[k] (NEVER range-declared!)
 *  - Fragment oDepth semantic is DCL OUT[N], POSITION (declared AFTER COLOR outputs!),
 *    written strictly with single-component .z mask (MOV_SAT OUT[N].z, ...)
 *  - Always declare DCL OUT[0], COLOR if any MRT oC1..oC3 is written
 *  - FACE (vFace) immediately copied to TEMP via full .xyzw MOV (NO .x writemask!)
 *  - CMP swaps src1/src2 (D3D cmp >= 0 ? s1 : s2 vs TGSI CMP < 0 ? s1 : s2!)
 *  - KILL_IF tests all 4 lanes (.xyzw) in ps_2_0 / ps_3_0 (masked lanes filled with 1.0)
 *  - TXD places SAMP[n] AFTER ddx, ddy; projective CUBE divides xyz/w explicitly
 *  - POW/RCP inputs .xxxx; XPD uses .xyz temp; DST uses .xyzw temp; NRM lowered
 *  - All subroutines (call/callnz/label/ret) inlined at compile time!
 */
#include "viogpu_ps9.h"

/* ---- D3D9 Shader Bytecode Constants ---- */
#define OP_MASK             0x0000FFFFu
#define OP_CTRL_SHIFT       16u
#define OP_CTRL_MASK        0x00FF0000u
#define OP_LEN_SHIFT        24u
#define OP_LEN_MASK         0x0F000000u
#define OP_PRED_BIT         0x10000000u

#define OP_NOP              0u
#define OP_MOV              1u
#define OP_ADD              2u
#define OP_SUB              3u
#define OP_MAD              4u
#define OP_MUL              5u
#define OP_RCP              6u
#define OP_RSQ              7u
#define OP_DP3              8u
#define OP_DP4              9u
#define OP_MIN              10u
#define OP_MAX              11u
#define OP_SLT              12u
#define OP_SGE              13u
#define OP_EXP              14u
#define OP_LOG              15u
#define OP_LIT              16u
#define OP_DST              17u
#define OP_LRP              18u
#define OP_FRC              19u
#define OP_M4x4             20u
#define OP_M4x3             21u
#define OP_M3x4             22u
#define OP_M3x3             23u
#define OP_M3x2             24u
#define OP_CALL             25u
#define OP_CALLNZ           26u
#define OP_LOOP             27u
#define OP_RET              28u
#define OP_ENDLOOP          29u
#define OP_LABEL            30u
#define OP_DCL              31u
#define OP_POW              32u
#define OP_CRS              33u
#define OP_SGN              34u
#define OP_ABS              35u
#define OP_NRM              36u
#define OP_SINCOS           37u
#define OP_REP              38u
#define OP_ENDREP           39u
#define OP_IF               40u
#define OP_IFC              41u
#define OP_ELSE             42u
#define OP_ENDIF            43u
#define OP_BREAK            44u
#define OP_BREAKC           45u
#define OP_DEFB             47u
#define OP_DEFI             48u
#define OP_TEXKILL          65u
#define OP_TEX              66u
#define OP_EXPP             78u
#define OP_LOGP             79u
#define OP_DEF              81u
#define OP_CMP              88u
#define OP_DP2ADD           90u
#define OP_DSX              91u
#define OP_DSY              92u
#define OP_TEXLDD           93u
#define OP_SETP             94u
#define OP_TEXLDL           95u
#define OP_BREAKP           96u
#define OP_COMMENT          0xFFFEu
#define OP_END              0xFFFFu

/* Register types */
#define RT_TEMP             0u
#define RT_INPUT            1u
#define RT_CONST            2u
#define RT_TEXTURE          3u
#define RT_CONSTINT         7u
#define RT_COLOROUT         8u
#define RT_DEPTHOUT         9u
#define RT_SAMPLER          10u
#define RT_CONST2           11u
#define RT_CONST3           12u
#define RT_CONST4           13u
#define RT_CONSTBOOL        14u
#define RT_LOOP             15u
#define RT_MISCTYPE         17u
#define RT_LABEL            18u
#define RT_PREDICATE        19u

/* Source modifiers */
#define SM_NONE             0u
#define SM_NEG              1u
#define SM_BIAS             2u
#define SM_BIASNEG          3u
#define SM_SIGN             4u
#define SM_SIGNNEG          5u
#define SM_COMP             6u
#define SM_X2               7u
#define SM_X2NEG            8u
#define SM_DZ               9u
#define SM_DW               10u
#define SM_ABS              11u
#define SM_ABSNEG           12u
#define SM_NOT              13u

/* Destination modifiers */
#define DM_SATURATE         0x00100000u
#define DM_CENTROID         0x00400000u

/* TEX flags in op_ctrl */
#define TEXLD_PROJECT       0x01u
#define TEXLD_BIAS          0x02u

/* Comparison codes */
#define CMP_GT              1u
#define CMP_EQ              2u
#define CMP_GE              3u
#define CMP_LT              4u
#define CMP_NE              5u
#define CMP_LE              6u

#define PS9_MAX_IMMS        320u
#define PS9_MAX_LOOP_DEPTH  8u
#define PS9_MAX_CALL_DEPTH  8u

/* ---- Zero-CRT Helpers (volatile prevents GCC -O2 from synthesizing CRT memset/memcpy!) ---- */
static void ps9_zero(void *p, uint32_t n) {
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--) *b++ = 0u;
}

static void ps9_copy(void *dst, const void *src, uint32_t n) {
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
}

static inline uint32_t tok_rtype(uint32_t t) {
    return ((t >> 28) & 0x7u) | ((t >> 8) & 0x18u);
}

static inline uint32_t tok_rnum(uint32_t t) {
    uint32_t rt = tok_rtype(t);
    uint32_t rn = t & 0x7FFu;
    if (rt == RT_CONST2)      rn += 2048u;
    else if (rt == RT_CONST3) rn += 4096u;
    else if (rt == RT_CONST4) rn += 6144u;
    return rn;
}

static inline uint32_t tok_is_const_f(uint32_t rt) {
    return (rt == RT_CONST || rt == RT_CONST2 || rt == RT_CONST3 || rt == RT_CONST4) ? 1u : 0u;
}

static inline uint32_t tok_wmask(uint32_t t) {
    return (t >> 16) & 0x0Fu;
}

static inline uint32_t tok_swiz_c(uint32_t t, uint32_t lane) {
    return (t >> (16u + lane * 2u)) & 3u;
}

static inline uint32_t tok_srcmod(uint32_t t) {
    return (t >> 24) & 0x0Fu;
}

static inline int tok_is_rel(uint32_t t) {
    return (t & 0x00002000u) ? 1 : 0;
}

static inline uint32_t f2u32(float f) {
    union { float fv; uint32_t uv; } u;
    u.fv = f;
    return u.uv;
}

static inline float u2f32(uint32_t uv) {
    union { float fv; uint32_t uv; } u;
    u.uv = uv;
    return u.fv;
}

/* ---- Bounded String Builder ---- */
typedef struct {
    char    *buf;
    uint32_t cap;
    uint32_t len;
    int      overflow;
} sb_t;

static void sb_putc(sb_t *s, char c) {
    if (s->len + 1u < s->cap) s->buf[s->len++] = c;
    else s->overflow = 1;
}

static void sb_puts(sb_t *s, const char *str) {
    while (*str) sb_putc(s, *str++);
}

static void sb_putu(sb_t *s, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (v == 0u) { sb_putc(s, '0'); return; }
    while (v > 0u) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0u) sb_putc(s, tmp[--n]);
}

static void sb_puthex32(sb_t *s, uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    int i;
    sb_puts(s, "0x");
    for (i = 28; i >= 0; i -= 4) sb_putc(s, hex[(v >> i) & 0xFu]);
}

static void sb_put_wmask(sb_t *s, uint32_t wm) {
    if (wm == 0xFu) return;
    sb_putc(s, '.');
    if (wm & 1u) sb_putc(s, 'x');
    if (wm & 2u) sb_putc(s, 'y');
    if (wm & 4u) sb_putc(s, 'z');
    if (wm & 8u) sb_putc(s, 'w');
}

static void sb_put_swiz(sb_t *s, uint32_t sw) {
    static const char ch[4] = { 'x', 'y', 'z', 'w' };
    sb_putc(s, '.');
    sb_putc(s, ch[(sw >> 0) & 3u]);
    sb_putc(s, ch[(sw >> 2) & 3u]);
    sb_putc(s, ch[(sw >> 4) & 3u]);
    sb_putc(s, ch[(sw >> 6) & 3u]);
}

static void sb_put_rep(sb_t *s, uint32_t c) {
    static const char ch[4] = { 'x', 'y', 'z', 'w' };
    char cc = ch[c & 3u];
    sb_putc(s, '.');
    sb_putc(s, cc); sb_putc(s, cc); sb_putc(s, cc); sb_putc(s, cc);
}

/* ---- Parsed Instruction Representation ---- */
typedef struct {
    uint32_t tok;
    uint32_t rel_tok;
    uint8_t  has_rel;
} ps9_param_t;

typedef struct {
    uint32_t    op;
    uint32_t    op_ctrl;
    uint8_t     predicated;
    uint8_t     ndst;
    uint8_t     nsrc;
    ps9_param_t dst;
    ps9_param_t pred;
    ps9_param_t src[4];
    uint32_t    next_pc;
} ps9_inst_t;

static int ps9_op_arity(uint32_t op, uint32_t major, uint8_t *ndst, uint8_t *nsrc) {
    *ndst = 0u; *nsrc = 0u;
    switch (op) {
    case OP_NOP: case OP_ELSE: case OP_ENDIF: case OP_ENDLOOP:
    case OP_ENDREP: case OP_RET: case OP_BREAK: case OP_END:
        return 1;
    case OP_CALL: case OP_LABEL: case OP_REP: case OP_IF: case OP_BREAKP:
        *nsrc = 1u; return 1;
    case OP_TEXKILL:
        *ndst = 1u; *nsrc = 0u; return 1;
    case OP_CALLNZ: case OP_LOOP: case OP_IFC: case OP_BREAKC:
        *nsrc = 2u; return 1;
    case OP_MOV: case OP_RCP: case OP_RSQ: case OP_EXP: case OP_EXPP:
    case OP_LOG: case OP_LOGP: case OP_LIT: case OP_FRC: case OP_ABS:
    case OP_NRM: case OP_DSX: case OP_DSY:
        *ndst = 1u; *nsrc = 1u; return 1;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DP3: case OP_DP4:
    case OP_MIN: case OP_MAX: case OP_SLT: case OP_SGE: case OP_DST:
    case OP_M4x4: case OP_M4x3: case OP_M3x4: case OP_M3x3: case OP_M3x2:
    case OP_POW: case OP_CRS: case OP_SETP: case OP_TEX: case OP_TEXLDL:
        *ndst = 1u; *nsrc = 2u; return 1;
    case OP_MAD: case OP_LRP: case OP_CMP: case OP_DP2ADD: case OP_SGN:
        *ndst = 1u; *nsrc = 3u; return 1;
    case OP_SINCOS:
        *ndst = 1u; *nsrc = (major >= 3u) ? 1u : 3u; return 1;
    case OP_TEXLDD:
        *ndst = 1u; *nsrc = 4u; return 1;
    default:
        return 0;
    }
}

static int ps9_decode_inst(const uint32_t *code, uint32_t ndw, uint32_t pc,
                           uint32_t major, ps9_inst_t *out) {
    uint32_t tok, op, ilen, end_pc, i;
    if (pc >= ndw) return 0;
    tok = code[pc++];
    op  = tok & OP_MASK;
    ps9_zero(out, sizeof(*out));
    out->op         = op;
    out->op_ctrl    = (tok & OP_CTRL_MASK) >> OP_CTRL_SHIFT;
    out->predicated = (tok & OP_PRED_BIT) ? 1u : 0u;

    if (op == OP_END) { out->next_pc = pc; return 1; }
    if (op == OP_COMMENT) {
        uint32_t csz = (tok >> 16) & 0x7FFFu;
        if (csz > ndw - pc) return 0;
        out->next_pc = pc + csz;
        return 1;
    }
    if (op == OP_DCL) {
        if (2u > ndw - pc) return 0;
        out->src[0].tok = code[pc++];
        out->dst.tok    = code[pc++];
        out->next_pc    = pc;
        return 1;
    }
    if (op == OP_DEF || op == OP_DEFI) {
        if (5u > ndw - pc) return 0;
        out->dst.tok    = code[pc++];
        out->src[0].tok = code[pc++];
        out->src[1].tok = code[pc++];
        out->src[2].tok = code[pc++];
        out->src[3].tok = code[pc++];
        out->next_pc    = pc;
        return 1;
    }
    if (op == OP_DEFB) {
        if (2u > ndw - pc) return 0;
        out->dst.tok    = code[pc++];
        out->src[0].tok = code[pc++];
        out->next_pc    = pc;
        return 1;
    }

    ilen = (tok & OP_LEN_MASK) >> OP_LEN_SHIFT;
    if (ilen > ndw - pc) return 0;
    end_pc = pc + ilen;

    if (!ps9_op_arity(op, major, &out->ndst, &out->nsrc)) return 0;

    if (out->ndst) {
        if (pc >= end_pc) return 0;
        out->dst.tok = code[pc++];
        if (tok_is_rel(out->dst.tok)) {
            if (pc >= end_pc) return 0;
            out->dst.has_rel = 1u;
            out->dst.rel_tok = code[pc++];
        }
    }
    if (out->predicated) {
        if (pc >= end_pc) return 0;
        out->pred.tok = code[pc++];
    }
    for (i = 0u; i < out->nsrc; i++) {
        if (op == OP_SGN && major >= 3u && i == 1u && pc == end_pc) {
            out->nsrc = 1u;
            break;
        }
        if (pc >= end_pc) return 0;
        out->src[i].tok = code[pc++];
        if (tok_is_rel(out->src[i].tok)) {
            if (pc >= end_pc) return 0;
            out->src[i].has_rel = 1u;
            out->src[i].rel_tok = code[pc++];
        }
    }
    out->next_pc = end_pc;
    return 1;
}

/* ---- Compiler State (caller-allocated scratch buffer) ---- */
typedef struct {
    const uint32_t *code;
    uint32_t        ndw;
    uint32_t        version;
    uint32_t        major;
    uint32_t        minor;
    int             is_sm3;
    ps9_info_t      info;

    uint32_t        fog_mode;
    uint32_t        fog_use_z;
    uint8_t         eff_tex_target[PS9_MAX_SAMPS];

    /* DEF / DEFI / DEFB tables */
    uint32_t        def_f_mask[7];
    uint32_t        def_f_bits[PS9_MAX_CONSTF][4];
    int16_t         def_f_imm[PS9_MAX_CONSTF];
    uint16_t        def_i_mask;
    int32_t         def_i_vals[PS9_MAX_CONSTI][4];
    int16_t         def_i_imm[PS9_MAX_CONSTI];
    uint16_t        def_b_mask;
    uint32_t        def_b_vals[PS9_MAX_CONSTB];
    int16_t         def_b_imm[PS9_MAX_CONSTB];

    /* Immediate pool: IMM[0]={0,1,0.5,2}, IMM[1]={-1,-1.442695,1e-12,0} */
    uint32_t        num_imms;
    uint32_t        imms[PS9_MAX_IMMS][4];

    /* Label table */
    uint32_t        num_labels;
    uint16_t        label_id[PS9_MAX_LABELS];
    uint32_t        label_pc[PS9_MAX_LABELS];
    uint8_t         label_has_early_ret[PS9_MAX_LABELS];

    /* Scratch decoded instruction (off Win98 recursive stack!) */
    ps9_inst_t      cur_ins;

    /* Input slot mapping */
    int8_t          in_v0_slot;
    int8_t          in_v1_slot;
    int8_t          in_tc_slot[8];
    int8_t          in_sm3_slot[PS9_MAX_INS];
    int8_t          in_pos_slot;    /* POSITION (table fog or SM3 vPos) */
    int8_t          in_fog_slot;    /* GENERIC[0] (SM2 vertex fog) */
    int8_t          in_face_slot;   /* FACE (SM3 vFace) */

    /* Output slot mapping */
    int8_t          out_c_slot[PS9_MAX_MRTS];
    int8_t          out_depth_slot;

    /* Temp allocation */
    uint32_t        max_user_temp;
    uint8_t         user_temp_used[PS9_MAX_TEMPS];
    uint8_t         uses_p0;
    uint8_t         uses_loop;
    uint8_t         uses_rel_in;
    uint16_t        rel_in_off_mask;
    int16_t         rel_in_off_imm[PS9_MAX_INS];
    uint32_t        p0_temp;
    uint32_t        rel_temp;
    uint32_t        v_arr_base;
    uint32_t        vface_temp;     /* Pitfall #5: full .xyzw copy of IN[face] */
    uint32_t        vpos_temp;      /* SM3 vPos integer pixel center */
    uint32_t        oc_temp[PS9_MAX_MRTS];
    uint32_t        odepth_temp;
    uint32_t        loop_cnt_temp[PS9_MAX_LOOP_DEPTH];
    uint32_t        loop_al_temp[PS9_MAX_LOOP_DEPTH];
    uint32_t        loop_step_temp[PS9_MAX_LOOP_DEPTH];
    uint32_t        scratch_t0;
    uint32_t        scratch_t1;
    uint32_t        scratch_t2;
    uint32_t        scratch_t3;
    uint32_t        pred_val_temp;
    uint32_t        pred_msk_temp;
    uint32_t        total_temps;

    /* Loop / call runtime emission state */
    uint32_t        loop_depth;
    uint8_t         loop_is_loop[PS9_MAX_LOOP_DEPTH];
    int32_t         active_al_depth;
    uint32_t        call_depth;
    int             main_emitted_ret;

    sb_t            sb;
} ps9_ctx_t;

typedef char ps9_scratch_size_check[(sizeof(ps9_ctx_t) <= PS9_SCRATCH_BYTES) ? 1 : -1];

static int ps9_add_imm(ps9_ctx_t *c, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    uint32_t i;
    for (i = 0u; i < c->num_imms; i++) {
        if (c->imms[i][0] == x && c->imms[i][1] == y &&
            c->imms[i][2] == z && c->imms[i][3] == w) {
            return (int)i;
        }
    }
    if (c->num_imms >= PS9_MAX_IMMS) return -1;
    i = c->num_imms++;
    c->imms[i][0] = x; c->imms[i][1] = y; c->imms[i][2] = z; c->imms[i][3] = w;
    return (int)i;
}

static int ps9_prescan_internal(const uint32_t *code, uint32_t ndw, int allow_sm3,
                                ps9_ctx_t *c, ps9_def_consts_t *out_defs) {
    uint32_t pc, ver, major, minor, i;
    int saw_end = 0;

    if (!code || ndw < 2u) return PS9_ERR_INVALID;
    ver = code[0];
    if ((ver & 0xFFFF0000u) != 0xFFFF0000u) return PS9_ERR_INVALID;
    major = (ver >> 8) & 0xFFu;
    minor = ver & 0xFFu;
    if (major < 2u || major > 3u) return PS9_ERR_UNSUPPORTED;
    if (major == 3u && !allow_sm3) return PS9_ERR_UNSUPPORTED;
    if (major == 2u && minor > 1u) return PS9_ERR_UNSUPPORTED;
    if (major == 3u && minor > 0u) return PS9_ERR_UNSUPPORTED;

    ps9_zero(c, sizeof(*c));
    c->code    = code;
    c->ndw     = ndw;
    c->version = ver;
    c->major   = major;
    c->minor   = minor;
    c->is_sm3  = (major >= 3u) ? 1 : 0;
    c->info.version = ver;
    c->info.is_sm3  = (uint8_t)c->is_sm3;
    for (i = 0u; i < PS9_MAX_SAMPS; i++) c->info.samp_dcl_target[i] = PS9_TEX_UNKNOWN;
    for (i = 0u; i < PS9_MAX_CONSTF; i++) c->def_f_imm[i] = -1;
    for (i = 0u; i < PS9_MAX_CONSTI; i++) c->def_i_imm[i] = -1;
    for (i = 0u; i < PS9_MAX_CONSTB; i++) c->def_b_imm[i] = -1;
    for (i = 0u; i < PS9_MAX_INS; i++)    c->rel_in_off_imm[i] = -1;
    if (out_defs) ps9_zero(out_defs, sizeof(*out_defs));

    /* Standard immediates:
     * IMM[0] = { 0.0, 1.0, 0.5, 2.0 }
     * IMM[1] = { -1.0, -1.44269504, FLT_MIN (1.175e-38), 100.0 }
     * IMM[2] = { 255.0, 128.0, -128.0, +1.0e38 }
     * IMM[3] = { -1.0e38, 9.0, 0.0, 0.0 } */
    ps9_add_imm(c, 0x00000000u, 0x3F800000u, 0x3F000000u, 0x40000000u);
    ps9_add_imm(c, 0xBF800000u, 0xBFB8AA3Bu, 0x00800000u, 0x42C80000u);
    ps9_add_imm(c, 0x437F0000u, 0x43000000u, 0xC3000000u, 0x7E967699u);
    ps9_add_imm(c, 0xFE967699u, 0x41100000u, 0x00000000u, 0x00000000u);

    pc = 1u;
    while (pc < ndw) {
        ps9_inst_t ins;
        uint32_t op;
        if (!ps9_decode_inst(code, ndw, pc, major, &ins)) return PS9_ERR_BYTECODE;
        op = ins.op;
        if (op == OP_END) { saw_end = 1; break; }
        pc = ins.next_pc;
        if (op == OP_COMMENT || op == OP_NOP) continue;

        if (op == OP_DCL) {
            uint32_t utok = ins.src[0].tok;
            uint32_t dtok = ins.dst.tok;
            uint32_t rt   = tok_rtype(dtok);
            uint32_t rn   = tok_rnum(dtok);
            if (rt == RT_SAMPLER) {
                uint32_t tt = (utok >> 27) & 0xFu;
                if (rn >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
                c->info.samp_dcl_target[rn] = (tt == 3u) ? PS9_TEX_CUBE :
                                              ((tt == 4u) ? PS9_TEX_3D : PS9_TEX_2D);
            } else if (!c->is_sm3) {
                if (rt == RT_INPUT) {
                    if (rn == 0u) { c->info.uses_v0 = 1u; if (dtok & DM_CENTROID) c->info.v0_centroid = 1u; }
                    else if (rn == 1u) { c->info.uses_v1 = 1u; if (dtok & DM_CENTROID) c->info.v1_centroid = 1u; }
                } else if (rt == RT_TEXTURE && rn < 8u) {
                    c->info.texcoord_mask |= (uint8_t)(1u << rn);
                    if (dtok & DM_CENTROID) c->info.tc_centroid_mask |= (uint8_t)(1u << rn);
                }
            } else {
                if (rt == RT_INPUT && rn < PS9_MAX_INS) {
                    if (!c->info.sm3_ins[rn].declared) {
                        c->info.sm3_ins[rn].declared = 1u;
                        c->info.sm3_ins[rn].usage    = (uint8_t)(utok & 0x1Fu);
                        c->info.sm3_ins[rn].uindex   = (uint8_t)((utok >> 16) & 0x0Fu);
                    }
                    if (dtok & DM_CENTROID) c->info.sm3_ins[rn].centroid = 1u;
                } else if (rt == RT_MISCTYPE) {
                    if (rn == 0u) c->info.uses_vpos = 1u;
                    else if (rn == 1u) c->info.uses_vface = 1u;
                }
            }
            continue;
        }
        if (op == OP_DEF) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_is_const_f(tok_rtype(ins.dst.tok)) && rn < PS9_MAX_CONSTF) {
                c->def_f_mask[rn >> 5] |= (1u << (rn & 31u));
                c->def_f_bits[rn][0] = ins.src[0].tok;
                c->def_f_bits[rn][1] = ins.src[1].tok;
                c->def_f_bits[rn][2] = ins.src[2].tok;
                c->def_f_bits[rn][3] = ins.src[3].tok;
                c->info.has_def_f = 1u;
                if (out_defs) {
                    out_defs->f_mask[rn >> 5] |= (1u << (rn & 31u));
                    out_defs->f_vals[rn][0] = u2f32(ins.src[0].tok);
                    out_defs->f_vals[rn][1] = u2f32(ins.src[1].tok);
                    out_defs->f_vals[rn][2] = u2f32(ins.src[2].tok);
                    out_defs->f_vals[rn][3] = u2f32(ins.src[3].tok);
                }
            }
            continue;
        }
        if (op == OP_DEFI) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_rtype(ins.dst.tok) == RT_CONSTINT && rn < PS9_MAX_CONSTI) {
                c->def_i_mask |= (uint16_t)(1u << rn);
                c->def_i_vals[rn][0] = (int32_t)ins.src[0].tok;
                c->def_i_vals[rn][1] = (int32_t)ins.src[1].tok;
                c->def_i_vals[rn][2] = (int32_t)ins.src[2].tok;
                c->def_i_vals[rn][3] = (int32_t)ins.src[3].tok;
                c->info.has_def_i = 1u;
                if (out_defs) {
                    out_defs->i_mask |= (uint16_t)(1u << rn);
                    out_defs->i_vals[rn][0] = (int32_t)ins.src[0].tok;
                    out_defs->i_vals[rn][1] = (int32_t)ins.src[1].tok;
                    out_defs->i_vals[rn][2] = (int32_t)ins.src[2].tok;
                    out_defs->i_vals[rn][3] = (int32_t)ins.src[3].tok;
                }
            }
            continue;
        }
        if (op == OP_DEFB) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_rtype(ins.dst.tok) == RT_CONSTBOOL && rn < PS9_MAX_CONSTB) {
                c->def_b_mask |= (uint16_t)(1u << rn);
                c->def_b_vals[rn] = ins.src[0].tok ? 1u : 0u;
                c->info.has_def_b = 1u;
                if (out_defs) {
                    out_defs->b_mask |= (uint16_t)(1u << rn);
                    out_defs->b_vals[rn] = ins.src[0].tok ? 1u : 0u;
                }
            }
            continue;
        }
        if (op == OP_LABEL) {
            uint32_t lid = tok_rnum(ins.src[0].tok);
            if (c->num_labels < PS9_MAX_LABELS) {
                c->label_id[c->num_labels] = (uint16_t)lid;
                c->label_pc[c->num_labels] = pc;
                c->num_labels++;
            }
            continue;
        }

        if (op == OP_LOOP || op == OP_REP) c->uses_loop = 1u;
        if (op == OP_SETP || op == OP_BREAKP || ins.predicated) c->uses_p0 = 1u;

        if (ins.ndst) {
            uint32_t rt = tok_rtype(ins.dst.tok);
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (ins.dst.has_rel) return PS9_ERR_UNSUPPORTED;
            if (rt == RT_TEMP && rn < PS9_MAX_TEMPS) {
                c->user_temp_used[rn] = 1u;
                if (rn + 1u > c->max_user_temp) c->max_user_temp = rn + 1u;
            } else if (rt == RT_COLOROUT && rn < PS9_MAX_MRTS) {
                c->info.mrt_write_mask |= (uint8_t)(1u << rn);
            } else if (rt == RT_DEPTHOUT) {
                c->info.writes_depth = 1u;
            } else if (rt == RT_PREDICATE) {
                c->uses_p0 = 1u;
            } else if (op == OP_TEXKILL) {
                if (rt == RT_TEXTURE && !c->is_sm3 && rn < 8u) {
                    c->info.texcoord_mask |= (uint8_t)(1u << rn);
                } else if (rt == RT_INPUT) {
                    if (!c->is_sm3) {
                        if (rn == 0u) c->info.uses_v0 = 1u;
                        else if (rn == 1u) c->info.uses_v1 = 1u;
                    } else if (rn < PS9_MAX_INS) {
                        c->info.sm3_ins[rn].declared = 1u;
                    }
                } else if (rt == RT_MISCTYPE && c->is_sm3) {
                    if (rn == 0u) c->info.uses_vpos = 1u;
                    else if (rn == 1u) c->info.uses_vface = 1u;
                }
            }
        }

        for (i = 0u; i < ins.nsrc; i++) {
            uint32_t rt = tok_rtype(ins.src[i].tok);
            uint32_t rn = tok_rnum(ins.src[i].tok);
            uint32_t mrows = 1u, r;
            if (i > 0u && (op == OP_SGN || op == OP_SINCOS)) continue;
            if (i == 1u) {
                if (op == OP_M4x4 || op == OP_M3x4) mrows = 4u;
                else if (op == OP_M4x3 || op == OP_M3x3) mrows = 3u;
                else if (op == OP_M3x2) mrows = 2u;
            }
            if (ins.src[i].has_rel) {
                if (c->is_sm3 && rt == RT_INPUT && tok_rtype(ins.src[i].rel_tok) == RT_LOOP) {
                    c->uses_rel_in = 1u;
                    for (r = rn; r < rn + mrows && r < PS9_MAX_INS; r++) {
                        if (r > 0u) c->rel_in_off_mask |= (uint16_t)(1u << r);
                    }
                } else {
                    return PS9_ERR_UNSUPPORTED;
                }
            }
            if (rt == RT_TEMP) {
                for (r = rn; r < rn + mrows && r < PS9_MAX_TEMPS; r++) {
                    c->user_temp_used[r] = 1u;
                    if (r + 1u > c->max_user_temp) c->max_user_temp = r + 1u;
                }
            } else if (tok_is_const_f(rt)) {
                uint32_t hi = rn + mrows;
                if (hi > PS9_MAX_CONSTF) hi = PS9_MAX_CONSTF;
                for (r = rn; r < hi; r++) {
                    if (!(c->def_f_mask[r >> 5] & (1u << (r & 31u)))) {
                        if (r + 1u > c->info.max_constf_used) c->info.max_constf_used = (uint16_t)(r + 1u);
                    }
                }
            } else if (rt == RT_CONSTINT && rn < PS9_MAX_CONSTI) {
                if (!(c->def_i_mask & (1u << rn))) c->info.uses_int_consts = 1u;
            } else if (rt == RT_CONSTBOOL && rn < PS9_MAX_CONSTB) {
                if (!(c->def_b_mask & (1u << rn))) c->info.uses_bool_consts = 1u;
            } else if (rt == RT_SAMPLER) {
                if (rn >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
                c->info.samp_used_mask |= (uint16_t)(1u << rn);
            } else if (rt == RT_INPUT && !ins.src[i].has_rel) {
                for (r = rn; r < rn + mrows; r++) {
                    if (!c->is_sm3) {
                        if (r == 0u) c->info.uses_v0 = 1u;
                        else if (r == 1u) c->info.uses_v1 = 1u;
                    } else if (r < PS9_MAX_INS) {
                        c->info.sm3_ins[r].declared = 1u;
                    }
                }
            } else if (rt == RT_TEXTURE && !c->is_sm3) {
                for (r = rn; r < rn + mrows && r < 8u; r++) {
                    c->info.texcoord_mask |= (uint8_t)(1u << r);
                }
            } else if (rt == RT_MISCTYPE && c->is_sm3) {
                if (rn == 0u) c->info.uses_vpos = 1u;
                else if (rn == 1u) c->info.uses_vface = 1u;
            }
        }
    }
    if (!saw_end) return PS9_ERR_BYTECODE;

    /* Prescan labels for early RET inside conditional blocks */
    for (i = 0u; i < c->num_labels; i++) {
        uint32_t lpc = c->label_pc[i], depth = 0u;
        while (lpc < ndw) {
            ps9_inst_t li;
            if (!ps9_decode_inst(code, ndw, lpc, major, &li)) break;
            lpc = li.next_pc;
            if (li.op == OP_END || li.op == OP_LABEL) break;
            if (li.op == OP_IF || li.op == OP_IFC || li.op == OP_REP || li.op == OP_LOOP) depth++;
            else if (li.op == OP_ENDIF || li.op == OP_ENDREP || li.op == OP_ENDLOOP) {
                if (depth > 0u) depth--;
            } else if (li.op == OP_RET) {
                if (depth > 0u) c->label_has_early_ret[i] = 1u;
                else break;
            }
        }
    }

    if (c->info.mrt_write_mask == 0u) c->info.mrt_write_mask = 1u; /* always at least oC0 */
    return PS9_OK;
}

int viogpu_ps9_prescan(const uint32_t *code, uint32_t code_dwords,
                       int allow_sm3, ps9_info_t *info,
                       ps9_def_consts_t *out_defs) {
    uint32_t pc, ver, major, minor, i;
    int saw_end = 0;
    uint32_t def_f_mask[7];
    uint16_t def_i_mask = 0u, def_b_mask = 0u;
    ps9_info_t loc;

    if (!code || code_dwords < 2u) return PS9_ERR_INVALID;
    ver = code[0];
    if ((ver & 0xFFFF0000u) != 0xFFFF0000u) return PS9_ERR_INVALID;
    major = (ver >> 8) & 0xFFu;
    minor = ver & 0xFFu;
    if (major < 2u || major > 3u) return PS9_ERR_UNSUPPORTED;
    if (major == 3u && !allow_sm3) return PS9_ERR_UNSUPPORTED;
    if (major == 2u && minor > 1u) return PS9_ERR_UNSUPPORTED;
    if (major == 3u && minor > 0u) return PS9_ERR_UNSUPPORTED;

    ps9_zero(&loc, sizeof(loc));
    ps9_zero(def_f_mask, sizeof(def_f_mask));
    loc.version = ver;
    loc.is_sm3  = (major >= 3u) ? 1u : 0u;
    for (i = 0u; i < PS9_MAX_SAMPS; i++) loc.samp_dcl_target[i] = PS9_TEX_UNKNOWN;
    if (out_defs) ps9_zero(out_defs, sizeof(*out_defs));

    pc = 1u;
    while (pc < code_dwords) {
        ps9_inst_t ins;
        uint32_t op;
        if (!ps9_decode_inst(code, code_dwords, pc, major, &ins)) return PS9_ERR_BYTECODE;
        op = ins.op;
        if (op == OP_END) { saw_end = 1; break; }
        pc = ins.next_pc;
        if (op == OP_COMMENT || op == OP_NOP || op == OP_LABEL) continue;

        if (op == OP_DCL) {
            uint32_t utok = ins.src[0].tok, dtok = ins.dst.tok;
            uint32_t rt = tok_rtype(dtok), rn = tok_rnum(dtok);
            if (rt == RT_SAMPLER) {
                uint32_t tt = (utok >> 27) & 0xFu;
                if (rn >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
                loc.samp_dcl_target[rn] = (tt == 3u) ? PS9_TEX_CUBE :
                                          ((tt == 4u) ? PS9_TEX_3D : PS9_TEX_2D);
            } else if (!loc.is_sm3) {
                if (rt == RT_INPUT) {
                    if (rn == 0u) { loc.uses_v0 = 1u; if (dtok & DM_CENTROID) loc.v0_centroid = 1u; }
                    else if (rn == 1u) { loc.uses_v1 = 1u; if (dtok & DM_CENTROID) loc.v1_centroid = 1u; }
                } else if (rt == RT_TEXTURE && rn < 8u) {
                    loc.texcoord_mask |= (uint8_t)(1u << rn);
                    if (dtok & DM_CENTROID) loc.tc_centroid_mask |= (uint8_t)(1u << rn);
                }
            } else {
                if (rt == RT_INPUT && rn < PS9_MAX_INS) {
                    if (!loc.sm3_ins[rn].declared) {
                        loc.sm3_ins[rn].declared = 1u;
                        loc.sm3_ins[rn].usage    = (uint8_t)(utok & 0x1Fu);
                        loc.sm3_ins[rn].uindex   = (uint8_t)((utok >> 16) & 0x0Fu);
                    }
                    if (dtok & DM_CENTROID) loc.sm3_ins[rn].centroid = 1u;
                } else if (rt == RT_MISCTYPE) {
                    if (rn == 0u) loc.uses_vpos = 1u;
                    else if (rn == 1u) loc.uses_vface = 1u;
                }
            }
            continue;
        }
        if (op == OP_DEF) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_is_const_f(tok_rtype(ins.dst.tok)) && rn < PS9_MAX_CONSTF) {
                def_f_mask[rn >> 5] |= (1u << (rn & 31u));
                loc.has_def_f = 1u;
                if (out_defs) {
                    out_defs->f_mask[rn >> 5] |= (1u << (rn & 31u));
                    out_defs->f_vals[rn][0] = u2f32(ins.src[0].tok);
                    out_defs->f_vals[rn][1] = u2f32(ins.src[1].tok);
                    out_defs->f_vals[rn][2] = u2f32(ins.src[2].tok);
                    out_defs->f_vals[rn][3] = u2f32(ins.src[3].tok);
                }
            }
            continue;
        }
        if (op == OP_DEFI) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_rtype(ins.dst.tok) == RT_CONSTINT && rn < PS9_MAX_CONSTI) {
                def_i_mask |= (uint16_t)(1u << rn);
                loc.has_def_i = 1u;
                if (out_defs) {
                    out_defs->i_mask |= (uint16_t)(1u << rn);
                    out_defs->i_vals[rn][0] = (int32_t)ins.src[0].tok;
                    out_defs->i_vals[rn][1] = (int32_t)ins.src[1].tok;
                    out_defs->i_vals[rn][2] = (int32_t)ins.src[2].tok;
                    out_defs->i_vals[rn][3] = (int32_t)ins.src[3].tok;
                }
            }
            continue;
        }
        if (op == OP_DEFB) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_rtype(ins.dst.tok) == RT_CONSTBOOL && rn < PS9_MAX_CONSTB) {
                def_b_mask |= (uint16_t)(1u << rn);
                loc.has_def_b = 1u;
                if (out_defs) {
                    out_defs->b_mask |= (uint16_t)(1u << rn);
                    out_defs->b_vals[rn] = ins.src[0].tok ? 1u : 0u;
                }
            }
            continue;
        }
        if (ins.ndst) {
            uint32_t rt = tok_rtype(ins.dst.tok), rn = tok_rnum(ins.dst.tok);
            if (ins.dst.has_rel) return PS9_ERR_UNSUPPORTED;
            if (rt == RT_COLOROUT && rn < PS9_MAX_MRTS) loc.mrt_write_mask |= (uint8_t)(1u << rn);
            else if (rt == RT_DEPTHOUT) loc.writes_depth = 1u;
            else if (op == OP_TEXKILL) {
                if (rt == RT_TEXTURE && !loc.is_sm3 && rn < 8u) loc.texcoord_mask |= (uint8_t)(1u << rn);
                else if (rt == RT_INPUT) {
                    if (!loc.is_sm3) { if (rn == 0u) loc.uses_v0 = 1u; else if (rn == 1u) loc.uses_v1 = 1u; }
                    else if (rn < PS9_MAX_INS) loc.sm3_ins[rn].declared = 1u;
                } else if (rt == RT_MISCTYPE && loc.is_sm3) {
                    if (rn == 0u) loc.uses_vpos = 1u; else if (rn == 1u) loc.uses_vface = 1u;
                }
            }
        }
        for (i = 0u; i < ins.nsrc; i++) {
            uint32_t rt = tok_rtype(ins.src[i].tok), rn = tok_rnum(ins.src[i].tok);
            uint32_t mrows = 1u, r;
            if (i > 0u && (op == OP_SGN || op == OP_SINCOS)) continue;
            if (ins.src[i].has_rel) {
                if (!(loc.is_sm3 && rt == RT_INPUT && tok_rtype(ins.src[i].rel_tok) == RT_LOOP)) {
                    return PS9_ERR_UNSUPPORTED;
                }
            }
            if (i == 1u) {
                if (op == OP_M4x4 || op == OP_M3x4) mrows = 4u;
                else if (op == OP_M4x3 || op == OP_M3x3) mrows = 3u;
                else if (op == OP_M3x2) mrows = 2u;
            }
            if (tok_is_const_f(rt)) {
                uint32_t hi = rn + mrows;
                if (hi > PS9_MAX_CONSTF) hi = PS9_MAX_CONSTF;
                for (r = rn; r < hi; r++) {
                    if (!(def_f_mask[r >> 5] & (1u << (r & 31u)))) {
                        if (r + 1u > loc.max_constf_used) loc.max_constf_used = (uint16_t)(r + 1u);
                    }
                }
            } else if (rt == RT_CONSTINT && rn < PS9_MAX_CONSTI && !(def_i_mask & (1u << rn))) {
                loc.uses_int_consts = 1u;
            } else if (rt == RT_CONSTBOOL && rn < PS9_MAX_CONSTB && !(def_b_mask & (1u << rn))) {
                loc.uses_bool_consts = 1u;
            } else if (rt == RT_SAMPLER) {
                if (rn >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
                loc.samp_used_mask |= (uint16_t)(1u << rn);
            } else if (rt == RT_INPUT && !ins.src[i].has_rel) {
                for (r = rn; r < rn + mrows; r++) {
                    if (!loc.is_sm3) {
                        if (r == 0u) loc.uses_v0 = 1u; else if (r == 1u) loc.uses_v1 = 1u;
                    } else if (r < PS9_MAX_INS) {
                        loc.sm3_ins[r].declared = 1u;
                    }
                }
            } else if (rt == RT_TEXTURE && !loc.is_sm3) {
                for (r = rn; r < rn + mrows && r < 8u; r++) loc.texcoord_mask |= (uint8_t)(1u << r);
            } else if (rt == RT_MISCTYPE && loc.is_sm3) {
                if (rn == 0u) loc.uses_vpos = 1u; else if (rn == 1u) loc.uses_vface = 1u;
            }
        }
    }
    if (!saw_end) return PS9_ERR_BYTECODE;
    if (loc.mrt_write_mask == 0u) loc.mrt_write_mask = 1u;
    {
        uint32_t n0 = 0u;
        if (loc.uses_int_consts) n0 += 16u;
        loc.bool_const_base = (uint8_t)n0;
        if (loc.uses_bool_consts) n0 += 4u;
        loc.fog_const_base = (uint8_t)n0;
        loc.const0_vec4_count = (uint8_t)n0;
    }
    if (info) ps9_copy(info, &loc, (uint32_t)sizeof(loc));
    return PS9_OK;
}

/* ---- Emission Helpers ---- */
static void emit_temp(sb_t *s, uint32_t t) {
    sb_puts(s, "TEMP["); sb_putu(s, t); sb_putc(s, ']');
}

static void emit_imm(sb_t *s, uint32_t k) {
    sb_puts(s, "IMM["); sb_putu(s, k); sb_putc(s, ']');
}

static const char *ps9_cmp_op(uint32_t cmp_code) {
    switch (cmp_code & 7u) {
    case CMP_GT: return "SGT";
    case CMP_EQ: return "SEQ";
    case CMP_GE: return "SGE";
    case CMP_LT: return "SLT";
    case CMP_NE: return "SNE";
    case CMP_LE: return "SLE";
    default:     return "SNE";
    }
}

static const char *ps9_tex_tgt_str(uint8_t tt) {
    if (tt == PS9_TEX_CUBE) return "CUBE";
    if (tt == PS9_TEX_3D)   return "3D";
    return "2D";
}

static void ps9_emit_raw_src(ps9_ctx_t *c, const ps9_param_t *p, uint32_t const_row_off,
                             uint32_t swiz_override, int use_swiz_override) {
    uint32_t tok = p->tok;
    uint32_t rt  = tok_rtype(tok);
    uint32_t rn  = tok_rnum(tok) + const_row_off;
    uint32_t sw  = use_swiz_override ? swiz_override : ((tok >> 16) & 0xFFu);

    if (rt == RT_TEMP && rn < PS9_MAX_TEMPS) {
        emit_temp(&c->sb, rn);
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_INPUT) {
        int8_t sl = -1;
        if (!c->is_sm3) {
            sl = (rn == 0u) ? c->in_v0_slot : ((rn == 1u) ? c->in_v1_slot : -1);
        } else if (rn < PS9_MAX_INS) {
            sl = c->in_sm3_slot[rn];
        }
        if (sl >= 0) {
            sb_puts(&c->sb, "IN["); sb_putu(&c->sb, (uint32_t)sl); sb_putc(&c->sb, ']');
            sb_put_swiz(&c->sb, sw);
        } else {
            /* Unmatched SM 3.0 input: COLOR defaults to (0,0,0,1), others to (0,0,0,0) */
            if (c->is_sm3 && rn < PS9_MAX_INS && c->info.sm3_ins[rn].usage == 10u) {
                uint32_t s2 = 0u, ci;
                for (ci = 0u; ci < 4u; ci++) {
                    uint32_t ch = (sw >> (ci * 2u)) & 3u;
                    s2 |= ((ch == 3u) ? 1u : 0u) << (ci * 2u);
                }
                emit_imm(&c->sb, 0u); sb_put_swiz(&c->sb, s2);
            } else {
                emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
            }
        }
    } else if (rt == RT_TEXTURE && !c->is_sm3 && rn < 8u && c->in_tc_slot[rn] >= 0) {
        sb_puts(&c->sb, "IN["); sb_putu(&c->sb, (uint32_t)c->in_tc_slot[rn]); sb_putc(&c->sb, ']');
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_MISCTYPE && c->is_sm3) {
        if (rn == 0u && c->info.uses_vpos) {
            emit_temp(&c->sb, c->vpos_temp); sb_put_swiz(&c->sb, sw);
        } else if (rn == 1u && c->info.uses_vface) {
            emit_temp(&c->sb, c->vface_temp); sb_put_swiz(&c->sb, sw);
        } else {
            emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
        }
    } else if (tok_is_const_f(rt)) {
        if (rn < PS9_MAX_CONSTF && c->def_f_imm[rn] >= 0) {
            emit_imm(&c->sb, (uint32_t)c->def_f_imm[rn]);
            sb_put_swiz(&c->sb, sw);
        } else if (rn < c->info.max_constf_used) {
            sb_puts(&c->sb, "CONST[1]["); sb_putu(&c->sb, rn); sb_putc(&c->sb, ']');
            sb_put_swiz(&c->sb, sw);
        } else {
            emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
        }
    } else if (rt == RT_CONSTINT && rn < PS9_MAX_CONSTI) {
        if (c->def_i_imm[rn] >= 0) {
            emit_imm(&c->sb, (uint32_t)c->def_i_imm[rn]);
        } else if (c->info.uses_int_consts) {
            sb_puts(&c->sb, "CONST[0]["); sb_putu(&c->sb, rn); sb_putc(&c->sb, ']');
        } else {
            emit_imm(&c->sb, 0u);
        }
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_CONSTBOOL && rn < PS9_MAX_CONSTB) {
        if (c->def_b_imm[rn] >= 0) {
            emit_imm(&c->sb, (uint32_t)c->def_b_imm[rn]);
            sb_puts(&c->sb, ".xxxx");
        } else if (c->info.uses_bool_consts) {
            sb_puts(&c->sb, "CONST[0][");
            sb_putu(&c->sb, (uint32_t)c->info.bool_const_base + (rn >> 2));
            sb_putc(&c->sb, ']');
            sb_put_rep(&c->sb, rn & 3u);
        } else {
            emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
        }
    } else if (rt == RT_LOOP && c->active_al_depth >= 0) {
        emit_temp(&c->sb, c->loop_al_temp[c->active_al_depth]);
        sb_puts(&c->sb, ".xxxx");
    } else if (rt == RT_PREDICATE) {
        emit_temp(&c->sb, c->p0_temp);
        sb_put_swiz(&c->sb, sw);
    } else {
        emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
    }
}

static int ps9_prep_src(ps9_ctx_t *c, const ps9_param_t *p, uint32_t const_row_off,
                        uint32_t scratch_t, uint32_t swiz_override, int use_swiz_override) {
    uint32_t sm = tok_srcmod(p->tok);
    uint32_t rt = tok_rtype(p->tok);

    /* SM 3.0 relative input indexing v#[aL] via bounds-clamped TEMP ARRAY(1) */
    if (p->has_rel && c->is_sm3 && rt == RT_INPUT) {
        uint32_t rn = tok_rnum(p->tok) + const_row_off;
        uint32_t sw = use_swiz_override ? swiz_override : ((p->tok >> 16) & 0xFFu);
        if (rn >= PS9_MAX_INS) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        } else {
            if (c->active_al_depth >= 0) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->loop_al_temp[c->active_al_depth]); sb_puts(&c->sb, ".xxxx\n");
            } else {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, IMM[0].xxxx\n");
            }
            if (rn > 0u && c->rel_in_off_imm[rn] >= 0) {
                sb_puts(&c->sb, "ADD "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, ");
                emit_imm(&c->sb, (uint32_t)c->rel_in_off_imm[rn]); sb_puts(&c->sb, ".xxxx\n");
            }
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy, IMM[3].yyyy\n");
            sb_puts(&c->sb, "ARL ADDR[0].x, "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy\n");
            if (sm == SM_DZ || sm == SM_DW) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", TEMP[ADDR[0].x+");
                sb_putu(&c->sb, c->v_arr_base); sb_puts(&c->sb, "].xyzw\n");
            } else {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", TEMP[ADDR[0].x+");
                sb_putu(&c->sb, c->v_arr_base); sb_putc(&c->sb, ']'); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
            }
            sb_puts(&c->sb, "SGE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".z, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".w, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[3].yyyy\n");
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".z, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".zzzz, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".wwww\n");
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".zzzz, ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].xxxx\n");
        }
        /* Apply source modifier in-place on scratch_t */
        if (sm == SM_NEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        } else if (sm == SM_ABS) {
            sb_puts(&c->sb, "ABS "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        } else if (sm == SM_ABSNEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -|");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw|\n");
        } else if (sm == SM_NOT) {
            sb_puts(&c->sb, "SEQ "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].xxxx\n");
        } else if (sm == SM_COMP) {
            sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].yyyy, ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        } else if (sm == SM_BIAS || sm == SM_BIASNEG) {
            sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].zzzz\n");
            if (sm == SM_BIASNEG) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
                emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (sm == SM_SIGN || sm == SM_SIGNNEG) {
            sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].wwww, IMM[1].xxxx\n");
            if (sm == SM_SIGNNEG) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
                emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (sm == SM_X2 || sm == SM_X2NEG) {
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].wwww\n");
            if (sm == SM_X2NEG) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
                emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (sm == SM_DZ || sm == SM_DW) {
            sb_puts(&c->sb, "RCP "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, (sm == SM_DZ) ? ".zzzz\n" : ".wwww\n");
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, scratch_t);
            sb_puts(&c->sb, (sm == SM_DZ) ? ".xy, " : ".xyz, ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx\n");
            if (sw != 0xE4u) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
                emit_temp(&c->sb, scratch_t); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
            }
        }
        return (int)scratch_t;
    }

    if (sm == SM_NONE || sm == SM_NEG || sm == SM_ABS || sm == SM_ABSNEG) return -1;

    if (sm == SM_NOT) {
        sb_puts(&c->sb, "SEQ "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].xxxx\n");
    } else if (sm == SM_COMP) {
        sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].yyyy, ");
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_putc(&c->sb, '\n');
    } else if (sm == SM_BIAS || sm == SM_BIASNEG) {
        sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].zzzz\n");
        if (sm == SM_BIASNEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else if (sm == SM_SIGN || sm == SM_SIGNNEG) {
        sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].wwww, IMM[1].xxxx\n");
        if (sm == SM_SIGNNEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else if (sm == SM_X2 || sm == SM_X2NEG) {
        sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].wwww\n");
        if (sm == SM_X2NEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else if (sm == SM_DZ || sm == SM_DW) {
        /* D3D9 _dz / _dw: divide unswizzled .xy by .z (or .xyz by .w) FIRST, preserve .w, then swizzle! */
        uint32_t sw = use_swiz_override ? swiz_override : ((p->tok >> 16) & 0xFFu);
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        ps9_emit_raw_src(c, p, const_row_off, 0xE4u, 1);
        sb_putc(&c->sb, '\n');
        sb_puts(&c->sb, "RCP "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
        emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, (sm == SM_DZ) ? ".zzzz\n" : ".wwww\n");
        sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, scratch_t);
        sb_puts(&c->sb, (sm == SM_DZ) ? ".xy, " : ".xyz, ");
        emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, ");
        emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx\n");
        if (sw != 0xE4u) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, scratch_t); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
        }
    } else {
        return -1;
    }
    return (int)scratch_t;
}

static void ps9_emit_src(ps9_ctx_t *c, const ps9_param_t *p, uint32_t const_row_off,
                         int mat_temp, uint32_t swiz_override, int use_swiz_override,
                         int force_abs) {
    if (mat_temp >= 0) {
        if (force_abs) sb_putc(&c->sb, '|');
        emit_temp(&c->sb, (uint32_t)mat_temp);
        sb_puts(&c->sb, ".xyzw");
        if (force_abs) sb_putc(&c->sb, '|');
        return;
    }
    {
        uint32_t sm = tok_srcmod(p->tok);
        int do_neg = (!force_abs && (sm == SM_NEG || sm == SM_ABSNEG)) ? 1 : 0;
        int do_abs = (force_abs || sm == SM_ABS || sm == SM_ABSNEG) ? 1 : 0;
        if (do_neg) sb_putc(&c->sb, '-');
        if (do_abs) sb_putc(&c->sb, '|');
        ps9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        if (do_abs) sb_putc(&c->sb, '|');
    }
}

static int ps9_resolve_dst_temp(ps9_ctx_t *c, uint32_t dtok) {
    uint32_t rt = tok_rtype(dtok);
    uint32_t rn = tok_rnum(dtok);
    if (rt == RT_TEMP && rn < PS9_MAX_TEMPS) return (int)rn;
    if (rt == RT_COLOROUT && rn < PS9_MAX_MRTS && (rn == 0u || (c->info.mrt_write_mask & (1u << rn)))) {
        return (int)c->oc_temp[rn];
    }
    if (rt == RT_DEPTHOUT)  return c->info.writes_depth ? (int)c->odepth_temp : -1;
    if (rt == RT_PREDICATE) return c->uses_p0 ? (int)c->p0_temp : -1;
    return -1;
}

static int ps9_find_label_idx(const ps9_ctx_t *c, uint32_t lid) {
    uint32_t i;
    for (i = 0u; i < c->num_labels; i++) {
        if ((uint32_t)c->label_id[i] == lid) return (int)i;
    }
    return -1;
}

static void ps9_emit_epilog(ps9_ctx_t *c) {
    uint32_t i;
    /* Color 0 (+ optional post-PS fog for ps_2_x ONLY; ps_3_0 ignores D3DRS_FOGENABLE!) */
    if (!c->is_sm3 && c->fog_mode != PS9_FOG_NONE) {
        uint32_t fb = c->info.fog_const_base;
        if (c->fog_mode == PS9_FOG_VERTEX) {
            sb_puts(&c->sb, "MOV_SAT "); emit_temp(&c->sb, c->scratch_t0);
            sb_puts(&c->sb, ".x, IN["); sb_putu(&c->sb, (uint32_t)c->in_fog_slot);
            sb_puts(&c->sb, "].wwww\n");
        } else {
            /* Table fog: compute depth d in scratch_t1.x */
            if (c->fog_use_z == 1u) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".x, IN["); sb_putu(&c->sb, (uint32_t)c->in_pos_slot);
                sb_puts(&c->sb, "].zzzz\n");
            } else if (c->fog_use_z == 2u) {
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".x, |IN["); sb_putu(&c->sb, (uint32_t)c->in_pos_slot);
                sb_puts(&c->sb, "].wwww|, IMM[1].zzzz\n");
                sb_puts(&c->sb, "RCP "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx\n");
            } else {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".x, |IN["); sb_putu(&c->sb, (uint32_t)c->in_fog_slot);
                sb_puts(&c->sb, "].wwww|\n");
            }
            if (c->fog_mode == PS9_FOG_LINEAR) {
                /* f = sat((end - d) * inv_range) where params = { end, inv_range, density, 0 } */
                sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, CONST[0]["); sb_putu(&c->sb, fb + 1u);
                sb_puts(&c->sb, "].xxxx, "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "MUL_SAT "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".xxxx, CONST[0]["); sb_putu(&c->sb, fb + 1u); sb_puts(&c->sb, "].yyyy\n");
            } else if (c->fog_mode == PS9_FOG_EXP) {
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".xxxx, CONST[0]["); sb_putu(&c->sb, fb + 1u); sb_puts(&c->sb, "].zzzz\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx, IMM[1].wwww\n");
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx, IMM[1].yyyy\n");
                sb_puts(&c->sb, "EX2_SAT "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\n");
            } else { /* PS9_FOG_EXP2 */
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".xxxx, CONST[0]["); sb_putu(&c->sb, fb + 1u); sb_puts(&c->sb, "].zzzz\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx, IMM[1].wwww\n");
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".xxxx, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx, IMM[1].yyyy\n");
                sb_puts(&c->sb, "EX2_SAT "); emit_temp(&c->sb, c->scratch_t0);
                sb_puts(&c->sb, ".x, "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\n");
            }
        }
        sb_puts(&c->sb, "LRP OUT[0].xyz, "); emit_temp(&c->sb, c->scratch_t0);
        sb_puts(&c->sb, ".xxxx, "); emit_temp(&c->sb, c->oc_temp[0]);
        sb_puts(&c->sb, ".xyzw, CONST[0]["); sb_putu(&c->sb, fb); sb_puts(&c->sb, "].xyzw\n");
        sb_puts(&c->sb, "MOV OUT[0].w, "); emit_temp(&c->sb, c->oc_temp[0]); sb_puts(&c->sb, ".wwww\n");
    } else {
        sb_puts(&c->sb, "MOV OUT[0], "); emit_temp(&c->sb, c->oc_temp[0]); sb_puts(&c->sb, ".xyzw\n");
    }

    for (i = 1u; i < PS9_MAX_MRTS; i++) {
        if (c->out_c_slot[i] >= 0) {
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_c_slot[i]);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->oc_temp[i]); sb_puts(&c->sb, ".xyzw\n");
        }
    }

    if (c->out_depth_slot >= 0) {
        /* VirGL Pitfall #4: gl_FragDepth MUST be written with single-component .z mask! */
        sb_puts(&c->sb, "MOV_SAT OUT["); sb_putu(&c->sb, (uint32_t)c->out_depth_slot);
        sb_puts(&c->sb, "].z, "); emit_temp(&c->sb, c->odepth_temp); sb_puts(&c->sb, ".xxxx\n");
    }
}

static int ps9_emit_block(ps9_ctx_t *c, uint32_t start_pc, int in_sub, int sub_wrapped);

static int ps9_emit_block(ps9_ctx_t *c, uint32_t start_pc, int in_sub, int sub_wrapped) {
    uint32_t pc = start_pc;
    uint32_t if_depth = 0u;
    uint32_t else_seen = 0u;
    uint32_t base_loop_depth = c->loop_depth;

    while (pc < c->ndw) {
        ps9_inst_t *ins = &c->cur_ins;
        uint32_t op;
        int dst_t = -1, write_t = -1;
        uint32_t wm = 0xFu;
        int sat = 0;

        if (c->sb.overflow) return PS9_ERR_OVERFLOW;
        if (!ps9_decode_inst(c->code, c->ndw, pc, c->major, ins)) return PS9_ERR_BYTECODE;
        op = ins->op;
        pc = ins->next_pc;

        if (op == OP_END || op == OP_LABEL) {
            if (if_depth != 0u || c->loop_depth != base_loop_depth) return PS9_ERR_BYTECODE;
            return PS9_OK;
        }
        if (op == OP_COMMENT || op == OP_NOP || op == OP_DCL ||
            op == OP_DEF || op == OP_DEFI || op == OP_DEFB) {
            continue;
        }
        if (op == OP_RET) {
            if (in_sub) {
                if (if_depth == 0u && c->loop_depth == base_loop_depth) return PS9_OK;
                if (sub_wrapped && c->loop_depth == base_loop_depth) {
                    sb_puts(&c->sb, "BRK\n");
                    continue;
                }
                return PS9_ERR_UNSUPPORTED;
            }
            ps9_emit_epilog(c);
            sb_puts(&c->sb, "RET\n");
            if (if_depth == 0u && c->loop_depth == base_loop_depth) {
                c->main_emitted_ret = 1;
                return PS9_OK;
            }
            continue;
        }

        /* ---- TEXKILL (ps_2_0/3_0: dst token operand, tests ALL 4 lanes .xyzw, honors predication!) ---- */
        if (op == OP_TEXKILL) {
            uint32_t kwm = tok_wmask(ins->dst.tok);
            uint32_t ksw = 0xE4u;
            if (kwm != 0u && kwm != 0xFu) {
                uint32_t first = (kwm & 1u) ? 0u : ((kwm & 2u) ? 1u : ((kwm & 4u) ? 2u : 3u));
                uint32_t c0 = (kwm & 1u) ? 0u : first;
                uint32_t c1 = (kwm & 2u) ? 1u : first;
                uint32_t c2 = (kwm & 4u) ? 2u : first;
                uint32_t c3 = (kwm & 8u) ? 3u : first;
                ksw = c0 | (c1 << 2) | (c2 << 4) | (c3 << 6);
            }
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ", ");
            ps9_emit_raw_src(c, &ins->dst, 0u, ksw, 1);
            sb_putc(&c->sb, '\n');
            if (ins->predicated) {
                int mp = ps9_prep_src(c, &ins->pred, 0u, c->pred_msk_temp, 0u, 0);
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ", ");
                ps9_emit_src(c, &ins->pred, 0u, mp, 0u, 0, 0); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ", -"); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ".xyzw, ");
                emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw, IMM[0].xxxx\n");
                sb_puts(&c->sb, "KILL_IF "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw\n");
            } else {
                sb_puts(&c->sb, "KILL_IF "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw\n");
            }
            continue;
        }

        /* ---- Control Flow & Subroutines ---- */
        if (op == OP_CALL || op == OP_CALLNZ) {
            uint32_t lid = tok_rnum(ins->src[0].tok);
            int lidx = ps9_find_label_idx(c, lid);
            int is_cnz = (op == OP_CALLNZ) ? 1 : 0;
            int wrap;
            int rc;
            if (c->call_depth >= PS9_MAX_CALL_DEPTH) return PS9_ERR_UNSUPPORTED;
            if (lidx < 0) return PS9_ERR_BYTECODE;
            wrap = c->label_has_early_ret[lidx] ? 1 : 0;
            if (is_cnz) {
                int mt = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t0, 0u, 0);
                sb_puts(&c->sb, "IF ");
                ps9_emit_src(c, &ins->src[1], 0u, mt, 0u, 0, 0);
                sb_putc(&c->sb, '\n');
            }
            if (wrap) sb_puts(&c->sb, "BGNLOOP\n");
            c->call_depth++;
            rc = ps9_emit_block(c, c->label_pc[lidx], 1, wrap);
            c->call_depth--;
            if (rc != PS9_OK) return rc;
            if (wrap) sb_puts(&c->sb, "BRK\nENDLOOP\n");
            if (is_cnz) sb_puts(&c->sb, "ENDIF\n");
            continue;
        }
        if (op == OP_IF) {
            int mt = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            if (if_depth >= 32u) return PS9_ERR_UNSUPPORTED;
            sb_puts(&c->sb, "IF "); ps9_emit_src(c, &ins->src[0], 0u, mt, 0u, 0, 0); sb_putc(&c->sb, '\n');
            else_seen &= ~(1u << if_depth);
            if_depth++;
            continue;
        }
        if (op == OP_IFC) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            if (if_depth >= 32u) return PS9_ERR_UNSUPPORTED;
            sb_puts(&c->sb, ps9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\n");
            else_seen &= ~(1u << if_depth);
            if_depth++;
            continue;
        }
        if (op == OP_ELSE) {
            if (if_depth == 0u || (else_seen & (1u << (if_depth - 1u)))) return PS9_ERR_BYTECODE;
            else_seen |= (1u << (if_depth - 1u));
            sb_puts(&c->sb, "ELSE\n");
            continue;
        }
        if (op == OP_ENDIF) {
            if (if_depth == 0u) return PS9_ERR_BYTECODE;
            if_depth--;
            sb_puts(&c->sb, "ENDIF\n");
            continue;
        }
        if (op == OP_REP) {
            uint32_t d = c->loop_depth;
            if (d >= PS9_MAX_LOOP_DEPTH) return PS9_ERR_UNSUPPORTED;
            c->loop_is_loop[d] = 0u;
            c->loop_depth++;
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            ps9_emit_raw_src(c, &ins->src[0], 0u, 0x00u, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "BGNLOOP\n");
            sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            continue;
        }
        if (op == OP_ENDREP) {
            uint32_t d;
            if (c->loop_depth <= base_loop_depth || c->loop_is_loop[c->loop_depth - 1u] != 0u) {
                return PS9_ERR_BYTECODE;
            }
            d = --c->loop_depth;
            sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].yyyy\n");
            sb_puts(&c->sb, "ENDLOOP\n");
            continue;
        }
        if (op == OP_LOOP) {
            uint32_t d = c->loop_depth;
            if (d >= PS9_MAX_LOOP_DEPTH) return PS9_ERR_UNSUPPORTED;
            c->loop_is_loop[d] = 1u;
            c->active_al_depth = (int32_t)d;
            c->loop_depth++;
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            ps9_emit_raw_src(c, &ins->src[1], 0u, 0x00u, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_al_temp[d]); sb_puts(&c->sb, ".x, ");
            ps9_emit_raw_src(c, &ins->src[1], 0u, 0x55u, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_step_temp[d]); sb_puts(&c->sb, ".x, ");
            ps9_emit_raw_src(c, &ins->src[1], 0u, 0xAAu, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "BGNLOOP\n");
            sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            continue;
        }
        if (op == OP_ENDLOOP) {
            uint32_t d;
            int32_t k;
            if (c->loop_depth <= base_loop_depth || c->loop_is_loop[c->loop_depth - 1u] != 1u) {
                return PS9_ERR_BYTECODE;
            }
            d = --c->loop_depth;
            sb_puts(&c->sb, "ADD "); emit_temp(&c->sb, c->loop_al_temp[d]); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_al_temp[d]); sb_puts(&c->sb, ".xxxx, ");
            emit_temp(&c->sb, c->loop_step_temp[d]); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].yyyy\n");
            sb_puts(&c->sb, "ENDLOOP\n");
            c->active_al_depth = -1;
            for (k = (int32_t)d - 1; k >= 0; k--) {
                if (c->loop_is_loop[k]) { c->active_al_depth = k; break; }
            }
            continue;
        }
        if (op == OP_BREAK) {
            if (c->loop_depth == 0u) return PS9_ERR_BYTECODE;
            sb_puts(&c->sb, "BRK\n");
            continue;
        }
        if (op == OP_BREAKC) {
            int m0, m1;
            if (c->loop_depth == 0u) return PS9_ERR_BYTECODE;
            m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, ps9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            continue;
        }
        if (op == OP_BREAKP) {
            int m0;
            if (c->loop_depth == 0u) return PS9_ERR_BYTECODE;
            m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "IF "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, "\nBRK\nENDIF\n");
            continue;
        }

        /* ---- Destination-Producing Instructions ---- */
        dst_t = ps9_resolve_dst_temp(c, ins->dst.tok);
        if (dst_t < 0) continue;
        wm  = tok_wmask(ins->dst.tok);
        if (wm == 0u) continue;
        sat = (ins->dst.tok & DM_SATURATE) ? 1 : 0;
        write_t = ins->predicated ? (int)c->pred_val_temp : dst_t;

        if (op == OP_SETP) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, ps9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_MOV || op == OP_FRC || op == OP_ABS || op == OP_SGN ||
                   op == OP_DSX || op == OP_DSY) {
            const char *mn = (op == OP_MOV) ? "MOV" : (op == OP_FRC) ? "FRC" :
                             (op == OP_ABS) ? "ABS" : (op == OP_SGN) ? "SSG" :
                             (op == OP_DSX) ? "DDX" : "DDY";
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_RCP || op == OP_RSQ || op == OP_EXP || op == OP_EXPP ||
                   op == OP_LOG || op == OP_LOGP) {
            const char *mn = (op == OP_RCP) ? "RCP" : (op == OP_RSQ) ? "RSQ" :
                             (op == OP_EXP || op == OP_EXPP) ? "EX2" : "LG2";
            int need_abs   = (op == OP_RSQ || op == OP_LOG || op == OP_LOGP) ? 1 : 0;
            int need_clamp = (op == OP_RCP || op == OP_RSQ || op == OP_LOG || op == OP_LOGP) ? 1 : 0;
            uint32_t c0  = tok_swiz_c(ins->src[0].tok, 0u);
            uint32_t rep = c0 | (c0 << 2) | (c0 << 4) | (c0 << 6);
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, rep, 1);
            if (need_clamp) {
                sb_puts(&c->sb, mn); sb_putc(&c->sb, ' '); emit_temp(&c->sb, c->scratch_t2);
                sb_puts(&c->sb, ".x, "); ps9_emit_src(c, &ins->src[0], 0u, m0, rep, 1, need_abs); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[3].xxxx\n");
                sb_puts(&c->sb, "MIN"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[2].wwww\n");
            } else {
                sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, rep, 1, need_abs); sb_putc(&c->sb, '\n');
            }
        } else if (op == OP_POW) {
            uint32_t c0 = tok_swiz_c(ins->src[0].tok, 0u), c1 = tok_swiz_c(ins->src[1].tok, 0u);
            uint32_t r0 = c0 | (c0 << 2) | (c0 << 4) | (c0 << 6);
            uint32_t r1 = c1 | (c1 << 2) | (c1 << 4) | (c1 << 6);
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, r0, 1);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, r1, 1);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, r1, 1, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "POW "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, r0, 1, 1); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "CMP"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", -|"); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx|, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[0].yyyy\n");
        } else if (op == OP_NRM) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "DP3 "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw\n");
            sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[1].zzzz\n");
            sb_puts(&c->sb, "RSQ "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".yyyy\n");
            sb_puts(&c->sb, "MUL"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\n");
        } else if (op == OP_SINCOS) {
            uint32_t c0 = tok_swiz_c(ins->src[0].tok, 0u);
            uint32_t r0 = c0 | (c0 << 2) | (c0 << 4) | (c0 << 6);
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, r0, 1);
            sb_puts(&c->sb, "SCS "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, r0, 1, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw\n");
        } else if (op == OP_CRS) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, "XPD "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyz, ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw\n");
        } else if (op == OP_LIT) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xw, IMM[0].yyyy\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".wwww, IMM[2].zzzz\n");
            sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx, IMM[2].yyyy\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".yyyy, IMM[1].zzzz\n");
            sb_puts(&c->sb, "POW "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".z, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".yyyy, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".z, -|");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx|, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".zzzz, IMM[0].yyyy\n");
            sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".w, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".yyyy, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".w, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".wwww, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".yyyy\n");
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".z, -");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".wwww, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".zzzz, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw\n");
        } else if (op == OP_DST) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            uint32_t tmp_d = (wm == 0xFu && !sat) ? (uint32_t)write_t : c->scratch_t2;
            sb_puts(&c->sb, "DST "); emit_temp(&c->sb, tmp_d);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0);
            sb_putc(&c->sb, '\n');
            if (tmp_d != (uint32_t)write_t) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, tmp_d); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (op == OP_DP2ADD) {
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            uint32_t c2 = tok_swiz_c(ins->src[2].tok, 0u);
            uint32_t r2 = c2 | (c2 << 2) | (c2 << 4) | (c2 << 6);
            int m2;
            sb_puts(&c->sb, "DP2 "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            m2 = ps9_prep_src(c, &ins->src[2], 0u, c->scratch_t0, r2, 1);
            sb_puts(&c->sb, "ADD"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, ");
            ps9_emit_src(c, &ins->src[2], 0u, m2, r2, 1, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_CMP) {
            /* CRITICAL: D3D9 cmp is (src0 >= 0 ? src1 : src2); TGSI CMP is (src0 < 0 ? arg1 : arg2)!
             * Swap src1 and src2! */
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            int m2 = ps9_prep_src(c, &ins->src[2], 0u, c->scratch_t2, 0u, 0);
            sb_puts(&c->sb, "CMP"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[2], 0u, m2, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_ADD || op == OP_SUB || op == OP_MUL || op == OP_DP3 ||
                   op == OP_DP4 || op == OP_MIN || op == OP_MAX || op == OP_SLT || op == OP_SGE) {
            const char *mn = (op == OP_ADD) ? "ADD" : (op == OP_SUB) ? "SUB" :
                             (op == OP_MUL) ? "MUL" : (op == OP_DP3) ? "DP3" :
                             (op == OP_DP4) ? "DP4" : (op == OP_MIN) ? "MIN" :
                             (op == OP_MAX) ? "MAX" : (op == OP_SLT) ? "SLT" : "SGE";
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_MAD || op == OP_LRP) {
            const char *mn = (op == OP_MAD) ? "MAD" : "LRP";
            int m0 = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = ps9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            int m2 = ps9_prep_src(c, &ins->src[2], 0u, c->scratch_t2, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[2], 0u, m2, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_M4x4 || op == OP_M4x3 || op == OP_M3x4 || op == OP_M3x3 || op == OP_M3x2) {
            const char *dp = (op == OP_M4x4 || op == OP_M4x3) ? "DP4" : "DP3";
            uint32_t nrows = (op == OP_M4x4 || op == OP_M3x4) ? 4u : ((op == OP_M3x2) ? 2u : 3u);
            uint32_t r;
            int stage_dst;
            uint32_t mat_dst;
            int m0;
            wm &= ((1u << nrows) - 1u);
            if (wm == 0u) continue;
            stage_dst = (tok_rtype(ins->src[1].tok) == RT_TEMP) ? 1 : 0;
            mat_dst   = stage_dst ? c->scratch_t3 : (uint32_t)write_t;
            m0        = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            for (r = 0u; r < nrows; r++) {
                uint32_t bit = 1u << r;
                int m1;
                if (!(wm & bit)) continue;
                m1 = ps9_prep_src(c, &ins->src[1], r, c->scratch_t1, 0u, 0);
                sb_puts(&c->sb, dp); if (sat && !stage_dst) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, mat_dst); sb_put_wmask(&c->sb, bit);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw, ");
                ps9_emit_src(c, &ins->src[1], r, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            }
            if (stage_dst) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (op == OP_TEX || op == OP_TEXLDL) {
            uint32_t sidx = tok_rnum(ins->src[1].tok);
            uint32_t ssw  = (ins->src[1].tok >> 16) & 0xFFu;
            uint8_t tt;
            const char *tgt;
            int m0;
            uint32_t tex_dst = (ssw != 0xE4u) ? c->scratch_t3 : (uint32_t)write_t;
            uint32_t tex_wm  = (ssw != 0xE4u) ? 0xFu : wm;
            int tex_sat      = (ssw != 0xE4u) ? 0 : sat;
            if (sidx >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
            tt  = c->eff_tex_target[sidx];
            tgt = ps9_tex_tgt_str(tt);
            m0  = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);

            if (op == OP_TEXLDL) {
                sb_puts(&c->sb, "TXL"); if (tex_sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, tex_dst); sb_put_wmask(&c->sb, tex_wm);
                sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
                sb_puts(&c->sb, ", SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], ");
                sb_puts(&c->sb, tgt); sb_putc(&c->sb, '\n');
            } else if ((ins->op_ctrl & TEXLD_PROJECT) && tt == PS9_TEX_CUBE) {
                /* VirGL drops Proj on TXP CUBE -> explicitly divide xyz by w! */
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ", ");
                ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "RCP "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".wwww\n");
                sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyz, ");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw, ");
                emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "TEX"); if (tex_sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, tex_dst); sb_put_wmask(&c->sb, tex_wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t1);
                sb_puts(&c->sb, ".xyzw, SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], CUBE\n");
            } else {
                const char *texop = (ins->op_ctrl & TEXLD_PROJECT) ? "TXP" :
                                    ((ins->op_ctrl & TEXLD_BIAS) ? "TXB" : "TEX");
                sb_puts(&c->sb, texop); if (tex_sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, tex_dst); sb_put_wmask(&c->sb, tex_wm);
                sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
                sb_puts(&c->sb, ", SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], ");
                sb_puts(&c->sb, tgt); sb_putc(&c->sb, '\n');
            }
            if (ssw != 0xE4u) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t3); sb_put_swiz(&c->sb, ssw); sb_putc(&c->sb, '\n');
            }
        } else if (op == OP_TEXLDD) {
            /* D3D9: texldd dst, coord(0), samp(1), ddx(2), ddy(3)
             * TGSI: TXD dst, coord, ddx, ddy, SAMP[s], <tgt> (SAMP is AFTER ddx, ddy!) */
            uint32_t sidx = tok_rnum(ins->src[1].tok);
            uint32_t ssw  = (ins->src[1].tok >> 16) & 0xFFu;
            uint8_t tt;
            const char *tgt;
            int m0, m2, m3;
            uint32_t tex_dst = (ssw != 0xE4u) ? c->scratch_t3 : (uint32_t)write_t;
            uint32_t tex_wm  = (ssw != 0xE4u) ? 0xFu : wm;
            int tex_sat      = (ssw != 0xE4u) ? 0 : sat;
            if (sidx >= PS9_MAX_SAMPS) return PS9_ERR_BYTECODE;
            tt  = c->eff_tex_target[sidx];
            tgt = ps9_tex_tgt_str(tt);
            m0  = ps9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            m2  = ps9_prep_src(c, &ins->src[2], 0u, c->scratch_t1, 0u, 0);
            m3  = ps9_prep_src(c, &ins->src[3], 0u, c->scratch_t2, 0u, 0);
            sb_puts(&c->sb, "TXD"); if (tex_sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, tex_dst); sb_put_wmask(&c->sb, tex_wm);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[2], 0u, m2, 0u, 0, 0);
            sb_puts(&c->sb, ", "); ps9_emit_src(c, &ins->src[3], 0u, m3, 0u, 0, 0);
            sb_puts(&c->sb, ", SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], ");
            sb_puts(&c->sb, tgt); sb_putc(&c->sb, '\n');
            if (ssw != 0xE4u) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t3); sb_put_swiz(&c->sb, ssw); sb_putc(&c->sb, '\n');
            }
        }

        /* Predicated writeback */
        if (ins->predicated) {
            int mp = ps9_prep_src(c, &ins->pred, 0u, c->pred_msk_temp, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ", ");
            ps9_emit_src(c, &ins->pred, 0u, mp, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, (uint32_t)dst_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", -"); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->pred_val_temp); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, (uint32_t)dst_t); sb_puts(&c->sb, ".xyzw\n");
        }
    }
    if (if_depth != 0u || c->loop_depth != base_loop_depth) return PS9_ERR_BYTECODE;
    return PS9_OK;
}

int viogpu_ps9_compile(const uint32_t *code, uint32_t code_dwords,
                       const ps9_compile_opts_t *opts,
                       char *out_tgsi, uint32_t out_cap,
                       ps9_info_t *info,
                       void *scratch, uint32_t scratch_bytes) {
    ps9_ctx_t *c;
    int allow_sm3 = opts ? (int)opts->allow_sm3 : 0;
    int rc;
    uint32_t i, next_t, in_idx, out_idx;

    if (!code || !out_tgsi || out_cap < 128u || !scratch || scratch_bytes < sizeof(ps9_ctx_t)) {
        return PS9_ERR_INVALID;
    }
    c = (ps9_ctx_t *)scratch;
    rc = ps9_prescan_internal(code, code_dwords, allow_sm3, c, NULL);
    if (rc != PS9_OK) return rc;

    c->fog_mode  = (!c->is_sm3 && opts) ? opts->fog_mode : PS9_FOG_NONE;
    c->fog_use_z = opts ? opts->fog_use_z : 0u;
    for (i = 0u; i < PS9_MAX_SAMPS; i++) {
        uint8_t dt = c->info.samp_dcl_target[i];
        uint8_t rt = (opts && opts->has_runtime_targets) ? opts->tex_targets[i] : PS9_TEX_UNKNOWN;
        if (rt != PS9_TEX_UNKNOWN)      c->eff_tex_target[i] = rt;
        else if (dt != PS9_TEX_UNKNOWN) c->eff_tex_target[i] = dt;
        else if (opts)                  c->eff_tex_target[i] = (opts->tex_targets[i] != PS9_TEX_UNKNOWN) ? opts->tex_targets[i] : PS9_TEX_2D;
        else                            c->eff_tex_target[i] = PS9_TEX_2D;
    }

    /* Map DEF / DEFI / DEFB directly to IMM[] (no relative c# addressing in PS!) */
    if (c->info.has_def_f) {
        for (i = 0u; i < PS9_MAX_CONSTF; i++) {
            if (c->def_f_mask[i >> 5] & (1u << (i & 31u))) {
                int idx = ps9_add_imm(c, c->def_f_bits[i][0], c->def_f_bits[i][1],
                                      c->def_f_bits[i][2], c->def_f_bits[i][3]);
                if (idx >= 0) c->def_f_imm[i] = (int16_t)idx;
                else if (i + 1u > c->info.max_constf_used) c->info.max_constf_used = (uint16_t)(i + 1u);
            }
        }
    }
    if (c->info.has_def_i) {
        for (i = 0u; i < PS9_MAX_CONSTI; i++) {
            if (c->def_i_mask & (1u << i)) {
                int idx = ps9_add_imm(c, f2u32((float)c->def_i_vals[i][0]),
                                      f2u32((float)c->def_i_vals[i][1]),
                                      f2u32((float)c->def_i_vals[i][2]),
                                      f2u32((float)c->def_i_vals[i][3]));
                if (idx >= 0) c->def_i_imm[i] = (int16_t)idx;
                else c->info.uses_int_consts = 1u;
            }
        }
    }
    if (c->info.has_def_b) {
        for (i = 0u; i < PS9_MAX_CONSTB; i++) {
            if (c->def_b_mask & (1u << i)) {
                uint32_t bv = c->def_b_vals[i] ? 0x3F800000u : 0x00000000u;
                int idx = ps9_add_imm(c, bv, bv, bv, bv);
                if (idx >= 0) c->def_b_imm[i] = (int16_t)idx;
                else c->info.uses_bool_consts = 1u;
            }
        }
    }
    if (c->uses_rel_in) {
        for (i = 1u; i < PS9_MAX_INS; i++) {
            if (c->rel_in_off_mask & (1u << i)) {
                int idx = ps9_add_imm(c, f2u32((float)i), 0u, 0u, 0u);
                if (idx >= 0) c->rel_in_off_imm[i] = (int16_t)idx;
            }
        }
    }

    /* Compute CONST[0] layout: optional i0..15, optional packed b0..15, optional fog_color/params */
    {
        uint32_t n0 = 0u;
        if (c->info.uses_int_consts) n0 += 16u;
        c->info.bool_const_base = (uint8_t)n0;
        if (c->info.uses_bool_consts) n0 += 4u;
        c->info.fog_const_base = (uint8_t)n0;
        if (!c->is_sm3 && c->fog_mode != PS9_FOG_NONE) n0 += 2u;
        c->info.const0_vec4_count = (uint8_t)n0;
    }

    /* Allocate TEMP register indices */
    next_t = c->max_user_temp;
    c->p0_temp    = c->uses_p0 ? next_t++ : 0u;
    c->rel_temp   = c->uses_rel_in ? next_t++ : 0u;
    c->vface_temp = (c->is_sm3 && c->info.uses_vface) ? next_t++ : 0u;
    c->vpos_temp  = (c->is_sm3 && c->info.uses_vpos)  ? next_t++ : 0u;
    for (i = 0u; i < PS9_MAX_MRTS; i++) {
        c->oc_temp[i] = (i == 0u || (c->info.mrt_write_mask & (1u << i))) ? next_t++ : 0u;
    }
    c->odepth_temp = c->info.writes_depth ? next_t++ : 0u;
    if (c->uses_loop) {
        for (i = 0u; i < PS9_MAX_LOOP_DEPTH; i++) {
            c->loop_cnt_temp[i]  = next_t++;
            c->loop_al_temp[i]   = next_t++;
            c->loop_step_temp[i] = next_t++;
        }
    }
    c->scratch_t0    = next_t++;
    c->scratch_t1    = next_t++;
    c->scratch_t2    = next_t++;
    c->scratch_t3    = next_t++;
    c->pred_val_temp = c->uses_p0 ? next_t++ : 0u;
    c->pred_msk_temp = c->uses_p0 ? next_t++ : 0u;
    c->total_temps   = next_t;
    c->v_arr_base    = next_t;

    c->in_v0_slot = -1; c->in_v1_slot = -1;
    c->in_pos_slot = -1; c->in_fog_slot = -1; c->in_face_slot = -1;
    for (i = 0u; i < 8u; i++) c->in_tc_slot[i] = -1;
    for (i = 0u; i < PS9_MAX_INS; i++) c->in_sm3_slot[i] = -1;
    for (i = 0u; i < PS9_MAX_MRTS; i++) c->out_c_slot[i] = -1;
    c->out_depth_slot = -1;

    c->sb.buf      = out_tgsi;
    c->sb.cap      = out_cap;
    c->sb.len      = 0u;
    c->sb.overflow = 0;
    c->active_al_depth = -1;

    /* ---- Emit TGSI FRAG Header & Properties ---- */
    sb_puts(&c->sb, "FRAG\n");
    sb_puts(&c->sb, "PROPERTY FS_COORD_ORIGIN UPPER_LEFT\n");
    if (c->is_sm3 && c->info.uses_vpos) {
        sb_puts(&c->sb, "PROPERTY FS_COORD_PIXEL_CENTER INTEGER\n");
    }

    /* ---- Input Declarations ---- */
    in_idx = 0u;
    if (!c->is_sm3) {
        if (c->info.uses_v0) {
            c->in_v0_slot = (int8_t)in_idx++;
            sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_v0_slot);
            sb_puts(&c->sb, "], COLOR[0], COLOR");
            if (c->info.v0_centroid) sb_puts(&c->sb, ", CENTROID");
            sb_putc(&c->sb, '\n');
        }
        if (c->info.uses_v1) {
            c->in_v1_slot = (int8_t)in_idx++;
            sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_v1_slot);
            sb_puts(&c->sb, "], COLOR[1], COLOR");
            if (c->info.v1_centroid) sb_puts(&c->sb, ", CENTROID");
            sb_putc(&c->sb, '\n');
        }
        for (i = 0u; i < 8u; i++) {
            if (c->info.texcoord_mask & (1u << i)) {
                c->in_tc_slot[i] = (int8_t)in_idx++;
                sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_tc_slot[i]);
                sb_puts(&c->sb, "], GENERIC["); sb_putu(&c->sb, 1u + i);
                sb_puts(&c->sb, "], PERSPECTIVE");
                if (c->info.tc_centroid_mask & (1u << i)) sb_puts(&c->sb, ", CENTROID");
                sb_putc(&c->sb, '\n');
            }
        }
        if (c->fog_mode != PS9_FOG_NONE) {
            if (c->fog_mode == PS9_FOG_VERTEX || c->fog_use_z == 0u) {
                c->in_fog_slot = (int8_t)in_idx++;
                sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_fog_slot);
                sb_puts(&c->sb, "], GENERIC[0], PERSPECTIVE\n");
            } else {
                c->in_pos_slot = (int8_t)in_idx++;
                sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_pos_slot);
                sb_puts(&c->sb, "], POSITION, LINEAR\n");
            }
        }
    } else {
        int8_t gen_to_slot[32];
        int8_t col_to_slot[2];
        uint32_t k;
        for (k = 0u; k < 32u; k++) gen_to_slot[k] = -1;
        col_to_slot[0] = -1; col_to_slot[1] = -1;
        for (i = 0u; i < PS9_MAX_INS; i++) {
            uint8_t gidx;
            if (!c->info.sm3_ins[i].declared) continue;
            gidx = (opts && opts->has_sm3_link) ? opts->sm3_in_generic[i] : (uint8_t)i;
            if (gidx == 0x80u || gidx == 0x81u) {
                uint32_t ci = (uint32_t)(gidx - 0x80u);
                if (col_to_slot[ci] >= 0) {
                    c->in_sm3_slot[i] = col_to_slot[ci];
                } else {
                    c->in_sm3_slot[i] = (int8_t)in_idx++;
                    col_to_slot[ci]   = c->in_sm3_slot[i];
                    sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_sm3_slot[i]);
                    sb_puts(&c->sb, "], COLOR["); sb_putu(&c->sb, ci); sb_puts(&c->sb, "], COLOR");
                    if (c->info.sm3_ins[i].centroid) sb_puts(&c->sb, ", CENTROID");
                    sb_putc(&c->sb, '\n');
                }
            } else if (gidx < 32u) {
                if (gen_to_slot[gidx] >= 0) {
                    c->in_sm3_slot[i] = gen_to_slot[gidx];
                } else {
                    c->in_sm3_slot[i] = (int8_t)in_idx++;
                    gen_to_slot[gidx] = c->in_sm3_slot[i];
                    sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_sm3_slot[i]);
                    sb_puts(&c->sb, "], GENERIC["); sb_putu(&c->sb, gidx);
                    sb_puts(&c->sb, (c->info.sm3_ins[i].usage == 10u /* COLOR */) ? "], COLOR" : "], PERSPECTIVE");
                    if (c->info.sm3_ins[i].centroid) sb_puts(&c->sb, ", CENTROID");
                    sb_putc(&c->sb, '\n');
                }
            }
        }
        if (c->info.uses_vpos) {
            c->in_pos_slot = (int8_t)in_idx++;
            sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_pos_slot);
            sb_puts(&c->sb, "], POSITION, LINEAR\n");
        }
        if (c->info.uses_vface) {
            c->in_face_slot = (int8_t)in_idx++;
            sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, (uint32_t)c->in_face_slot);
            sb_puts(&c->sb, "], FACE, CONSTANT\n");
        }
    }

    /* ---- Output Declarations (COLOR[0] always first, DEPTH/POSITION always last!) ---- */
    out_idx = 0u;
    c->out_c_slot[0] = (int8_t)out_idx++;
    sb_puts(&c->sb, "DCL OUT[0], COLOR\n");
    for (i = 1u; i < PS9_MAX_MRTS; i++) {
        if (c->info.mrt_write_mask & (1u << i)) {
            c->out_c_slot[i] = (int8_t)out_idx++;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_c_slot[i]);
            sb_puts(&c->sb, "], COLOR["); sb_putu(&c->sb, i); sb_puts(&c->sb, "]\n");
        }
    }
    if (c->info.writes_depth) {
        c->out_depth_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_depth_slot);
        sb_puts(&c->sb, "], POSITION\n");
    }

    /* Individual DCL SAMP[k] (NEVER range-declared!) */
    for (i = 0u; i < PS9_MAX_SAMPS; i++) {
        if (c->info.samp_used_mask & (1u << i)) {
            sb_puts(&c->sb, "DCL SAMP["); sb_putu(&c->sb, i); sb_puts(&c->sb, "]\n");
        }
    }

    /* Constant buffers */
    if (c->info.const0_vec4_count > 0u) {
        if (c->info.const0_vec4_count == 1u) {
            sb_puts(&c->sb, "DCL CONST[0][0]\n");
        } else {
            sb_puts(&c->sb, "DCL CONST[0][0..");
            sb_putu(&c->sb, (uint32_t)c->info.const0_vec4_count - 1u);
            sb_puts(&c->sb, "]\n");
        }
    }
    if (c->info.max_constf_used > 0u) {
        if (c->info.max_constf_used == 1u) {
            sb_puts(&c->sb, "DCL CONST[1][0]\n");
        } else {
            sb_puts(&c->sb, "DCL CONST[1][0..");
            sb_putu(&c->sb, (uint32_t)c->info.max_constf_used - 1u);
            sb_puts(&c->sb, "]\n");
        }
    }

    sb_puts(&c->sb, "DCL TEMP[0.."); sb_putu(&c->sb, c->total_temps - 1u); sb_puts(&c->sb, "]\n");
    if (c->uses_rel_in) {
        sb_puts(&c->sb, "DCL TEMP["); sb_putu(&c->sb, c->v_arr_base);
        sb_puts(&c->sb, ".."); sb_putu(&c->sb, c->v_arr_base + PS9_MAX_INS - 1u);
        sb_puts(&c->sb, "], ARRAY(1)\n");
        sb_puts(&c->sb, "DCL ADDR[0]\n");
    }

    for (i = 0u; i < c->num_imms; i++) {
        sb_puts(&c->sb, "IMM["); sb_putu(&c->sb, i); sb_puts(&c->sb, "] FLT32 { ");
        sb_puthex32(&c->sb, c->imms[i][0]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][1]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][2]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][3]); sb_puts(&c->sb, " }\n");
    }

    /* ---- Prologue ---- */
    for (i = 0u; i < c->max_user_temp; i++) {
        if (c->user_temp_used[i]) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, i); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        }
    }
    if (c->uses_p0) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->p0_temp); sb_puts(&c->sb, ", IMM[0].xxxx\n");
    }
    if (c->uses_rel_in) {
        for (i = 0u; i < PS9_MAX_INS; i++) {
            int8_t sl = c->in_sm3_slot[i];
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->v_arr_base + i);
            if (sl >= 0) {
                sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)sl); sb_puts(&c->sb, "].xyzw\n");
            } else if (c->info.sm3_ins[i].declared && c->info.sm3_ins[i].usage == 10u) {
                sb_puts(&c->sb, ", IMM[0].xxxy\n");
            } else {
                sb_puts(&c->sb, ", IMM[0].xxxx\n");
            }
        }
    }
    if (c->is_sm3 && c->info.uses_vpos && c->in_pos_slot >= 0) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->vpos_temp);
        sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)c->in_pos_slot); sb_puts(&c->sb, "].xyzw\n");
    }
    if (c->is_sm3 && c->info.uses_vface && c->in_face_slot >= 0) {
        /* VirGL Pitfall #5: MUST copy scalar FACE with FULL .xyzw writemask (NO .x)! */
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->vface_temp);
        sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)c->in_face_slot); sb_puts(&c->sb, "]\n");
    }
    for (i = 0u; i < PS9_MAX_MRTS; i++) {
        if (i == 0u || (c->info.mrt_write_mask & (1u << i))) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->oc_temp[i]); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        }
    }
    if (c->info.writes_depth) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->odepth_temp); sb_puts(&c->sb, ", IMM[0].xxxx\n");
    }

    /* ---- Emit Main Instruction Stream ---- */
    rc = ps9_emit_block(c, 1u, 0, 0);
    if (rc != PS9_OK) return rc;

    /* ---- Epilog & END (suppress duplicate epilog if main ended with top-level RET) ---- */
    if (!c->main_emitted_ret) ps9_emit_epilog(c);
    sb_puts(&c->sb, "END\n");
    if (c->sb.overflow) return PS9_ERR_OVERFLOW;
    c->sb.buf[c->sb.len] = '\0';

    c->info.out_len = c->sb.len;
    if (info) ps9_copy(info, &c->info, (uint32_t)sizeof(c->info));
    return PS9_OK;
}
