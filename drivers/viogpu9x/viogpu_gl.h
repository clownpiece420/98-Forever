/*
 * viogpu_gl.h - Clean-Room MIT OpenGL 1.5 (+ ARB/EXT/WGL) ICD over \\.\VIOGPU9 VirGL 3D
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VIOGPU_GL_H
#define VIOGPU_GL_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#include "virtio_modern.h"
#include "virtio_gpu.h"
#include "viogpu_ioctl.h"
#include "virgl_gl.h"

/* ---- OpenGL Basic Types ---- */
typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef signed char    GLbyte;
typedef short          GLshort;
typedef int            GLint;
typedef int            GLsizei;
typedef unsigned char  GLubyte;
typedef unsigned short GLushort;
typedef unsigned int   GLuint;
typedef float          GLfloat;
typedef float          GLclampf;
typedef double         GLdouble;
typedef double         GLclampd;
typedef void           GLvoid;
typedef ptrdiff_t      GLintptr;
typedef ptrdiff_t      GLsizeiptr;

/* ---- Core OpenGL 1.1 - 1.5 & Extension Constants ---- */
#define GL_FALSE                          0
#define GL_TRUE                           1

/* Data types */
#define GL_BYTE                           0x1400
#define GL_UNSIGNED_BYTE                  0x1401
#define GL_SHORT                          0x1402
#define GL_UNSIGNED_SHORT                 0x1403
#define GL_INT                            0x1404
#define GL_UNSIGNED_INT                   0x1405
#define GL_FLOAT                          0x1406
#define GL_2_BYTES                        0x1407
#define GL_3_BYTES                        0x1408
#define GL_4_BYTES                        0x1409
#define GL_DOUBLE                         0x140A
#define GL_UNSIGNED_BYTE_3_3_2            0x8032
#define GL_UNSIGNED_SHORT_4_4_4_4         0x8033
#define GL_UNSIGNED_SHORT_5_5_5_1         0x8034
#define GL_UNSIGNED_INT_8_8_8_8           0x8035
#define GL_UNSIGNED_INT_10_10_10_2        0x8036
#define GL_UNSIGNED_BYTE_2_3_3_REV        0x8362
#define GL_UNSIGNED_SHORT_5_6_5           0x8363
#define GL_UNSIGNED_SHORT_5_6_5_REV       0x8364
#define GL_UNSIGNED_SHORT_4_4_4_4_REV     0x8365
#define GL_UNSIGNED_SHORT_1_5_5_5_REV     0x8366
#define GL_UNSIGNED_INT_8_8_8_8_REV       0x8367
#define GL_UNSIGNED_INT_2_10_10_10_REV    0x8368

/* Primitives */
#define GL_POINTS                         0x0000
#define GL_LINES                          0x0001
#define GL_LINE_LOOP                      0x0002
#define GL_LINE_STRIP                     0x0003
#define GL_TRIANGLES                      0x0004
#define GL_TRIANGLE_STRIP                 0x0005
#define GL_TRIANGLE_FAN                   0x0006
#define GL_QUADS                          0x0007
#define GL_QUAD_STRIP                     0x0008
#define GL_POLYGON                        0x0009

/* Errors */
#define GL_NO_ERROR                       0x0000
#define GL_INVALID_ENUM                   0x0500
#define GL_INVALID_VALUE                  0x0501
#define GL_INVALID_OPERATION              0x0502
#define GL_STACK_OVERFLOW                 0x0503
#define GL_STACK_UNDERFLOW                0x0504
#define GL_OUT_OF_MEMORY                  0x0505
#define GL_INVALID_FRAMEBUFFER_OPERATION  0x0506

/* Clear bits */
#define GL_DEPTH_BUFFER_BIT               0x00000100
#define GL_ACCUM_BUFFER_BIT               0x00000200
#define GL_STENCIL_BUFFER_BIT             0x00000400
#define GL_COLOR_BUFFER_BIT               0x00004000

/* Attrib bits */
#define GL_CURRENT_BIT                    0x00000001
#define GL_POINT_BIT                      0x00000002
#define GL_LINE_BIT                       0x00000004
#define GL_POLYGON_BIT                    0x00000008
#define GL_POLYGON_STIPPLE_BIT            0x00000010
#define GL_PIXEL_MODE_BIT                 0x00000020
#define GL_LIGHTING_BIT                   0x00000040
#define GL_FOG_BIT                        0x00000080
#define GL_ENABLE_BIT                     0x00002000
#define GL_VIEWPORT_BIT                   0x00000800
#define GL_TRANSFORM_BIT                  0x00001000
#define GL_HINT_BIT                       0x00008000
#define GL_EVAL_BIT                       0x00010000
#define GL_LIST_BIT                       0x00020000
#define GL_TEXTURE_BIT                    0x00040000
#define GL_SCISSOR_BIT                    0x00080000
#define GL_ALL_ATTRIB_BITS                0x000FFFFF
#define GL_CLIENT_PIXEL_STORE_BIT         0x00000001
#define GL_CLIENT_VERTEX_ARRAY_BIT        0x00000002
#define GL_CLIENT_ALL_ATTRIB_BITS         0xFFFFFFFF

/* Matrix modes */
#define GL_MODELVIEW                      0x1700
#define GL_PROJECTION                     0x1701
#define GL_TEXTURE                        0x1702
#define GL_COLOR                          0x1800

/* Compare funcs */
#define GL_NEVER                          0x0200
#define GL_LESS                           0x0201
#define GL_EQUAL                          0x0202
#define GL_LEQUAL                         0x0203
#define GL_GREATER                        0x0204
#define GL_NOTEQUAL                       0x0205
#define GL_GEQUAL                         0x0206
#define GL_ALWAYS                         0x0207

/* Blend factors & equations */
#define GL_ZERO                           0
#define GL_ONE                            1
#define GL_SRC_COLOR                      0x0300
#define GL_ONE_MINUS_SRC_COLOR            0x0301
#define GL_SRC_ALPHA                      0x0302
#define GL_ONE_MINUS_SRC_ALPHA            0x0303
#define GL_DST_ALPHA                      0x0304
#define GL_ONE_MINUS_DST_ALPHA            0x0305
#define GL_DST_COLOR                      0x0306
#define GL_ONE_MINUS_DST_COLOR            0x0307
#define GL_SRC_ALPHA_SATURATE             0x0308
#define GL_CONSTANT_COLOR                 0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR       0x8002
#define GL_CONSTANT_ALPHA                 0x8003
#define GL_ONE_MINUS_CONSTANT_ALPHA       0x8004
#define GL_FUNC_ADD                       0x8006
#define GL_MIN                            0x8007
#define GL_MAX                            0x8008
#define GL_FUNC_SUBTRACT                  0x800A
#define GL_FUNC_REVERSE_SUBTRACT          0x800B

/* Stencil ops */
#define GL_KEEP                           0x1E00
#define GL_REPLACE                        0x1E01
#define GL_INCR                           0x1E02
#define GL_DECR                           0x1E03
#define GL_INVERT                         0x150A
#define GL_INCR_WRAP                      0x8507
#define GL_DECR_WRAP                      0x8508

/* Logic ops */
#define GL_CLEAR                          0x1500
#define GL_AND                            0x1501
#define GL_AND_REVERSE                    0x1502
#define GL_COPY                           0x1503
#define GL_AND_INVERTED                   0x1504
#define GL_NOOP                           0x1505
#define GL_XOR                            0x1506
#define GL_OR                             0x1507
#define GL_NOR                            0x1508
#define GL_EQUIV                          0x1509
#define GL_OR_REVERSE                     0x150B
#define GL_COPY_INVERTED                  0x150C
#define GL_OR_INVERTED                    0x150D
#define GL_NAND                           0x150E
#define GL_SET                            0x150F

/* Faces / winding / polygon modes / shading */
#define GL_NONE                           0
#define GL_FRONT_LEFT                     0x0400
#define GL_FRONT_RIGHT                    0x0401
#define GL_BACK_LEFT                      0x0402
#define GL_BACK_RIGHT                     0x0403
#define GL_FRONT                          0x0404
#define GL_BACK                           0x0405
#define GL_LEFT                           0x0406
#define GL_RIGHT                          0x0407
#define GL_FRONT_AND_BACK                 0x0408
#define GL_CW                             0x0900
#define GL_CCW                            0x0901
#define GL_POINT                          0x1B00
#define GL_LINE                           0x1B01
#define GL_FILL                           0x1B02
#define GL_FLAT                           0x1D00
#define GL_SMOOTH                         0x1D01

/* Enable / Disable / Get caps */
#define GL_POINT_SMOOTH                   0x0B10
#define GL_POINT_SIZE                     0x0B11
#define GL_LINE_SMOOTH                    0x0B20
#define GL_LINE_WIDTH                     0x0B21
#define GL_LINE_STIPPLE                   0x0B24
#define GL_POLYGON_MODE                   0x0B40
#define GL_POLYGON_SMOOTH                 0x0B41
#define GL_POLYGON_STIPPLE                0x0B42
#define GL_CULL_FACE                      0x0B44
#define GL_CULL_FACE_MODE                 0x0B45
#define GL_FRONT_FACE                     0x0B46
#define GL_LIGHTING                       0x0B50
#define GL_LIGHT_MODEL_LOCAL_VIEWER       0x0B51
#define GL_LIGHT_MODEL_TWO_SIDE           0x0B52
#define GL_LIGHT_MODEL_AMBIENT            0x0B53
#define GL_SHADE_MODEL                    0x0B54
#define GL_COLOR_MATERIAL_FACE            0x0B55
#define GL_COLOR_MATERIAL_PARAMETER       0x0B56
#define GL_COLOR_MATERIAL                 0x0B57
#define GL_FOG                            0x0B60
#define GL_FOG_INDEX                      0x0B61
#define GL_FOG_DENSITY                    0x0B62
#define GL_FOG_START                      0x0B63
#define GL_FOG_END                        0x0B64
#define GL_FOG_MODE                       0x0B65
#define GL_FOG_COLOR                      0x0B66
#define GL_DEPTH_RANGE                    0x0B70
#define GL_DEPTH_TEST                     0x0B71
#define GL_DEPTH_WRITEMASK                0x0B72
#define GL_DEPTH_CLEAR_VALUE              0x0B73
#define GL_DEPTH_FUNC                     0x0B74
#define GL_STENCIL_TEST                   0x0B90
#define GL_STENCIL_CLEAR_VALUE            0x0B91
#define GL_STENCIL_FUNC                   0x0B92
#define GL_STENCIL_VALUE_MASK             0x0B93
#define GL_STENCIL_FAIL                   0x0B94
#define GL_STENCIL_PASS_DEPTH_FAIL        0x0B95
#define GL_STENCIL_PASS_DEPTH_PASS        0x0B96
#define GL_STENCIL_REF                    0x0B97
#define GL_STENCIL_WRITEMASK              0x0B98
#define GL_MATRIX_MODE                    0x0BA0
#define GL_NORMALIZE                      0x0BA1
#define GL_VIEWPORT                       0x0BA2
#define GL_MODELVIEW_STACK_DEPTH          0x0BA3
#define GL_PROJECTION_STACK_DEPTH         0x0BA4
#define GL_TEXTURE_STACK_DEPTH            0x0BA5
#define GL_MODELVIEW_MATRIX               0x0BA6
#define GL_PROJECTION_MATRIX              0x0BA7
#define GL_TEXTURE_MATRIX                 0x0BA8
#define GL_ALPHA_TEST                     0x0BC0
#define GL_ALPHA_TEST_FUNC                0x0BC1
#define GL_ALPHA_TEST_REF                 0x0BC2
#define GL_DITHER                         0x0BD0
#define GL_BLEND_DST                      0x0BE0
#define GL_BLEND_SRC                      0x0BE1
#define GL_BLEND                          0x0BE2
#define GL_LOGIC_OP_MODE                  0x0BF0
#define GL_COLOR_LOGIC_OP                 0x0BF2
#define GL_DRAW_BUFFER                    0x0C01
#define GL_READ_BUFFER                    0x0C02
#define GL_SCISSOR_BOX                    0x0C10
#define GL_SCISSOR_TEST                   0x0C11
#define GL_COLOR_CLEAR_VALUE              0x0C22
#define GL_COLOR_WRITEMASK                0x0C23
#define GL_DOUBLEBUFFER                   0x0C32
#define GL_STEREO                         0x0C33
#define GL_TEXTURE_GEN_S                  0x0C60
#define GL_TEXTURE_GEN_T                  0x0C61
#define GL_TEXTURE_GEN_R                  0x0C62
#define GL_TEXTURE_GEN_Q                  0x0C63
#define GL_MAX_LIGHTS                     0x0D31
#define GL_MAX_CLIP_PLANES                0x0D32
#define GL_MAX_TEXTURE_SIZE               0x0D33
#define GL_MAX_MODELVIEW_STACK_DEPTH      0x0D36
#define GL_MAX_PROJECTION_STACK_DEPTH     0x0D38
#define GL_MAX_TEXTURE_STACK_DEPTH        0x0D39
#define GL_MAX_VIEWPORT_DIMS              0x0D3A
#define GL_SUBPIXEL_BITS                  0x0D50
#define GL_RED_BITS                       0x0D52
#define GL_GREEN_BITS                     0x0D53
#define GL_BLUE_BITS                      0x0D54
#define GL_ALPHA_BITS                     0x0D55
#define GL_DEPTH_BITS                     0x0D56
#define GL_STENCIL_BITS                   0x0D57
#define GL_TEXTURE_1D                     0x0DE0
#define GL_TEXTURE_2D                     0x0DE1
#define GL_TEXTURE_3D                     0x806F
#define GL_TEXTURE_CUBE_MAP               0x8513
#define GL_TEXTURE_BINDING_CUBE_MAP       0x8514
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X    0x8515
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_X    0x8516
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Y    0x8517
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Y    0x8518
#define GL_TEXTURE_CUBE_MAP_POSITIVE_Z    0x8519
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Z    0x851A
#define GL_PROXY_TEXTURE_CUBE_MAP         0x851B
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE      0x851C
#define GL_POLYGON_OFFSET_UNITS           0x2A00
#define GL_POLYGON_OFFSET_POINT           0x2A01
#define GL_POLYGON_OFFSET_LINE            0x2A02
#define GL_POLYGON_OFFSET_FILL            0x8037
#define GL_POLYGON_OFFSET_FACTOR          0x8038
#define GL_TEXTURE_BINDING_1D             0x8068
#define GL_TEXTURE_BINDING_2D             0x8069
#define GL_RESCALE_NORMAL                 0x803A
#define GL_LIGHT_MODEL_COLOR_CONTROL      0x81F8
#define GL_SINGLE_COLOR                   0x81F9
#define GL_SEPARATE_SPECULAR_COLOR        0x81FA
#define GL_COLOR_SUM                      0x8458
#define GL_FOG_COORD_SRC                  0x8450
#define GL_FOG_COORD                      0x8451
#define GL_FRAGMENT_DEPTH                 0x8452
#define GL_MULTISAMPLE                    0x809D
#define GL_POINT_SPRITE                   0x8861
#define GL_COORD_REPLACE                  0x8862

