/*
 * viogpu_vs8.h - DirectX 8.0/8.1 Vertex Declaration (D3DVSD_*) Parser &
 *                vs_1_0 / vs_1_1 Bytecode -> Gallium TGSI VERT Compiler
 *
 * Standalone, zero-CRT, Win98 SE stack-safe (< 2000 B/frame) module.
 * Shared header only requires <stdint.h> so it compiles identically under
 * both i686-w64-mingw32-gcc (viogpudd.dll) and native Linux gcc unit tests.
 */
#ifndef VIOGPU_VS8_H
#define VIOGPU_VS8_H

#include <stdint.h>

#define VS8_MAX_ELEMS       16u
#define VS8_MAX_STREAMS     16u
#define VS8_MAX_VREGS       18u
#define VS8_MAX_CONSTS      96u
#define VS8_MAX_DECL_CONSTS VS8_MAX_CONSTS

/* Compact vertex declaration (~204 B, safe on Win98 4 KB stacks) */
typedef struct vs8_decl_t {
    uint32_t num_elems;
    uint8_t  elem_stream[VS8_MAX_ELEMS];
    uint16_t elem_offset[VS8_MAX_ELEMS];
    uint32_t elem_pipe_fmt[VS8_MAX_ELEMS];
    uint8_t  elem_vreg[VS8_MAX_ELEMS];
    uint8_t  elem_dtype[VS8_MAX_ELEMS];
    int8_t   vreg_to_in[VS8_MAX_VREGS];      /* -1 if undeclared, else 0..num_elems-1 */
    uint16_t stream_used_mask;               /* bit s (0..15) set if stream s referenced */
    uint16_t stream_min_stride[VS8_MAX_STREAMS];
    uint32_t num_const_defs;                 /* count of unique D3DVSD_CONST regs (0..95) */
} vs8_decl_t;

/* Split inline declaration constant table (~1548 B, heap/pool stored) */
typedef struct vs8_decl_consts_t {
    uint32_t const_mask[3];                  /* bit r (0..95) set if D3DVSD_CONST wrote c[r] */
    float    const_vals[VS8_MAX_CONSTS][4];
} vs8_decl_consts_t;

typedef struct vs8_info_t {
    uint32_t version;        /* 0xFFFE0100 (vs_1_0) or 0xFFFE0101 (vs_1_1) */
    uint32_t out_len;        /* length of emitted TGSI string excluding NUL */
    uint8_t  tex_out_mask;   /* bits 0..7 for oT0..oT7 written */
    uint8_t  max_const_used; /* 0..96 (96 if relative a0.x used) */
    uint8_t  aux_const_slot; /* uses_addr ? 96u : max_const_used;
                              * CONST[aux] = { +1.0f/vw, -1.0f/vh, pt_min, pt_max } */
    uint8_t  writes_od0;     /* 1 if oD0 written */
    uint8_t  writes_od1;     /* 1 if oD1 written (any of .xyzw) */
    uint8_t  writes_od1_a;   /* 1 if oD1.w (bit 3) written */
    uint8_t  writes_fog;     /* 1 if oFog written */
    uint8_t  writes_pts;     /* 1 if oPts written */
    uint8_t  uses_addr;      /* 1 if a0.x written or relative constant read used */
    uint8_t  has_def_consts; /* 1 if bytecode contained any D3DSIO_DEF */
} vs8_info_t;

/*
 * Parse a DX8 D3DVSD_* vertex declaration token stream.
 * If out_consts != NULL, writes all D3DVSD_CONST registers (0..95) into
 * out_consts with bitmask const_mask[reg >> 5] |= (1u << (reg & 31u)).
 * Returns 1 on success, 0 on malformed or unsupported declaration.
 */
int viogpu_vs8_parse_decl(const uint32_t *decl, uint32_t decl_dwords,
                          vs8_decl_t *out, vs8_decl_consts_t *out_consts);

/*
 * Validate decl-only fixed-function vertex register data types:
 *   POSITION / POSITION2 : FLOAT3, FLOAT4
 *   BLENDWEIGHT          : FLOAT1..FLOAT4
 *   BLENDINDICES         : UBYTE4, D3DCOLOR
 *   NORMAL / NORMAL2     : FLOAT3
 *   PSIZE                : FLOAT1
 *   DIFFUSE / SPECULAR   : D3DCOLOR
 *   TEXCOORD0..7         : FLOAT1..FLOAT4, SHORT2, SHORT4
 * Returns 1 if valid for fixed-function pipeline, 0 otherwise.
 */
int viogpu_vs8_validate_ff_decl(const vs8_decl_t *decl);

/*
 * Compile a DX8 vs_1_0 / vs_1_1 binary shader into Gallium TGSI VERT text.
 *
 * Unified VS <-> FS Varying ABI (matches viogpud3d.c & viogpu_ps8.c):
 *   OUT[0]      = POSITION   (oPos: D3D->GL z=2*z-w, half-pixel MAD w*CONST[aux].xy,
 *                             and off-clip cull if writes_pts && clamped_psize <= 0)
 *   OUT[1]      = COLOR[0]   (oD0, full RGBA, MOV_SAT [0,1], default (1,1,1,1))
 *   OUT[2]      = COLOR[1]   (oD1, full RGBA, MOV_SAT [0,1], default (0,0,0,1))
 *   OUT[3]      = GENERIC[0] (oFog replicated scalar MOV_SAT [0,1]; when !writes_fog,
 *                             falls back to oD1.a if writes_od1_a else 0.0)
 *   OUT[4..11]  = GENERIC[1..8] (oT0..oT7, always declared, default (0,0,0,1))
 *   OUT[next]   = PSIZE      (declared ONLY if writes_pts; clamped to CONST[aux].zw)
 *   OUT[next]   = CLIPVERTEX (always declared; receives pre-remap D3D clip-space oPos)
 *
 * Constant Buffer ABI:
 *   CONST[0 .. aux_const_slot - 1] : DX8 vertex shader constants c0..cN
 *   CONST[aux_const_slot]          : { +1.0f/vw, -1.0f/vh, pt_min, pt_max }
 *
 * emit_psize_out is reserved/ignored (PSIZE is emitted strictly when writes_pts != 0).
 * Returns 1 on success, 0 on invalid bytecode, undeclared input, or buffer overflow.
 */
int viogpu_vs8_compile(const uint32_t *code, uint32_t code_dwords,
                       const vs8_decl_t *decl, int emit_psize_out,
                       char *out_tgsi, uint32_t out_cap, vs8_info_t *info);

/*
 * Extract inline D3DSIO_DEF constant definitions (c0..c95) from a vs_1_0 / vs_1_1
 * token stream into out_defs (used when uses_addr && has_def_consts so relative
 * c[a0.x + k] reads see DEF overrides without mutating ctx->vs8_consts).
 * Returns number of DEF registers extracted (0..96).
 */
uint32_t viogpu_vs8_extract_defs(const uint32_t *code, uint32_t code_dwords,
                                 vs8_decl_consts_t *out_defs);

#endif /* VIOGPU_VS8_H */
