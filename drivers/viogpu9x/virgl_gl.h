/*
 * virgl_gl.h - Verified VirGL 1.2.0 / Gallium3D Protocol Constants for d3d8virgl
 *
 * Verified directly against host libvirglrenderer 1.2.0 virgl_protocol.h & p_defines.h.
 */
#ifndef D3D8VIRGL_GL_H
#define D3D8VIRGL_GL_H

#include <stdint.h>

#define VIRGL_CMD0(cmd, obj, len) \
    (((uint32_t)(cmd) & 0xFFu) | (((uint32_t)(obj) & 0xFFu) << 8) | (((uint32_t)(len) & 0xFFFFu) << 16))

/* VirGL Command Opcodes */
#define VIRGL_CCMD_NOP                      0u
#define VIRGL_CCMD_CREATE_OBJECT            1u
#define VIRGL_CCMD_BIND_OBJECT              2u
#define VIRGL_CCMD_DESTROY_OBJECT           3u
#define VIRGL_CCMD_SET_VIEWPORT_STATE       4u
#define VIRGL_CCMD_SET_FRAMEBUFFER_STATE    5u
#define VIRGL_CCMD_SET_VERTEX_BUFFERS       6u
#define VIRGL_CCMD_CLEAR                    7u
#define VIRGL_CCMD_DRAW_VBO                 8u
#define VIRGL_CCMD_RESOURCE_INLINE_WRITE    9u
#define VIRGL_CCMD_SET_SAMPLER_VIEWS        10u
#define VIRGL_CCMD_SET_INDEX_BUFFER         11u
#define VIRGL_CCMD_SET_CONSTANT_BUFFER      12u
#define VIRGL_CCMD_SET_STENCIL_REF          13u
#define VIRGL_CCMD_SET_BLEND_COLOR          14u
#define VIRGL_CCMD_SET_SCISSOR_STATE        15u
#define VIRGL_CCMD_BLIT                     16u
#define VIRGL_CCMD_RESOURCE_COPY_REGION     17u
#define VIRGL_CCMD_BIND_SAMPLER_STATES      18u
#define VIRGL_CCMD_BEGIN_QUERY              19u
#define VIRGL_CCMD_END_QUERY                20u
#define VIRGL_CCMD_GET_QUERY_RESULT         21u
#define VIRGL_CCMD_SET_CLIP_STATE           23u
#define VIRGL_CCMD_SET_UNIFORM_BUFFER       27u
#define VIRGL_CCMD_BIND_SHADER              31u
#define VIRGL_CCMD_GET_QUERY_RESULT_QBO     42u
#define VIRGL_CCMD_TRANSFER3D               43u
#define VIRGL_CCMD_COPY_TRANSFER3D          45u
#define VIRGL_CCMD_CLEAR_TEXTURE            47u
#define VIRGL_CCMD_CLEAR_SURFACE            62u

#define VIRGL_TRANSFER_TO_HOST              1u
#define VIRGL_TRANSFER_FROM_HOST            2u
#define VIRGL_COPY_TRANSFER3D_FLAGS_SYNCHRONIZED (1u << 0)

/* VirGL Object Types */
#define VIRGL_OBJECT_BLEND                  1u
#define VIRGL_OBJECT_RASTERIZER             2u
#define VIRGL_OBJECT_DSA                    3u
#define VIRGL_OBJECT_SHADER                 4u
#define VIRGL_OBJECT_VERTEX_ELEMENTS        5u
#define VIRGL_OBJECT_SAMPLER_VIEW           6u
#define VIRGL_OBJECT_SAMPLER_STATE          7u
#define VIRGL_OBJECT_SURFACE                8u
#define VIRGL_OBJECT_QUERY                  9u

/* Extra VirGL Resource Bind Flags (virgl_hw.h) */
#ifndef VIRGL_BIND_QUERY_BUFFER
#define VIRGL_BIND_QUERY_BUFFER             (1u << 15)
#endif
#ifndef VIRGL_BIND_CUSTOM
#define VIRGL_BIND_CUSTOM                   (1u << 17)
#endif

/* Gallium Query Types & Result Value Types */
#define PIPE_QUERY_OCCLUSION_COUNTER        0u
#define PIPE_QUERY_OCCLUSION_PREDICATE      1u
#define PIPE_QUERY_TIMESTAMP                2u
#define PIPE_QUERY_TIME_ELAPSED             4u

#define PIPE_QUERY_TYPE_I32                 0u
#define PIPE_QUERY_TYPE_U32                 1u
#define PIPE_QUERY_TYPE_I64                 2u
#define PIPE_QUERY_TYPE_U64                 3u

