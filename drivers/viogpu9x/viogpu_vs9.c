/*
 * viogpu_vs9.c - DirectX 9.0c Vertex Shader (vs_2_0 / vs_2_x / vs_3_0) ->
 *                Gallium TGSI VERT Compiler
 *
 * Standalone, zero-CRT, Win98 SE stack-safe (< 2000 B/frame) compiler targeting
 * VirGLRenderer 1.1.0 / Gallium TGSI VERT shaders.
 *
 * Key VirGL 1.1.0 TGSI invariants enforced:
 *  - Individual DCL IN[k] and DCL SAMP[k] (NEVER range-declared!)
 *  - NO whitespace after '+'/'-' in indirect addressing: CONST[1][ADDR[0].x+12]
 *  - Source swizzles ALWAYS 4 chars (.xyzw / .xxxx); dest masks ascending xyzw
 *  - POW/RCP inputs always .xxxx; DST uses full .xyzw temp; XPD uses .xyz temp
 *  - ARR/CAL/BGNSUB/ENDSUB/NRM/FMA lowered (all subroutines inlined at compile time!)
 *  - Hex IEEE-754 float immediates (0xXXXXXXXX) in IMM[] for bit-exact DEF constants
 */
#include "viogpu_vs9.h"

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
#define OP_MOVA             46u
#define OP_DEFB             47u
#define OP_DEFI             48u
#define OP_EXPP             78u
#define OP_LOGP             79u
#define OP_DEF              81u
#define OP_SETP             94u
#define OP_TEXLDL           95u
#define OP_BREAKP           96u
#define OP_COMMENT          0xFFFEu
#define OP_END              0xFFFFu

/* Register types */
#define RT_TEMP             0u
#define RT_INPUT            1u
#define RT_CONST            2u
#define RT_ADDR             3u
#define RT_RASTOUT          4u
#define RT_ATTROUT          5u
#define RT_TEXCRDOUT        6u
#define RT_OUTPUT           6u
#define RT_CONSTINT         7u
#define RT_SAMPLER          10u
#define RT_CONST2           11u
#define RT_CONST3           12u
#define RT_CONST4           13u
#define RT_CONSTBOOL        14u
#define RT_LOOP             15u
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

/* D3DDECLUSAGE_* (subset needed for SM 3.0 output linking) */
#define USAGE_POSITION      0u
#define USAGE_PSIZE         4u
#define USAGE_TEXCOORD      5u
#define USAGE_COLOR         10u
#define USAGE_FOG           11u

/* Comparison codes (D3DSHADER_COMPARISON) */
#define CMP_GT              1u
#define CMP_EQ              2u
#define CMP_GE              3u
#define CMP_LT              4u
#define CMP_NE              5u
#define CMP_LE              6u

#define VS9_MAX_IMMS        560u
#define VS9_MAX_LOOP_DEPTH  8u
#define VS9_MAX_CALL_DEPTH  8u

/* ---- Zero-CRT Helpers (volatile prevents GCC -O2 from synthesizing CRT memset/memcpy!) ---- */
static void vs9_zero(void *p, uint32_t n) {
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--) *b++ = 0u;
}

static void vs9_copy(void *dst, const void *src, uint32_t n) {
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
} vs9_param_t;

typedef struct {
    uint32_t    op;
    uint32_t    op_ctrl;
    uint8_t     predicated;
    uint8_t     ndst;
    uint8_t     nsrc;
    vs9_param_t dst;
    vs9_param_t pred;
    vs9_param_t src[4];
    uint32_t    next_pc;
} vs9_inst_t;

static int vs9_op_arity(uint32_t op, uint32_t major, uint8_t *ndst, uint8_t *nsrc) {
    *ndst = 0u; *nsrc = 0u;
    switch (op) {
    case OP_NOP: case OP_ELSE: case OP_ENDIF: case OP_ENDLOOP:
    case OP_ENDREP: case OP_RET: case OP_BREAK: case OP_END:
        return 1;
    case OP_CALL: case OP_LABEL: case OP_REP: case OP_IF: case OP_BREAKP:
        *nsrc = 1u; return 1;
    case OP_CALLNZ: case OP_LOOP: case OP_IFC: case OP_BREAKC:
        *nsrc = 2u; return 1;
    case OP_MOV: case OP_MOVA: case OP_RCP: case OP_RSQ: case OP_EXP:
    case OP_EXPP: case OP_LOG: case OP_LOGP: case OP_LIT: case OP_FRC:
    case OP_ABS: case OP_NRM:
        *ndst = 1u; *nsrc = 1u; return 1;
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DP3: case OP_DP4:
    case OP_MIN: case OP_MAX: case OP_SLT: case OP_SGE: case OP_DST:
    case OP_M4x4: case OP_M4x3: case OP_M3x4: case OP_M3x3: case OP_M3x2:
    case OP_POW: case OP_CRS: case OP_SETP: case OP_TEXLDL:
        *ndst = 1u; *nsrc = 2u; return 1;
    case OP_MAD: case OP_LRP: case OP_SGN:
        *ndst = 1u; *nsrc = 3u; return 1;
    case OP_SINCOS:
        *ndst = 1u; *nsrc = (major >= 3u) ? 1u : 3u; return 1;
    default:
        return 0;
    }
}