/* Pixel store */
#define GL_UNPACK_SWAP_BYTES              0x0CF0
#define GL_UNPACK_LSB_FIRST               0x0CF1
#define GL_UNPACK_ROW_LENGTH              0x0CF2
#define GL_UNPACK_SKIP_ROWS               0x0CF3
#define GL_UNPACK_SKIP_PIXELS             0x0CF4
#define GL_UNPACK_ALIGNMENT               0x0CF5
#define GL_PACK_SWAP_BYTES                0x0D00
#define GL_PACK_LSB_FIRST                 0x0D01
#define GL_PACK_ROW_LENGTH                0x0D02
#define GL_PACK_SKIP_ROWS                 0x0D03
#define GL_PACK_SKIP_PIXELS               0x0D04
#define GL_PACK_ALIGNMENT                 0x0D05

/* Fog / Lighting / Materials / Clip Planes */
#define GL_EXP                            0x0800
#define GL_EXP2                           0x0801
#define GL_LINEAR                         0x2601
#define GL_AMBIENT                        0x1200
#define GL_DIFFUSE                        0x1201
#define GL_SPECULAR                       0x1202
#define GL_POSITION                       0x1203
#define GL_SPOT_DIRECTION                 0x1204
#define GL_SPOT_EXPONENT                  0x1205
#define GL_SPOT_CUTOFF                    0x1206
#define GL_CONSTANT_ATTENUATION           0x1207
#define GL_LINEAR_ATTENUATION             0x1208
#define GL_QUADRATIC_ATTENUATION          0x1209
#define GL_EMISSION                       0x1600
#define GL_SHININESS                      0x1601
#define GL_AMBIENT_AND_DIFFUSE            0x1602
#define GL_LIGHT0                         0x4000
#define GL_CLIP_PLANE0                    0x3000

/* Strings */
#define GL_VENDOR                         0x1F00
#define GL_RENDERER                       0x1F01
#define GL_VERSION                        0x1F02
#define GL_EXTENSIONS                     0x1F03

/* Texture formats / parameters / env / gen */
#define GL_COLOR_INDEX                    0x1900
#define GL_STENCIL_INDEX                  0x1901
#define GL_DEPTH_COMPONENT                0x1902
#define GL_RED                            0x1903
#define GL_GREEN                          0x1904
#define GL_BLUE                           0x1905
#define GL_ALPHA                          0x1906
#define GL_RGB                            0x1907
#define GL_RGBA                           0x1908
#define GL_LUMINANCE                      0x1909
#define GL_LUMINANCE_ALPHA                0x190A
#define GL_BGR                            0x80E0
#define GL_BGRA                           0x80E1
#define GL_ABGR_EXT                       0x8000
#define GL_INTENSITY                      0x8049
#define GL_INTENSITY4                     0x804A
#define GL_INTENSITY8                     0x804B
#define GL_INTENSITY12                    0x804C
#define GL_INTENSITY16                    0x804D
#define GL_ALPHA4                         0x803B
#define GL_ALPHA8                         0x803C
#define GL_ALPHA12                        0x803D
#define GL_ALPHA16                        0x803E
#define GL_LUMINANCE4                     0x803F
#define GL_LUMINANCE8                     0x8040
#define GL_LUMINANCE12                    0x8041
#define GL_LUMINANCE16                    0x8042
#define GL_LUMINANCE4_ALPHA4              0x8043
#define GL_LUMINANCE6_ALPHA2              0x8044
#define GL_LUMINANCE8_ALPHA8              0x8045
#define GL_LUMINANCE12_ALPHA4             0x8046
#define GL_LUMINANCE12_ALPHA12            0x8047
#define GL_LUMINANCE16_ALPHA16            0x8048
#define GL_R3_G3_B2                       0x2A10
#define GL_RGB4                           0x804F
#define GL_RGB5                           0x8050
#define GL_RGB8                           0x8051
#define GL_RGB10                          0x8052
#define GL_RGB12                          0x8053
#define GL_RGB16                          0x8054
#define GL_RGBA2                          0x8055
#define GL_RGBA4                          0x8056
#define GL_RGB5_A1                        0x8057
#define GL_RGBA8                          0x8058
#define GL_RGB10_A2                       0x8059
#define GL_RGBA12                         0x805A
#define GL_RGBA16                         0x805B
#define GL_DEPTH_COMPONENT16              0x81A5
#define GL_DEPTH_COMPONENT24              0x81A6
#define GL_DEPTH_COMPONENT32              0x81A7
#define GL_DEPTH_STENCIL                  0x84F9
#define GL_DEPTH24_STENCIL8               0x88F0
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT   0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT  0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT  0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT  0x83F3
#define GL_COMPRESSED_RGB_ARB             0x84ED
#define GL_COMPRESSED_RGBA_ARB            0x84EE
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS 0x86A2
#define GL_COMPRESSED_TEXTURE_FORMATS     0x86A3
#define GL_PROXY_TEXTURE_1D               0x8063
#define GL_PROXY_TEXTURE_2D               0x8064

#define GL_TEXTURE_WIDTH                  0x1000
#define GL_TEXTURE_HEIGHT                 0x1001
#define GL_TEXTURE_INTERNAL_FORMAT        0x1003
#define GL_TEXTURE_BORDER_COLOR           0x1004
#define GL_TEXTURE_RED_SIZE               0x805C
#define GL_TEXTURE_GREEN_SIZE             0x805D
#define GL_TEXTURE_BLUE_SIZE              0x805E
#define GL_TEXTURE_ALPHA_SIZE             0x805F
#define GL_TEXTURE_LUMINANCE_SIZE         0x8060
#define GL_TEXTURE_INTENSITY_SIZE         0x8061
#define GL_TEXTURE_COMPRESSED_IMAGE_SIZE  0x86A0
#define GL_TEXTURE_COMPRESSED             0x86A1

#define GL_NEAREST                        0x2600
#define GL_NEAREST_MIPMAP_NEAREST         0x2700
#define GL_LINEAR_MIPMAP_NEAREST          0x2701
#define GL_NEAREST_MIPMAP_LINEAR          0x2702
#define GL_LINEAR_MIPMAP_LINEAR           0x2703
#define GL_TEXTURE_MAG_FILTER             0x2800
#define GL_TEXTURE_MIN_FILTER             0x2801
#define GL_TEXTURE_WRAP_S                 0x2802
#define GL_TEXTURE_WRAP_T                 0x2803
#define GL_TEXTURE_WRAP_R                 0x8072
#define GL_CLAMP                          0x2900
#define GL_REPEAT                         0x2901
#define GL_CLAMP_TO_EDGE                  0x812F
#define GL_CLAMP_TO_BORDER                0x812D
#define GL_MIRRORED_REPEAT                0x8370
#define GL_TEXTURE_MIN_LOD                0x813A
#define GL_TEXTURE_MAX_LOD                0x813B
#define GL_TEXTURE_BASE_LEVEL             0x813C
#define GL_TEXTURE_MAX_LEVEL              0x813D
#define GL_GENERATE_MIPMAP                0x8191
#define GL_TEXTURE_MAX_ANISOTROPY_EXT     0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#define GL_TEXTURE_LOD_BIAS               0x8501
#define GL_TEXTURE_FILTER_CONTROL         0x8500
#define GL_MAX_TEXTURE_LOD_BIAS           0x84FD

#define GL_TEXTURE_ENV                    0x2300
#define GL_TEXTURE_ENV_MODE               0x2200
#define GL_TEXTURE_ENV_COLOR              0x2201
#define GL_MODULATE                       0x2100
#define GL_DECAL                          0x2101
#define GL_ADD                            0x0104
#define GL_COMBINE                        0x8570
#define GL_COMBINE_RGB                    0x8571
#define GL_COMBINE_ALPHA                  0x8572
#define GL_SOURCE0_RGB                    0x8580
#define GL_SOURCE1_RGB                    0x8581
#define GL_SOURCE2_RGB                    0x8582
#define GL_SOURCE0_ALPHA                  0x8588
#define GL_SOURCE1_ALPHA                  0x8589
#define GL_SOURCE2_ALPHA                  0x858A
#define GL_OPERAND0_RGB                   0x8590
#define GL_OPERAND1_RGB                   0x8591
#define GL_OPERAND2_RGB                   0x8592
#define GL_OPERAND0_ALPHA                 0x8598
#define GL_OPERAND1_ALPHA                 0x8599
#define GL_OPERAND2_ALPHA                 0x859A
#define GL_RGB_SCALE                      0x8573
#define GL_ALPHA_SCALE                    0x0D1C
#define GL_ADD_SIGNED                     0x8574
#define GL_INTERPOLATE                    0x8575
#define GL_SUBTRACT                       0x84E7
#define GL_CONSTANT                       0x8576
#define GL_PRIMARY_COLOR                  0x8577
#define GL_PREVIOUS                       0x8578
#define GL_DOT3_RGB                       0x86AE
#define GL_DOT3_RGBA                      0x86AF
#define GL_DOT3_RGB_EXT                   0x8740
#define GL_DOT3_RGBA_EXT                  0x8741

#define GL_S                              0x2000
#define GL_T                              0x2001
#define GL_R                              0x2002
#define GL_Q                              0x2003
#define GL_EYE_LINEAR                     0x2400
#define GL_OBJECT_LINEAR                  0x2401
#define GL_SPHERE_MAP                     0x2402
#define GL_TEXTURE_GEN_MODE               0x2500
#define GL_OBJECT_PLANE                   0x2501
#define GL_EYE_PLANE                      0x2502
#define GL_NORMAL_MAP                     0x8511
#define GL_REFLECTION_MAP                 0x8512

/* Multitexture */
#define GL_TEXTURE0                       0x84C0
#define GL_ACTIVE_TEXTURE                 0x84E0
#define GL_CLIENT_ACTIVE_TEXTURE          0x84E1
#define GL_MAX_TEXTURE_UNITS              0x84E2
#define GL_MAX_TEXTURE_COORDS             0x8871
#define GL_MAX_TEXTURE_IMAGE_UNITS        0x8872

/* Client state / Vertex arrays / Interleaved / VBO */
#define GL_VERTEX_ARRAY                   0x8074
#define GL_NORMAL_ARRAY                   0x8075
#define GL_COLOR_ARRAY                    0x8076
#define GL_INDEX_ARRAY                    0x8077
#define GL_TEXTURE_COORD_ARRAY            0x8078
#define GL_EDGE_FLAG_ARRAY                0x8079
#define GL_SECONDARY_COLOR_ARRAY          0x845E
#define GL_FOG_COORD_ARRAY                0x8457
#define GL_VERTEX_ARRAY_POINTER           0x808E
#define GL_NORMAL_ARRAY_POINTER           0x808F
#define GL_COLOR_ARRAY_POINTER            0x8090
#define GL_INDEX_ARRAY_POINTER            0x8091
#define GL_TEXTURE_COORD_ARRAY_POINTER    0x8092
#define GL_EDGE_FLAG_ARRAY_POINTER        0x8093
#define GL_V2F                            0x2A20
#define GL_V3F                            0x2A21
#define GL_C4UB_V2F                       0x2A22
#define GL_C4UB_V3F                       0x2A23
#define GL_C3F_V3F                        0x2A24
#define GL_N3F_V3F                        0x2A25
#define GL_C4F_N3F_V3F                    0x2A26
#define GL_T2F_V3F                        0x2A27
#define GL_T4F_V4F                        0x2A28
#define GL_T2F_C4UB_V3F                   0x2A29
#define GL_T2F_C3F_V3F                    0x2A2A
#define GL_T2F_N3F_V3F                    0x2A2B
#define GL_T2F_C4F_N3F_V3F                0x2A2C
#define GL_T4F_C4F_N3F_V4F                0x2A2D

#define GL_ARRAY_BUFFER                   0x8892
#define GL_ELEMENT_ARRAY_BUFFER           0x8893
#define GL_ARRAY_BUFFER_BINDING           0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING   0x8895
#define GL_BUFFER_SIZE                    0x8764
#define GL_BUFFER_USAGE                   0x8765
#define GL_BUFFER_ACCESS                  0x88BB
#define GL_BUFFER_MAPPED                  0x88BC
#define GL_BUFFER_MAP_POINTER             0x88BD
#define GL_READ_ONLY                      0x88B8
#define GL_WRITE_ONLY                     0x88B9
#define GL_READ_WRITE                     0x88BA

/* Display lists */
#define GL_COMPILE                        0x1300
#define GL_COMPILE_AND_EXECUTE            0x1301
#define GL_LIST_BASE                      0x0B32
#define GL_LIST_INDEX                     0x0B33
#define GL_LIST_MODE                      0x0B30

/* Blend separate queries */
#define GL_BLEND_DST_RGB                  0x80C8
#define GL_BLEND_SRC_RGB                  0x80C9
#define GL_BLEND_DST_ALPHA                0x80CA
#define GL_BLEND_SRC_ALPHA                0x80CB
#define GL_BLEND_EQUATION_RGB             0x8009
#define GL_BLEND_EQUATION_ALPHA           0x883D
#define GL_BLEND_COLOR                    0x8005

/* FBO (GL_EXT_framebuffer_object) */
#define GL_FRAMEBUFFER_EXT                0x8D40
#define GL_RENDERBUFFER_EXT               0x8D41
#define GL_COLOR_ATTACHMENT0_EXT          0x8CE0
#define GL_DEPTH_ATTACHMENT_EXT           0x8D00
#define GL_STENCIL_ATTACHMENT_EXT         0x8D20
#define GL_FRAMEBUFFER_COMPLETE_EXT       0x8CD5
#define GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT 0x8CD6
#define GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT 0x8CD7
#define GL_FRAMEBUFFER_UNSUPPORTED_EXT    0x8CDD
#define GL_FRAMEBUFFER_BINDING_EXT        0x8CA6
#define GL_RENDERBUFFER_BINDING_EXT       0x8CA7
#define GL_MAX_COLOR_ATTACHMENTS_EXT      0x8CDF
#define GL_MAX_RENDERBUFFER_SIZE_EXT      0x84E8
#define GL_RENDERBUFFER_WIDTH_EXT         0x8D42
#define GL_RENDERBUFFER_HEIGHT_EXT        0x8D43
#define GL_RENDERBUFFER_INTERNAL_FORMAT_EXT 0x8D44

/* Occlusion queries (GL_ARB_occlusion_query / GL 1.5) */
#define GL_SAMPLES_PASSED                 0x8914
#define GL_QUERY_COUNTER_BITS             0x8864
#define GL_CURRENT_QUERY                  0x8865
#define GL_QUERY_RESULT                   0x8866
#define GL_QUERY_RESULT_AVAILABLE         0x8867

