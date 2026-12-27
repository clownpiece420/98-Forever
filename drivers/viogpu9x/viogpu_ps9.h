/*
 * viogpu_ps9.h - DirectX 9.0c Pixel Shader (ps_2_0 / ps_2_a / ps_2_b / ps_3_0) ->
 *                Gallium TGSI FRAG Compiler
 *
 * Standalone, zero-CRT, Win98 SE stack-safe (< 2000 B/frame) module.
 * Shared header only requires <stdint.h> so it compiles identically under
 * both i686-w64-mingw32-gcc (viogpudd.dll) and native Linux gcc unit tests.
 */
#ifndef VIOGPU_PS9_H
#define VIOGPU_PS9_H

#include <stddef.h>
#include <stdint.h>

#define PS9_MAX_SAMPS       16u
#define PS9_MAX_CONSTF      224u
#define PS9_MAX_CONSTI      16u
#define PS9_MAX_CONSTB      16u
#define PS9_MAX_TEMPS       32u
#define PS9_MAX_INS         10u
#define PS9_MAX_MRTS        4u
#define PS9_MAX_LABELS      64u

/* Texture target encodings */
#define PS9_TEX_2D          0u
#define PS9_TEX_CUBE        1u
#define PS9_TEX_3D          2u
#define PS9_TEX_UNKNOWN     3u

/* Fog mode encodings (matches viogpud3d.c & viogpu_ps8.h; ignored under ps_3_0) */
#define PS9_FOG_NONE        0u
#define PS9_FOG_LINEAR      1u
#define PS9_FOG_EXP         2u
#define PS9_FOG_EXP2        3u
#define PS9_FOG_VERTEX      4u

/* Return codes */
#define PS9_OK               0
#define PS9_ERR_INVALID     (-1)
#define PS9_ERR_BYTECODE    (-2)
#define PS9_ERR_OVERFLOW    (-3)
#define PS9_ERR_UNSUPPORTED (-4)

/* Caller-allocated scratch workspace size */
#define PS9_SCRATCH_BYTES   32768u

/* Inline DEF / DEFI / DEFB tables extracted from bytecode (heap/pool stored) */
typedef struct ps9_def_consts_t {
    uint32_t f_mask[7];                     /* bit r (0..223) set if DEF wrote c[r] */
    float    f_vals[PS9_MAX_CONSTF][4];
    uint16_t i_mask;                        /* bit r (0..15) set if DEFI wrote i[r] */
    int32_t  i_vals[PS9_MAX_CONSTI][4];
    uint16_t b_mask;                        /* bit r (0..15) set if DEFB wrote b[r] */
    uint32_t b_vals[PS9_MAX_CONSTB];
} ps9_def_consts_t;

/* SM 3.0 input semantic declaration (v0..v9) */
typedef struct ps9_in_decl_t {
    uint8_t declared;
    uint8_t usage;      /* D3DDECLUSAGE_* */
    uint8_t uindex;     /* 0..15 */
    uint8_t centroid;   /* 1 if D3DSPDM_MSAMPCENTROID */
} ps9_in_decl_t;