static int vs9_decode_inst(const uint32_t *code, uint32_t ndw, uint32_t pc,
                           uint32_t major, vs9_inst_t *out) {
    uint32_t tok, op, ilen, end_pc, i;
    if (pc >= ndw) return 0;
    tok = code[pc++];
    op  = tok & OP_MASK;
    vs9_zero(out, sizeof(*out));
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
        out->src[0].tok = code[pc++]; /* usage_tok */
        out->dst.tok    = code[pc++]; /* dst_tok */
        out->next_pc    = pc;
        return 1;
    }
    if (op == OP_DEF || op == OP_DEFI) {
        if (5u > ndw - pc) return 0;
        out->dst.tok = code[pc++];
        out->src[0].tok = code[pc++];
        out->src[1].tok = code[pc++];
        out->src[2].tok = code[pc++];
        out->src[3].tok = code[pc++];
        out->next_pc = pc;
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

    if (!vs9_op_arity(op, major, &out->ndst, &out->nsrc)) return 0;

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

/* ---- Compiler State (lives in caller-allocated scratch buffer) ---- */
typedef struct {
    const uint32_t *code;
    uint32_t        ndw;
    uint32_t        version;
    uint32_t        major;
    uint32_t        minor;
    int             is_sm3;
    vs9_info_t      info;

    /* DEF / DEFI / DEFB tables */
    uint32_t        def_f_mask[8];
    uint32_t        def_f_bits[VS9_MAX_CONSTF][4];
    int16_t         def_f_imm[VS9_MAX_CONSTF];
    uint16_t        def_i_mask;
    int32_t         def_i_vals[VS9_MAX_CONSTI][4];
    int16_t         def_i_imm[VS9_MAX_CONSTI];
    uint16_t        def_b_mask;
    uint32_t        def_b_vals[VS9_MAX_CONSTB];
    int16_t         def_b_imm[VS9_MAX_CONSTB];

    /* Immediate pool: IMM[0] = {0.0, 1.0, 0.5, 2.0}, IMM[1] = {-1.0, 1e-12, 0, 0} */
    uint32_t        num_imms;
    uint32_t        imms[VS9_MAX_IMMS][4];

    /* Label table for subroutine inlining */
    uint32_t        num_labels;
    uint16_t        label_id[VS9_MAX_LABELS];
    uint32_t        label_pc[VS9_MAX_LABELS];
    uint8_t         label_has_early_ret[VS9_MAX_LABELS];

    /* Relative constant offset immediate table: rel_off_imm[rn] -> {-(float)rn, (float)(255-rn), 0, 0} */
    uint32_t        rel_off_mask[8];
    int16_t         rel_off_imm[VS9_MAX_CONSTF];
    /* SM 3.0 relative input (v#[a0/aL]) offset immediate table & TEMP ARRAY(1) base */
    uint16_t        rel_in_off_mask;
    int16_t         rel_in_off_imm[VS9_MAX_VREGS];
    uint8_t         uses_rel_in;
    uint8_t         uses_rel_const;
    uint32_t        v_arr_base;

    /* Scratch decoded instruction (off Win98 recursive stack!) */
    vs9_inst_t      cur_ins;

    /* Register allocation */
    uint32_t        max_user_temp; /* highest r# used + 1 */
    uint8_t         user_temp_used[VS9_MAX_TEMPS];
    uint8_t         uses_a0;
    uint8_t         uses_p0;
    uint8_t         uses_loop;
    uint8_t         uses_vtf;
    uint8_t         vtf_targets[VS9_MAX_SAMPS];
    uint32_t        a0_temp;
    uint32_t        p0_temp;
    uint32_t        rel_temp;
    uint32_t        opos_temp;
    uint32_t        od0_temp;
    uint32_t        od1_temp;
    uint32_t        ofog_temp;
    uint32_t        opts_temp;
    uint32_t        otex_temp[8];    /* SM 2.0 oT0..oT7 */
    uint32_t        sm3_out_temp[VS9_MAX_OUTS]; /* SM 3.0 o0..o11 */
    uint32_t        loop_cnt_temp[VS9_MAX_LOOP_DEPTH];
    uint32_t        loop_al_temp[VS9_MAX_LOOP_DEPTH];
    uint32_t        loop_step_temp[VS9_MAX_LOOP_DEPTH];
    uint32_t        scratch_t0;
    uint32_t        scratch_t1;
    uint32_t        scratch_t2;
    uint32_t        scratch_t3;
    uint32_t        pred_val_temp;
    uint32_t        pred_msk_temp;
    uint32_t        total_temps;

    /* Output slot indices */
    int8_t          out_pos_slot;
    int8_t          out_od0_slot;
    int8_t          out_od1_slot;
    int8_t          out_fog_slot;
    int8_t          out_tex_slot[8];
    int8_t          out_sm3_slot[VS9_MAX_OUTS];
    int8_t          out_def_col0_slot;
    int8_t          out_def_col1_slot;
    int8_t          out_pts_slot;
    int8_t          out_clipv_slot;

    /* Active loop/call stack state during emission */
    uint32_t        loop_depth;
    uint8_t         loop_is_loop[VS9_MAX_LOOP_DEPTH]; /* 1=loop aL, 0=rep */
    int32_t         active_al_depth;                  /* -1 if none */
    uint32_t        call_depth;
    int             a0_loaded_in_addr0;
    int             main_emitted_ret;

    sb_t            sb;
} vs9_ctx_t;

typedef char vs9_scratch_size_check[(sizeof(vs9_ctx_t) <= VS9_SCRATCH_BYTES) ? 1 : -1];

static int vs9_add_imm(vs9_ctx_t *c, uint32_t x, uint32_t y, uint32_t z, uint32_t w) {
    uint32_t i;
    for (i = 0u; i < c->num_imms; i++) {
        if (c->imms[i][0] == x && c->imms[i][1] == y &&
            c->imms[i][2] == z && c->imms[i][3] == w) {
            return (int)i;
        }
    }
    if (c->num_imms >= VS9_MAX_IMMS) return -1;
    i = c->num_imms++;
    c->imms[i][0] = x; c->imms[i][1] = y; c->imms[i][2] = z; c->imms[i][3] = w;
    return (int)i;
}

static int vs9_prescan_internal(const uint32_t *code, uint32_t ndw, int allow_sm3,
                                vs9_ctx_t *c, vs9_def_consts_t *out_defs) {
    uint32_t pc, ver, major, minor, i;
    int saw_end = 0;
    uint8_t seen_vreg[VS9_MAX_VREGS];

    if (!code || ndw < 2u) return VS9_ERR_INVALID;
    ver = code[0];
    if ((ver & 0xFFFF0000u) != 0xFFFE0000u) return VS9_ERR_INVALID;
    major = (ver >> 8) & 0xFFu;
    minor = ver & 0xFFu;
    if (major < 2u || major > 3u) return VS9_ERR_UNSUPPORTED;
    if (major == 3u && !allow_sm3) return VS9_ERR_UNSUPPORTED;
    if (major == 2u && minor > 1u) return VS9_ERR_UNSUPPORTED;
    if (major == 3u && minor > 0u) return VS9_ERR_UNSUPPORTED;

    vs9_zero(c, sizeof(*c));
    vs9_zero(seen_vreg, sizeof(seen_vreg));
    c->code    = code;
    c->ndw     = ndw;
    c->version = ver;
    c->major   = major;
    c->minor   = minor;
    c->is_sm3  = (major >= 3u) ? 1 : 0;
    c->info.version = ver;
    c->info.is_sm3  = (uint8_t)c->is_sm3;
    for (i = 0u; i < VS9_MAX_VREGS; i++) c->info.vreg_to_in[i] = -1;
    for (i = 0u; i < VS9_MAX_CONSTF; i++) {
        c->def_f_imm[i]   = -1;
        c->rel_off_imm[i] = -1;
    }
    for (i = 0u; i < VS9_MAX_CONSTI; i++) c->def_i_imm[i] = -1;
    for (i = 0u; i < VS9_MAX_CONSTB; i++) c->def_b_imm[i] = -1;
    for (i = 0u; i < VS9_MAX_VREGS; i++)  c->rel_in_off_imm[i] = -1;
    for (i = 0u; i < VS9_MAX_SAMPS; i++)  c->vtf_targets[i] = 3u;
    if (out_defs) vs9_zero(out_defs, sizeof(*out_defs));

    /* Standard immediates:
     * IMM[0] = { 0.0, 1.0, 0.5, 2.0 }
     * IMM[1] = { -1.0, FLT_MIN (1.175e-38), 0.0, 0.0 }
     * IMM[2] = { 255.0, 128.0, -128.0, +1.0e38 }
     * IMM[3] = { -1.0e38, 15.0, 0.0, 0.0 } */
    vs9_add_imm(c, 0x00000000u, 0x3F800000u, 0x3F000000u, 0x40000000u);
    vs9_add_imm(c, 0xBF800000u, 0x00800000u, 0x00000000u, 0x00000000u);
    vs9_add_imm(c, 0x437F0000u, 0x43000000u, 0xC3000000u, 0x7E967699u);
    vs9_add_imm(c, 0xFE967699u, 0x41700000u, 0x00000000u, 0x00000000u);

    pc = 1u;
    while (pc < ndw) {
        vs9_inst_t ins;
        uint32_t op;
        if (!vs9_decode_inst(code, ndw, pc, major, &ins)) return VS9_ERR_BYTECODE;
        op = ins.op;
        if (op == OP_END) { saw_end = 1; break; }
        pc = ins.next_pc;
        if (op == OP_COMMENT || op == OP_NOP) continue;

        if (op == OP_DCL) {
            uint32_t utok = ins.src[0].tok;
            uint32_t dtok = ins.dst.tok;
            uint32_t rt   = tok_rtype(dtok);
            uint32_t rn   = tok_rnum(dtok);
            if (rt == RT_INPUT) {
                if (rn < VS9_MAX_VREGS && !seen_vreg[rn] && c->info.num_dcls < VS9_MAX_ELEMS) {
                    uint32_t k = c->info.num_dcls++;
                    seen_vreg[rn] = 1u;
                    c->info.dcl_vreg[k]     = (uint8_t)rn;
                    c->info.dcl_usage[k]    = (uint8_t)(utok & 0x1Fu);
                    c->info.dcl_uindex[k]   = (uint8_t)((utok >> 16) & 0x0Fu);
                    c->info.vreg_to_in[rn]  = (int8_t)k;
                }
            } else if (rt == RT_OUTPUT && c->is_sm3 && rn < VS9_MAX_OUTS) {
                uint8_t usage  = (uint8_t)(utok & 0x1Fu);
                uint8_t uindex = (uint8_t)((utok >> 16) & 0x0Fu);
                if (!c->info.sm3_outs[rn].declared) {
                    c->info.sm3_outs[rn].declared   = 1u;
                    c->info.sm3_outs[rn].usage      = usage;
                    c->info.sm3_outs[rn].uindex     = uindex;
                    c->info.sm3_outs[rn].write_mask = (uint8_t)tok_wmask(dtok);
                    if (usage == USAGE_PSIZE) c->info.writes_pts = 1u;
                    if (usage == USAGE_COLOR && uindex == 0u) c->info.writes_od0 = 1u;
                    if (usage == USAGE_COLOR && uindex == 1u) c->info.writes_od1 = 1u;
                    if (usage == USAGE_FOG && uindex == 0u) c->info.writes_fog = 1u;
                    if (usage == USAGE_TEXCOORD && uindex < 8u) c->info.tex_out_mask |= (uint8_t)(1u << uindex);
                } else {
                    c->info.sm3_outs[rn].write_mask |= (uint8_t)tok_wmask(dtok);
                }
            } else if (rt == RT_SAMPLER && c->is_sm3) {
                uint32_t tt = (utok >> 27) & 0xFu;
                uint8_t vt = (tt == 3u) ? 1u : ((tt == 4u) ? 2u : 0u);
                if (rn >= VS9_MAX_SAMPS) return VS9_ERR_BYTECODE;
                c->vtf_targets[rn]        = vt;
                c->info.vtf_tex_types[rn] = vt;
            }
            continue;
        }

        if (op == OP_DEF) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_is_const_f(tok_rtype(ins.dst.tok)) && rn < VS9_MAX_CONSTF) {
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
            if (tok_rtype(ins.dst.tok) == RT_CONSTINT && rn < VS9_MAX_CONSTI) {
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
            if (tok_rtype(ins.dst.tok) == RT_CONSTBOOL && rn < VS9_MAX_CONSTB) {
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
            if (c->num_labels < VS9_MAX_LABELS) {
                c->label_id[c->num_labels] = (uint16_t)lid;
                c->label_pc[c->num_labels] = pc; /* first instruction AFTER label */
                c->num_labels++;
            }
            continue;
        }

        if (op == OP_LOOP || op == OP_REP) c->uses_loop = 1u;
        if (op == OP_MOVA) { c->uses_a0 = 1u; c->info.uses_addr = 1u; }
        if (op == OP_SETP || op == OP_BREAKP || ins.predicated) c->uses_p0 = 1u;

        /* Scan destination */
        if (ins.ndst) {
            uint32_t rt = tok_rtype(ins.dst.tok);
            uint32_t rn = tok_rnum(ins.dst.tok);
            uint32_t wm = tok_wmask(ins.dst.tok);
            if (ins.dst.has_rel) return VS9_ERR_UNSUPPORTED;
            if (rt == RT_TEMP && rn < VS9_MAX_TEMPS) {
                c->user_temp_used[rn] = 1u;
                if (rn + 1u > c->max_user_temp) c->max_user_temp = rn + 1u;
            } else if (rt == RT_ADDR) {
                c->uses_a0 = 1u; c->info.uses_addr = 1u;
            } else if (rt == RT_PREDICATE) {
                c->uses_p0 = 1u;
            } else if (!c->is_sm3) {
                if (rt == RT_RASTOUT) {
                    if (rn == 1u) c->info.writes_fog = 1u;
                    else if (rn == 2u) c->info.writes_pts = 1u;
                } else if (rt == RT_ATTROUT) {
                    if (rn == 0u) c->info.writes_od0 = 1u;
                    else if (rn == 1u) {
                        c->info.writes_od1 = 1u;
                        if (wm & 8u) c->info.writes_od1_a = 1u;
                    }
                } else if (rt == RT_TEXCRDOUT && rn < 8u) {
                    c->info.tex_out_mask |= (uint8_t)(1u << rn);
                }
            }
        }

        /* Scan sources (skip dummy src[1..2] on OP_SGN and SM 2.x OP_SINCOS!) */
        for (i = 0u; i < ins.nsrc; i++) {
            uint32_t rt = tok_rtype(ins.src[i].tok);
            uint32_t rn = tok_rnum(ins.src[i].tok);
            uint32_t mat_rows = 1u, r;
            if (i > 0u && (op == OP_SGN || op == OP_SINCOS)) continue;
            if (i == 1u) {
                if (op == OP_M4x4 || op == OP_M3x4) mat_rows = 4u;
                else if (op == OP_M4x3 || op == OP_M3x3) mat_rows = 3u;
                else if (op == OP_M3x2) mat_rows = 2u;
            }
            if (ins.src[i].has_rel) {
                if (tok_is_const_f(rt)) {
                    c->info.uses_addr = 1u;
                    c->uses_rel_const = 1u;
                    if (tok_rtype(ins.src[i].rel_tok) == RT_ADDR) c->uses_a0 = 1u;
                    c->info.max_constf_used = VS9_MAX_CONSTF;
                    for (r = rn; r < rn + mat_rows && r < VS9_MAX_CONSTF; r++) {
                        if (r > 0u) c->rel_off_mask[r >> 5] |= (1u << (r & 31u));
                    }
                } else if (c->is_sm3 && rt == RT_INPUT) {
                    c->info.uses_addr = 1u;
                    c->uses_rel_in    = 1u;
                    if (tok_rtype(ins.src[i].rel_tok) == RT_ADDR) c->uses_a0 = 1u;
                    for (r = rn; r < rn + mat_rows && r < VS9_MAX_VREGS; r++) {
                        if (r > 0u) c->rel_in_off_mask |= (uint16_t)(1u << r);
                    }
                } else {
                    return VS9_ERR_UNSUPPORTED;
                }
            }
            if (rt == RT_TEMP) {
                for (r = rn; r < rn + mat_rows && r < VS9_MAX_TEMPS; r++) {
                    c->user_temp_used[r] = 1u;
                    if (r + 1u > c->max_user_temp) c->max_user_temp = r + 1u;
                }
            } else if (tok_is_const_f(rt)) {
                uint32_t hi = rn + mat_rows;
                if (hi > VS9_MAX_CONSTF) hi = VS9_MAX_CONSTF;
                if (!ins.src[i].has_rel) {
                    for (r = rn; r < hi; r++) {
                        if (!(c->def_f_mask[r >> 5] & (1u << (r & 31u)))) {
                            if (r + 1u > c->info.max_constf_used) c->info.max_constf_used = (uint16_t)(r + 1u);
                        }
                    }
                }
            } else if (rt == RT_CONSTINT && rn < VS9_MAX_CONSTI) {
                if (!(c->def_i_mask & (1u << rn))) c->info.uses_int_consts = 1u;
            } else if (rt == RT_CONSTBOOL && rn < VS9_MAX_CONSTB) {
                if (!(c->def_b_mask & (1u << rn))) c->info.uses_bool_consts = 1u;
            } else if (rt == RT_SAMPLER) {
                if (rn >= VS9_MAX_SAMPS) return VS9_ERR_BYTECODE;
                c->info.vtf_samp_mask |= (uint8_t)(1u << rn);
                c->uses_vtf = 1u;
            } else if (rt == RT_INPUT && !ins.src[i].has_rel) {
                for (r = rn; r < rn + mat_rows && r < VS9_MAX_VREGS; r++) {
                    if (c->info.vreg_to_in[r] < 0 && c->info.num_dcls < VS9_MAX_ELEMS) {
                        uint32_t k = c->info.num_dcls++;
                        seen_vreg[r]           = 1u;
                        c->info.dcl_vreg[k]    = (uint8_t)r;
                        c->info.dcl_usage[k]   = USAGE_POSITION;
                        c->info.dcl_uindex[k]  = (uint8_t)r;
                        c->info.vreg_to_in[r]  = (int8_t)k;
                    }
                }
            }
        }
    }
    if (!saw_end) return VS9_ERR_BYTECODE;

    /* If relative addressing is used on constants (or DEF floats exist with rel const), bind all 256 UBO slots */
    if (c->uses_rel_const && (c->info.max_constf_used > 0u || c->info.has_def_f)) {
        c->info.max_constf_used = VS9_MAX_CONSTF;
    }

    /* Prescan labels for early RET inside conditional blocks so we can wrap them in BGNLOOP..ENDLOOP */
    for (i = 0u; i < c->num_labels; i++) {
        uint32_t lpc = c->label_pc[i], depth = 0u;
        while (lpc < ndw) {
            vs9_inst_t li;
            if (!vs9_decode_inst(code, ndw, lpc, major, &li)) break;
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

    /* Compute CONST[0] layout: [0]=aux, optional [1..16]=i0..i15, optional [b_base..+3]=b0..b15 */
    {
        uint32_t n0 = 1u;
        if (c->info.uses_int_consts) n0 += 16u;
        c->info.bool_const_base = (uint8_t)n0;
        if (c->info.uses_bool_consts) n0 += 4u;
        c->info.const0_vec4_count = (uint8_t)n0;
    }

    return VS9_OK;
}

int viogpu_vs9_prescan(const uint32_t *code, uint32_t code_dwords,
                       int allow_sm3, vs9_info_t *info,
                       vs9_def_consts_t *out_defs) {
    /* Use a minimal stack-safe prescan (we cannot place vs9_ctx_t on Win98 4KB stack!) */
    uint32_t pc, ver, major, minor, i;
    int saw_end = 0;
    uint8_t seen_vreg[VS9_MAX_VREGS];
    uint32_t def_f_mask[8];
    uint16_t def_i_mask = 0u, def_b_mask = 0u;
    int uses_rel_const = 0;
    vs9_info_t loc;

    if (!code || code_dwords < 2u) return VS9_ERR_INVALID;
    ver = code[0];
    if ((ver & 0xFFFF0000u) != 0xFFFE0000u) return VS9_ERR_INVALID;
    major = (ver >> 8) & 0xFFu;
    minor = ver & 0xFFu;
    if (major < 2u || major > 3u) return VS9_ERR_UNSUPPORTED;
    if (major == 3u && !allow_sm3) return VS9_ERR_UNSUPPORTED;
    if (major == 2u && minor > 1u) return VS9_ERR_UNSUPPORTED;
    if (major == 3u && minor > 0u) return VS9_ERR_UNSUPPORTED;

    vs9_zero(&loc, sizeof(loc));
    vs9_zero(seen_vreg, sizeof(seen_vreg));
    vs9_zero(def_f_mask, sizeof(def_f_mask));
    loc.version = ver;
    loc.is_sm3  = (major >= 3u) ? 1u : 0u;
    for (i = 0u; i < VS9_MAX_VREGS; i++) loc.vreg_to_in[i] = -1;
    if (out_defs) vs9_zero(out_defs, sizeof(*out_defs));

    pc = 1u;
    while (pc < code_dwords) {
        vs9_inst_t ins;
        uint32_t op;
        if (!vs9_decode_inst(code, code_dwords, pc, major, &ins)) return VS9_ERR_BYTECODE;
        op = ins.op;
        if (op == OP_END) { saw_end = 1; break; }
        pc = ins.next_pc;
        if (op == OP_COMMENT || op == OP_NOP || op == OP_LABEL) continue;

        if (op == OP_DCL) {
            uint32_t utok = ins.src[0].tok, dtok = ins.dst.tok;
            uint32_t rt = tok_rtype(dtok), rn = tok_rnum(dtok);
            if (rt == RT_INPUT && rn < VS9_MAX_VREGS && !seen_vreg[rn] && loc.num_dcls < VS9_MAX_ELEMS) {
                uint32_t k = loc.num_dcls++;
                seen_vreg[rn] = 1u;
                loc.dcl_vreg[k]    = (uint8_t)rn;
                loc.dcl_usage[k]   = (uint8_t)(utok & 0x1Fu);
                loc.dcl_uindex[k]  = (uint8_t)((utok >> 16) & 0x0Fu);
                loc.vreg_to_in[rn] = (int8_t)k;
            } else if (rt == RT_OUTPUT && loc.is_sm3 && rn < VS9_MAX_OUTS) {
                uint8_t usage = (uint8_t)(utok & 0x1Fu), uindex = (uint8_t)((utok >> 16) & 0x0Fu);
                if (!loc.sm3_outs[rn].declared) {
                    loc.sm3_outs[rn].declared   = 1u;
                    loc.sm3_outs[rn].usage      = usage;
                    loc.sm3_outs[rn].uindex     = uindex;
                    loc.sm3_outs[rn].write_mask = (uint8_t)tok_wmask(dtok);
                    if (usage == USAGE_PSIZE) loc.writes_pts = 1u;
                    if (usage == USAGE_COLOR && uindex == 0u) loc.writes_od0 = 1u;
                    if (usage == USAGE_COLOR && uindex == 1u) loc.writes_od1 = 1u;
                    if (usage == USAGE_FOG && uindex == 0u) loc.writes_fog = 1u;
                    if (usage == USAGE_TEXCOORD && uindex < 8u) loc.tex_out_mask |= (uint8_t)(1u << uindex);
                } else {
                    loc.sm3_outs[rn].write_mask |= (uint8_t)tok_wmask(dtok);
                }
            } else if (rt == RT_SAMPLER && loc.is_sm3) {
                uint32_t tt = (utok >> 27) & 0xFu;
                if (rn >= VS9_MAX_SAMPS) return VS9_ERR_BYTECODE;
                loc.vtf_tex_types[rn] = (tt == 3u) ? 1u : ((tt == 4u) ? 2u : 0u);
            }
            continue;
        }
        if (op == OP_DEF) {
            uint32_t rn = tok_rnum(ins.dst.tok);
            if (tok_is_const_f(tok_rtype(ins.dst.tok)) && rn < VS9_MAX_CONSTF) {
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
            if (tok_rtype(ins.dst.tok) == RT_CONSTINT && rn < VS9_MAX_CONSTI) {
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
            if (tok_rtype(ins.dst.tok) == RT_CONSTBOOL && rn < VS9_MAX_CONSTB) {
                def_b_mask |= (uint16_t)(1u << rn);
                loc.has_def_b = 1u;
                if (out_defs) {
                    out_defs->b_mask |= (uint16_t)(1u << rn);
                    out_defs->b_vals[rn] = ins.src[0].tok ? 1u : 0u;
                }
            }
            continue;
        }
        if (op == OP_MOVA) loc.uses_addr = 1u;
        if (ins.ndst) {
            uint32_t rt = tok_rtype(ins.dst.tok), rn = tok_rnum(ins.dst.tok);
            if (ins.dst.has_rel) return VS9_ERR_UNSUPPORTED;
            if (!loc.is_sm3) {
                if (rt == RT_RASTOUT && rn == 1u) loc.writes_fog = 1u;
                else if (rt == RT_RASTOUT && rn == 2u) loc.writes_pts = 1u;
                else if (rt == RT_ATTROUT && rn == 0u) loc.writes_od0 = 1u;
                else if (rt == RT_ATTROUT && rn == 1u) {
                    loc.writes_od1 = 1u;
                    if (tok_wmask(ins.dst.tok) & 8u) loc.writes_od1_a = 1u;
                } else if (rt == RT_TEXCRDOUT && rn < 8u) {
                    loc.tex_out_mask |= (uint8_t)(1u << rn);
                }
            }
        }
        for (i = 0u; i < ins.nsrc; i++) {
            uint32_t rt = tok_rtype(ins.src[i].tok), rn = tok_rnum(ins.src[i].tok);
            uint32_t mrows = 1u, r;
            if (i > 0u && (op == OP_SGN || op == OP_SINCOS)) continue;
            if (i == 1u) {
                if (op == OP_M4x4 || op == OP_M3x4) mrows = 4u;
                else if (op == OP_M4x3 || op == OP_M3x3) mrows = 3u;
                else if (op == OP_M3x2) mrows = 2u;
            }
            if (ins.src[i].has_rel) {
                if (tok_is_const_f(rt)) {
                    loc.uses_addr = 1u;
                    uses_rel_const = 1;
                    loc.max_constf_used = VS9_MAX_CONSTF;
                } else if (loc.is_sm3 && rt == RT_INPUT) {
                    loc.uses_addr = 1u;
                } else {
                    return VS9_ERR_UNSUPPORTED;
                }
            }
            if (tok_is_const_f(rt) && !ins.src[i].has_rel) {
                uint32_t hi = rn + mrows;
                if (hi > VS9_MAX_CONSTF) hi = VS9_MAX_CONSTF;
                for (r = rn; r < hi; r++) {
                    if (!(def_f_mask[r >> 5] & (1u << (r & 31u)))) {
                        if (r + 1u > loc.max_constf_used) loc.max_constf_used = (uint16_t)(r + 1u);
                    }
                }
            } else if (rt == RT_CONSTINT && rn < VS9_MAX_CONSTI && !(def_i_mask & (1u << rn))) {
                loc.uses_int_consts = 1u;
            } else if (rt == RT_CONSTBOOL && rn < VS9_MAX_CONSTB && !(def_b_mask & (1u << rn))) {
                loc.uses_bool_consts = 1u;
            } else if (rt == RT_SAMPLER) {
                if (rn >= VS9_MAX_SAMPS) return VS9_ERR_BYTECODE;
                loc.vtf_samp_mask |= (uint8_t)(1u << rn);
            } else if (rt == RT_INPUT && !ins.src[i].has_rel) {
                for (r = rn; r < rn + mrows && r < VS9_MAX_VREGS; r++) {
                    if (loc.vreg_to_in[r] < 0 && loc.num_dcls < VS9_MAX_ELEMS) {
                        uint32_t k = loc.num_dcls++;
                        seen_vreg[r]       = 1u;
                        loc.dcl_vreg[k]    = (uint8_t)r;
                        loc.dcl_usage[k]   = USAGE_POSITION;
                        loc.dcl_uindex[k]  = (uint8_t)r;
                        loc.vreg_to_in[r]  = (int8_t)k;
                    }
                }
            }
        }
    }
    if (!saw_end) return VS9_ERR_BYTECODE;
    if (uses_rel_const && (loc.max_constf_used > 0u || loc.has_def_f)) loc.max_constf_used = VS9_MAX_CONSTF;
    {
        uint32_t n0 = 1u;
        if (loc.uses_int_consts) n0 += 16u;
        loc.bool_const_base = (uint8_t)n0;
        if (loc.uses_bool_consts) n0 += 4u;
        loc.const0_vec4_count = (uint8_t)n0;
    }
    if (info) vs9_copy(info, &loc, (uint32_t)sizeof(loc));
    return VS9_OK;
}

/* ---- Emission Helpers ---- */
static void emit_temp(sb_t *s, uint32_t t) {
    sb_puts(s, "TEMP["); sb_putu(s, t); sb_putc(s, ']');
}

static void emit_imm(sb_t *s, uint32_t k) {
    sb_puts(s, "IMM["); sb_putu(s, k); sb_putc(s, ']');
}

/* Load ADDR[0].x for relative addressing token (a0.<c> or aL) */
static void vs9_load_rel_addr(vs9_ctx_t *c, uint32_t rel_tok) {
    uint32_t rrt = tok_rtype(rel_tok);
    uint32_t rsw = tok_swiz_c(rel_tok, 0u);
    if (rrt == RT_LOOP && c->active_al_depth >= 0) {
        sb_puts(&c->sb, "ARL ADDR[0].x, ");
        emit_temp(&c->sb, c->loop_al_temp[c->active_al_depth]);
        sb_puts(&c->sb, ".xxxx\n");
        c->a0_loaded_in_addr0 = 0;
    } else if (rrt == RT_ADDR) {
        if (rsw == 0u && c->a0_loaded_in_addr0) return;
        sb_puts(&c->sb, "ARL ADDR[0].x, ");
        emit_temp(&c->sb, c->a0_temp);
        sb_put_rep(&c->sb, rsw);
        sb_putc(&c->sb, '\n');
        c->a0_loaded_in_addr0 = (rsw == 0u) ? 1 : 0;
    }
}

/* Emit a raw source register reference (no modifiers, no swizzle) and return optional swizzle override */
static void vs9_emit_raw_src(vs9_ctx_t *c, const vs9_param_t *p, uint32_t const_row_off,
                             uint32_t swiz_override, int use_swiz_override) {
    uint32_t tok = p->tok;
    uint32_t rt  = tok_rtype(tok);
    uint32_t rn  = tok_rnum(tok) + const_row_off;
    uint32_t sw  = use_swiz_override ? swiz_override : ((tok >> 16) & 0xFFu);

    if (rt == RT_TEMP && rn < VS9_MAX_TEMPS) {
        emit_temp(&c->sb, rn);
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_INPUT) {
        int8_t in_idx = (rn < VS9_MAX_VREGS) ? c->info.vreg_to_in[rn] : -1;
        if (in_idx >= 0) {
            sb_puts(&c->sb, "IN["); sb_putu(&c->sb, (uint32_t)in_idx); sb_putc(&c->sb, ']');
            sb_put_swiz(&c->sb, sw);
        } else {
            emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
        }
    } else if (tok_is_const_f(rt)) {
        if (!p->has_rel && rn < VS9_MAX_CONSTF && c->def_f_imm[rn] >= 0) {
            emit_imm(&c->sb, (uint32_t)c->def_f_imm[rn]);
            sb_put_swiz(&c->sb, sw);
        } else if (p->has_rel && rn < VS9_MAX_CONSTF) {
            /* CRITICAL VirGL 1.1.0 rule: NO space after '+' in CONST[1][ADDR[0].x+N]! */
            sb_puts(&c->sb, "CONST[1][ADDR[0].x");
            if (rn > 0u) { sb_putc(&c->sb, '+'); sb_putu(&c->sb, rn); }
            sb_putc(&c->sb, ']');
            sb_put_swiz(&c->sb, sw);
        } else if (!p->has_rel && rn < c->info.max_constf_used) {
            sb_puts(&c->sb, "CONST[1]["); sb_putu(&c->sb, rn); sb_putc(&c->sb, ']');
            sb_put_swiz(&c->sb, sw);
        } else {
            emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
        }
    } else if (rt == RT_CONSTINT && rn < VS9_MAX_CONSTI) {
        if (c->def_i_imm[rn] >= 0) {
            emit_imm(&c->sb, (uint32_t)c->def_i_imm[rn]);
        } else if (c->info.uses_int_consts) {
            sb_puts(&c->sb, "CONST[0]["); sb_putu(&c->sb, 1u + rn); sb_putc(&c->sb, ']');
        } else {
            emit_imm(&c->sb, 0u);
        }
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_CONSTBOOL && rn < VS9_MAX_CONSTB) {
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
    } else if (rt == RT_ADDR) {
        emit_temp(&c->sb, c->a0_temp);
        sb_put_swiz(&c->sb, sw);
    } else if (rt == RT_PREDICATE) {
        emit_temp(&c->sb, c->p0_temp);
        sb_put_swiz(&c->sb, sw);
    } else {
        emit_imm(&c->sb, 0u); sb_puts(&c->sb, ".xxxx");
    }
}

/* Materialize any complex source modifier OR relative constant read into scratch_t.
 * Relative c[a0/aL+rn] is ALWAYS bounds-clamped to [0, 255] (OOB -> 0) and materialized into
 * scratch_t so multi-source relative instructions never clobber ADDR[0].x! */
static int vs9_prep_src(vs9_ctx_t *c, const vs9_param_t *p, uint32_t const_row_off,
                        uint32_t scratch_t, uint32_t swiz_override, int use_swiz_override) {
    uint32_t sm = tok_srcmod(p->tok);
    uint32_t rt = tok_rtype(p->tok);

    if (p->has_rel && (tok_is_const_f(rt) || (c->is_sm3 && rt == RT_INPUT))) {
        uint32_t rn  = tok_rnum(p->tok) + const_row_off;
        uint32_t sw  = use_swiz_override ? swiz_override : ((p->tok >> 16) & 0xFFu);
        uint32_t rrt = tok_rtype(p->rel_tok);
        uint32_t rsw = tok_swiz_c(p->rel_tok, 0u);
        if (rt == RT_INPUT) {
            if (rn >= VS9_MAX_VREGS) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].xxxx\n");
            } else {
                if (rrt == RT_LOOP && c->active_al_depth >= 0) {
                    sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                    emit_temp(&c->sb, c->loop_al_temp[c->active_al_depth]); sb_puts(&c->sb, ".xxxx\n");
                } else if (rrt == RT_ADDR && c->uses_a0) {
                    sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                    emit_temp(&c->sb, c->a0_temp); sb_put_rep(&c->sb, rsw); sb_putc(&c->sb, '\n');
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
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", TEMP[ADDR[0].x+");
                sb_putu(&c->sb, c->v_arr_base); sb_putc(&c->sb, ']'); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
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
                c->a0_loaded_in_addr0 = 0;
            }
        } else if (rn >= VS9_MAX_CONSTF) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        } else {
            /* Load raw relative index into rel_temp.x */
            if (rrt == RT_LOOP && c->active_al_depth >= 0) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->loop_al_temp[c->active_al_depth]); sb_puts(&c->sb, ".xxxx\n");
            } else if (rrt == RT_ADDR && c->uses_a0) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->a0_temp); sb_put_rep(&c->sb, rsw); sb_putc(&c->sb, '\n');
            } else {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".x, IMM[0].xxxx\n");
            }
            /* Clamp ADDR[0].x to [-rn, 255-rn] so ADDR[0].x+rn is strictly in [0, 255] */
            if (rn == 0u) {
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy, IMM[2].xxxx\n");
                sb_puts(&c->sb, "ARL ADDR[0].x, "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy\n");
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", CONST[1][ADDR[0].x]");
                sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "SGE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".z, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
                sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".w, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, IMM[2].xxxx\n");
            } else if (c->rel_off_imm[rn] >= 0) {
                uint32_t ki = (uint32_t)c->rel_off_imm[rn];
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, "); emit_imm(&c->sb, ki); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".y, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy, "); emit_imm(&c->sb, ki); sb_puts(&c->sb, ".yyyy\n");
                sb_puts(&c->sb, "ARL ADDR[0].x, "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".yyyy\n");
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", CONST[1][ADDR[0].x+");
                sb_putu(&c->sb, rn); sb_putc(&c->sb, ']'); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "SGE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".z, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, "); emit_imm(&c->sb, ki); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".w, ");
                emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".xxxx, "); emit_imm(&c->sb, ki); sb_puts(&c->sb, ".yyyy\n");
            } else {
                /* Fallback if IMM table was completely full */
                vs9_load_rel_addr(c, p->rel_tok);
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", CONST[1][ADDR[0].x+");
                sb_putu(&c->sb, rn); sb_putc(&c->sb, ']'); sb_put_swiz(&c->sb, sw); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".zw, IMM[0].yyyy\n");
            }
            sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".z, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".zzzz, ");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".wwww\n");
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, c->rel_temp); sb_puts(&c->sb, ".zzzz, ");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw, IMM[0].xxxx\n");
            c->a0_loaded_in_addr0 = 0;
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
        }
        return (int)scratch_t;
    }

    if (sm == SM_NONE || sm == SM_NEG || sm == SM_ABS || sm == SM_ABSNEG) return -1;

    /* Emit modifier into scratch_t */
    if (sm == SM_NOT) {
        /* 1.0 - x (or SEQ x, 0.0 -> bool NOT: 0->1, nonzero->0) */
        sb_puts(&c->sb, "SEQ "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].xxxx\n");
    } else if (sm == SM_COMP) {
        sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", IMM[0].yyyy, ");
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_putc(&c->sb, '\n');
    } else if (sm == SM_BIAS || sm == SM_BIASNEG) {
        sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].zzzz\n");
        if (sm == SM_BIASNEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else if (sm == SM_SIGN || sm == SM_SIGNNEG) {
        sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].wwww, IMM[1].xxxx\n");
        if (sm == SM_SIGNNEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else if (sm == SM_X2 || sm == SM_X2NEG) {
        sb_puts(&c->sb, "MUL "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", ");
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        sb_puts(&c->sb, ", IMM[0].wwww\n");
        if (sm == SM_X2NEG) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, scratch_t); sb_puts(&c->sb, ".xyzw\n");
        }
    } else {
        return -1;
    }
    return (int)scratch_t;
}