/* Misc queries */
#define GL_RENDER                         0x1C00
#define GL_FEEDBACK                       0x1C01
#define GL_SELECT                         0x1C02
#define GL_RENDER_MODE                    0x0C40
#define GL_MAX_ELEMENTS_VERTICES          0x80E8
#define GL_MAX_ELEMENTS_INDICES           0x80E9
#define GL_POINT_SIZE_MIN                 0x8126
#define GL_POINT_SIZE_MAX                 0x8127
#define GL_POINT_FADE_THRESHOLD_SIZE      0x8128
#define GL_POINT_DISTANCE_ATTENUATION     0x8129
#define GL_CURRENT_COLOR                  0x0B00
#define GL_CURRENT_NORMAL                 0x0B02
#define GL_CURRENT_TEXTURE_COORDS         0x0B03
#define GL_CURRENT_RASTER_POSITION        0x0B07
#define GL_CURRENT_RASTER_POSITION_VALID  0x0B08
#define GL_CURRENT_RASTER_COLOR           0x0B04
#define GL_ALIASED_POINT_SIZE_RANGE       0x846D
#define GL_SMOOTH_POINT_SIZE_RANGE        0x0B12
#define GL_ALIASED_LINE_WIDTH_RANGE       0x846E
#define GL_SMOOTH_LINE_WIDTH_RANGE        0x0B22

/* WGL ARB Pixel Format & Context Attributes */
#define WGL_NUMBER_PIXEL_FORMATS_ARB      0x2000
#define WGL_DRAW_TO_WINDOW_ARB            0x2001
#define WGL_DRAW_TO_BITMAP_ARB            0x2002
#define WGL_ACCELERATION_ARB              0x2003
#define WGL_NEED_PALETTE_ARB              0x2004
#define WGL_NEED_SYSTEM_PALETTE_ARB       0x2005
#define WGL_SWAP_LAYER_BUFFERS_ARB        0x2006
#define WGL_SWAP_METHOD_ARB               0x2007
#define WGL_NUMBER_OVERLAYS_ARB           0x2008
#define WGL_NUMBER_UNDERLAYS_ARB          0x2009
#define WGL_TRANSPARENT_ARB               0x200A
#define WGL_SHARE_DEPTH_ARB               0x200C
#define WGL_SHARE_STENCIL_ARB             0x200D
#define WGL_SHARE_ACCUM_ARB               0x200E
#define WGL_SUPPORT_GDI_ARB               0x200F
#define WGL_SUPPORT_OPENGL_ARB            0x2010
#define WGL_DOUBLE_BUFFER_ARB             0x2011
#define WGL_STEREO_ARB                    0x2012
#define WGL_PIXEL_TYPE_ARB                0x2013
#define WGL_COLOR_BITS_ARB                0x2014
#define WGL_RED_BITS_ARB                  0x2015
#define WGL_RED_SHIFT_ARB                 0x2016
#define WGL_GREEN_BITS_ARB                0x2017
#define WGL_GREEN_SHIFT_ARB               0x2018
#define WGL_BLUE_BITS_ARB                 0x2019
#define WGL_BLUE_SHIFT_ARB                0x201A
#define WGL_ALPHA_BITS_ARB                0x201B
#define WGL_ALPHA_SHIFT_ARB               0x201C
#define WGL_ACCUM_BITS_ARB                0x201D
#define WGL_ACCUM_RED_BITS_ARB            0x201E
#define WGL_ACCUM_GREEN_BITS_ARB          0x201F
#define WGL_ACCUM_BLUE_BITS_ARB           0x2020
#define WGL_ACCUM_ALPHA_BITS_ARB          0x2021
#define WGL_DEPTH_BITS_ARB                0x2022
#define WGL_STENCIL_BITS_ARB              0x2023
#define WGL_AUX_BUFFERS_ARB               0x2024
#define WGL_NO_ACCELERATION_ARB           0x2025
#define WGL_GENERIC_ACCELERATION_ARB      0x2026
#define WGL_FULL_ACCELERATION_ARB         0x2027
#define WGL_SWAP_EXCHANGE_ARB             0x2028
#define WGL_SWAP_COPY_ARB                 0x2029
#define WGL_SWAP_UNDEFINED_ARB            0x202A
#define WGL_TYPE_RGBA_ARB                 0x202B
#define WGL_TYPE_COLORINDEX_ARB           0x202C
#define WGL_SAMPLE_BUFFERS_ARB            0x2041
#define WGL_SAMPLES_ARB                   0x2042
#define WGL_CONTEXT_MAJOR_VERSION_ARB     0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB     0x2092
#define WGL_CONTEXT_LAYER_PLANE_ARB       0x2093
#define WGL_CONTEXT_FLAGS_ARB             0x2094
#define WGL_CONTEXT_PROFILE_MASK_ARB      0x9126

/* =========================================================================
 * Win98 SE OPENGL32.DLL ICD Structures (Verified 336/336 vs Stock Win98SE)
 * ========================================================================= */
#define OPENGL_VERSION_100_ENTRIES  306
#define OPENGL_VERSION_110_ENTRIES  336
#define VIOGPU_GL_DRIVER_VERSION    0x00010000UL

typedef ULONG DHGLRC;