typedef struct ps9_info_t {
    uint32_t      version;            /* 0xFFFF0200, 0xFFFF0201, 0xFFFF0300 */
    uint32_t      out_len;            /* emitted TGSI byte length excluding NUL */
    uint16_t      samp_used_mask;     /* bits 0..15 for s0..s15 sampled */
    uint8_t       samp_dcl_target[PS9_MAX_SAMPS]; /* PS9_TEX_2D/CUBE/3D/UNKNOWN */
    uint16_t      max_constf_used;    /* 0..224 needed in UBO CONST[1] */
    uint8_t       uses_int_consts;    /* 1 if i0..i15 referenced in CONST[0] */
    uint8_t       uses_bool_consts;   /* 1 if b0..b15 referenced in CONST[0] */
    uint8_t       bool_const_base;    /* slot in CONST[0] where packed b0..b15 start */
    uint8_t       fog_const_base;     /* slot in CONST[0] where fog_color/fog_params start */
    uint8_t       const0_vec4_count;  /* total vec4s needed in CONST[0] (0 if none) */
    uint8_t       has_def_f;
    uint8_t       has_def_i;
    uint8_t       has_def_b;
    uint8_t       mrt_write_mask;     /* bits 0..3 for oC0..oC3 written */
    uint8_t       writes_depth;       /* 1 if oDepth written */
    uint8_t       uses_v0;            /* SM 2.0: v0 (COLOR[0]) */
    uint8_t       uses_v1;            /* SM 2.0: v1 (COLOR[1]) */
    uint8_t       texcoord_mask;      /* SM 2.0: bits 0..7 for t0..t7 */
    uint8_t       v0_centroid;        /* SM 2.x: v0 centroid */
    uint8_t       v1_centroid;        /* SM 2.x: v1 centroid */
    uint8_t       tc_centroid_mask;   /* SM 2.x: bits 0..7 for t0..t7 centroid */
    uint8_t       uses_vpos;          /* SM 3.0: vPos (MISCTYPE 0) */
    uint8_t       uses_vface;         /* SM 3.0: vFace (MISCTYPE 1) */
    uint8_t       is_sm3;             /* 1 if ps_3_0 */
    ps9_in_decl_t sm3_ins[PS9_MAX_INS]; /* SM 3.0 v0..v9 declarations */
} ps9_info_t;

typedef struct ps9_compile_opts_t {
    uint8_t  allow_sm3;               /* 0 in Stage 2 (reject ps_3_0), 1 in Stage 3 */
    uint8_t  has_runtime_targets;     /* 1 = prefer tex_targets[] (matches bound VirGL sview target!) */
    uint8_t  tex_targets[PS9_MAX_SAMPS]; /* runtime bound target (PS9_TEX_*) */
    uint32_t fog_mode;                /* PS9_FOG_* (ignored for ps_3_0) */
    uint32_t fog_use_z;               /* 0=GENERIC[0].w, 1=POS.z, 2=1/|POS.w| */
    /* SM 3.0 VS->PS semantic varying link table: sm3_in_generic[v] = GENERIC[n] index (or 0xFF) */
    uint8_t  has_sm3_link;
    uint8_t  sm3_in_generic[PS9_MAX_INS];
} ps9_compile_opts_t;

/*
 * Fast structural prescan & validation of ps_2_0 / ps_2_a / ps_2_b (/ ps_3_0) bytecode.
 * Populates info and optionally out_defs.
 * Returns PS9_OK (0) on valid bytecode, negative PS9_ERR_* otherwise.
 */
int viogpu_ps9_prescan(const uint32_t *code, uint32_t code_dwords,
                       int allow_sm3, ps9_info_t *info,
                       ps9_def_consts_t *out_defs);

/*
 * Compile DX9 ps_2_0 / ps_2_a / ps_2_b (/ ps_3_0) bytecode into Gallium TGSI FRAG text.
 *
 * Constant Buffer ABI:
 *   CONST[0][0..15]              = i0..i15 as float vec4 (only if uses_int_consts)
 *   CONST[0][b_base..b_base+3]   = b0..b15 packed 4/vec4 as 0.0f/1.0f (only if uses_bool_consts)
 *   CONST[0][fog_base..+1]       = fog_color, fog_params (only if ps_2_x && fog_mode != NONE)
 *   CONST[1][0..max_constf-1]    = c0..c223 unclamped float constants via 256B-aligned UBO ring
 *
 * scratch must point to at least PS9_SCRATCH_BYTES of writable memory (heap-allocated).
 * Returns PS9_OK (0) on success, negative PS9_ERR_* on failure.
 */
int viogpu_ps9_compile(const uint32_t *code, uint32_t code_dwords,
                       const ps9_compile_opts_t *opts,
                       char *out_tgsi, uint32_t out_cap,
                       ps9_info_t *info,
                       void *scratch, uint32_t scratch_bytes);

#endif /* VIOGPU_PS9_H */