static void vs9_emit_src(vs9_ctx_t *c, const vs9_param_t *p, uint32_t const_row_off,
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
        vs9_emit_raw_src(c, p, const_row_off, swiz_override, use_swiz_override);
        if (do_abs) sb_putc(&c->sb, '|');
    }
}

/* Resolve D3D9 destination token to its TGSI TEMP shadow register index */
static int vs9_resolve_dst_temp(vs9_ctx_t *c, uint32_t dtok) {
    uint32_t rt = tok_rtype(dtok);
    uint32_t rn = tok_rnum(dtok);
    if (rt == RT_TEMP && rn < VS9_MAX_TEMPS) return (int)rn;
    if (rt == RT_ADDR)      return c->uses_a0 ? (int)c->a0_temp : -1;
    if (rt == RT_PREDICATE) return c->uses_p0 ? (int)c->p0_temp : -1;
    if (c->is_sm3) {
        if (rt == RT_OUTPUT && rn < VS9_MAX_OUTS && c->info.sm3_outs[rn].declared) {
            return (int)c->sm3_out_temp[rn];
        }
        return -1;
    }
    if (rt == RT_RASTOUT) {
        if (rn == 0u) return (int)c->opos_temp;
        if (rn == 1u) return (int)c->ofog_temp;
        if (rn == 2u) return c->info.writes_pts ? (int)c->opts_temp : -1;
    } else if (rt == RT_ATTROUT) {
        if (rn == 0u) return (int)c->od0_temp;
        if (rn == 1u) return (int)c->od1_temp;
    } else if (rt == RT_TEXCRDOUT && rn < 8u) {
        return (int)c->otex_temp[rn];
    }
    return -1;
}