typedef struct _GLDISPATCHTABLE {
    void      (APIENTRY *glNewList               )(GLuint, GLenum);
    void      (APIENTRY *glEndList               )(void);
    void      (APIENTRY *glCallList              )(GLuint);
    void      (APIENTRY *glCallLists             )(GLsizei, GLenum, const GLvoid *);
    void      (APIENTRY *glDeleteLists           )(GLuint, GLsizei);
    GLuint    (APIENTRY *glGenLists              )(GLsizei);
    void      (APIENTRY *glListBase              )(GLuint);
    void      (APIENTRY *glBegin                 )(GLenum);
    void      (APIENTRY *glBitmap                )(GLsizei, GLsizei, GLfloat, GLfloat, GLfloat, GLfloat, const GLubyte *);
    void      (APIENTRY *glColor3b               )(GLbyte, GLbyte, GLbyte);
    void      (APIENTRY *glColor3bv              )(const GLbyte *);
    void      (APIENTRY *glColor3d               )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glColor3dv              )(const GLdouble *);
    void      (APIENTRY *glColor3f               )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glColor3fv              )(const GLfloat *);
    void      (APIENTRY *glColor3i               )(GLint, GLint, GLint);
    void      (APIENTRY *glColor3iv              )(const GLint *);
    void      (APIENTRY *glColor3s               )(GLshort, GLshort, GLshort);
    void      (APIENTRY *glColor3sv              )(const GLshort *);
    void      (APIENTRY *glColor3ub              )(GLubyte, GLubyte, GLubyte);
    void      (APIENTRY *glColor3ubv             )(const GLubyte *);
    void      (APIENTRY *glColor3ui              )(GLuint, GLuint, GLuint);
    void      (APIENTRY *glColor3uiv             )(const GLuint *);
    void      (APIENTRY *glColor3us              )(GLushort, GLushort, GLushort);
    void      (APIENTRY *glColor3usv             )(const GLushort *);
    void      (APIENTRY *glColor4b               )(GLbyte, GLbyte, GLbyte, GLbyte);
    void      (APIENTRY *glColor4bv              )(const GLbyte *);
    void      (APIENTRY *glColor4d               )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glColor4dv              )(const GLdouble *);
    void      (APIENTRY *glColor4f               )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glColor4fv              )(const GLfloat *);
    void      (APIENTRY *glColor4i               )(GLint, GLint, GLint, GLint);
    void      (APIENTRY *glColor4iv              )(const GLint *);
    void      (APIENTRY *glColor4s               )(GLshort, GLshort, GLshort, GLshort);
    void      (APIENTRY *glColor4sv              )(const GLshort *);
    void      (APIENTRY *glColor4ub              )(GLubyte, GLubyte, GLubyte, GLubyte);
    void      (APIENTRY *glColor4ubv             )(const GLubyte *);
    void      (APIENTRY *glColor4ui              )(GLuint, GLuint, GLuint, GLuint);
    void      (APIENTRY *glColor4uiv             )(const GLuint *);
    void      (APIENTRY *glColor4us              )(GLushort, GLushort, GLushort, GLushort);
    void      (APIENTRY *glColor4usv             )(const GLushort *);
    void      (APIENTRY *glEdgeFlag              )(GLboolean);
    void      (APIENTRY *glEdgeFlagv             )(const GLboolean *);
    void      (APIENTRY *glEnd                   )(void);
    void      (APIENTRY *glIndexd                )(GLdouble);
    void      (APIENTRY *glIndexdv               )(const GLdouble *);
    void      (APIENTRY *glIndexf                )(GLfloat);
    void      (APIENTRY *glIndexfv               )(const GLfloat *);
    void      (APIENTRY *glIndexi                )(GLint);
    void      (APIENTRY *glIndexiv               )(const GLint *);
    void      (APIENTRY *glIndexs                )(GLshort);
    void      (APIENTRY *glIndexsv               )(const GLshort *);
    void      (APIENTRY *glNormal3b              )(GLbyte, GLbyte, GLbyte);
    void      (APIENTRY *glNormal3bv             )(const GLbyte *);
    void      (APIENTRY *glNormal3d              )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glNormal3dv             )(const GLdouble *);
    void      (APIENTRY *glNormal3f              )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glNormal3fv             )(const GLfloat *);
    void      (APIENTRY *glNormal3i              )(GLint, GLint, GLint);
    void      (APIENTRY *glNormal3iv             )(const GLint *);
    void      (APIENTRY *glNormal3s              )(GLshort, GLshort, GLshort);
    void      (APIENTRY *glNormal3sv             )(const GLshort *);
    void      (APIENTRY *glRasterPos2d           )(GLdouble, GLdouble);
    void      (APIENTRY *glRasterPos2dv          )(const GLdouble *);
    void      (APIENTRY *glRasterPos2f           )(GLfloat, GLfloat);
    void      (APIENTRY *glRasterPos2fv          )(const GLfloat *);
    void      (APIENTRY *glRasterPos2i           )(GLint, GLint);
    void      (APIENTRY *glRasterPos2iv          )(const GLint *);
    void      (APIENTRY *glRasterPos2s           )(GLshort, GLshort);
    void      (APIENTRY *glRasterPos2sv          )(const GLshort *);
    void      (APIENTRY *glRasterPos3d           )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glRasterPos3dv          )(const GLdouble *);
    void      (APIENTRY *glRasterPos3f           )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glRasterPos3fv          )(const GLfloat *);
    void      (APIENTRY *glRasterPos3i           )(GLint, GLint, GLint);
    void      (APIENTRY *glRasterPos3iv          )(const GLint *);
    void      (APIENTRY *glRasterPos3s           )(GLshort, GLshort, GLshort);
    void      (APIENTRY *glRasterPos3sv          )(const GLshort *);
    void      (APIENTRY *glRasterPos4d           )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glRasterPos4dv          )(const GLdouble *);
    void      (APIENTRY *glRasterPos4f           )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glRasterPos4fv          )(const GLfloat *);
    void      (APIENTRY *glRasterPos4i           )(GLint, GLint, GLint, GLint);
    void      (APIENTRY *glRasterPos4iv          )(const GLint *);
    void      (APIENTRY *glRasterPos4s           )(GLshort, GLshort, GLshort, GLshort);
    void      (APIENTRY *glRasterPos4sv          )(const GLshort *);
    void      (APIENTRY *glRectd                 )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glRectdv                )(const GLdouble *, const GLdouble *);
    void      (APIENTRY *glRectf                 )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glRectfv                )(const GLfloat *, const GLfloat *);
    void      (APIENTRY *glRecti                 )(GLint, GLint, GLint, GLint);
    void      (APIENTRY *glRectiv                )(const GLint *, const GLint *);
    void      (APIENTRY *glRects                 )(GLshort, GLshort, GLshort, GLshort);
    void      (APIENTRY *glRectsv                )(const GLshort *, const GLshort *);
    void      (APIENTRY *glTexCoord1d            )(GLdouble);
    void      (APIENTRY *glTexCoord1dv           )(const GLdouble *);
    void      (APIENTRY *glTexCoord1f            )(GLfloat);
    void      (APIENTRY *glTexCoord1fv           )(const GLfloat *);
    void      (APIENTRY *glTexCoord1i            )(GLint);
    void      (APIENTRY *glTexCoord1iv           )(const GLint *);
    void      (APIENTRY *glTexCoord1s            )(GLshort);
    void      (APIENTRY *glTexCoord1sv           )(const GLshort *);
    void      (APIENTRY *glTexCoord2d            )(GLdouble, GLdouble);
    void      (APIENTRY *glTexCoord2dv           )(const GLdouble *);
    void      (APIENTRY *glTexCoord2f            )(GLfloat, GLfloat);
    void      (APIENTRY *glTexCoord2fv           )(const GLfloat *);
    void      (APIENTRY *glTexCoord2i            )(GLint, GLint);
    void      (APIENTRY *glTexCoord2iv           )(const GLint *);
    void      (APIENTRY *glTexCoord2s            )(GLshort, GLshort);
    void      (APIENTRY *glTexCoord2sv           )(const GLshort *);
    void      (APIENTRY *glTexCoord3d            )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glTexCoord3dv           )(const GLdouble *);
    void      (APIENTRY *glTexCoord3f            )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glTexCoord3fv           )(const GLfloat *);
    void      (APIENTRY *glTexCoord3i            )(GLint, GLint, GLint);
    void      (APIENTRY *glTexCoord3iv           )(const GLint *);
    void      (APIENTRY *glTexCoord3s            )(GLshort, GLshort, GLshort);
    void      (APIENTRY *glTexCoord3sv           )(const GLshort *);
    void      (APIENTRY *glTexCoord4d            )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glTexCoord4dv           )(const GLdouble *);
    void      (APIENTRY *glTexCoord4f            )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glTexCoord4fv           )(const GLfloat *);
    void      (APIENTRY *glTexCoord4i            )(GLint, GLint, GLint, GLint);
    void      (APIENTRY *glTexCoord4iv           )(const GLint *);
    void      (APIENTRY *glTexCoord4s            )(GLshort, GLshort, GLshort, GLshort);
    void      (APIENTRY *glTexCoord4sv           )(const GLshort *);
    void      (APIENTRY *glVertex2d              )(GLdouble, GLdouble);
    void      (APIENTRY *glVertex2dv             )(const GLdouble *);
    void      (APIENTRY *glVertex2f              )(GLfloat, GLfloat);
    void      (APIENTRY *glVertex2fv             )(const GLfloat *);
    void      (APIENTRY *glVertex2i              )(GLint, GLint);
    void      (APIENTRY *glVertex2iv             )(const GLint *);
    void      (APIENTRY *glVertex2s              )(GLshort, GLshort);
    void      (APIENTRY *glVertex2sv             )(const GLshort *);
    void      (APIENTRY *glVertex3d              )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glVertex3dv             )(const GLdouble *);
    void      (APIENTRY *glVertex3f              )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glVertex3fv             )(const GLfloat *);
    void      (APIENTRY *glVertex3i              )(GLint, GLint, GLint);
    void      (APIENTRY *glVertex3iv             )(const GLint *);
    void      (APIENTRY *glVertex3s              )(GLshort, GLshort, GLshort);
    void      (APIENTRY *glVertex3sv             )(const GLshort *);
    void      (APIENTRY *glVertex4d              )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glVertex4dv             )(const GLdouble *);
    void      (APIENTRY *glVertex4f              )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glVertex4fv             )(const GLfloat *);
    void      (APIENTRY *glVertex4i              )(GLint, GLint, GLint, GLint);
    void      (APIENTRY *glVertex4iv             )(const GLint *);
    void      (APIENTRY *glVertex4s              )(GLshort, GLshort, GLshort, GLshort);
    void      (APIENTRY *glVertex4sv             )(const GLshort *);
    void      (APIENTRY *glClipPlane             )(GLenum, const GLdouble *);
    void      (APIENTRY *glColorMaterial         )(GLenum, GLenum);
    void      (APIENTRY *glCullFace              )(GLenum);
    void      (APIENTRY *glFogf                  )(GLenum, GLfloat);
    void      (APIENTRY *glFogfv                 )(GLenum, const GLfloat *);
    void      (APIENTRY *glFogi                  )(GLenum, GLint);
    void      (APIENTRY *glFogiv                 )(GLenum, const GLint *);
    void      (APIENTRY *glFrontFace             )(GLenum);
    void      (APIENTRY *glHint                  )(GLenum, GLenum);
    void      (APIENTRY *glLightf                )(GLenum, GLenum, GLfloat);
    void      (APIENTRY *glLightfv               )(GLenum, GLenum, const GLfloat *);
    void      (APIENTRY *glLighti                )(GLenum, GLenum, GLint);
    void      (APIENTRY *glLightiv               )(GLenum, GLenum, const GLint *);
    void      (APIENTRY *glLightModelf           )(GLenum, GLfloat);
    void      (APIENTRY *glLightModelfv          )(GLenum, const GLfloat *);
    void      (APIENTRY *glLightModeli           )(GLenum, GLint);
    void      (APIENTRY *glLightModeliv          )(GLenum, const GLint *);
    void      (APIENTRY *glLineStipple           )(GLint, GLushort);
    void      (APIENTRY *glLineWidth             )(GLfloat);
    void      (APIENTRY *glMaterialf             )(GLenum, GLenum, GLfloat);
    void      (APIENTRY *glMaterialfv            )(GLenum, GLenum, const GLfloat *);
    void      (APIENTRY *glMateriali             )(GLenum, GLenum, GLint);
    void      (APIENTRY *glMaterialiv            )(GLenum, GLenum, const GLint *);
    void      (APIENTRY *glPointSize             )(GLfloat);
    void      (APIENTRY *glPolygonMode           )(GLenum, GLenum);
    void      (APIENTRY *glPolygonStipple        )(const GLubyte *);
    void      (APIENTRY *glScissor               )(GLint, GLint, GLsizei, GLsizei);
    void      (APIENTRY *glShadeModel            )(GLenum);
    void      (APIENTRY *glTexParameterf         )(GLenum, GLenum, GLfloat);
    void      (APIENTRY *glTexParameterfv        )(GLenum, GLenum, const GLfloat *);
    void      (APIENTRY *glTexParameteri         )(GLenum, GLenum, GLint);
    void      (APIENTRY *glTexParameteriv        )(GLenum, GLenum, const GLint *);
    void      (APIENTRY *glTexImage1D            )(GLenum, GLint, GLint, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void      (APIENTRY *glTexImage2D            )(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
    void      (APIENTRY *glTexEnvf               )(GLenum, GLenum, GLfloat);
    void      (APIENTRY *glTexEnvfv              )(GLenum, GLenum, const GLfloat *);
    void      (APIENTRY *glTexEnvi               )(GLenum, GLenum, GLint);
    void      (APIENTRY *glTexEnviv              )(GLenum, GLenum, const GLint *);
    void      (APIENTRY *glTexGend               )(GLenum, GLenum, GLdouble);
    void      (APIENTRY *glTexGendv              )(GLenum, GLenum, const GLdouble *);
    void      (APIENTRY *glTexGenf               )(GLenum, GLenum, GLfloat);
    void      (APIENTRY *glTexGenfv              )(GLenum, GLenum, const GLfloat *);
    void      (APIENTRY *glTexGeni               )(GLenum, GLenum, GLint);
    void      (APIENTRY *glTexGeniv              )(GLenum, GLenum, const GLint *);
    void      (APIENTRY *glFeedbackBuffer        )(GLsizei, GLenum, GLfloat *);
    void      (APIENTRY *glSelectBuffer          )(GLsizei, GLuint *);
    GLint     (APIENTRY *glRenderMode            )(GLenum);
    void      (APIENTRY *glInitNames             )(void);
    void      (APIENTRY *glLoadName              )(GLuint);
    void      (APIENTRY *glPassThrough           )(GLfloat);
    void      (APIENTRY *glPopName               )(void);
    void      (APIENTRY *glPushName              )(GLuint);
    void      (APIENTRY *glDrawBuffer            )(GLenum);
    void      (APIENTRY *glClear                 )(GLbitfield);
    void      (APIENTRY *glClearAccum            )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glClearIndex            )(GLfloat);
    void      (APIENTRY *glClearColor            )(GLclampf, GLclampf, GLclampf, GLclampf);
    void      (APIENTRY *glClearStencil          )(GLint);
    void      (APIENTRY *glClearDepth            )(GLclampd);
    void      (APIENTRY *glStencilMask           )(GLuint);
    void      (APIENTRY *glColorMask             )(GLboolean, GLboolean, GLboolean, GLboolean);
    void      (APIENTRY *glDepthMask             )(GLboolean);
    void      (APIENTRY *glIndexMask             )(GLuint);
    void      (APIENTRY *glAccum                 )(GLenum, GLfloat);
    void      (APIENTRY *glDisable               )(GLenum);
    void      (APIENTRY *glEnable                )(GLenum);
    void      (APIENTRY *glFinish                )(void);
    void      (APIENTRY *glFlush                 )(void);
    void      (APIENTRY *glPopAttrib             )(void);
    void      (APIENTRY *glPushAttrib            )(GLbitfield);
    void      (APIENTRY *glMap1d                 )(GLenum, GLdouble, GLdouble, GLint, GLint, const GLdouble *);
    void      (APIENTRY *glMap1f                 )(GLenum, GLfloat, GLfloat, GLint, GLint, const GLfloat *);
    void      (APIENTRY *glMap2d                 )(GLenum, GLdouble, GLdouble, GLint, GLint, GLdouble, GLdouble, GLint, GLint, const GLdouble *);
    void      (APIENTRY *glMap2f                 )(GLenum, GLfloat, GLfloat, GLint, GLint, GLfloat, GLfloat, GLint, GLint, const GLfloat *);
    void      (APIENTRY *glMapGrid1d             )(GLint, GLdouble, GLdouble);
    void      (APIENTRY *glMapGrid1f             )(GLint, GLfloat, GLfloat);
    void      (APIENTRY *glMapGrid2d             )(GLint, GLdouble, GLdouble, GLint, GLdouble, GLdouble);
    void      (APIENTRY *glMapGrid2f             )(GLint, GLfloat, GLfloat, GLint, GLfloat, GLfloat);
    void      (APIENTRY *glEvalCoord1d           )(GLdouble);
    void      (APIENTRY *glEvalCoord1dv          )(const GLdouble *);
    void      (APIENTRY *glEvalCoord1f           )(GLfloat);
    void      (APIENTRY *glEvalCoord1fv          )(const GLfloat *);
    void      (APIENTRY *glEvalCoord2d           )(GLdouble, GLdouble);
    void      (APIENTRY *glEvalCoord2dv          )(const GLdouble *);
    void      (APIENTRY *glEvalCoord2f           )(GLfloat, GLfloat);
    void      (APIENTRY *glEvalCoord2fv          )(const GLfloat *);
    void      (APIENTRY *glEvalMesh1             )(GLenum, GLint, GLint);
    void      (APIENTRY *glEvalPoint1            )(GLint);
    void      (APIENTRY *glEvalMesh2             )(GLenum, GLint, GLint, GLint, GLint);
    void      (APIENTRY *glEvalPoint2            )(GLint, GLint);
    void      (APIENTRY *glAlphaFunc             )(GLenum, GLclampf);
    void      (APIENTRY *glBlendFunc             )(GLenum, GLenum);
    void      (APIENTRY *glLogicOp               )(GLenum);
    void      (APIENTRY *glStencilFunc           )(GLenum, GLint, GLuint);
    void      (APIENTRY *glStencilOp             )(GLenum, GLenum, GLenum);
    void      (APIENTRY *glDepthFunc             )(GLenum);
    void      (APIENTRY *glPixelZoom             )(GLfloat, GLfloat);
    void      (APIENTRY *glPixelTransferf        )(GLenum, GLfloat);
    void      (APIENTRY *glPixelTransferi        )(GLenum, GLint);
    void      (APIENTRY *glPixelStoref           )(GLenum, GLfloat);
    void      (APIENTRY *glPixelStorei           )(GLenum, GLint);
    void      (APIENTRY *glPixelMapfv            )(GLenum, GLsizei, const GLfloat *);
    void      (APIENTRY *glPixelMapuiv           )(GLenum, GLsizei, const GLuint *);
    void      (APIENTRY *glPixelMapusv           )(GLenum, GLsizei, const GLushort *);
    void      (APIENTRY *glReadBuffer            )(GLenum);
    void      (APIENTRY *glCopyPixels            )(GLint, GLint, GLsizei, GLsizei, GLenum);
    void      (APIENTRY *glReadPixels            )(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
    void      (APIENTRY *glDrawPixels            )(GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
    void      (APIENTRY *glGetBooleanv           )(GLenum, GLboolean *);
    void      (APIENTRY *glGetClipPlane          )(GLenum, GLdouble *);
    void      (APIENTRY *glGetDoublev            )(GLenum, GLdouble *);
    GLenum    (APIENTRY *glGetError              )(void);
    void      (APIENTRY *glGetFloatv             )(GLenum, GLfloat *);
    void      (APIENTRY *glGetIntegerv           )(GLenum, GLint *);
    void      (APIENTRY *glGetLightfv            )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetLightiv            )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetMapdv              )(GLenum, GLenum, GLdouble *);
    void      (APIENTRY *glGetMapfv              )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetMapiv              )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetMaterialfv         )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetMaterialiv         )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetPixelMapfv         )(GLenum, GLfloat *);
    void      (APIENTRY *glGetPixelMapuiv        )(GLenum, GLuint *);
    void      (APIENTRY *glGetPixelMapusv        )(GLenum, GLushort *);
    void      (APIENTRY *glGetPolygonStipple     )(GLubyte *);
    const GLubyte *(APIENTRY *glGetString        )(GLenum);
    void      (APIENTRY *glGetTexEnvfv           )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetTexEnviv           )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetTexGendv           )(GLenum, GLenum, GLdouble *);
    void      (APIENTRY *glGetTexGenfv           )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetTexGeniv           )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetTexImage           )(GLenum, GLint, GLenum, GLenum, GLvoid *);
    void      (APIENTRY *glGetTexParameterfv     )(GLenum, GLenum, GLfloat *);
    void      (APIENTRY *glGetTexParameteriv     )(GLenum, GLenum, GLint *);
    void      (APIENTRY *glGetTexLevelParameterfv)(GLenum, GLint, GLenum, GLfloat *);
    void      (APIENTRY *glGetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint *);
    GLboolean (APIENTRY *glIsEnabled             )(GLenum);
    GLboolean (APIENTRY *glIsList                )(GLuint);
    void      (APIENTRY *glDepthRange            )(GLclampd, GLclampd);
    void      (APIENTRY *glFrustum               )(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glLoadIdentity          )(void);
    void      (APIENTRY *glLoadMatrixf           )(const GLfloat *);
    void      (APIENTRY *glLoadMatrixd           )(const GLdouble *);
    void      (APIENTRY *glMatrixMode            )(GLenum);
    void      (APIENTRY *glMultMatrixf           )(const GLfloat *);
    void      (APIENTRY *glMultMatrixd           )(const GLdouble *);
    void      (APIENTRY *glOrtho                 )(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glPopMatrix             )(void);
    void      (APIENTRY *glPushMatrix            )(void);
    void      (APIENTRY *glRotated               )(GLdouble, GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glRotatef               )(GLfloat, GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glScaled                )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glScalef                )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glTranslated            )(GLdouble, GLdouble, GLdouble);
    void      (APIENTRY *glTranslatef            )(GLfloat, GLfloat, GLfloat);
    void      (APIENTRY *glViewport              )(GLint, GLint, GLsizei, GLsizei);
    /* OpenGL 1.1 additions (slots 306..335) */
    void      (APIENTRY *glArrayElement          )(GLint);
    void      (APIENTRY *glBindTexture           )(GLenum, GLuint);
    void      (APIENTRY *glColorPointer          )(GLint, GLenum, GLsizei, const GLvoid *);
    void      (APIENTRY *glDisableClientState    )(GLenum);
    void      (APIENTRY *glDrawArrays            )(GLenum, GLint, GLsizei);
    void      (APIENTRY *glDrawElements          )(GLenum, GLsizei, GLenum, const GLvoid *);
    void      (APIENTRY *glEdgeFlagPointer       )(GLsizei, const GLvoid *);
    void      (APIENTRY *glEnableClientState     )(GLenum);
    void      (APIENTRY *glIndexPointer          )(GLenum, GLsizei, const GLvoid *);
    void      (APIENTRY *glIndexub               )(GLubyte);
    void      (APIENTRY *glIndexubv              )(const GLubyte *);
    void      (APIENTRY *glInterleavedArrays     )(GLenum, GLsizei, const GLvoid *);
    void      (APIENTRY *glNormalPointer         )(GLenum, GLsizei, const GLvoid *);
    void      (APIENTRY *glPolygonOffset         )(GLfloat, GLfloat);
    void      (APIENTRY *glTexCoordPointer       )(GLint, GLenum, GLsizei, const GLvoid *);
    void      (APIENTRY *glVertexPointer         )(GLint, GLenum, GLsizei, const GLvoid *);
    GLboolean (APIENTRY *glAreTexturesResident   )(GLsizei, const GLuint *, GLboolean *);
    void      (APIENTRY *glCopyTexImage1D        )(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLint);
    void      (APIENTRY *glCopyTexImage2D        )(GLenum, GLint, GLenum, GLint, GLint, GLsizei, GLsizei, GLint);
    void      (APIENTRY *glCopyTexSubImage1D     )(GLenum, GLint, GLint, GLint, GLint, GLsizei);
    void      (APIENTRY *glCopyTexSubImage2D     )(GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
    void      (APIENTRY *glDeleteTextures        )(GLsizei, const GLuint *);
    void      (APIENTRY *glGenTextures           )(GLsizei, GLuint *);
    void      (APIENTRY *glGetPointerv           )(GLenum, GLvoid **);
    GLboolean (APIENTRY *glIsTexture             )(GLuint);
    void      (APIENTRY *glPrioritizeTextures    )(GLsizei, const GLuint *, const GLclampf *);
    void      (APIENTRY *glTexSubImage1D         )(GLenum, GLint, GLint, GLsizei, GLenum, GLenum, const GLvoid *);
    void      (APIENTRY *glTexSubImage2D         )(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
    void      (APIENTRY *glPopClientAttrib       )(void);
    void      (APIENTRY *glPushClientAttrib      )(GLbitfield);
} GLDISPATCHTABLE;

typedef struct _GLCLTPROCTABLE {
    int             cEntries;
    GLDISPATCHTABLE glDispatchTable;
} GLCLTPROCTABLE, *PGLCLTPROCTABLE;

typedef VOID   (APIENTRY *PFN_SETPROCTABLE)(PGLCLTPROCTABLE);
typedef VOID   (APIENTRY *PFN_SETCURRENTVALUE)(VOID *pv);
typedef VOID  *(APIENTRY *PFN_GETCURRENTVALUE)(VOID);
typedef DHGLRC (APIENTRY *PFN_GETDHGLRC)(HGLRC hrc);

/* Compile-time verification of exact Win98 SE GLCLTPROCTABLE binary size! */
typedef char vgl_assert_dispatch_size[(sizeof(GLDISPATCHTABLE) == 336 * 4) ? 1 : -1];
typedef char vgl_assert_table_size[(sizeof(GLCLTPROCTABLE) == 1348) ? 1 : -1];

/* =========================================================================
 * Driver Limits & Internal Data Structures
 * ========================================================================= */
#define VGL_MAX_TEX_UNITS      4u
#define VGL_MAX_LIGHTS         8u
#define VGL_MAX_CLIP_PLANES    6u
#define VGL_MAX_MV_STACK       32u
#define VGL_MAX_PROJ_STACK     8u
#define VGL_MAX_TEX_STACK      8u
#define VGL_MAX_ATTRIB_STACK   16u
#define VGL_MAX_CLIENT_STACK   16u
#define VGL_MAX_TEXTURES       2048u
#define VGL_MAX_VBOS           512u
#define VGL_MAX_DLISTS         2048u
#define VGL_MAX_FBOS           64u
#define VGL_MAX_RBOS           128u
#define VGL_MAX_QUERIES        64u
#define VGL_MAX_TEX_SIZE       2048u
#define VGL_MAX_MIP_LEVELS     12u

#define VGL_CB_MAX_DW          61440u
#define VGL_VB_RING_COUNT      3u
#define VGL_VB_RING_BYTES      (2u * 1024u * 1024u)
#define VGL_IB_RING_BYTES      (512u * 1024u)
#define VGL_ZOMBIE_MAX         128u

#define VGL_VS_CACHE_SIZE      64u
#define VGL_FS_CACHE_SIZE      128u
#define VGL_BLEND_CACHE_SIZE   64u
#define VGL_DSA_CACHE_SIZE     64u
#define VGL_RS_CACHE_SIZE      64u
#define VGL_SAMP_CACHE_SIZE    128u
#define VGL_SVIEW_CACHE_SIZE   128u

/* Packed streaming vertex sent to VirGL FFP VS (128 bytes = 32 floats):
 *   +0x00: pos[4]      (x, y, z, w)          -> IN[0]
 *   +0x10: norm[4]     (nx, ny, nz, fogc)    -> IN[1]
 *   +0x20: color[4]    (r, g, b, a)          -> IN[2]
 *   +0x30: sec_col[4]  (sr, sg, sb, sa)      -> IN[3]
 *   +0x40: tc0[4]      (s, t, r, q)          -> IN[4]
 *   +0x50: tc1[4]      (s, t, r, q)          -> IN[5]
 *   +0x60: tc2[4]      (s, t, r, q)          -> IN[6]
 *   +0x70: tc3[4]      (s, t, r, q)          -> IN[7]
 */
typedef struct vgl_vertex {
    float pos[4];
    float norm[4];    /* xyz = normal, w = fog coord */
    float col[4];
    float scol[4];
    float tc[VGL_MAX_TEX_UNITS][4];
} vgl_vertex_t;

/* Fixed-function texture unit state */
typedef struct vgl_tex_unit {
    uint32_t bound_1d;
    uint32_t bound_2d;
    uint32_t bound_cube;
    uint8_t  en_1d;
    uint8_t  en_2d;
    uint8_t  en_cube;
    uint8_t  pad0;

    /* TexEnv */
    GLenum   env_mode;
    float    env_color[4];
    GLenum   comb_rgb;
    GLenum   comb_alpha;
    GLenum   src_rgb[3];
    GLenum   src_alpha[3];
    GLenum   op_rgb[3];
    GLenum   op_alpha[3];
    float    rgb_scale;
    float    alpha_scale;
    float    lod_bias;

    /* TexGen (0=S, 1=T, 2=R, 3=Q) */
    uint8_t  gen_en[4];
    GLenum   gen_mode[4];
    float    gen_obj[4][4];
    float    gen_eye[4][4];

    /* Texture matrix stack (column-major 4x4) */
    float    mat_stack[VGL_MAX_TEX_STACK][16];
    uint32_t mat_top;
} vgl_tex_unit_t;

typedef struct vgl_light {
    uint8_t  enabled;
    uint8_t  pad[3];
    float    ambient[4];
    float    diffuse[4];
    float    specular[4];
    float    position[4];      /* stored in EYE space per GL spec! */
    float    spot_dir[4];      /* stored in EYE space! */
    float    spot_exp;
    float    spot_cutoff;
    float    spot_cos_cutoff;
    float    atten_const;
    float    atten_linear;
    float    atten_quad;
} vgl_light_t;

typedef struct vgl_material {
    float ambient[4];
    float diffuse[4];
    float specular[4];
    float emission[4];
    float shininess;
} vgl_material_t;

typedef struct vgl_array_ptr {
    uint8_t     enabled;
    uint8_t     pad[3];
    GLint       size;
    GLenum      type;
    GLsizei     stride;
    const void *ptr;
    GLuint      vbo;
} vgl_array_ptr_t;

typedef struct vgl_pixel_store {
    GLint   alignment;
    GLint   row_length;
    GLint   skip_pixels;
    GLint   skip_rows;
    uint8_t swap_bytes;
    uint8_t lsb_first;
    uint8_t pad[2];
} vgl_pixel_store_t;

/* Core GL render/server state (also snapshotted by glPushAttrib) */
typedef struct vgl_state {
    /* Clear */
    float    clear_color[4];
    double   clear_depth;
    GLint    clear_stencil;

    /* Color / Blend / LogicOp */
    uint8_t  blend_en;
    uint8_t  logicop_en;
    uint8_t  dither_en;
    uint8_t  color_mask[4];
    uint8_t  pad_b;
    GLenum   blend_src_rgb;
    GLenum   blend_dst_rgb;
    GLenum   blend_src_a;
    GLenum   blend_dst_a;
    GLenum   blend_eq_rgb;
    GLenum   blend_eq_a;
    float    blend_color[4];
    GLenum   logicop_mode;

    /* Depth / Alpha / Stencil */
    uint8_t  depth_test;
    uint8_t  depth_mask;
    uint8_t  alpha_test;
    uint8_t  stencil_test;
    GLenum   depth_func;
    GLenum   alpha_func;
    float    alpha_ref;
    GLenum   stencil_func[2];   /* 0=front, 1=back */
    GLint    stencil_ref[2];
    GLuint   stencil_mask[2];
    GLuint   stencil_wmask[2];
    GLenum   stencil_sfail[2];
    GLenum   stencil_dpfail[2];
    GLenum   stencil_dppass[2];

    /* Rasterizer / Viewport / Scissor */
    uint8_t  cull_en;
    uint8_t  scissor_en;
    uint8_t  poly_off_fill;
    uint8_t  poly_off_line;
    uint8_t  poly_off_point;
    uint8_t  line_smooth;
    uint8_t  point_smooth;
    uint8_t  line_stipple_en;
    uint8_t  poly_stipple_en;
    uint8_t  point_sprite_en;
    uint8_t  point_sprite_replace;
    uint8_t  pad_r;
    GLenum   cull_mode;
    GLenum   front_face;
    GLenum   poly_mode[2];      /* 0=front, 1=back */
    GLenum   shade_model;
    float    poly_off_factor;
    float    poly_off_units;
    float    line_width;
    float    point_size;
    float    point_size_min;
    float    point_size_max;
    float    point_atten[3];
    GLint    line_stipple_factor;
    GLushort line_stipple_pat;
    uint16_t pad_ls;
    GLint    vp_x, vp_y, vp_w, vp_h;
    double   depth_near, depth_far;
    GLint    sc_x, sc_y, sc_w, sc_h;

    /* Lighting & Materials */
    uint8_t  lighting_en;
    uint8_t  normalize_en;
    uint8_t  rescale_normal_en;
    uint8_t  color_mat_en;
    uint8_t  light_local_viewer;
    uint8_t  light_two_side;
    uint8_t  sep_specular;
    uint8_t  color_sum_en;
    GLenum   color_mat_face;
    GLenum   color_mat_mode;
    float    light_ambient[4];
    vgl_light_t    lights[VGL_MAX_LIGHTS];
    vgl_material_t mat[2];      /* 0=front, 1=back */

    /* Fog */
    uint8_t  fog_en;
    uint8_t  pad_f[3];
    GLenum   fog_mode;
    GLenum   fog_coord_src;
    float    fog_density;
    float    fog_start;
    float    fog_end;
    float    fog_color[4];

    /* Clip planes (stored in EYE space!) */
    uint8_t  clip_en[VGL_MAX_CLIP_PLANES];
    uint8_t  pad_c[2];
    float    clip_plane[VGL_MAX_CLIP_PLANES][4];

    /* Buffers */
    GLenum   draw_buffer;
    GLenum   read_buffer;

    /* Texture units */
    uint32_t active_tex;
    uint32_t client_active_tex;
    vgl_tex_unit_t tu[VGL_MAX_TEX_UNITS];

    /* Current vertex attributes */
    float    cur_col[4];
    float    cur_scol[4];
    float    cur_norm[3];
    float    cur_fogc;
    float    cur_tc[VGL_MAX_TEX_UNITS][4];
    uint8_t  cur_edge;
    uint8_t  pad_v[3];

    /* RasterPos / PixelZoom */
    float    rpos[4];
    float    rpos_col[4];
    uint8_t  rpos_valid;
    uint8_t  pad_rp[3];
    float    pixel_zoom_x;
    float    pixel_zoom_y;

    /* Matrix stacks */
    GLenum   matrix_mode;
    float    mv_stack[VGL_MAX_MV_STACK][16];
    uint32_t mv_top;
    float    proj_stack[VGL_MAX_PROJ_STACK][16];
    uint32_t proj_top;

    /* Pixel pack/unpack & list base */
    vgl_pixel_store_t pack;
    vgl_pixel_store_t unpack;
    GLuint   list_base;
} vgl_state_t;

typedef struct vgl_client_state {
    vgl_array_ptr_t pos;
    vgl_array_ptr_t norm;
    vgl_array_ptr_t col;
    vgl_array_ptr_t scol;
    vgl_array_ptr_t fogc;
    vgl_array_ptr_t edge;
    vgl_array_ptr_t tc[VGL_MAX_TEX_UNITS];
    GLuint          array_vbo;
    GLuint          elem_vbo;
    uint32_t        client_active_tex;
    vgl_pixel_store_t pack;
    vgl_pixel_store_t unpack;
} vgl_client_state_t;

/* Texture object */
typedef struct vgl_tex_obj {
    uint8_t  used;
    uint8_t  target_kind;      /* 0=none, 1=1D, 2=2D, 3=CUBE */
    uint8_t  gen_mipmap;
    uint8_t  compressed;
    GLuint   name;
    GLenum   internal_fmt;
    uint32_t pipe_fmt;
    uint32_t width;
    uint32_t height;
    uint32_t max_level_loaded;
    uint32_t base_level;
    uint32_t max_level;

    /* Sampler params */
    GLenum   min_filter;
    GLenum   mag_filter;
    GLenum   wrap_s;
    GLenum   wrap_t;
    GLenum   wrap_r;
    float    border_color[4];
    float    max_aniso;
    float    lod_bias;
    float    min_lod;
    float    max_lod;

    /* VirGL GPU resource (sampler views cached per-context for DrvShareLists safety!) */
    uint32_t res_id;
    uint32_t res_w;
    uint32_t res_h;
    uint32_t res_target;
    uint32_t res_pipe_fmt;
    uint32_t res_last_lvl;
    uint8_t *level_data[6][VGL_MAX_MIP_LEVELS]; /* CPU shadow for mip regen / glGetTexImage / resize */
    uint32_t level_w[6][VGL_MAX_MIP_LEVELS];
    uint32_t level_h[6][VGL_MAX_MIP_LEVELS];
    uint32_t level_bytes[6][VGL_MAX_MIP_LEVELS];
} vgl_tex_obj_t;

/* Buffer object (VBO) */
typedef struct vgl_vbo_obj {
    uint8_t  used;
    uint8_t  mapped;
    uint8_t  pad[2];
    GLuint   name;
    GLenum   usage;
    GLenum   access;
    uint32_t size;
    uint8_t *data;
} vgl_vbo_obj_t;

/* Renderbuffer & Framebuffer objects */
typedef struct vgl_rbo_obj {
    uint8_t  used;
    uint8_t  is_depth;
    uint8_t  pad[2];
    GLuint   name;
    GLenum   internal_fmt;
    uint32_t pipe_fmt;
    uint32_t width;
    uint32_t height;
    uint32_t res_id;
} vgl_rbo_obj_t;

typedef struct vgl_fbo_obj {
    uint8_t  used;
    uint8_t  pad[3];
    GLuint   name;
    uint8_t  col_is_tex;
    uint8_t  ds_is_tex;
    uint8_t  pad2[2];
    GLuint   col_id;
    uint32_t col_level;
    uint32_t col_layer;
    GLuint   ds_id;
    uint32_t ds_level;
    uint32_t ds_layer;
    uint32_t col_surf_h;
    uint32_t col_surf_res;
    uint32_t col_surf_lvl;
    uint32_t col_surf_layer;
    uint32_t ds_surf_h;
    uint32_t ds_surf_res;
    uint32_t ds_surf_lvl;
    uint32_t ds_surf_layer;
    uint32_t width;
    uint32_t height;
} vgl_fbo_obj_t;

/* Occlusion query */
typedef struct vgl_query_obj {
    uint8_t  used;
    uint8_t  active;
    uint8_t  submitted;
    uint8_t  pad;
    GLuint   name;
    uint32_t virgl_h;
    uint32_t res_id;
    uint32_t qbo_res_id;
    uint32_t *qbo_backing;
    uint32_t result;
} vgl_query_obj_t;

/* Display list command stream */
typedef struct vgl_dlist_obj {
    uint8_t  used;
    uint8_t  compiled;
    uint8_t  pad[2];
    uint32_t cap;
    uint32_t len;
    uint8_t *cmds;
} vgl_dlist_obj_t;

/* Shared object namespace (refcounted for DrvShareLists!) */
typedef struct vgl_share {
    LONG            refcount;
    CRITICAL_SECTION cs;
    vgl_tex_obj_t   def_1d;
    vgl_tex_obj_t   def_2d;
    vgl_tex_obj_t   def_cube;
    vgl_tex_obj_t  *tex;      /* [VGL_MAX_TEXTURES] */
    vgl_vbo_obj_t  *vbo;      /* [VGL_MAX_VBOS] */
    vgl_dlist_obj_t *dlist;   /* [VGL_MAX_DLISTS] */
    vgl_rbo_obj_t  *rbo;      /* [VGL_MAX_RBOS] */
    uint32_t        next_tex_id;
    uint32_t        next_vbo_id;
    uint32_t        next_rbo_id;
} vgl_share_t;

/* Shader & VirGL state caches */
typedef struct vgl_vs_key {
    uint32_t flags;        /* bits: 0=lighting, 1=norm, 2=rescale, 3=local_v, 4=two_side, 5=sep_spec, 6=cmat, 7=fog, 8=fog_coord, 9..14=clip0..5 */
    uint32_t light_mask;   /* bits 0..7 enabled lights, bits 8..15 positional, bits 16..23 spot */
    uint32_t cmat_mode;    /* 0..4 */
    uint32_t tex_gen_key[2]; /* 4 units x 4 coords x 4 bits: 0=off,1=OBJ,2=EYE,3=SPHERE,4=REFL,5=NORM */
    uint8_t  tex_active;   /* bitmask of active texture units 0..3 */
    uint8_t  tex_mat_mask; /* bitmask of non-identity texture matrices */
    uint8_t  pad[2];
} vgl_vs_key_t;

typedef struct vgl_fs_key {
    uint8_t  tex_kind[VGL_MAX_TEX_UNITS];   /* 0=off, 1=1D, 2=2D, 3=CUBE */
    uint8_t  env_mode[VGL_MAX_TEX_UNITS];   /* 0=MODULATE,1=DECAL,2=BLEND,3=REPLACE,4=ADD,5=COMBINE */
    uint8_t  tex_fmt_kind[VGL_MAX_TEX_UNITS]; /* 0=RGBA,1=RGB,2=ALPHA,3=LUM,4=LUM_ALPHA,5=INTENSITY */
    uint8_t  comb_rgb[VGL_MAX_TEX_UNITS];
    uint8_t  comb_a[VGL_MAX_TEX_UNITS];
    uint8_t  src_rgb[VGL_MAX_TEX_UNITS][3];
    uint8_t  src_a[VGL_MAX_TEX_UNITS][3];
    uint8_t  op_rgb[VGL_MAX_TEX_UNITS][3];
    uint8_t  op_a[VGL_MAX_TEX_UNITS][3];
    uint8_t  scale_rgb[VGL_MAX_TEX_UNITS];  /* 0=1x, 1=2x, 2=4x */
    uint8_t  scale_a[VGL_MAX_TEX_UNITS];
    uint8_t  fog_mode;     /* 0=off, 1=LINEAR, 2=EXP, 3=EXP2 */
    uint8_t  sep_spec;
    uint8_t  pad[2];
} vgl_fs_key_t;

typedef struct vgl_vs_entry {
    uint8_t      used;
    uint32_t     lru;
    uint32_t     handle;
    vgl_vs_key_t key;
} vgl_vs_entry_t;

typedef struct vgl_fs_entry {
    uint8_t      used;
    uint32_t     lru;
    uint32_t     handle;
    vgl_fs_key_t key;
} vgl_fs_entry_t;

typedef struct vgl_blend_entry {
    uint8_t  used;
    uint32_t lru, handle;
    uint32_t s0, s1, s2;
} vgl_blend_entry_t;

typedef struct vgl_dsa_entry {
    uint8_t  used;
    uint32_t lru, handle;
    uint32_t s0, s1, s2, alpha_ref_u32;
} vgl_dsa_entry_t;

typedef struct vgl_rs_entry {
    uint8_t  used;
    uint32_t lru, handle;
    uint32_t s0, s3, ps_u32, lw_u32, ou_u32, os_u32, sprite_en;
} vgl_rs_entry_t;

typedef struct vgl_samp_entry {
    uint8_t  used;
    uint32_t lru, handle;
    uint32_t s0, lod_bias_u32, min_lod_u32, max_lod_u32;
    uint32_t bc[4];
} vgl_samp_entry_t;

typedef struct vgl_sview_entry {
    uint8_t  used;
    uint32_t lru, handle;
    uint32_t res_id, pipe_fmt, target;
    GLenum   ifmt;
    uint32_t first_lvl, last_lvl, last_layer;
} vgl_sview_entry_t;

typedef struct vgl_zombie {
    uint32_t res_id;
    uint32_t epoch;
} vgl_zombie_t;

/* Per-context main structure */
typedef struct vgl_ctx {
    uint32_t magic;
    DHGLRC   dhglrc;
    int      pfd_index;
    int      double_buffered;
    int      has_depth;
    int      has_stencil;

    /* Current bound drawable */
    HDC      hdc;
    HWND     hwnd;
    uint32_t win_w;
    uint32_t win_h;
    uint32_t disp_w;
    uint32_t disp_h;
    int      swap_interval;
    int      fullscreen_active;
    int      scanout_bound;

    /* VxD / VirGL transport */
    HANDLE   hDev;
    uint32_t virgl_ctx_id;
    uint32_t next_obj_h;
    uint32_t pres_epoch;
    uint32_t *cb_raw;
    uint32_t *cb;
    uint32_t cb_dw;
    uint32_t fb_res_id_2d;     /* 2D desktop scanout res_id for restore */

    /* IVSHMEM VBL9 hardware VSync */
    volatile uint32_t *vbl_shm;
    uint32_t last_vbl_seq;

    /* Default framebuffer GPU resources */
    uint32_t rt_res_id;
    uint32_t rt_surf_h;
    uint32_t rt_sview_h;
    uint8_t *rt_backing;
    uint32_t rt_backing_sz;
    uint32_t ds_res_id;
    uint32_t ds_surf_h;
    uint32_t scan_res_id;      /* Fixed scanout resource for zero-reexport 1-kick fullscreen present */
    uint32_t scan_surf_h;      /* Surface view of scan_res_id for GPU gamma LUT pass */
    uint32_t rt_w, rt_h;

    /* Hardware gamma ramp (SetDeviceGammaRamp / DDIGammaRamp) GPU LUT pass */
    uint32_t gamma_lut_res;    /* 256x1 B8G8R8A8_UNORM LUT texture */
    uint32_t gamma_lut_sview;
    uint32_t gamma_samp_h;     /* LINEAR + CLAMP_TO_EDGE sampler for LUT */
    uint32_t gamma_fs_h;       /* 2-tex LUT fragment shader */
    uint8_t  gamma_valid;
    uint8_t  gamma_non_identity;
    uint8_t  gamma_pad[2];
    uint16_t gamma_ramp[3][256];
    uint16_t gamma_poll[3][256];
    uint8_t  gamma_lut8[3][256];
    uint32_t gamma_lut32[256];

    /* 1x1 dummy white texture & sampler for unbound units */
    uint32_t dummy_tex_res;
    uint32_t dummy_tex_sview;
    uint32_t dummy_samp_h;

    /* Reusable scratch staging buffer for ReadPixels / DrawPixels */
    uint32_t scratch_res_id;
    uint8_t *scratch_backing;
    uint32_t scratch_w, scratch_h;
    uint32_t scratch_fmt;

    /* Per-context TGSI/constant scratch (thread-safe!) & helper shaders */
    char    *tgsi_scratch;
    float   *vs_consts;       /* [106 * 4] floats */
    float    fs_consts[8 * 4];
    uint32_t clear_vs_h;
    uint32_t clear_fs_h;
    uint32_t bmp_fs_h;

    /* Streaming VB/IB rings (triple-buffered) */
    uint32_t vb_res[VGL_VB_RING_COUNT];
    uint8_t *vb_mem[VGL_VB_RING_COUNT];
    uint32_t vb_off[VGL_VB_RING_COUNT];
    uint32_t vb_sent[VGL_VB_RING_COUNT];
    uint32_t vb_idx;
    uint32_t ib_res[VGL_VB_RING_COUNT];
    uint8_t *ib_mem[VGL_VB_RING_COUNT];
    uint32_t ib_off[VGL_VB_RING_COUNT];
    uint32_t ib_sent[VGL_VB_RING_COUNT];
    uint32_t ib_idx;
    uint32_t ve_h;

    /* Bound VirGL handles (avoid redundant binds) */
    uint32_t cur_vs_h, cur_fs_h, cur_blend_h, cur_dsa_h, cur_rs_h, cur_ve_h;
    uint32_t cur_fb_col_h, cur_fb_ds_h;
    uint32_t cur_sview_h[VGL_MAX_TEX_UNITS];
    uint32_t cur_samp_h[VGL_MAX_TEX_UNITS];
    uint32_t lru_clock;
    uint8_t  dirty_state;
    uint8_t  dirty_vp;
    uint8_t  dirty_scissor;
    uint8_t  dirty_fb;
    uint8_t  dirty_blend_col;
    uint8_t  dirty_stencil_ref;
    uint8_t  dirty_clip;
    uint8_t  pad_d;

    /* State & shader caches */
    vgl_vs_entry_t    vs_cache[VGL_VS_CACHE_SIZE];
    vgl_fs_entry_t    fs_cache[VGL_FS_CACHE_SIZE];
    vgl_blend_entry_t blend_cache[VGL_BLEND_CACHE_SIZE];
    vgl_dsa_entry_t   dsa_cache[VGL_DSA_CACHE_SIZE];
    vgl_rs_entry_t    rs_cache[VGL_RS_CACHE_SIZE];
    vgl_samp_entry_t  samp_cache[VGL_SAMP_CACHE_SIZE];
    vgl_sview_entry_t sview_cache[VGL_SVIEW_CACHE_SIZE];
    vgl_zombie_t      zombies[VGL_ZOMBIE_MAX];
    uint32_t          zombie_n;

    /* OpenGL state */
    GLenum            gl_error;
    vgl_state_t       st;
    vgl_client_state_t cst;
    vgl_state_t      *attrib_stack;  /* allocated lazily [VGL_MAX_ATTRIB_STACK] */
    uint32_t          attrib_mask_stack[VGL_MAX_ATTRIB_STACK];
    uint32_t          attrib_top;
    vgl_client_state_t *client_stack; /* allocated lazily [VGL_MAX_CLIENT_STACK] */
    uint32_t          client_mask_stack[VGL_MAX_CLIENT_STACK];
    uint32_t          client_top;

    /* Immediate mode & batch builder */
    uint8_t           in_begin;
    uint8_t           pad_im[3];
    GLenum            begin_mode;
    vgl_vertex_t     *imm_buf;
    uint32_t          imm_cap;
    uint32_t          imm_cnt;

    /* CVA (GL_EXT_compiled_vertex_array) */
    uint8_t           cva_locked;
    uint8_t           pad_cva[3];
    GLint             cva_first;
    GLsizei           cva_count;

    /* Display list recording */
    GLuint            rec_list;
    GLenum            rec_mode; /* 0=none, GL_COMPILE, GL_COMPILE_AND_EXECUTE */
    uint32_t          list_nest;

    /* FBO & Queries (per-context container objects) */
    vgl_fbo_obj_t    *fbos;    /* [VGL_MAX_FBOS] */
    GLuint            bound_fbo;
    GLuint            bound_rbo;
    vgl_query_obj_t  *queries; /* [VGL_MAX_QUERIES] */
    GLuint            active_query;
    uint32_t          next_fbo_id;
    uint32_t          next_query_id;

    /* Shared namespace */
    vgl_share_t      *share;
} vgl_ctx_t;

#define VGL_CTX_MAGIC 0x56474C31u /* 'VGL1' */

/* ---- Freestanding CRT / Math Helpers (in viogpu_gl_virgl.c) ---- */
void     vgl_memset(void *dst, uint8_t val, uint32_t n);
void     vgl_memcpy(void *dst, const void *src, uint32_t n);
void     vgl_memmove(void *dst, const void *src, uint32_t n);
uint32_t vgl_strlen(const char *s);
int      vgl_strcmp(const char *a, const char *b);
void    *vgl_alloc(uint32_t bytes);
void    *vgl_realloc(void *ptr, uint32_t bytes);
void     vgl_free(void *ptr);
float    vgl_sqrtf(float x);
float    vgl_sinf(float x);
float    vgl_cosf(float x);
float    vgl_expf(float x);
float    vgl_powf(float base, float e);
void     vgl_dbg(vgl_ctx_t *c, const char *s);

static inline uint32_t vgl_f2u(float f) {
    union { float fv; uint32_t uv; } u;
    u.fv = f;
    return u.uv;
}

static inline float vgl_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* ---- Context / TLS / Dispatch Helpers (in viogpu_gl_icd.c) ---- */
vgl_ctx_t *vgl_get_current(void);
void       vgl_fill_dispatch_table(PGLCLTPROCTABLE tbl);
PROC       vgl_lookup_ext_proc(const char *name);
const char *vgl_get_wgl_extensions_str(void);

/* ---- VirGL 3D Backend API (in viogpu_gl_virgl.c) ---- */
int  vgl_hw_probe_virgl(void);
int  vgl_hw_init(vgl_ctx_t *c);
void vgl_hw_destroy(vgl_ctx_t *c);
void vgl_hw_set_drawable(vgl_ctx_t *c, HDC hdc, HWND hwnd);
void vgl_hw_ensure_rt(vgl_ctx_t *c);
void vgl_hw_restore_desktop_scanout(vgl_ctx_t *c);
void vgl_hw_flush(vgl_ctx_t *c, int sync);
void vgl_hw_swap_buffers(vgl_ctx_t *c, HDC hdc);
void vgl_hw_clear(vgl_ctx_t *c, GLbitfield mask);
void vgl_hw_draw_vertices(vgl_ctx_t *c, GLenum gl_mode, const vgl_vertex_t *verts, uint32_t vcount,
                          const uint32_t *indices, uint32_t icount);
void vgl_hw_upload_tex_level(vgl_ctx_t *c, vgl_tex_obj_t *t, uint32_t face, uint32_t level,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                             const uint8_t *rgba_or_comp, uint32_t data_bytes, int is_sub);
void vgl_hw_destroy_tex(vgl_ctx_t *c, vgl_tex_obj_t *t);
void vgl_hw_gen_mipmaps(vgl_ctx_t *c, vgl_tex_obj_t *t);
void vgl_hw_copy_tex_sub_image(vgl_ctx_t *c, vgl_tex_obj_t *t, uint32_t face, uint32_t level,
                               int dx, int dy, int sx, int sy, int w, int h);
void vgl_hw_read_pixels(vgl_ctx_t *c, int x, int y, int w, int h, GLenum fmt, GLenum type, void *dst);
void vgl_hw_draw_pixels(vgl_ctx_t *c, int w, int h, GLenum fmt, GLenum type, const void *src);
void vgl_hw_draw_bitmap(vgl_ctx_t *c, int w, int h, float xorig, float yorig, const uint8_t *rgba);
void vgl_hw_copy_pixels(vgl_ctx_t *c, int sx, int sy, int w, int h, GLenum type);
void vgl_hw_rbo_alloc(vgl_ctx_t *c, vgl_rbo_obj_t *rbo);
void vgl_hw_rbo_free(vgl_ctx_t *c, vgl_rbo_obj_t *rbo);
void vgl_hw_fbo_update(vgl_ctx_t *c, vgl_fbo_obj_t *fbo);
void vgl_hw_query_begin(vgl_ctx_t *c, vgl_query_obj_t *q);
void vgl_hw_query_end(vgl_ctx_t *c, vgl_query_obj_t *q);
void vgl_hw_query_get(vgl_ctx_t *c, vgl_query_obj_t *q, uint32_t *out_res, int *out_avail, int wait);
void vgl_hw_query_free(vgl_ctx_t *c, vgl_query_obj_t *q);
void vgl_hw_get_fb_dims(vgl_ctx_t *c, uint32_t *out_w, uint32_t *out_h, int *out_is_fbo);

/* ---- State / Share Helpers (in viogpu_gl_state.c) ---- */
void        vgl_state_init(vgl_ctx_t *c);
void        vgl_state_destroy(vgl_ctx_t *c);
vgl_share_t *vgl_share_create(void);
void        vgl_share_addref(vgl_share_t *sh);
void        vgl_share_release(vgl_ctx_t *c, vgl_share_t *sh);
void        vgl_set_error(vgl_ctx_t *c, GLenum err);
vgl_tex_obj_t *vgl_get_bound_tex(vgl_ctx_t *c, uint32_t unit, GLenum target);
void        vgl_mat_identity(float m[16]);
void        vgl_mat_mul(float out[16], const float a[16], const float b[16]);
int         vgl_mat_invert(float out[16], const float m[16]);
void        vgl_mat_mul_vec4(float out[4], const float m[16], const float v[4]);
void        vgl_copy_context_state(vgl_ctx_t *dst, const vgl_ctx_t *src, UINT mask);
int         vgl_is_fbo_complete(vgl_ctx_t *c, vgl_fbo_obj_t *fbo);

/* ---- Matrix / State / GL Entrypoint Declarations (in viogpu_gl_state.c) ---- */
void APIENTRY vgl_glNewList(GLuint list, GLenum mode);
void APIENTRY vgl_glEndList(void);
void APIENTRY vgl_glCallList(GLuint list);
void APIENTRY vgl_glCallLists(GLsizei n, GLenum type, const GLvoid *lists);
void APIENTRY vgl_glDeleteLists(GLuint list, GLsizei range);
GLuint APIENTRY vgl_glGenLists(GLsizei range);
void APIENTRY vgl_glListBase(GLuint base);
void APIENTRY vgl_glBegin(GLenum mode);
void APIENTRY vgl_glEnd(void);
void APIENTRY vgl_glBitmap(GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap);
void APIENTRY vgl_glEdgeFlag(GLboolean flag);
void APIENTRY vgl_glEdgeFlagv(const GLboolean *flag);
void APIENTRY vgl_glColor3b(GLbyte r, GLbyte g, GLbyte b);
void APIENTRY vgl_glColor3bv(const GLbyte *v);
void APIENTRY vgl_glColor3d(GLdouble r, GLdouble g, GLdouble b);
void APIENTRY vgl_glColor3dv(const GLdouble *v);
void APIENTRY vgl_glColor3f(GLfloat r, GLfloat g, GLfloat b);
void APIENTRY vgl_glColor3fv(const GLfloat *v);
void APIENTRY vgl_glColor3i(GLint r, GLint g, GLint b);
void APIENTRY vgl_glColor3iv(const GLint *v);
void APIENTRY vgl_glColor3s(GLshort r, GLshort g, GLshort b);
void APIENTRY vgl_glColor3sv(const GLshort *v);
void APIENTRY vgl_glColor3ub(GLubyte r, GLubyte g, GLubyte b);
void APIENTRY vgl_glColor3ubv(const GLubyte *v);
void APIENTRY vgl_glColor3ui(GLuint r, GLuint g, GLuint b);
void APIENTRY vgl_glColor3uiv(const GLuint *v);
void APIENTRY vgl_glColor3us(GLushort r, GLushort g, GLushort b);
void APIENTRY vgl_glColor3usv(const GLushort *v);
void APIENTRY vgl_glColor4b(GLbyte r, GLbyte g, GLbyte b, GLbyte a);
void APIENTRY vgl_glColor4bv(const GLbyte *v);
void APIENTRY vgl_glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a);
void APIENTRY vgl_glColor4dv(const GLdouble *v);
void APIENTRY vgl_glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void APIENTRY vgl_glColor4fv(const GLfloat *v);
void APIENTRY vgl_glColor4i(GLint r, GLint g, GLint b, GLint a);
void APIENTRY vgl_glColor4iv(const GLint *v);
void APIENTRY vgl_glColor4s(GLshort r, GLshort g, GLshort b, GLshort a);
void APIENTRY vgl_glColor4sv(const GLshort *v);
void APIENTRY vgl_glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a);
void APIENTRY vgl_glColor4ubv(const GLubyte *v);
void APIENTRY vgl_glColor4ui(GLuint r, GLuint g, GLuint b, GLuint a);
void APIENTRY vgl_glColor4uiv(const GLuint *v);
void APIENTRY vgl_glColor4us(GLushort r, GLushort g, GLushort b, GLushort a);
void APIENTRY vgl_glColor4usv(const GLushort *v);
void APIENTRY vgl_glNormal3b(GLbyte nx, GLbyte ny, GLbyte nz);
void APIENTRY vgl_glNormal3bv(const GLbyte *v);
void APIENTRY vgl_glNormal3d(GLdouble nx, GLdouble ny, GLdouble nz);
void APIENTRY vgl_glNormal3dv(const GLdouble *v);
void APIENTRY vgl_glNormal3f(GLfloat nx, GLfloat ny, GLfloat nz);
void APIENTRY vgl_glNormal3fv(const GLfloat *v);
void APIENTRY vgl_glNormal3i(GLint nx, GLint ny, GLint nz);
void APIENTRY vgl_glNormal3iv(const GLint *v);
void APIENTRY vgl_glNormal3s(GLshort nx, GLshort ny, GLshort nz);
void APIENTRY vgl_glNormal3sv(const GLshort *v);
void APIENTRY vgl_glRasterPos2d(GLdouble x, GLdouble y);
void APIENTRY vgl_glRasterPos2dv(const GLdouble *v);
void APIENTRY vgl_glRasterPos2f(GLfloat x, GLfloat y);
void APIENTRY vgl_glRasterPos2fv(const GLfloat *v);
void APIENTRY vgl_glRasterPos2i(GLint x, GLint y);
void APIENTRY vgl_glRasterPos2iv(const GLint *v);
void APIENTRY vgl_glRasterPos2s(GLshort x, GLshort y);
void APIENTRY vgl_glRasterPos2sv(const GLshort *v);
void APIENTRY vgl_glRasterPos3d(GLdouble x, GLdouble y, GLdouble z);
void APIENTRY vgl_glRasterPos3dv(const GLdouble *v);
void APIENTRY vgl_glRasterPos3f(GLfloat x, GLfloat y, GLfloat z);
void APIENTRY vgl_glRasterPos3fv(const GLfloat *v);
void APIENTRY vgl_glRasterPos3i(GLint x, GLint y, GLint z);
void APIENTRY vgl_glRasterPos3iv(const GLint *v);
void APIENTRY vgl_glRasterPos3s(GLshort x, GLshort y, GLshort z);
void APIENTRY vgl_glRasterPos3sv(const GLshort *v);
void APIENTRY vgl_glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
void APIENTRY vgl_glRasterPos4dv(const GLdouble *v);
void APIENTRY vgl_glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void APIENTRY vgl_glRasterPos4fv(const GLfloat *v);
void APIENTRY vgl_glRasterPos4i(GLint x, GLint y, GLint z, GLint w);
void APIENTRY vgl_glRasterPos4iv(const GLint *v);
void APIENTRY vgl_glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w);
void APIENTRY vgl_glRasterPos4sv(const GLshort *v);
void APIENTRY vgl_glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2);
void APIENTRY vgl_glRectdv(const GLdouble *v1, const GLdouble *v2);
void APIENTRY vgl_glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2);
void APIENTRY vgl_glRectfv(const GLfloat *v1, const GLfloat *v2);
void APIENTRY vgl_glRecti(GLint x1, GLint y1, GLint x2, GLint y2);
void APIENTRY vgl_glRectiv(const GLint *v1, const GLint *v2);
void APIENTRY vgl_glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2);
void APIENTRY vgl_glRectsv(const GLshort *v1, const GLshort *v2);
void APIENTRY vgl_glTexCoord1d(GLdouble s);
void APIENTRY vgl_glTexCoord1dv(const GLdouble *v);
void APIENTRY vgl_glTexCoord1f(GLfloat s);
void APIENTRY vgl_glTexCoord1fv(const GLfloat *v);
void APIENTRY vgl_glTexCoord1i(GLint s);
void APIENTRY vgl_glTexCoord1iv(const GLint *v);
void APIENTRY vgl_glTexCoord1s(GLshort s);
void APIENTRY vgl_glTexCoord1sv(const GLshort *v);
void APIENTRY vgl_glTexCoord2d(GLdouble s, GLdouble t);
void APIENTRY vgl_glTexCoord2dv(const GLdouble *v);
void APIENTRY vgl_glTexCoord2f(GLfloat s, GLfloat t);
void APIENTRY vgl_glTexCoord2fv(const GLfloat *v);
void APIENTRY vgl_glTexCoord2i(GLint s, GLint t);
void APIENTRY vgl_glTexCoord2iv(const GLint *v);
void APIENTRY vgl_glTexCoord2s(GLshort s, GLshort t);
void APIENTRY vgl_glTexCoord2sv(const GLshort *v);
void APIENTRY vgl_glTexCoord3d(GLdouble s, GLdouble t, GLdouble r);
void APIENTRY vgl_glTexCoord3dv(const GLdouble *v);
void APIENTRY vgl_glTexCoord3f(GLfloat s, GLfloat t, GLfloat r);
void APIENTRY vgl_glTexCoord3fv(const GLfloat *v);
void APIENTRY vgl_glTexCoord3i(GLint s, GLint t, GLint r);
void APIENTRY vgl_glTexCoord3iv(const GLint *v);
void APIENTRY vgl_glTexCoord3s(GLshort s, GLshort t, GLshort r);
void APIENTRY vgl_glTexCoord3sv(const GLshort *v);
void APIENTRY vgl_glTexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q);
void APIENTRY vgl_glTexCoord4dv(const GLdouble *v);
void APIENTRY vgl_glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void APIENTRY vgl_glTexCoord4fv(const GLfloat *v);
void APIENTRY vgl_glTexCoord4i(GLint s, GLint t, GLint r, GLint q);
void APIENTRY vgl_glTexCoord4iv(const GLint *v);
void APIENTRY vgl_glTexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q);
void APIENTRY vgl_glTexCoord4sv(const GLshort *v);
void APIENTRY vgl_glVertex2d(GLdouble x, GLdouble y);
void APIENTRY vgl_glVertex2dv(const GLdouble *v);
void APIENTRY vgl_glVertex2f(GLfloat x, GLfloat y);
void APIENTRY vgl_glVertex2fv(const GLfloat *v);
void APIENTRY vgl_glVertex2i(GLint x, GLint y);
void APIENTRY vgl_glVertex2iv(const GLint *v);
void APIENTRY vgl_glVertex2s(GLshort x, GLshort y);
void APIENTRY vgl_glVertex2sv(const GLshort *v);
void APIENTRY vgl_glVertex3d(GLdouble x, GLdouble y, GLdouble z);
void APIENTRY vgl_glVertex3dv(const GLdouble *v);
void APIENTRY vgl_glVertex3f(GLfloat x, GLfloat y, GLfloat z);
void APIENTRY vgl_glVertex3fv(const GLfloat *v);
void APIENTRY vgl_glVertex3i(GLint x, GLint y, GLint z);
void APIENTRY vgl_glVertex3iv(const GLint *v);
void APIENTRY vgl_glVertex3s(GLshort x, GLshort y, GLshort z);
void APIENTRY vgl_glVertex3sv(const GLshort *v);
void APIENTRY vgl_glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w);
void APIENTRY vgl_glVertex4dv(const GLdouble *v);
void APIENTRY vgl_glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w);
void APIENTRY vgl_glVertex4fv(const GLfloat *v);
void APIENTRY vgl_glVertex4i(GLint x, GLint y, GLint z, GLint w);
void APIENTRY vgl_glVertex4iv(const GLint *v);
void APIENTRY vgl_glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w);
void APIENTRY vgl_glVertex4sv(const GLshort *v);
void APIENTRY vgl_glClipPlane(GLenum plane, const GLdouble *eq);
void APIENTRY vgl_glColorMaterial(GLenum face, GLenum mode);
void APIENTRY vgl_glCullFace(GLenum mode);
void APIENTRY vgl_glFogf(GLenum pname, GLfloat param);
void APIENTRY vgl_glFogfv(GLenum pname, const GLfloat *params);
void APIENTRY vgl_glFogi(GLenum pname, GLint param);
void APIENTRY vgl_glFogiv(GLenum pname, const GLint *params);
void APIENTRY vgl_glFrontFace(GLenum mode);
void APIENTRY vgl_glHint(GLenum target, GLenum mode);
void APIENTRY vgl_glLightf(GLenum light, GLenum pname, GLfloat param);
void APIENTRY vgl_glLightfv(GLenum light, GLenum pname, const GLfloat *params);
void APIENTRY vgl_glLighti(GLenum light, GLenum pname, GLint param);
void APIENTRY vgl_glLightiv(GLenum light, GLenum pname, const GLint *params);
void APIENTRY vgl_glLightModelf(GLenum pname, GLfloat param);
void APIENTRY vgl_glLightModelfv(GLenum pname, const GLfloat *params);
void APIENTRY vgl_glLightModeli(GLenum pname, GLint param);
void APIENTRY vgl_glLightModeliv(GLenum pname, const GLint *params);
void APIENTRY vgl_glLineStipple(GLint factor, GLushort pattern);
void APIENTRY vgl_glLineWidth(GLfloat width);
void APIENTRY vgl_glMaterialf(GLenum face, GLenum pname, GLfloat param);
void APIENTRY vgl_glMaterialfv(GLenum face, GLenum pname, const GLfloat *params);
void APIENTRY vgl_glMateriali(GLenum face, GLenum pname, GLint param);
void APIENTRY vgl_glMaterialiv(GLenum face, GLenum pname, const GLint *params);
void APIENTRY vgl_glPointSize(GLfloat size);
void APIENTRY vgl_glPolygonMode(GLenum face, GLenum mode);
void APIENTRY vgl_glPolygonStipple(const GLubyte *mask);
void APIENTRY vgl_glScissor(GLint x, GLint y, GLsizei w, GLsizei h);
void APIENTRY vgl_glShadeModel(GLenum mode);
void APIENTRY vgl_glTexParameterf(GLenum target, GLenum pname, GLfloat param);
void APIENTRY vgl_glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params);
void APIENTRY vgl_glTexParameteri(GLenum target, GLenum pname, GLint param);
void APIENTRY vgl_glTexParameteriv(GLenum target, GLenum pname, const GLint *params);
void APIENTRY vgl_glTexImage1D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
void APIENTRY vgl_glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
void APIENTRY vgl_glTexEnvf(GLenum target, GLenum pname, GLfloat param);
void APIENTRY vgl_glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params);
void APIENTRY vgl_glTexEnvi(GLenum target, GLenum pname, GLint param);
void APIENTRY vgl_glTexEnviv(GLenum target, GLenum pname, const GLint *params);
void APIENTRY vgl_glTexGend(GLenum coord, GLenum pname, GLdouble param);
void APIENTRY vgl_glTexGendv(GLenum coord, GLenum pname, const GLdouble *params);
void APIENTRY vgl_glTexGenf(GLenum coord, GLenum pname, GLfloat param);
void APIENTRY vgl_glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params);
void APIENTRY vgl_glTexGeni(GLenum coord, GLenum pname, GLint param);
void APIENTRY vgl_glTexGeniv(GLenum coord, GLenum pname, const GLint *params);
void APIENTRY vgl_glDrawBuffer(GLenum mode);
void APIENTRY vgl_glClear(GLbitfield mask);
void APIENTRY vgl_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void APIENTRY vgl_glClearStencil(GLint s);
void APIENTRY vgl_glClearDepth(GLclampd depth);
void APIENTRY vgl_glStencilMask(GLuint mask);
void APIENTRY vgl_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void APIENTRY vgl_glDepthMask(GLboolean flag);
void APIENTRY vgl_glDisable(GLenum cap);
void APIENTRY vgl_glEnable(GLenum cap);
void APIENTRY vgl_glFinish(void);
void APIENTRY vgl_glFlush(void);
void APIENTRY vgl_glPopAttrib(void);
void APIENTRY vgl_glPushAttrib(GLbitfield mask);
void APIENTRY vgl_glAlphaFunc(GLenum func, GLclampf ref);
void APIENTRY vgl_glBlendFunc(GLenum sfactor, GLenum dfactor);
void APIENTRY vgl_glLogicOp(GLenum opcode);
void APIENTRY vgl_glStencilFunc(GLenum func, GLint ref, GLuint mask);
void APIENTRY vgl_glStencilOp(GLenum fail, GLenum zfail, GLenum zpass);
void APIENTRY vgl_glDepthFunc(GLenum func);
void APIENTRY vgl_glPixelZoom(GLfloat xfactor, GLfloat yfactor);
void APIENTRY vgl_glPixelStoref(GLenum pname, GLfloat param);
void APIENTRY vgl_glPixelStorei(GLenum pname, GLint param);
void APIENTRY vgl_glReadBuffer(GLenum mode);
void APIENTRY vgl_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type);
void APIENTRY vgl_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, GLvoid *pixels);
void APIENTRY vgl_glDrawPixels(GLsizei w, GLsizei h, GLenum fmt, GLenum type, const GLvoid *pixels);
void APIENTRY vgl_glGetBooleanv(GLenum pname, GLboolean *params);
void APIENTRY vgl_glGetClipPlane(GLenum plane, GLdouble *equation);
void APIENTRY vgl_glGetDoublev(GLenum pname, GLdouble *params);
GLenum APIENTRY vgl_glGetError(void);
void APIENTRY vgl_glGetFloatv(GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetIntegerv(GLenum pname, GLint *params);
void APIENTRY vgl_glGetLightfv(GLenum light, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetLightiv(GLenum light, GLenum pname, GLint *params);
void APIENTRY vgl_glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetMaterialiv(GLenum face, GLenum pname, GLint *params);
const GLubyte *APIENTRY vgl_glGetString(GLenum name);
void APIENTRY vgl_glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetTexEnviv(GLenum target, GLenum pname, GLint *params);
void APIENTRY vgl_glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params);
void APIENTRY vgl_glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetTexGeniv(GLenum coord, GLenum pname, GLint *params);
void APIENTRY vgl_glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels);
void APIENTRY vgl_glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetTexParameteriv(GLenum target, GLenum pname, GLint *params);
void APIENTRY vgl_glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params);
void APIENTRY vgl_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params);
GLboolean APIENTRY vgl_glIsEnabled(GLenum cap);
GLboolean APIENTRY vgl_glIsList(GLuint list);
void APIENTRY vgl_glDepthRange(GLclampd zNear, GLclampd zFar);
void APIENTRY vgl_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void APIENTRY vgl_glLoadIdentity(void);
void APIENTRY vgl_glLoadMatrixf(const GLfloat *m);
void APIENTRY vgl_glLoadMatrixd(const GLdouble *m);
void APIENTRY vgl_glMatrixMode(GLenum mode);
void APIENTRY vgl_glMultMatrixf(const GLfloat *m);
void APIENTRY vgl_glMultMatrixd(const GLdouble *m);
void APIENTRY vgl_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f);
void APIENTRY vgl_glPopMatrix(void);
void APIENTRY vgl_glPushMatrix(void);
void APIENTRY vgl_glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z);
void APIENTRY vgl_glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
void APIENTRY vgl_glScaled(GLdouble x, GLdouble y, GLdouble z);
void APIENTRY vgl_glScalef(GLfloat x, GLfloat y, GLfloat z);
void APIENTRY vgl_glTranslated(GLdouble x, GLdouble y, GLdouble z);
void APIENTRY vgl_glTranslatef(GLfloat x, GLfloat y, GLfloat z);
void APIENTRY vgl_glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void APIENTRY vgl_glArrayElement(GLint i);
void APIENTRY vgl_glBindTexture(GLenum target, GLuint texture);
void APIENTRY vgl_glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glDisableClientState(GLenum array);
void APIENTRY vgl_glDrawArrays(GLenum mode, GLint first, GLsizei count);
void APIENTRY vgl_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
void APIENTRY vgl_glEdgeFlagPointer(GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glEnableClientState(GLenum array);
void APIENTRY vgl_glIndexPointer(GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer);
void APIENTRY vgl_glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glPolygonOffset(GLfloat factor, GLfloat units);
void APIENTRY vgl_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
GLboolean APIENTRY vgl_glAreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences);
void APIENTRY vgl_glCopyTexImage1D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei w, GLint border);
void APIENTRY vgl_glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei w, GLsizei h, GLint border);
void APIENTRY vgl_glCopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y, GLsizei w);
void APIENTRY vgl_glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h);
void APIENTRY vgl_glDeleteTextures(GLsizei n, const GLuint *textures);
void APIENTRY vgl_glGenTextures(GLsizei n, GLuint *textures);
void APIENTRY vgl_glGetPointerv(GLenum pname, GLvoid **params);
GLboolean APIENTRY vgl_glIsTexture(GLuint texture);
void APIENTRY vgl_glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities);
void APIENTRY vgl_glTexSubImage1D(GLenum target, GLint level, GLint xoff, GLsizei w, GLenum fmt, GLenum type, const GLvoid *pixels);
void APIENTRY vgl_glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei w, GLsizei h, GLenum fmt, GLenum type, const GLvoid *pixels);
void APIENTRY vgl_glPopClientAttrib(void);
void APIENTRY vgl_glPushClientAttrib(GLbitfield mask);

