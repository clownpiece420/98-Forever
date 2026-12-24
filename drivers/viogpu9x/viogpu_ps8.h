/*
 * viogpu_ps8.h - DirectX 8.0/8.1 Pixel Shader (ps_1_0..ps_1_4) -> Gallium TGSI FRAG Compiler
 *
 * Standalone, zero-CRT, Win98-stack-safe (<1024B stack frame) compiler targeting
 * VirGL 1.2.0 / Gallium TGSI FRAG shaders with matching viogpud3d.c & viogpu_vs8.c ABI.
 */
#ifndef VIOGPU_PS8_H
#define VIOGPU_PS8_H

#include <stdint.h>

#define PS8_MAX_STAGES  6u

/* tex_target values passed per stage */
#define PS8_TEX_2D      0u
#define PS8_TEX_CUBE    1u
#define PS8_TEX_3D      2u

/* fog_mode values (matches viogpud3d.c) */
#define PS8_FOG_NONE    0u
#define PS8_FOG_LINEAR  1u
#define PS8_FOG_EXP     2u
#define PS8_FOG_EXP2    3u
#define PS8_FOG_VERTEX  4u

/* Return codes from viogpu_ps8_compile */
#define PS8_OK           0
#define PS8_ERR_INVALID  (-1)
#define PS8_ERR_BYTECODE (-2)
#define PS8_ERR_OVERFLOW (-3)

typedef struct ps8_info {
    uint32_t version;          /* 0xFFFF0100 .. 0xFFFF0104 */
    uint32_t out_len;          /* emitted TGSI length excluding NUL */
    uint8_t  tex_used_mask;    /* bit s (0..5) set if sampler s is sampled */
    uint8_t  coord_used_mask;  /* bit s (0..5) set if GENERIC[1+s] is read */
    uint8_t  uses_bump_mask;   /* bit s (0..5) set if texbem/texbeml/bem reads stage s bump matrix */
    uint8_t  writes_depth;     /* 1 if texdepth/texm3x2depth emitted OUT[1] POSITION (.z -> gl_FragDepth) */
    uint8_t  uses_v0;          /* 1 if v0 (COLOR[0]) read */
    uint8_t  uses_v1;          /* 1 if v1 (COLOR[1]) read */
    uint8_t  fog_const_base;   /* 20 if uses_bump_mask != 0, else 8 (fog color at [base], params at [base+1]) */
    uint8_t  num_consts_needed;/* 8 (no bump/fog), 10 (fog only), 20 (bump only), 22 (bump + fog) */
} ps8_info_t;

/*
 * Fast synchronous structural prescan/validator for DX8 ps_1_0..ps_1_4 bytecode.
 *
 * Returns 1 if bytecode is structurally valid with supported opcodes, 0 if invalid.
 * Any of out_version, out_tex_used_mask (bits 0..5), out_uses_bump_mask (bits 0..5)
 * may be NULL.
 */
int viogpu_ps8_prescan(const uint32_t *code, uint32_t code_dwords,
                       uint32_t *out_version, uint8_t *out_tex_used_mask,
                       uint8_t *out_uses_bump_mask);

/*
 * Compile a DX8.0/8.1 ps_1_0..ps_1_4 bytecode stream into Gallium TGSI FRAG text.
 *
 * Returns PS8_OK (0) on success, or negative error code on failure:
 *   PS8_ERR_INVALID  (-1): NULL pointers, zero cap, unsupported version, invalid fog_mode
 *   PS8_ERR_BYTECODE (-2): truncated bytecode, unsupported opcode, out-of-range register
 *   PS8_ERR_OVERFLOW (-3): out_tgsi buffer too small
 *
 * Unified VS <-> FS Varying ABI:
 *   COLOR[0], COLOR          -> v0 (diffuse RGBA, honors flatshade)
 *   COLOR[1], COLOR          -> v1 (specular RGBA, full 4 channels, honors flatshade)
 *   GENERIC[0], PERSPECTIVE  -> oFog (.w) / FF VS W-fog (.w)
 *   GENERIC[1..6], PERSPECTIVE -> t0..t5
 *   POSITION, LINEAR         -> gl_FragCoord (table Z/W fog)
 *
 * tex_targets may be NULL (defaults all stages to PS8_TEX_2D).
 * fog_use_z: 0 = ABS(GENERIC[0].w) (FF VS W-fog), 1 = IN[pos].z (Z-fog),
 *            2 = 1 / max(|IN[pos].w|, 1e-12) (prog VS W-fog).
 * bump_signed_modes: 2 bits per stage s (0..5) at shift (s*2):
 *                    0 = unsigned, 1 = signed .xy (V8U8/L6V5U5/X8L8V8U8/V16U16),
 *                    2 = signed .xyz (W11V11U10), 3 = signed .xyzw (Q8W8V8U8).
 * proj_mask: bit s (0..3) set if ps_1_0..1_3 stage s has D3DTTFF_PROJECTED (TXP on 2D/3D tex;
 *            texbem/texbeml divides static coord by w before bump matrix displacement).
 * info may be NULL.
 */
int viogpu_ps8_compile(const uint32_t *code, uint32_t code_dwords,
                       const uint8_t tex_targets[PS8_MAX_STAGES],
                       uint32_t fog_mode, uint32_t fog_use_z,
                       uint16_t bump_signed_modes, uint8_t proj_mask,
                       char *out_tgsi, uint32_t out_cap,
                       ps8_info_t *info);

#endif /* VIOGPU_PS8_H */