#define VIRGL_QUERY_STATE_NEW               0u
#define VIRGL_QUERY_STATE_DONE              1u
#define VIRGL_QUERY_STATE_WAIT_HOST         2u

/* Gallium Blit / Channel Masks (p_defines.h) */
#define PIPE_MASK_R                         0x1u
#define PIPE_MASK_G                         0x2u
#define PIPE_MASK_B                         0x4u
#define PIPE_MASK_A                         0x8u
#define PIPE_MASK_RGBA                      0xFu
#define PIPE_MASK_Z                         0x10u
#define PIPE_MASK_S                         0x20u
#define PIPE_MASK_ZS                        0x30u

/* Gallium Shader Stages */
#define PIPE_SHADER_VERTEX                  0u
#define PIPE_SHADER_FRAGMENT                1u

/* Gallium Primitives */
#define PIPE_PRIM_POINTS                    0u
#define PIPE_PRIM_LINES                     1u
#define PIPE_PRIM_LINE_STRIP                3u
#define PIPE_PRIM_TRIANGLES                 4u
#define PIPE_PRIM_TRIANGLE_STRIP            5u
#define PIPE_PRIM_TRIANGLE_FAN              6u

/* Gallium Clear Masks */
#define PIPE_CLEAR_DEPTH                    (1u << 0)
#define PIPE_CLEAR_STENCIL                  (1u << 1)
#define PIPE_CLEAR_COLOR0                   (1u << 2)
#define PIPE_CLEAR_COLOR1                   (1u << 3)
#define PIPE_CLEAR_COLOR2                   (1u << 4)
#define PIPE_CLEAR_COLOR3                   (1u << 5)
#define PIPE_CLEAR_COLOR_ALL4               (PIPE_CLEAR_COLOR0 | PIPE_CLEAR_COLOR1 | PIPE_CLEAR_COLOR2 | PIPE_CLEAR_COLOR3)

/* Gallium Pipe Formats (verified against refs/virglrenderer-1.1.0/src/virgl_hw.h & vrend_formats.c) */
#define PIPE_FORMAT_B8G8R8A8_UNORM          1u
#define PIPE_FORMAT_B8G8R8X8_UNORM          2u
#define PIPE_FORMAT_B5G5R5A1_UNORM          5u
#define PIPE_FORMAT_B4G4R4A4_UNORM          6u
#define PIPE_FORMAT_B5G6R5_UNORM            7u
#define PIPE_FORMAT_R10G10B10A2_UNORM       8u
#define PIPE_FORMAT_L8_UNORM                9u
#define PIPE_FORMAT_A8_UNORM                10u
#define PIPE_FORMAT_L16_UNORM               13u
#define PIPE_FORMAT_Z16_UNORM               16u
#define PIPE_FORMAT_Z32_FLOAT               18u
#define PIPE_FORMAT_Z24_UNORM_S8_UINT       19u /* NOT registered in vrend 1.1.0; use S8_UINT_Z24_UNORM(20)! */
#define PIPE_FORMAT_S8_UINT_Z24_UNORM       20u
#define PIPE_FORMAT_Z24X8_UNORM             21u
#define PIPE_FORMAT_R32_FLOAT               28u
#define PIPE_FORMAT_R32G32_FLOAT            29u
#define PIPE_FORMAT_R32G32B32_FLOAT         30u
#define PIPE_FORMAT_R32G32B32A32_FLOAT      31u
#define PIPE_FORMAT_R16_UNORM               48u
#define PIPE_FORMAT_R16G16_UNORM            49u
#define PIPE_FORMAT_R16G16B16A16_UNORM      51u
#define PIPE_FORMAT_R16G16_SNORM            57u
#define PIPE_FORMAT_R16G16B16A16_SNORM      59u
#define PIPE_FORMAT_R16G16_SSCALED          61u
#define PIPE_FORMAT_R16G16B16A16_SSCALED    63u
#define PIPE_FORMAT_R8_UNORM                64u
#define PIPE_FORMAT_R8G8_UNORM              65u
#define PIPE_FORMAT_R8G8B8A8_UNORM          67u
#define PIPE_FORMAT_R8G8B8A8_USCALED        72u
#define PIPE_FORMAT_R8G8_SNORM              75u
#define PIPE_FORMAT_R8G8B8A8_SNORM          77u
#define PIPE_FORMAT_R16_FLOAT               91u
#define PIPE_FORMAT_R16G16_FLOAT            92u
#define PIPE_FORMAT_R16G16B16A16_FLOAT      94u
#define PIPE_FORMAT_B8G8R8A8_SRGB           100u
#define PIPE_FORMAT_B8G8R8X8_SRGB           101u
#define PIPE_FORMAT_R8G8B8A8_SRGB           104u
#define PIPE_FORMAT_DXT1_RGB                105u
#define PIPE_FORMAT_DXT1_RGBA               106u
#define PIPE_FORMAT_DXT3_RGBA               107u
#define PIPE_FORMAT_DXT5_RGBA               108u
#define PIPE_FORMAT_DXT1_SRGB               109u
#define PIPE_FORMAT_DXT1_SRGBA              110u
#define PIPE_FORMAT_DXT3_SRGBA              111u
#define PIPE_FORMAT_DXT5_SRGBA              112u
#define PIPE_FORMAT_RGTC1_UNORM             113u
#define PIPE_FORMAT_RGTC2_UNORM             115u
#define PIPE_FORMAT_B5G5R5X1_UNORM          122u
#define PIPE_FORMAT_R10G10B10A2_USCALED     123u
#define PIPE_FORMAT_Z32_FLOAT_S8X24_UINT    126u
#define PIPE_FORMAT_B10G10R10A2_UNORM       131u
#define PIPE_FORMAT_R8G8B8X8_UNORM          134u
#define PIPE_FORMAT_B4G4R4X4_UNORM          135u
#define PIPE_FORMAT_R10G10B10A2_SNORM       173u
#define PIPE_FORMAT_B10G10R10A2_SNORM       176u
#define PIPE_FORMAT_R8G8B8X8_SRGB           230u