/* GL 1.2 - 1.5 & Extension entrypoints (via DrvGetProcAddress) */
void APIENTRY vgl_glActiveTexture(GLenum texture);
void APIENTRY vgl_glClientActiveTexture(GLenum texture);
void APIENTRY vgl_glMultiTexCoord1f(GLenum target, GLfloat s);
void APIENTRY vgl_glMultiTexCoord1fv(GLenum target, const GLfloat *v);
void APIENTRY vgl_glMultiTexCoord1d(GLenum target, GLdouble s);
void APIENTRY vgl_glMultiTexCoord1dv(GLenum target, const GLdouble *v);
void APIENTRY vgl_glMultiTexCoord1i(GLenum target, GLint s);
void APIENTRY vgl_glMultiTexCoord1iv(GLenum target, const GLint *v);
void APIENTRY vgl_glMultiTexCoord1s(GLenum target, GLshort s);
void APIENTRY vgl_glMultiTexCoord1sv(GLenum target, const GLshort *v);
void APIENTRY vgl_glMultiTexCoord2f(GLenum target, GLfloat s, GLfloat t);
void APIENTRY vgl_glMultiTexCoord2fv(GLenum target, const GLfloat *v);
void APIENTRY vgl_glMultiTexCoord2d(GLenum target, GLdouble s, GLdouble t);
void APIENTRY vgl_glMultiTexCoord2dv(GLenum target, const GLdouble *v);
void APIENTRY vgl_glMultiTexCoord2i(GLenum target, GLint s, GLint t);
void APIENTRY vgl_glMultiTexCoord2iv(GLenum target, const GLint *v);
void APIENTRY vgl_glMultiTexCoord2s(GLenum target, GLshort s, GLshort t);
void APIENTRY vgl_glMultiTexCoord2sv(GLenum target, const GLshort *v);
void APIENTRY vgl_glMultiTexCoord3f(GLenum target, GLfloat s, GLfloat t, GLfloat r);
void APIENTRY vgl_glMultiTexCoord3fv(GLenum target, const GLfloat *v);
void APIENTRY vgl_glMultiTexCoord3d(GLenum target, GLdouble s, GLdouble t, GLdouble r);
void APIENTRY vgl_glMultiTexCoord3dv(GLenum target, const GLdouble *v);
void APIENTRY vgl_glMultiTexCoord3i(GLenum target, GLint s, GLint t, GLint r);
void APIENTRY vgl_glMultiTexCoord3iv(GLenum target, const GLint *v);
void APIENTRY vgl_glMultiTexCoord3s(GLenum target, GLshort s, GLshort t, GLshort r);
void APIENTRY vgl_glMultiTexCoord3sv(GLenum target, const GLshort *v);
void APIENTRY vgl_glMultiTexCoord4f(GLenum target, GLfloat s, GLfloat t, GLfloat r, GLfloat q);
void APIENTRY vgl_glMultiTexCoord4fv(GLenum target, const GLfloat *v);
void APIENTRY vgl_glMultiTexCoord4d(GLenum target, GLdouble s, GLdouble t, GLdouble r, GLdouble q);
void APIENTRY vgl_glMultiTexCoord4dv(GLenum target, const GLdouble *v);
void APIENTRY vgl_glMultiTexCoord4i(GLenum target, GLint s, GLint t, GLint r, GLint q);
void APIENTRY vgl_glMultiTexCoord4iv(GLenum target, const GLint *v);
void APIENTRY vgl_glMultiTexCoord4s(GLenum target, GLshort s, GLshort t, GLshort r, GLshort q);
void APIENTRY vgl_glMultiTexCoord4sv(GLenum target, const GLshort *v);
void APIENTRY vgl_glLockArraysEXT(GLint first, GLsizei count);
void APIENTRY vgl_glUnlockArraysEXT(void);
void APIENTRY vgl_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices);
void APIENTRY vgl_glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei primcount);
void APIENTRY vgl_glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei primcount);
void APIENTRY vgl_glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
void APIENTRY vgl_glBlendEquation(GLenum mode);
void APIENTRY vgl_glBlendEquationSeparate(GLenum modeRGB, GLenum modeAlpha);
void APIENTRY vgl_glBlendFuncSeparate(GLenum sRGB, GLenum dRGB, GLenum sA, GLenum dA);
void APIENTRY vgl_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask);
void APIENTRY vgl_glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
void APIENTRY vgl_glStencilMaskSeparate(GLenum face, GLuint mask);
void APIENTRY vgl_glSecondaryColor3f(GLfloat r, GLfloat g, GLfloat b);
void APIENTRY vgl_glSecondaryColor3fv(const GLfloat *v);
void APIENTRY vgl_glSecondaryColor3ub(GLubyte r, GLubyte g, GLubyte b);
void APIENTRY vgl_glSecondaryColor3ubv(const GLubyte *v);
void APIENTRY vgl_glSecondaryColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glFogCoordf(GLfloat coord);
void APIENTRY vgl_glFogCoordfv(const GLfloat *coord);
void APIENTRY vgl_glFogCoordd(GLdouble coord);
void APIENTRY vgl_glFogCoorddv(const GLdouble *coord);
void APIENTRY vgl_glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *ptr);
void APIENTRY vgl_glPointParameterf(GLenum pname, GLfloat param);
void APIENTRY vgl_glPointParameterfv(GLenum pname, const GLfloat *params);
void APIENTRY vgl_glPointParameteri(GLenum pname, GLint param);
void APIENTRY vgl_glPointParameteriv(GLenum pname, const GLint *params);
void APIENTRY vgl_glLoadTransposeMatrixf(const GLfloat *m);
void APIENTRY vgl_glLoadTransposeMatrixd(const GLdouble *m);
void APIENTRY vgl_glMultTransposeMatrixf(const GLfloat *m);
void APIENTRY vgl_glMultTransposeMatrixd(const GLdouble *m);
void APIENTRY vgl_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei w, GLsizei h, GLint border, GLsizei imageSize, const GLvoid *data);
void APIENTRY vgl_glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei w, GLsizei h, GLenum format, GLsizei imageSize, const GLvoid *data);
void APIENTRY vgl_glGenBuffers(GLsizei n, GLuint *buffers);
void APIENTRY vgl_glDeleteBuffers(GLsizei n, const GLuint *buffers);
void APIENTRY vgl_glBindBuffer(GLenum target, GLuint buffer);
GLboolean APIENTRY vgl_glIsBuffer(GLuint buffer);
void APIENTRY vgl_glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage);
void APIENTRY vgl_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data);
void APIENTRY vgl_glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data);
void *APIENTRY vgl_glMapBuffer(GLenum target, GLenum access);
GLboolean APIENTRY vgl_glUnmapBuffer(GLenum target);
void APIENTRY vgl_glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params);
void APIENTRY vgl_glGetBufferPointerv(GLenum target, GLenum pname, GLvoid **params);
void APIENTRY vgl_glGenQueries(GLsizei n, GLuint *ids);
void APIENTRY vgl_glDeleteQueries(GLsizei n, const GLuint *ids);
GLboolean APIENTRY vgl_glIsQuery(GLuint id);
void APIENTRY vgl_glBeginQuery(GLenum target, GLuint id);
void APIENTRY vgl_glEndQuery(GLenum target);
void APIENTRY vgl_glGetQueryiv(GLenum target, GLenum pname, GLint *params);
void APIENTRY vgl_glGetQueryObjectiv(GLuint id, GLenum pname, GLint *params);
void APIENTRY vgl_glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint *params);
void APIENTRY vgl_glGenFramebuffersEXT(GLsizei n, GLuint *framebuffers);
void APIENTRY vgl_glDeleteFramebuffersEXT(GLsizei n, const GLuint *framebuffers);
void APIENTRY vgl_glBindFramebufferEXT(GLenum target, GLuint framebuffer);
GLboolean APIENTRY vgl_glIsFramebufferEXT(GLuint framebuffer);
GLenum APIENTRY vgl_glCheckFramebufferStatusEXT(GLenum target);
void APIENTRY vgl_glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
void APIENTRY vgl_glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum rbtarget, GLuint renderbuffer);
void APIENTRY vgl_glGenRenderbuffersEXT(GLsizei n, GLuint *renderbuffers);
void APIENTRY vgl_glDeleteRenderbuffersEXT(GLsizei n, const GLuint *renderbuffers);
void APIENTRY vgl_glBindRenderbufferEXT(GLenum target, GLuint renderbuffer);
GLboolean APIENTRY vgl_glIsRenderbufferEXT(GLuint renderbuffer);
void APIENTRY vgl_glRenderbufferStorageEXT(GLenum target, GLenum internalformat, GLsizei w, GLsizei h);
void APIENTRY vgl_glGetRenderbufferParameterivEXT(GLenum target, GLenum pname, GLint *params);
void APIENTRY vgl_glGenerateMipmapEXT(GLenum target);

#endif /* VIOGPU_GL_H */