static const char *vs9_cmp_op(uint32_t cmp_code) {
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

/* Emit VS epilog (D3D->GL position remap, point size clamp/cull, outputs) */
static void vs9_emit_epilog(vs9_ctx_t *c) {
    uint32_t i;
    if (c->uses_rel_in) {
        for (i = 0u; i < VS9_MAX_VREGS; i++) {
            int8_t sl = c->info.vreg_to_in[i];
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->v_arr_base + i);
            if (sl >= 0) {
                sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)sl); sb_puts(&c->sb, "].xyzw\n");
            } else {
                sb_puts(&c->sb, ", IMM[0].xxxy\n");
            }
        }
    }
    if (!c->is_sm3) {
        /* Clip vertex gets pre-remap D3D clip-space oPos */
        sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_clipv_slot);
        sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".xyzw\n");

        /* Remap oPos into scratch_t0: half-pixel xy offset + D3D [0,w] -> GL [-w,w] */
        sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xy, ");
        emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".wwww, CONST[0][0].xyyy, ");
        emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".xyyy\n");
        sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".z, ");
        emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".zzzz, IMM[0].wwww, -");
        emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".wwww\n");
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".w, ");
        emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ".wwww\n");

        if (c->out_pts_slot >= 0) {
            /* Clamp oPts to [CONST[0][0].z, CONST[0][0].w] and cull off-clip if <= 0 */
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->opts_temp); sb_puts(&c->sb, ".xxxx, CONST[0][0].zzzz\n");
            sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, CONST[0][0].wwww\n");
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pts_slot);
            sb_puts(&c->sb, "].x, "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ", -");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".yyyy, ");
            emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw, IMM[0].wwwy\n");
        }
        sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pos_slot);
        sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw\n");

        sb_puts(&c->sb, "MOV_SAT OUT["); sb_putu(&c->sb, (uint32_t)c->out_od0_slot);
        sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->od0_temp); sb_puts(&c->sb, ".xyzw\n");
        sb_puts(&c->sb, "MOV_SAT OUT["); sb_putu(&c->sb, (uint32_t)c->out_od1_slot);
        sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->od1_temp); sb_puts(&c->sb, ".xyzw\n");

        if (c->info.writes_fog) {
            sb_puts(&c->sb, "MOV_SAT OUT["); sb_putu(&c->sb, (uint32_t)c->out_fog_slot);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->ofog_temp); sb_puts(&c->sb, ".xxxx\n");
        } else if (c->info.writes_od1_a) {
            sb_puts(&c->sb, "MOV_SAT OUT["); sb_putu(&c->sb, (uint32_t)c->out_fog_slot);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->od1_temp); sb_puts(&c->sb, ".wwww\n");
        } else {
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_fog_slot);
            sb_puts(&c->sb, "], IMM[0].xxxx\n");
        }
        for (i = 0u; i < 8u; i++) {
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_tex_slot[i]);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->otex_temp[i]); sb_puts(&c->sb, ".xyzw\n");
        }
    } else {
        /* SM 3.0 outputs (o0..o11 dispatched strictly by assigned tgsi_sem!) */
        int pos_o = -1, pts_o = -1;
        for (i = 0u; i < VS9_MAX_OUTS; i++) {
            const vs9_out_decl_t *od = &c->info.sm3_outs[i];
            if (!od->declared) continue;
            if (od->tgsi_sem == 0u) pos_o = (int)i;
            else if (od->tgsi_sem == 1u) pts_o = (int)i;
            else if (c->out_sm3_slot[i] >= 0) {
                int splat_fog = (od->usage == USAGE_FOG && od->uindex == 0u && od->write_mask == 1u) ? 1 : 0;
                sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_sm3_slot[i]);
                sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->sm3_out_temp[i]);
                sb_puts(&c->sb, splat_fog ? ".xxxx\n" : ".xyzw\n");
            }
        }
        /* Desktop GL FFP-PS / ps_2_0 fallback COLOR[0/1] outputs when undeclared in vs_3_0 */
        if (c->out_def_col0_slot >= 0) {
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_def_col0_slot);
            sb_puts(&c->sb, "], IMM[0].yyyy\n");
        }
        if (c->out_def_col1_slot >= 0) {
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_def_col1_slot);
            sb_puts(&c->sb, "], IMM[0].xxxy\n");
        }
        if (pos_o >= 0) {
            uint32_t pt = c->sm3_out_temp[pos_o];
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_clipv_slot);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, pt); sb_puts(&c->sb, ".xyzw\n");
            sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xy, ");
            emit_temp(&c->sb, pt); sb_puts(&c->sb, ".wwww, CONST[0][0].xyyy, ");
            emit_temp(&c->sb, pt); sb_puts(&c->sb, ".xyyy\n");
            sb_puts(&c->sb, "MAD "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".z, ");
            emit_temp(&c->sb, pt); sb_puts(&c->sb, ".zzzz, IMM[0].wwww, -");
            emit_temp(&c->sb, pt); sb_puts(&c->sb, ".wwww\n");
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".w, ");
            emit_temp(&c->sb, pt); sb_puts(&c->sb, ".wwww\n");
            if (pts_o >= 0 && c->out_pts_slot >= 0) {
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->sm3_out_temp[pts_o]); sb_puts(&c->sb, ".xxxx, CONST[0][0].zzzz\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, CONST[0][0].wwww\n");
                sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pts_slot);
                sb_puts(&c->sb, "].x, "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx\n");
                sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".y, ");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
                sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ", -");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".yyyy, ");
                emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw, IMM[0].wwwy\n");
            }
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pos_slot);
            sb_puts(&c->sb, "], "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xyzw\n");
        } else {
            if (pts_o >= 0 && c->out_pts_slot >= 0) {
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->sm3_out_temp[pts_o]); sb_puts(&c->sb, ".xxxx, CONST[0][0].zzzz\n");
                sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, CONST[0][0].wwww\n");
                sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pts_slot);
                sb_puts(&c->sb, "].x, "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx\n");
            }
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_clipv_slot);
            sb_puts(&c->sb, "], IMM[0].xxxy\n");
            sb_puts(&c->sb, "MOV OUT["); sb_putu(&c->sb, (uint32_t)c->out_pos_slot);
            sb_puts(&c->sb, "], IMM[0].xxxy\n");
        }
    }
}