/* Gallium Blend Factors */
#define PIPE_BLENDFACTOR_ONE                1u
#define PIPE_BLENDFACTOR_SRC_COLOR          2u
#define PIPE_BLENDFACTOR_SRC_ALPHA          3u
#define PIPE_BLENDFACTOR_DST_ALPHA          4u
#define PIPE_BLENDFACTOR_DST_COLOR          5u
#define PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE 6u
#define PIPE_BLENDFACTOR_CONST_COLOR        7u
#define PIPE_BLENDFACTOR_CONST_ALPHA        8u
#define PIPE_BLENDFACTOR_ZERO               0x11u
#define PIPE_BLENDFACTOR_INV_SRC_COLOR      0x12u
#define PIPE_BLENDFACTOR_INV_SRC_ALPHA      0x13u
#define PIPE_BLENDFACTOR_INV_DST_ALPHA      0x14u
#define PIPE_BLENDFACTOR_INV_DST_COLOR      0x15u
#define PIPE_BLENDFACTOR_INV_CONST_COLOR    0x17u
#define PIPE_BLENDFACTOR_INV_CONST_ALPHA    0x18u

/* Gallium Blend Functions */
#define PIPE_BLEND_ADD                      0u
#define PIPE_BLEND_SUBTRACT                 1u
#define PIPE_BLEND_REVERSE_SUBTRACT         2u
#define PIPE_BLEND_MIN                      3u
#define PIPE_BLEND_MAX                      4u

/* Gallium Compare Functions */
#define PIPE_FUNC_NEVER                     0u
#define PIPE_FUNC_LESS                      1u
#define PIPE_FUNC_EQUAL                     2u
#define PIPE_FUNC_LEQUAL                    3u
#define PIPE_FUNC_GREATER                   4u
#define PIPE_FUNC_NOTEQUAL                  5u
#define PIPE_FUNC_GEQUAL                    6u
#define PIPE_FUNC_ALWAYS                    7u

/* Gallium Cull Faces & Fill Modes */
#define PIPE_FACE_NONE                      0u
#define PIPE_FACE_FRONT                     1u
#define PIPE_FACE_BACK                      2u
#define PIPE_POLYGON_MODE_FILL              0u
#define PIPE_POLYGON_MODE_LINE              1u
#define PIPE_POLYGON_MODE_POINT             2u

/* Gallium Texture Wrap & Filter */
#define PIPE_TEX_WRAP_REPEAT                0u
#define PIPE_TEX_WRAP_CLAMP                 1u
#define PIPE_TEX_WRAP_CLAMP_TO_EDGE         2u
#define PIPE_TEX_WRAP_CLAMP_TO_BORDER       3u
#define PIPE_TEX_WRAP_MIRROR_REPEAT         4u
#define PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE  6u

#define PIPE_TEX_MIPFILTER_NEAREST          0u
#define PIPE_TEX_MIPFILTER_LINEAR           1u
#define PIPE_TEX_MIPFILTER_NONE             2u

#define PIPE_TEX_FILTER_NEAREST             0u
#define PIPE_TEX_FILTER_LINEAR              1u

