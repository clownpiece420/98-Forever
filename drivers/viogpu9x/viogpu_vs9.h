/*
 * viogpu_vs9.h - DirectX 9.0c Vertex Shader (vs_2_0 / vs_2_x / vs_3_0) ->
 *                Gallium TGSI VERT Compiler
 *
 * Standalone, zero-CRT, Win98 SE stack-safe (< 2000 B/frame) module.
 * Shared header only requires <stdint.h> so it compiles identically under
 * both i686-w64-mingw32-gcc (viogpudd.dll) and native Linux gcc unit tests.
 */
#ifndef VIOGPU_VS9_H
#define VIOGPU_VS9_H

#include <stddef.h>
#include <stdint.h>

#define VS9_MAX_ELEMS       16u
#define VS9_MAX_VREGS       16u
#define VS9_MAX_CONSTF      256u
#define VS9_MAX_CONSTI      16u
#define VS9_MAX_CONSTB      16u
#define VS9_MAX_TEMPS       32u
#define VS9_MAX_OUTS        12u
#define VS9_MAX_LABELS      64u
#define VS9_MAX_DEFS        256u
#define VS9_MAX_SAMPS       4u

/* Return codes */
#define VS9_OK               0
#define VS9_ERR_INVALID     (-1)
#define VS9_ERR_BYTECODE    (-2)
#define VS9_ERR_OVERFLOW    (-3)
#define VS9_ERR_UNSUPPORTED (-4)

/* Caller-allocated scratch workspace size (keeps Win98 stack frames tiny!) */
#define VS9_SCRATCH_BYTES   32768u

/* Inline DEF / DEFI / DEFB tables extracted from bytecode (heap/pool stored) */
typedef struct vs9_def_consts_t {
    uint32_t f_mask[8];                     /* bit r (0..255) set if DEF wrote c[r] */
    float    f_vals[VS9_MAX_CONSTF][4];
    uint16_t i_mask;                        /* bit r (0..15) set if DEFI wrote i[r] */
    int32_t  i_vals[VS9_MAX_CONSTI][4];
    uint16_t b_mask;                        /* bit r (0..15) set if DEFB wrote b[r] */
    uint32_t b_vals[VS9_MAX_CONSTB];
} vs9_def_consts_t;

/* SM 3.0 output semantic declaration (o0..o11) */
typedef struct vs9_out_decl_t {
    uint8_t declared;
    uint8_t usage;      /* D3DDECLUSAGE_* */
    uint8_t uindex;     /* 0..15 */
    uint8_t write_mask; /* bits 0..3 */
    uint8_t tgsi_sem;   /* 0=POSITION, 1=PSIZE, 2=COLOR0, 3=COLOR1, 4=GENERIC */
    uint8_t tgsi_idx;   /* GENERIC[tgsi_idx] or COLOR[tgsi_idx] */
} vs9_out_decl_t;

typedef struct vs9_info_t {
    uint32_t       version;           /* 0xFFFE0200, 0xFFFE0201, 0xFFFE0300 */
    uint32_t       out_len;           /* emitted TGSI byte length excluding NUL */
    uint32_t       num_dcls;          /* number of input v# declarations (0..16) */
    uint8_t        dcl_vreg[VS9_MAX_ELEMS];
    uint8_t        dcl_usage[VS9_MAX_ELEMS];
    uint8_t        dcl_uindex[VS9_MAX_ELEMS];
    int8_t         vreg_to_in[VS9_MAX_VREGS]; /* -1 if undeclared, else 0..num_dcls-1 */
    uint16_t       max_constf_used;   /* 0..256 (256 if relative c[a0/aL+k] used) */
    uint8_t        uses_addr;         /* 1 if a0 or aL relative indexing used */
    uint8_t        uses_int_consts;   /* 1 if i0..i15 referenced (CONST[0][1..16]) */
    uint8_t        uses_bool_consts;  /* 1 if b0..b15 referenced (CONST[0][b_base..b_base+3]) */
    uint8_t        bool_const_base;   /* slot in CONST[0] where packed b0..b15 start (1 or 17) */
    uint8_t        const0_vec4_count; /* total vec4s needed in CONST[0]: 1, 5, 17, or 21 */
    uint8_t        has_def_f;         /* 1 if any D3DSIO_DEF present */
    uint8_t        has_def_i;         /* 1 if any D3DSIO_DEFI present */
    uint8_t        has_def_b;         /* 1 if any D3DSIO_DEFB present */
    uint8_t        tex_out_mask;      /* SM 2.0: bits 0..7 for oT0..oT7 written */
    uint8_t        writes_od0;        /* 1 if oD0 / POSITION COLOR0 written */
    uint8_t        writes_od1;        /* 1 if oD1 written */
    uint8_t        writes_od1_a;      /* 1 if oD1.w written */
    uint8_t        writes_fog;        /* 1 if oFog written */
    uint8_t        writes_pts;        /* 1 if oPts / PSIZE written */
    uint8_t        vtf_samp_mask;     /* SM 3.0: bits 0..3 for vertex samplers 0..3 */
    uint8_t        vtf_tex_types[VS9_MAX_SAMPS]; /* 0=2D, 1=CUBE, 2=3D declared target */
    uint8_t        is_sm3;            /* 1 if vs_3_0 */
    vs9_out_decl_t sm3_outs[VS9_MAX_OUTS]; /* SM 3.0 o0..o11 semantic declarations */
} vs9_info_t;

typedef struct vs9_compile_opts_t {
    uint8_t allow_sm3;           /* 0 in Stage 2 (reject vs_3_0), 1 in Stage 3 */
    uint8_t has_vtf_targets;     /* 1 = force runtime vtf_targets[] (match bound VirGL sview target!) */
    uint8_t vtf_targets[VS9_MAX_SAMPS]; /* 0=2D, 1=CUBE, 2=3D (SM 3.0 VTF) */
} vs9_compile_opts_t;

/*
 * Fast structural prescan & validation of vs_2_0 / vs_2_x (/ vs_3_0) bytecode.
 * Populates info (input dcls, output semantics, constant usage) and optionally
 * out_defs (DEF/DEFI/DEFB tables).
 * Returns VS9_OK (0) on valid bytecode, negative VS9_ERR_* otherwise.
 */
int viogpu_vs9_prescan(const uint32_t *code, uint32_t code_dwords,
                       int allow_sm3, vs9_info_t *info,
                       vs9_def_consts_t *out_defs);

/*
 * Compile DX9 vs_2_0 / vs_2_x (/ vs_3_0) binary bytecode into Gallium TGSI VERT text.
 *
 * Constant Buffer ABI:
 *   CONST[0][0]                  = { +1.0f/vw, -1.0f/vh, pt_min, pt_max }
 *   CONST[0][1..16]              = i0..i15 as float vec4 (only if uses_int_consts)
 *   CONST[0][b_base..b_base+3]   = b0..b15 packed 4/vec4 as 0.0f/1.0f (only if uses_bool_consts)
 *   CONST[1][0..max_constf-1]    = c0..c255 float constants via 256B-aligned UBO ring
 *
 * scratch must point to at least VS9_SCRATCH_BYTES of writable memory (heap-allocated).
 * Returns VS9_OK (0) on success, negative VS9_ERR_* on failure.
 */
int viogpu_vs9_compile(const uint32_t *code, uint32_t code_dwords,
                       const vs9_compile_opts_t *opts,
                       char *out_tgsi, uint32_t out_cap,
                       vs9_info_t *info,
                       void *scratch, uint32_t scratch_bytes);

#endif /* VIOGPU_VS9_H */