/* Forward declaration for recursive subroutine inlining */
static int vs9_emit_block(vs9_ctx_t *c, uint32_t start_pc, int in_sub, int sub_wrapped);

static int vs9_find_label_idx(const vs9_ctx_t *c, uint32_t lid) {
    uint32_t i;
    for (i = 0u; i < c->num_labels; i++) {
        if ((uint32_t)c->label_id[i] == lid) return (int)i;
    }
    return -1;
}

/* Emit one instruction block (either main body or an inlined subroutine body) */
static int vs9_emit_block(vs9_ctx_t *c, uint32_t start_pc, int in_sub, int sub_wrapped) {
    uint32_t pc = start_pc;
    uint32_t if_depth = 0u;
    uint32_t else_seen = 0u;
    uint32_t base_loop_depth = c->loop_depth;

    while (pc < c->ndw) {
        vs9_inst_t *ins = &c->cur_ins;
        uint32_t op;
        int dst_t = -1, write_t = -1;
        uint32_t wm = 0xFu;
        int sat = 0;

        if (c->sb.overflow) return VS9_ERR_OVERFLOW;
        if (!vs9_decode_inst(c->code, c->ndw, pc, c->major, ins)) return VS9_ERR_BYTECODE;
        op = ins->op;
        pc = ins->next_pc;

        if (op == OP_END || op == OP_LABEL) {
            if (if_depth != 0u || c->loop_depth != base_loop_depth) return VS9_ERR_BYTECODE;
            return VS9_OK;
        }
        if (op == OP_COMMENT || op == OP_NOP || op == OP_DCL ||
            op == OP_DEF || op == OP_DEFI || op == OP_DEFB) {
            continue;
        }
        if (op == OP_RET) {
            if (in_sub) {
                if (if_depth == 0u && c->loop_depth == base_loop_depth) return VS9_OK;
                if (sub_wrapped && c->loop_depth == base_loop_depth) {
                    sb_puts(&c->sb, "BRK\n");
                    continue;
                }
                return VS9_ERR_UNSUPPORTED;
            }
            vs9_emit_epilog(c);
            sb_puts(&c->sb, "RET\n");
            if (if_depth == 0u && c->loop_depth == base_loop_depth) {
                c->main_emitted_ret = 1;
                return VS9_OK;
            }
            continue;
        }

        /* ---- Control Flow & Subroutines ---- */
        if (op == OP_CALL || op == OP_CALLNZ) {
            uint32_t lid = tok_rnum(ins->src[0].tok);
            int lidx = vs9_find_label_idx(c, lid);
            int is_cnz = (op == OP_CALLNZ) ? 1 : 0;
            int wrap;
            int rc;
            if (c->call_depth >= VS9_MAX_CALL_DEPTH) return VS9_ERR_UNSUPPORTED;
            if (lidx < 0) return VS9_ERR_BYTECODE;
            wrap = c->label_has_early_ret[lidx] ? 1 : 0;
            if (is_cnz) {
                int mt = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t0, 0u, 0);
                sb_puts(&c->sb, "IF ");
                vs9_emit_src(c, &ins->src[1], 0u, mt, 0u, 0, 0);
                sb_putc(&c->sb, '\n');
            }
            if (wrap) sb_puts(&c->sb, "BGNLOOP\n");
            c->a0_loaded_in_addr0 = 0;
            c->call_depth++;
            rc = vs9_emit_block(c, c->label_pc[lidx], 1, wrap);
            c->call_depth--;
            c->a0_loaded_in_addr0 = 0;
            if (rc != VS9_OK) return rc;
            if (wrap) sb_puts(&c->sb, "BRK\nENDLOOP\n");
            if (is_cnz) sb_puts(&c->sb, "ENDIF\n");
            continue;
        }
        if (op == OP_IF) {
            int mt = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            if (if_depth >= 32u) return VS9_ERR_UNSUPPORTED;
            sb_puts(&c->sb, "IF ");
            vs9_emit_src(c, &ins->src[0], 0u, mt, 0u, 0, 0);
            sb_putc(&c->sb, '\n');
            c->a0_loaded_in_addr0 = 0;
            else_seen &= ~(1u << if_depth);
            if_depth++;
            continue;
        }
        if (op == OP_IFC) {
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            if (if_depth >= 32u) return VS9_ERR_UNSUPPORTED;
            sb_puts(&c->sb, vs9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\n");
            c->a0_loaded_in_addr0 = 0;
            else_seen &= ~(1u << if_depth);
            if_depth++;
            continue;
        }
        if (op == OP_ELSE) {
            if (if_depth == 0u || (else_seen & (1u << (if_depth - 1u)))) return VS9_ERR_BYTECODE;
            else_seen |= (1u << (if_depth - 1u));
            sb_puts(&c->sb, "ELSE\n");
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_ENDIF) {
            if (if_depth == 0u) return VS9_ERR_BYTECODE;
            if_depth--;
            sb_puts(&c->sb, "ENDIF\n");
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_REP) {
            uint32_t d = c->loop_depth;
            if (d >= VS9_MAX_LOOP_DEPTH) return VS9_ERR_UNSUPPORTED;
            c->loop_is_loop[d] = 0u;
            c->loop_depth++;
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            vs9_emit_raw_src(c, &ins->src[0], 0u, 0x00u, 1); /* .xxxx */
            sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "BGNLOOP\n");
            sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_ENDREP) {
            uint32_t d;
            if (c->loop_depth <= base_loop_depth || c->loop_is_loop[c->loop_depth - 1u] != 0u) {
                return VS9_ERR_BYTECODE;
            }
            d = --c->loop_depth;
            sb_puts(&c->sb, "SUB "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].yyyy\n");
            sb_puts(&c->sb, "ENDLOOP\n");
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_LOOP) {
            uint32_t d = c->loop_depth;
            if (d >= VS9_MAX_LOOP_DEPTH) return VS9_ERR_UNSUPPORTED;
            c->loop_is_loop[d] = 1u;
            c->active_al_depth = (int32_t)d;
            c->loop_depth++;
            /* i#.x = count, i#.y = start aL, i#.z = step */
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".x, ");
            vs9_emit_raw_src(c, &ins->src[1], 0u, 0x00u, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_al_temp[d]); sb_puts(&c->sb, ".x, ");
            vs9_emit_raw_src(c, &ins->src[1], 0u, 0x55u, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->loop_step_temp[d]); sb_puts(&c->sb, ".x, ");
            vs9_emit_raw_src(c, &ins->src[1], 0u, 0xAAu, 1); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "BGNLOOP\n");
            sb_puts(&c->sb, "SLE "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->loop_cnt_temp[d]); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t0); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_ENDLOOP) {
            uint32_t d;
            int32_t k;
            if (c->loop_depth <= base_loop_depth || c->loop_is_loop[c->loop_depth - 1u] != 1u) {
                return VS9_ERR_BYTECODE;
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
            c->a0_loaded_in_addr0 = 0;
            continue;
        }
        if (op == OP_BREAK) {
            if (c->loop_depth == 0u) return VS9_ERR_BYTECODE;
            sb_puts(&c->sb, "BRK\n");
            continue;
        }
        if (op == OP_BREAKC) {
            int m0, m1;
            if (c->loop_depth == 0u) return VS9_ERR_BYTECODE;
            m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, vs9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "IF "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx\nBRK\nENDIF\n");
            continue;
        }
        if (op == OP_BREAKP) {
            int m0;
            if (c->loop_depth == 0u) return VS9_ERR_BYTECODE;
            m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "IF ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, "\nBRK\nENDIF\n");
            continue;
        }

        /* ---- Destination-Producing Instructions ---- */
        dst_t = vs9_resolve_dst_temp(c, ins->dst.tok);
        if (dst_t < 0) continue;
        wm  = tok_wmask(ins->dst.tok);
        if (wm == 0u) continue;
        sat = (ins->dst.tok & DM_SATURATE) ? 1 : 0;

        /* If predicated, compute result into pred_val_temp then blend into dst_t via CMP */
        write_t = ins->predicated ? (int)c->pred_val_temp : dst_t;

        if (op == OP_MOVA) {
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "ROUND "); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            c->a0_loaded_in_addr0 = 0;
        } else if (op == OP_SETP) {
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, vs9_cmp_op(ins->op_ctrl)); sb_putc(&c->sb, ' ');
            emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_MOV || op == OP_FRC || op == OP_ABS || op == OP_SGN) {
            const char *mn = (op == OP_MOV) ? "MOV" :
                             (op == OP_FRC) ? "FRC" :
                             (op == OP_ABS) ? "ABS" : "SSG";
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_RCP || op == OP_RSQ || op == OP_EXP || op == OP_EXPP ||
                   op == OP_LOG || op == OP_LOGP) {
            /* Scalar-replicated transcendentals clamped to [-1e38, +1e38] to prevent GLSL 0*Inf=NaN! */
            const char *mn = (op == OP_RCP) ? "RCP" :
                             (op == OP_RSQ) ? "RSQ" :
                             (op == OP_EXP || op == OP_EXPP) ? "EX2" : "LG2";
            int need_abs = (op == OP_RSQ || op == OP_LOG || op == OP_LOGP) ? 1 : 0;
            int need_clamp = (op == OP_RCP || op == OP_RSQ || op == OP_LOG || op == OP_LOGP) ? 1 : 0;
            uint32_t c0  = tok_swiz_c(ins->src[0].tok, 0u);
            uint32_t rep = c0 | (c0 << 2) | (c0 << 4) | (c0 << 6);
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, rep, 1);
            if (need_clamp) {
                sb_puts(&c->sb, mn); sb_putc(&c->sb, ' '); emit_temp(&c->sb, c->scratch_t2);
                sb_puts(&c->sb, ".x, "); vs9_emit_src(c, &ins->src[0], 0u, m0, rep, 1, need_abs); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
                emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[3].xxxx\n");
                sb_puts(&c->sb, "MIN"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[2].wwww\n");
            } else {
                sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, rep, 1, need_abs); sb_putc(&c->sb, '\n');
            }
        } else if (op == OP_POW) {
            /* D3D9: pow(x, 0) == 1.0 even when x == 0 (GLSL pow(0,0) is undefined/NaN!) */
            uint32_t c0 = tok_swiz_c(ins->src[0].tok, 0u), c1 = tok_swiz_c(ins->src[1].tok, 0u);
            uint32_t r0 = c0 | (c0 << 2) | (c0 << 4) | (c0 << 6);
            uint32_t r1 = c1 | (c1 << 2) | (c1 << 4) | (c1 << 6);
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, r0, 1);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, r1, 1);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            vs9_emit_src(c, &ins->src[1], 0u, m1, r1, 1, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "POW "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, r0, 1, 1); sb_puts(&c->sb, ", ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx\n");
            sb_puts(&c->sb, "CMP"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", -|"); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx|, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[0].yyyy\n");
        } else if (op == OP_NRM) {
            /* Safe NRM: zero vector returns 0 (avoids 0*Inf = NaN!) */
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "DP3 "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xyzw\n");
            sb_puts(&c->sb, "SGT "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xxxx, IMM[1].yyyy\n");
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
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, r0, 1);
            sb_puts(&c->sb, "SCS "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, r0, 1, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw\n");
        } else if (op == OP_LIT) {
            /* Exact D3D9 LIT lowering (strict s.x > 0, s.y >= 0, clamp(s.w,-128,128), zero NaNs!) */
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xw, IMM[0].yyyy\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".xxxx, IMM[0].xxxx\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".wwww, IMM[2].zzzz\n");
            sb_puts(&c->sb, "MIN "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".x, ");
            emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xxxx, IMM[2].yyyy\n");
            sb_puts(&c->sb, "MAX "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".y, ");
            emit_temp(&c->sb, c->scratch_t1); sb_puts(&c->sb, ".yyyy, IMM[1].yyyy\n");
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
            /* VirGL 1.1.0 DST requires full .xyzw destination; route through scratch_t2 if partial mask */
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            uint32_t tmp_d = (wm == 0xFu && !sat) ? (uint32_t)write_t : c->scratch_t2;
            sb_puts(&c->sb, "DST "); emit_temp(&c->sb, tmp_d);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0);
            sb_putc(&c->sb, '\n');
            if (tmp_d != (uint32_t)write_t) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, tmp_d); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (op == OP_CRS) {
            /* VirGL 1.1.0 XPD requires .xyz destination! */
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, "XPD "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyz, ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw\n");
        } else if (op == OP_ADD || op == OP_SUB || op == OP_MUL || op == OP_DP3 ||
                   op == OP_DP4 || op == OP_MIN || op == OP_MAX || op == OP_SLT || op == OP_SGE) {
            const char *mn = (op == OP_ADD) ? "ADD" : (op == OP_SUB) ? "SUB" :
                             (op == OP_MUL) ? "MUL" : (op == OP_DP3) ? "DP3" :
                             (op == OP_DP4) ? "DP4" : (op == OP_MIN) ? "MIN" :
                             (op == OP_MAX) ? "MAX" : (op == OP_SLT) ? "SLT" : "SGE";
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
        } else if (op == OP_MAD || op == OP_LRP) {
            const char *mn = (op == OP_MAD) ? "MAD" : "LRP";
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            int m1 = vs9_prep_src(c, &ins->src[1], 0u, c->scratch_t1, 0u, 0);
            int m2 = vs9_prep_src(c, &ins->src[2], 0u, c->scratch_t2, 0u, 0);
            sb_puts(&c->sb, mn); if (sat) sb_puts(&c->sb, "_SAT");
            sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[1], 0u, m1, 0u, 0, 0);
            sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[2], 0u, m2, 0u, 0, 0); sb_putc(&c->sb, '\n');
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
            m0        = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0); sb_putc(&c->sb, '\n');
            for (r = 0u; r < nrows; r++) {
                uint32_t bit = 1u << r;
                int m1;
                if (!(wm & bit)) continue;
                m1 = vs9_prep_src(c, &ins->src[1], r, c->scratch_t1, 0u, 0);
                sb_puts(&c->sb, dp); if (sat && !stage_dst) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, mat_dst); sb_put_wmask(&c->sb, bit);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_puts(&c->sb, ".xyzw, ");
                vs9_emit_src(c, &ins->src[1], r, m1, 0u, 0, 0); sb_putc(&c->sb, '\n');
            }
            if (stage_dst) {
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t3); sb_puts(&c->sb, ".xyzw\n");
            }
        } else if (op == OP_TEXLDL) {
            /* SM 3.0 Vertex Texture Fetch: TXL dst.wm, coord, SAMP[s], <2D|CUBE|3D> (+ sampler swizzle!) */
            uint32_t sidx = tok_rnum(ins->src[1].tok);
            uint32_t ssw  = (ins->src[1].tok >> 16) & 0xFFu;
            const char *tgt = "2D";
            int m0 = vs9_prep_src(c, &ins->src[0], 0u, c->scratch_t0, 0u, 0);
            if (sidx >= VS9_MAX_SAMPS) return VS9_ERR_BYTECODE;
            if (c->vtf_targets[sidx] == 1u) tgt = "CUBE";
            else if (c->vtf_targets[sidx] == 2u) tgt = "3D";
            if (ssw != 0xE4u) {
                sb_puts(&c->sb, "TXL "); emit_temp(&c->sb, c->scratch_t2);
                sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
                sb_puts(&c->sb, ", SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], ");
                sb_puts(&c->sb, tgt); sb_putc(&c->sb, '\n');
                sb_puts(&c->sb, "MOV"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); emit_temp(&c->sb, c->scratch_t2); sb_put_swiz(&c->sb, ssw); sb_putc(&c->sb, '\n');
            } else {
                sb_puts(&c->sb, "TXL"); if (sat) sb_puts(&c->sb, "_SAT");
                sb_putc(&c->sb, ' '); emit_temp(&c->sb, (uint32_t)write_t); sb_put_wmask(&c->sb, wm);
                sb_puts(&c->sb, ", "); vs9_emit_src(c, &ins->src[0], 0u, m0, 0u, 0, 0);
                sb_puts(&c->sb, ", SAMP["); sb_putu(&c->sb, sidx); sb_puts(&c->sb, "], ");
                sb_puts(&c->sb, tgt); sb_putc(&c->sb, '\n');
            }
        }

        /* Predicated writeback: CMP dst.wm, -pred, new_val, old_dst */
        if (ins->predicated) {
            int mp = vs9_prep_src(c, &ins->pred, 0u, c->pred_msk_temp, 0u, 0);
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ", ");
            vs9_emit_src(c, &ins->pred, 0u, mp, 0u, 0, 0); sb_putc(&c->sb, '\n');
            sb_puts(&c->sb, "CMP "); emit_temp(&c->sb, (uint32_t)dst_t); sb_put_wmask(&c->sb, wm);
            sb_puts(&c->sb, ", -"); emit_temp(&c->sb, c->pred_msk_temp); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, c->pred_val_temp); sb_puts(&c->sb, ".xyzw, ");
            emit_temp(&c->sb, (uint32_t)dst_t); sb_puts(&c->sb, ".xyzw\n");
            if (tok_rtype(ins->dst.tok) == RT_ADDR) c->a0_loaded_in_addr0 = 0;
        }
    }
    if (if_depth != 0u || c->loop_depth != base_loop_depth) return VS9_ERR_BYTECODE;
    return VS9_OK;
}