/* Gallium Swizzles */
#define PIPE_SWIZZLE_X                      0u
#define PIPE_SWIZZLE_Y                      1u
#define PIPE_SWIZZLE_Z                      2u
#define PIPE_SWIZZLE_W                      3u
#define PIPE_SWIZZLE_0                      4u
#define PIPE_SWIZZLE_1                      5u

/* VirGL Blend S2 bitfield helpers */
#define VGL_BLEND_S2(en, rgbf, rgbsrc, rgbdst, af, asrc, adst, cmask) \
    (((uint32_t)(en) & 1u) | \
     (((uint32_t)(rgbf) & 7u) << 1) | \
     (((uint32_t)(rgbsrc) & 0x1Fu) << 4) | \
     (((uint32_t)(rgbdst) & 0x1Fu) << 9) | \
     (((uint32_t)(af) & 7u) << 14) | \
     (((uint32_t)(asrc) & 0x1Fu) << 17) | \
     (((uint32_t)(adst) & 0x1Fu) << 22) | \
     (((uint32_t)(cmask) & 0xFu) << 27))

/* VirGL DSA S0 bitfield helper */
#define VGL_DSA_S0(z_en, z_wr, z_fn, a_en, a_fn) \
    (((uint32_t)(z_en) & 1u) | \
     (((uint32_t)(z_wr) & 1u) << 1) | \
     (((uint32_t)(z_fn) & 7u) << 2) | \
     (((uint32_t)(a_en) & 1u) << 8) | \
     (((uint32_t)(a_fn) & 7u) << 9))

/* Gallium Point Sprite coordinate origin */
#define PIPE_SPRITE_COORD_UPPER_LEFT        0u
#define PIPE_SPRITE_COORD_LOWER_LEFT        1u

/* VirGL Rasterizer S0 extra bit helpers */
#define VIRGL_RS_S0_DEPTH_CLIP              (1u << 1)
#define VIRGL_RS_S0_SPRITE_COORD_MODE(x)    (((uint32_t)(x) & 1u) << 6)
#define VIRGL_RS_S0_POINT_QUAD_RASTER       (1u << 7)
#define VIRGL_RS_S0_OFFSET_LINE             (1u << 18)
#define VIRGL_RS_S0_OFFSET_POINT            (1u << 19)
#define VIRGL_RS_S0_OFFSET_TRI              (1u << 20)
#define VIRGL_RS_S0_POINT_SIZE_PER_VERTEX   (1u << 24)

/* VirGL Rasterizer S0 bitfield helpers (bit 4 = flatshade_first, bit 14 = scissor enabled) */
#define VIRGL_RS_S0_CLAMP_VERTEX_COLOR      (1u << 16)
#define VIRGL_RS_S0_CLAMP_FRAGMENT_COLOR    (1u << 17)

#define VGL_RS_S0_EX(flat, cull, fill, front_ccw, clamp_vtx, clamp_frag) \
    (((uint32_t)(flat) & 1u) | \
     (1u << 1) /* depth_clip */ | \
     (1u << 4) /* flatshade_first */ | \
     (((uint32_t)(cull) & 3u) << 8) | \
     (((uint32_t)(fill) & 3u) << 10) | \
     (((uint32_t)(fill) & 3u) << 12) | \
     (1u << 14) /* scissor */ | \
     (((uint32_t)(front_ccw) & 1u) << 15) | \
     (((uint32_t)(clamp_vtx) & 1u) << 16) | \
     (((uint32_t)(clamp_frag) & 1u) << 17))

#define VGL_RS_S0(flat, cull, fill, front_ccw) \
    VGL_RS_S0_EX(flat, cull, fill, front_ccw, 1u, 1u)

/* VirGL Sampler State S0 bitfield helpers (bits 6..8 = wrap_r, bits 20..25 = max_anisotropy) */
#define VGL_SAMP_S0_EX(ws, wt, wr, minf, mipf, magf, max_aniso) \
    (((uint32_t)(ws) & 7u) | \
     (((uint32_t)(wt) & 7u) << 3) | \
     (((uint32_t)(wr) & 7u) << 6) | \
     (((uint32_t)(minf) & 1u) << 9) | \
     (((uint32_t)(mipf) & 3u) << 11) | \
     (((uint32_t)(magf) & 1u) << 13) | \
     (((uint32_t)(max_aniso) & 0x3Fu) << 20))

#define VGL_SAMP_S0(ws, wt, minf, mipf, magf) \
    VGL_SAMP_S0_EX(ws, wt, PIPE_TEX_WRAP_CLAMP_TO_EDGE, minf, mipf, magf, 0u)

#endif /* D3D8VIRGL_GL_H */