int viogpu_vs9_compile(const uint32_t *code, uint32_t code_dwords,
                       const vs9_compile_opts_t *opts,
                       char *out_tgsi, uint32_t out_cap,
                       vs9_info_t *info,
                       void *scratch, uint32_t scratch_bytes) {
    vs9_ctx_t *c;
    int allow_sm3 = opts ? (int)opts->allow_sm3 : 0;
    int rc;
    uint32_t i, next_t, out_idx;

    if (!code || !out_tgsi || out_cap < 128u || !scratch || scratch_bytes < sizeof(vs9_ctx_t)) {
        return VS9_ERR_INVALID;
    }
    c = (vs9_ctx_t *)scratch;
    rc = vs9_prescan_internal(code, code_dwords, allow_sm3, c, NULL);
    if (rc != VS9_OK) return rc;

    for (i = 0u; i < VS9_MAX_SAMPS; i++) {
        if (opts && opts->has_vtf_targets) c->vtf_targets[i] = opts->vtf_targets[i];
        else if (c->vtf_targets[i] == 3u)  c->vtf_targets[i] = (opts ? opts->vtf_targets[i] : 0u);
        if (c->vtf_targets[i] > 2u) c->vtf_targets[i] = 0u;
    }

    /* Always register inline DEF/DEFI/DEFB immediates FIRST so DEFI/DEFB can never spill! */
    if (c->info.has_def_f) {
        for (i = 0u; i < VS9_MAX_CONSTF; i++) {
            if (c->def_f_mask[i >> 5] & (1u << (i & 31u))) {
                int idx = vs9_add_imm(c, c->def_f_bits[i][0], c->def_f_bits[i][1],
                                      c->def_f_bits[i][2], c->def_f_bits[i][3]);
                if (idx >= 0) c->def_f_imm[i] = (int16_t)idx;
                else if (i + 1u > c->info.max_constf_used) c->info.max_constf_used = (uint16_t)(i + 1u);
            }
        }
    }
    if (c->info.has_def_i) {
        for (i = 0u; i < VS9_MAX_CONSTI; i++) {
            if (c->def_i_mask & (1u << i)) {
                int idx = vs9_add_imm(c, f2u32((float)c->def_i_vals[i][0]),
                                      f2u32((float)c->def_i_vals[i][1]),
                                      f2u32((float)c->def_i_vals[i][2]),
                                      f2u32((float)c->def_i_vals[i][3]));
                if (idx >= 0) c->def_i_imm[i] = (int16_t)idx;
                else c->info.uses_int_consts = 1u;
            }
        }
    }
    if (c->info.has_def_b) {
        for (i = 0u; i < VS9_MAX_CONSTB; i++) {
            if (c->def_b_mask & (1u << i)) {
                uint32_t bv = c->def_b_vals[i] ? 0x3F800000u : 0x00000000u;
                int idx = vs9_add_imm(c, bv, bv, bv, bv);
                if (idx >= 0) c->def_b_imm[i] = (int16_t)idx;
                else c->info.uses_bool_consts = 1u;
            }
        }
    }
    /* Register bounds-clamp immediates {-(float)rn, (float)(255-rn), 0, 0} for relative c[a0/aL+rn] */
    if (c->info.uses_addr) {
        for (i = 1u; i < VS9_MAX_CONSTF; i++) {
            if (c->rel_off_mask[i >> 5] & (1u << (i & 31u))) {
                int idx = vs9_add_imm(c, f2u32(-(float)i), f2u32((float)(255u - i)), 0u, 0u);
                if (idx >= 0) c->rel_off_imm[i] = (int16_t)idx;
            }
        }
    }
    if (c->uses_rel_in) {
        for (i = 1u; i < VS9_MAX_VREGS; i++) {
            if (c->rel_in_off_mask & (1u << i)) {
                int idx = vs9_add_imm(c, f2u32((float)i), 0u, 0u, 0u);
                if (idx >= 0) c->rel_in_off_imm[i] = (int16_t)idx;
            }
        }
    }

    /* Recompute CONST[0] layout in case any DEFI/DEFB spilled */
    {
        uint32_t n0 = 1u;
        if (c->info.uses_int_consts) n0 += 16u;
        c->info.bool_const_base = (uint8_t)n0;
        if (c->info.uses_bool_consts) n0 += 4u;
        c->info.const0_vec4_count = (uint8_t)n0;
    }

    /* Allocate TEMP register indices */
    next_t = c->max_user_temp;
    c->a0_temp  = c->uses_a0 ? next_t++ : 0u;
    c->p0_temp  = c->uses_p0 ? next_t++ : 0u;
    c->rel_temp = c->info.uses_addr ? next_t++ : 0u;
    if (c->uses_rel_in) {
        for (i = 0u; i < VS9_MAX_VREGS; i++) {
            int8_t sl = c->info.vreg_to_in[i];
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->v_arr_base + i);
            if (sl >= 0) {
                sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)sl); sb_puts(&c->sb, "].xyzw\n");
            } else {
                sb_puts(&c->sb, ", IMM[0].xxxy\n");
            }
        }
    }
    if (!c->is_sm3) {
        c->opos_temp = next_t++;
        c->od0_temp  = next_t++;
        c->od1_temp  = next_t++;
        c->ofog_temp = next_t++;
        c->opts_temp = c->info.writes_pts ? next_t++ : 0u;
        for (i = 0u; i < 8u; i++) c->otex_temp[i] = next_t++;
    } else {
        for (i = 0u; i < VS9_MAX_OUTS; i++) {
            c->sm3_out_temp[i] = c->info.sm3_outs[i].declared ? next_t++ : 0u;
        }
    }
    if (c->uses_loop) {
        for (i = 0u; i < VS9_MAX_LOOP_DEPTH; i++) {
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

    /* Initialize output slots */
    c->out_pos_slot      = -1;
    c->out_od0_slot      = -1;
    c->out_od1_slot      = -1;
    c->out_fog_slot      = -1;
    c->out_pts_slot      = -1;
    c->out_clipv_slot    = -1;
    c->out_def_col0_slot = -1;
    c->out_def_col1_slot = -1;
    for (i = 0u; i < 8u; i++) c->out_tex_slot[i] = -1;
    for (i = 0u; i < VS9_MAX_OUTS; i++) c->out_sm3_slot[i] = -1;

    c->sb.buf      = out_tgsi;
    c->sb.cap      = out_cap;
    c->sb.len      = 0u;
    c->sb.overflow = 0;
    c->active_al_depth = -1;

    /* ---- Emit TGSI VERT Header & Declarations ---- */
    sb_puts(&c->sb, "VERT\n");

    /* Individual DCL IN[k] (NEVER range-declared per VirGL 1.1.0 Pitfall #3!) */
    for (i = 0u; i < c->info.num_dcls; i++) {
        sb_puts(&c->sb, "DCL IN["); sb_putu(&c->sb, i); sb_puts(&c->sb, "]\n");
    }

    /* Outputs (OUT[0] MUST be POSITION!) */
    out_idx = 0u;
    c->out_pos_slot = (int8_t)out_idx++;
    sb_puts(&c->sb, "DCL OUT[0], POSITION\n");

    if (c->uses_rel_in) {
        for (i = 0u; i < VS9_MAX_VREGS; i++) {
            int8_t sl = c->info.vreg_to_in[i];
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->v_arr_base + i);
            if (sl >= 0) {
                sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)sl); sb_puts(&c->sb, "].xyzw\n");
            } else {
                sb_puts(&c->sb, ", IMM[0].xxxy\n");
            }
        }
    }
    if (!c->is_sm3) {
        c->out_od0_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT[1], COLOR[0]\n");
        c->out_od1_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT[2], COLOR[1]\n");
        c->out_fog_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT[3], GENERIC[0]\n");
        for (i = 0u; i < 8u; i++) {
            c->out_tex_slot[i] = (int8_t)out_idx++;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_tex_slot[i]);
            sb_puts(&c->sb, "], GENERIC["); sb_putu(&c->sb, 1u + i); sb_puts(&c->sb, "]\n");
        }
        if (c->info.writes_pts) {
            c->out_pts_slot = (int8_t)out_idx++;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_pts_slot);
            sb_puts(&c->sb, "], PSIZE\n");
        }
        c->out_clipv_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_clipv_slot);
        sb_puts(&c->sb, "], CLIPVERTEX\n");
    } else {
        /* Deterministic SM 3.0 semantic slot assignment:
         *  - POSITION[0]     -> OUT[0], POSITION
         *  - PSIZE           -> PSIZE
         *  - COLOR[0..1]     -> COLOR[0..1] (unclamped in GL Core + FFP PS compatible!)
         *  - FOG[0]          -> GENERIC[0]  (FFP PS fog compatible!)
         *  - TEXCOORD[0..7]  -> GENERIC[1..8] (FFP PS + hardware point sprites compatible!)
         *  - All other semantics (POSITION[1+], TEXCOORD[8..15], NORMAL, TANGENT, etc.)
         *                    -> GENERIC[9..31] (dynamic SM 3.0 linker matches exact slot!) */
        uint32_t used_gen_mask = 0u;
        uint8_t  used_col_mask = 0u;
        uint8_t  used_pos0     = 0u;
        uint32_t extra_gen = 9u;
        /* Pass 1: reserve fixed slots for POSITION[0], PSIZE, COLOR[0..1], FOG[0], TEXCOORD[0..7] */
        for (i = 0u; i < VS9_MAX_OUTS; i++) {
            vs9_out_decl_t *od = &c->info.sm3_outs[i];
            if (!od->declared) continue;
            if (od->usage == USAGE_POSITION && od->uindex == 0u && !used_pos0) {
                used_pos0          = 1u;
                c->out_sm3_slot[i] = c->out_pos_slot;
                od->tgsi_sem = 0u; od->tgsi_idx = 0u;
            } else if (od->usage == USAGE_PSIZE && c->out_pts_slot < 0) {
                c->out_pts_slot    = (int8_t)out_idx++;
                c->out_sm3_slot[i] = c->out_pts_slot;
                od->tgsi_sem = 1u; od->tgsi_idx = 0u;
                sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_pts_slot);
                sb_puts(&c->sb, "], PSIZE\n");
            } else if (od->usage == USAGE_COLOR && od->uindex < 2u &&
                       !(used_col_mask & (1u << od->uindex))) {
                used_col_mask     |= (uint8_t)(1u << od->uindex);
                c->out_sm3_slot[i] = (int8_t)out_idx++;
                od->tgsi_sem = (uint8_t)(2u + od->uindex); od->tgsi_idx = od->uindex;
                sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_sm3_slot[i]);
                sb_puts(&c->sb, "], COLOR["); sb_putu(&c->sb, od->uindex); sb_puts(&c->sb, "]\n");
            } else if (od->usage == USAGE_FOG && od->uindex == 0u && !(used_gen_mask & 1u)) {
                used_gen_mask     |= 1u;
                c->out_sm3_slot[i] = (int8_t)out_idx++;
                od->tgsi_sem = 4u; od->tgsi_idx = 0u;
                sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_sm3_slot[i]);
                sb_puts(&c->sb, "], GENERIC[0]\n");
            } else if (od->usage == USAGE_TEXCOORD && od->uindex < 8u &&
                       !(used_gen_mask & (1u << (1u + od->uindex)))) {
                uint32_t gi = 1u + (uint32_t)od->uindex;
                used_gen_mask     |= (1u << gi);
                c->out_sm3_slot[i] = (int8_t)out_idx++;
                od->tgsi_sem = 4u; od->tgsi_idx = (uint8_t)gi;
                sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_sm3_slot[i]);
                sb_puts(&c->sb, "], GENERIC["); sb_putu(&c->sb, gi); sb_puts(&c->sb, "]\n");
            }
        }
        /* Pass 2: assign remaining SM 3.0 outputs to free GENERIC[9..31] (fallback 0..8) */
        for (i = 0u; i < VS9_MAX_OUTS; i++) {
            vs9_out_decl_t *od = &c->info.sm3_outs[i];
            uint32_t gi;
            if (!od->declared || c->out_sm3_slot[i] >= 0) continue;
            while (extra_gen < 32u && (used_gen_mask & (1u << extra_gen))) extra_gen++;
            if (extra_gen < 32u) {
                gi = extra_gen++;
            } else {
                gi = 0u;
                while (gi < 32u && (used_gen_mask & (1u << gi))) gi++;
                if (gi >= 32u) return VS9_ERR_UNSUPPORTED;
            }
            used_gen_mask     |= (1u << gi);
            c->out_sm3_slot[i] = (int8_t)out_idx++;
            od->tgsi_sem = 4u; od->tgsi_idx = (uint8_t)gi;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_sm3_slot[i]);
            sb_puts(&c->sb, "], GENERIC["); sb_putu(&c->sb, gi); sb_puts(&c->sb, "]\n");
        }
        /* Desktop GL compatibility: emit default COLOR[0/1] when undeclared so FFP PS / ps_2_0
         * never read undefined GLSL inputs (sm3_outs[] stays untouched so ps_3_0 sees unmatched!). */
        if (!(used_col_mask & 1u)) {
            c->out_def_col0_slot = (int8_t)out_idx++;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_def_col0_slot);
            sb_puts(&c->sb, "], COLOR[0]\n");
        }
        if (!(used_col_mask & 2u)) {
            c->out_def_col1_slot = (int8_t)out_idx++;
            sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_def_col1_slot);
            sb_puts(&c->sb, "], COLOR[1]\n");
        }
        c->out_clipv_slot = (int8_t)out_idx++;
        sb_puts(&c->sb, "DCL OUT["); sb_putu(&c->sb, (uint32_t)c->out_clipv_slot);
        sb_puts(&c->sb, "], CLIPVERTEX\n");
    }

    /* Vertex Texture Fetch samplers (individual DCL SAMP[k]!) */
    if (c->uses_vtf) {
        for (i = 0u; i < VS9_MAX_SAMPS; i++) {
            if (c->info.vtf_samp_mask & (1u << i)) {
                sb_puts(&c->sb, "DCL SAMP["); sb_putu(&c->sb, i); sb_puts(&c->sb, "]\n");
            }
        }
    }

    /* Constant buffers */
    if (c->info.const0_vec4_count == 1u) {
        sb_puts(&c->sb, "DCL CONST[0][0]\n");
    } else {
        sb_puts(&c->sb, "DCL CONST[0][0..");
        sb_putu(&c->sb, (uint32_t)c->info.const0_vec4_count - 1u);
        sb_puts(&c->sb, "]\n");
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

    /* Temporaries & Address register */
    sb_puts(&c->sb, "DCL TEMP[0.."); sb_putu(&c->sb, c->total_temps - 1u); sb_puts(&c->sb, "]\n");
    if (c->uses_rel_in) {
        sb_puts(&c->sb, "DCL TEMP["); sb_putu(&c->sb, c->v_arr_base);
        sb_puts(&c->sb, ".."); sb_putu(&c->sb, c->v_arr_base + VS9_MAX_VREGS - 1u);
        sb_puts(&c->sb, "], ARRAY(1)\n");
    }
    if (c->info.uses_addr) sb_puts(&c->sb, "DCL ADDR[0]\n");

    /* Immediates (bit-exact 0xXXXXXXXX IEEE-754) */
    for (i = 0u; i < c->num_imms; i++) {
        sb_puts(&c->sb, "IMM["); sb_putu(&c->sb, i); sb_puts(&c->sb, "] FLT32 { ");
        sb_puthex32(&c->sb, c->imms[i][0]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][1]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][2]); sb_puts(&c->sb, ", ");
        sb_puthex32(&c->sb, c->imms[i][3]); sb_puts(&c->sb, " }\n");
    }

    /* ---- Prologue: deterministic initialization of used temps & default outputs ---- */
    for (i = 0u; i < c->max_user_temp; i++) {
        if (c->user_temp_used[i]) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, i); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        }
    }
    if (c->uses_a0) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->a0_temp); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        sb_puts(&c->sb, "ARL ADDR[0].x, IMM[0].xxxx\n");
        c->a0_loaded_in_addr0 = 1;
    }
    if (c->uses_p0) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->p0_temp); sb_puts(&c->sb, ", IMM[0].xxxx\n");
    }
    if (c->uses_rel_in) {
        for (i = 0u; i < VS9_MAX_VREGS; i++) {
            int8_t sl = c->info.vreg_to_in[i];
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->v_arr_base + i);
            if (sl >= 0) {
                sb_puts(&c->sb, ", IN["); sb_putu(&c->sb, (uint32_t)sl); sb_puts(&c->sb, "].xyzw\n");
            } else {
                sb_puts(&c->sb, ", IMM[0].xxxy\n");
            }
        }
    }
    if (!c->is_sm3) {
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->opos_temp); sb_puts(&c->sb, ", IMM[0].xxxy\n");
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->od0_temp);  sb_puts(&c->sb, ", IMM[0].yyyy\n");
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->od1_temp);  sb_puts(&c->sb, ", IMM[0].xxxy\n");
        sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->ofog_temp); sb_puts(&c->sb, ", IMM[0].xxxx\n");
        if (c->info.writes_pts) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->opts_temp); sb_puts(&c->sb, ", IMM[0].yyyy\n");
        }
        for (i = 0u; i < 8u; i++) {
            sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->otex_temp[i]); sb_puts(&c->sb, ", IMM[0].xxxy\n");
        }
    } else {
        for (i = 0u; i < VS9_MAX_OUTS; i++) {
            if (c->info.sm3_outs[i].declared) {
                sb_puts(&c->sb, "MOV "); emit_temp(&c->sb, c->sm3_out_temp[i]);
                sb_puts(&c->sb, (c->info.sm3_outs[i].usage == USAGE_PSIZE) ? ", IMM[0].yyyy\n" : ", IMM[0].xxxy\n");
            }
        }
    }

    /* ---- Emit Main Instruction Stream ---- */
    rc = vs9_emit_block(c, 1u, 0, 0);
    if (rc != VS9_OK) return rc;

    /* ---- Epilog & END (suppress duplicate epilog if main ended with top-level RET) ---- */
    if (!c->main_emitted_ret) vs9_emit_epilog(c);
    sb_puts(&c->sb, "END\n");
    if (c->sb.overflow) return VS9_ERR_OVERFLOW;
    c->sb.buf[c->sb.len] = '\0';

    c->info.out_len = c->sb.len;
    if (info) vs9_copy(info, &c->info, (uint32_t)sizeof(c->info));
    return VS9_OK;
}
