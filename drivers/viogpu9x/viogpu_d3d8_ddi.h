/*
 * viogpu_d3d8_ddi.h - Self-contained DirectX 8.0/8.1 DDI Definitions for viogpu9x
 *
 * Avoids header collisions between MinGW's <d3d.h>/<d3dhal.h> (DX7) and <d3d8.h>.
 * Every struct layout, constant, and byte size is verified against the Microsoft
 * Windows DDK / DX8.1 DDI headers (ddrawi.h, d3dhal.h, d3d8caps.h, d3d8types.h).
 */
#ifndef VIOGPU_D3D8_DDI_H
#define VIOGPU_D3D8_DDI_H

#include <stdint.h>

/* ============================================================================
 * DirectDraw / GetDriverInfo2 Handshake Flags & Structures
 * ============================================================================ */
#ifndef DDHALINFO_GETDRIVERINFO2
#define DDHALINFO_GETDRIVERINFO2        0x00000008UL
#endif

#ifndef DDSCAPS2_INDEXBUFFER
#define DDSCAPS2_INDEXBUFFER            0x04000000UL /* DDSCAPS2_RESERVED3 */
#endif
#ifndef MY_DDSCAPS2_VOLUME
#define MY_DDSCAPS2_VOLUME              0x00200000UL
#endif

#ifndef DDPF_NOVEL_TEXTURE_FORMAT
#define DDPF_NOVEL_TEXTURE_FORMAT       0x00100000UL
#endif
#ifndef DDPF_D3DFORMAT
#define DDPF_D3DFORMAT                  0x00200000UL
#endif

/* D3DFORMAT_OP_* flags (stored in DDPIXELFORMAT::dwOperations = dwRBitMask union slot) */
#define MY_D3DFORMAT_OP_TEXTURE                             0x00000001UL
#define MY_D3DFORMAT_OP_VOLUMETEXTURE                       0x00000002UL
#define MY_D3DFORMAT_OP_CUBETEXTURE                         0x00000004UL
#define MY_D3DFORMAT_OP_OFFSCREEN_RENDERTARGET              0x00000008UL
#define MY_D3DFORMAT_OP_SAME_FORMAT_RENDERTARGET            0x00000010UL
#define MY_D3DFORMAT_OP_ZSTENCIL                            0x00000040UL
#define MY_D3DFORMAT_OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH 0x00000080UL
#define MY_D3DFORMAT_OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET 0x00000100UL
#define MY_D3DFORMAT_OP_DISPLAYMODE                         0x00000400UL
#define MY_D3DFORMAT_OP_3DACCELERATION                      0x00000800UL
#define MY_D3DFORMAT_OP_PIXELSIZE                           0x00001000UL
#define MY_D3DFORMAT_OP_CONVERT_TO_ARGB                     0x00002000UL
#define MY_D3DFORMAT_OP_OFFSCREENPLAIN                      0x00004000UL
#define MY_D3DFORMAT_OP_SRGBREAD                            0x00008000UL
#define MY_D3DFORMAT_OP_BUMPMAP                             0x00010000UL
#define MY_D3DFORMAT_OP_NOFILTER                            0x00040000UL

/* GUID_GetDriverInfo2 == GUID_DDStereoMode: {F828169C-A8E8-11D2-A1F2-00A0C983EAF6} */
#define MY_D3DGDI2_MAGIC                    0xFFFFFFFFUL
#define MY_D3DGDI2_TYPE_GETD3DCAPS8         0x00000001UL
#define MY_D3DGDI2_TYPE_GETFORMATCOUNT      0x00000002UL
#define MY_D3DGDI2_TYPE_GETFORMAT           0x00000003UL
#define MY_D3DGDI2_TYPE_DXVERSION           0x00000004UL
#define MY_D3DGDI2_TYPE_GETD3DCAPS9         0x00000010UL

/* ============================================================================
 * D3DFORMAT Values (exact d3d8types.h enumeration)
 * ============================================================================ */
#define MY_D3DFMT_UNKNOWN        0UL
#define MY_D3DFMT_R8G8B8         20UL
#define MY_D3DFMT_A8R8G8B8       21UL
#define MY_D3DFMT_X8R8G8B8       22UL
#define MY_D3DFMT_R5G6B5         23UL
#define MY_D3DFMT_X1R5G5B5       24UL
#define MY_D3DFMT_A1R5G5B5       25UL
#define MY_D3DFMT_A4R4G4B4       26UL
#define MY_D3DFMT_R3G3B2         27UL
#define MY_D3DFMT_A8             28UL
#define MY_D3DFMT_A8R3G3B2       29UL
#define MY_D3DFMT_X4R4G4B4       30UL
#define MY_D3DFMT_A2B10G10R10    31UL
#define MY_D3DFMT_G16R16         34UL
#define MY_D3DFMT_A8P8           40UL
#define MY_D3DFMT_P8             41UL
#define MY_D3DFMT_L8             50UL
#define MY_D3DFMT_A8L8           51UL
#define MY_D3DFMT_A4L4           52UL
#define MY_D3DFMT_V8U8           60UL
#define MY_D3DFMT_L6V5U5         61UL
#define MY_D3DFMT_X8L8V8U8       62UL
#define MY_D3DFMT_Q8W8V8U8       63UL
#define MY_D3DFMT_V16U16         64UL
#define MY_D3DFMT_W11V11U10      65UL
#define MY_D3DFMT_A2W10V10U10    67UL
#define MY_D3DFMT_UYVY           0x59565955UL
#define MY_D3DFMT_YUY2           0x32595559UL
#define MY_D3DFMT_DXT1           0x31545844UL
#define MY_D3DFMT_DXT2           0x32545844UL
#define MY_D3DFMT_DXT3           0x33545844UL
#define MY_D3DFMT_DXT4           0x34545844UL
#define MY_D3DFMT_DXT5           0x35545844UL
#define MY_D3DFMT_D16_LOCKABLE   70UL
#define MY_D3DFMT_D32            71UL
#define MY_D3DFMT_D15S1          73UL
#define MY_D3DFMT_D24S8          75UL
#define MY_D3DFMT_D24X8          77UL
#define MY_D3DFMT_D24X4S4        79UL
#define MY_D3DFMT_D16            80UL
#define MY_D3DFMT_VERTEXDATA     100UL
#define MY_D3DFMT_INDEX16        101UL
#define MY_D3DFMT_INDEX32        102UL

/* ============================================================================
 * DX8 Render States, TSS, Ops, Args, FVF & Shader Tokens (Phases 1-4)
 * ============================================================================ */
#define MY_D3DRS_POINTSIZE                  154u
#define MY_D3DRS_POINTSIZE_MIN              155u
#define MY_D3DRS_POINTSPRITEENABLE          156u
#define MY_D3DRS_POINTSCALEENABLE           157u
#define MY_D3DRS_POINTSCALE_A               158u
#define MY_D3DRS_POINTSCALE_B               159u
#define MY_D3DRS_POINTSCALE_C               160u
#define MY_D3DRS_MULTISAMPLEANTIALIAS       161u
#define MY_D3DRS_MULTISAMPLEMASK            162u
#define MY_D3DRS_PATCHEDGESTYLE             163u
#define MY_D3DRS_PATCHSEGMENTS              164u
#define MY_D3DRS_DEBUGMONITORTOKEN          165u
#define MY_D3DRS_POINTSIZE_MAX              166u
#define MY_D3DRS_INDEXEDVERTEXBLENDENABLE   167u
#define MY_D3DRS_COLORWRITEENABLE           168u
#define MY_D3DRS_TWEENFACTOR                170u
#define MY_D3DRS_BLENDOP                    171u
#define MY_D3DRS_POSITIONORDER              172u
#define MY_D3DRS_NORMALORDER                173u

/* DX8 Texture Stage States, Ops, Args & Filter Modes */
#define MY_D3DTSS_MAXANISOTROPY             21u
#define MY_D3DTSS_ADDRESSW                  25u
#define MY_D3DTSS_COLORARG0                 26u
#define MY_D3DTSS_ALPHAARG0                 27u
#define MY_D3DTSS_RESULTARG                 28u

#define MY_D3DTOP_MULTIPLYADD               25u
#define MY_D3DTOP_LERP                      26u
#define MY_D3DTA_TEMP                       5u
#define MY_D3DTEXF_ANISOTROPIC              3u

/* DX8 FVF Bits */
#define MY_D3DFVF_PSIZE                     0x00000020UL
#define MY_D3DFVF_LASTBETA_UBYTE4           0x00001000UL

#define MY_D3DCOLORWRITEENABLE_RED          (1UL << 0)
#define MY_D3DCOLORWRITEENABLE_GREEN        (1UL << 1)
#define MY_D3DCOLORWRITEENABLE_BLUE         (1UL << 2)
#define MY_D3DCOLORWRITEENABLE_ALPHA        (1UL << 3)
#define MY_D3DCOLORWRITEENABLE_ALL          0x0FUL

#define MY_D3DBLENDOP_ADD                   1UL
#define MY_D3DBLENDOP_SUBTRACT              2UL
#define MY_D3DBLENDOP_REVSUBTRACT           3UL
#define MY_D3DBLENDOP_MIN                   4UL
#define MY_D3DBLENDOP_MAX                   5UL

/* ============================================================================
 * DX8 Vertex Declaration (D3DVSD_*) Tokens, Registers & Data Types
 * ============================================================================ */
#define MY_D3DVSD_TOKENTYPESHIFT            29u
#define MY_D3DVSD_TOKENTYPEMASK             (0x7u << 29)
#define MY_D3DVSD_TOKEN_NOP                 0u
#define MY_D3DVSD_TOKEN_STREAM              1u
#define MY_D3DVSD_TOKEN_STREAMDATA          2u
#define MY_D3DVSD_TOKEN_TESSELLATOR         3u
#define MY_D3DVSD_TOKEN_CONSTMEM            4u
#define MY_D3DVSD_TOKEN_EXT                 5u
#define MY_D3DVSD_TOKEN_END                 7u

#define MY_D3DVSD_STREAMNUMBERMASK          0x0Fu
#define MY_D3DVSD_STREAMTESSMASK            (1u << 28)
#define MY_D3DVSD_DATALOADTYPEMASK          (1u << 28) /* 1 = SKIP, 0 = REG */
#define MY_D3DVSD_VERTEXREGMASK             0x1Fu
#define MY_D3DVSD_DATATYPESHIFT             16u
#define MY_D3DVSD_DATATYPEMASK              (0xFu << 16)
#define MY_D3DVSD_SKIPCOUNTSHIFT            16u
#define MY_D3DVSD_SKIPCOUNTMASK             (0xFu << 16)
#define MY_D3DVSD_CONSTADDRESSMASK          0x7Fu
#define MY_D3DVSD_CONSTCOUNTSHIFT           25u
#define MY_D3DVSD_CONSTCOUNTMASK            (0xFu << 25)
#define MY_D3DVSD_EXTCOUNTSHIFT             24u
#define MY_D3DVSD_EXTCOUNTMASK              (0x1Fu << 24)

#define MY_D3DVSDT_FLOAT1                   0x00u
#define MY_D3DVSDT_FLOAT2                   0x01u
#define MY_D3DVSDT_FLOAT3                   0x02u
#define MY_D3DVSDT_FLOAT4                   0x03u
#define MY_D3DVSDT_D3DCOLOR                 0x04u
#define MY_D3DVSDT_UBYTE4                   0x05u
#define MY_D3DVSDT_SHORT2                   0x06u
#define MY_D3DVSDT_SHORT4                   0x07u

#define MY_D3DVSDE_POSITION                 0u
#define MY_D3DVSDE_BLENDWEIGHT              1u
#define MY_D3DVSDE_BLENDINDICES             2u
#define MY_D3DVSDE_NORMAL                   3u
#define MY_D3DVSDE_PSIZE                    4u
#define MY_D3DVSDE_DIFFUSE                  5u
#define MY_D3DVSDE_SPECULAR                 6u
#define MY_D3DVSDE_TEXCOORD0                7u
#define MY_D3DVSDE_TEXCOORD1                8u
#define MY_D3DVSDE_TEXCOORD2                9u
#define MY_D3DVSDE_TEXCOORD3                10u
#define MY_D3DVSDE_TEXCOORD4                11u
#define MY_D3DVSDE_TEXCOORD5                12u
#define MY_D3DVSDE_TEXCOORD6                13u
#define MY_D3DVSDE_TEXCOORD7                14u
#define MY_D3DVSDE_POSITION2                15u
#define MY_D3DVSDE_NORMAL2                  16u

/* ============================================================================
 * DX8 Vertex & Pixel Shader Bytecode Tokens (vs_1_1 & ps_1_1..ps_1_4)
 * ============================================================================ */
#define MY_D3DVS_VERSION(maj, min)          (0xFFFE0000UL | (((uint32_t)(maj) & 0xFFu) << 8) | ((uint32_t)(min) & 0xFFu))
#define MY_D3DPS_VERSION(maj, min)          (0xFFFF0000UL | (((uint32_t)(maj) & 0xFFu) << 8) | ((uint32_t)(min) & 0xFFu))
#define MY_D3DSI_OPCODE_MASK                0x0000FFFFUL
#define MY_D3DSI_COISSUE                    0x40000000UL
#define MY_D3DSI_COMMENTSIZE_SHIFT          16u
#define MY_D3DSI_COMMENTSIZE_MASK           (0x7FFFUL << 16)

#define MY_D3DSIO_NOP                       0u
#define MY_D3DSIO_MOV                       1u
#define MY_D3DSIO_ADD                       2u
#define MY_D3DSIO_SUB                       3u
#define MY_D3DSIO_MAD                       4u
#define MY_D3DSIO_MUL                       5u
#define MY_D3DSIO_RCP                       6u
#define MY_D3DSIO_RSQ                       7u
#define MY_D3DSIO_DP3                       8u
#define MY_D3DSIO_DP4                       9u
#define MY_D3DSIO_MIN                       10u
#define MY_D3DSIO_MAX                       11u
#define MY_D3DSIO_SLT                       12u
#define MY_D3DSIO_SGE                       13u
#define MY_D3DSIO_EXP                       14u
#define MY_D3DSIO_LOG                       15u
#define MY_D3DSIO_LIT                       16u
#define MY_D3DSIO_DST                       17u
#define MY_D3DSIO_LRP                       18u
#define MY_D3DSIO_FRC                       19u
#define MY_D3DSIO_M4x4                      20u
#define MY_D3DSIO_M4x3                      21u
#define MY_D3DSIO_M3x4                      22u
#define MY_D3DSIO_M3x3                      23u
#define MY_D3DSIO_M3x2                      24u
#define MY_D3DSIO_TEXCOORD                  64u
#define MY_D3DSIO_TEXKILL                   65u
#define MY_D3DSIO_TEX                       66u
#define MY_D3DSIO_TEXBEM                    67u
#define MY_D3DSIO_TEXBEML                   68u
#define MY_D3DSIO_TEXREG2AR                 69u
#define MY_D3DSIO_TEXREG2GB                 70u
#define MY_D3DSIO_TEXM3x2PAD                71u
#define MY_D3DSIO_TEXM3x2TEX                72u
#define MY_D3DSIO_TEXM3x3PAD                73u
#define MY_D3DSIO_TEXM3x3TEX                74u
#define MY_D3DSIO_TEXM3x3DIFF               75u
#define MY_D3DSIO_TEXM3x3SPEC               76u
#define MY_D3DSIO_TEXM3x3VSPEC              77u
#define MY_D3DSIO_EXPP                      78u
#define MY_D3DSIO_LOGP                      79u
#define MY_D3DSIO_CND                       80u
#define MY_D3DSIO_DEF                       81u
#define MY_D3DSIO_TEXREG2RGB                82u
#define MY_D3DSIO_TEXDP3TEX                 83u
#define MY_D3DSIO_TEXM3x2DEPTH              84u
#define MY_D3DSIO_TEXDP3                    85u
#define MY_D3DSIO_TEXM3x3                   86u
#define MY_D3DSIO_TEXDEPTH                  87u
#define MY_D3DSIO_CMP                       88u
#define MY_D3DSIO_BEM                       89u
#define MY_D3DSIO_PHASE                     0xFFFDu
#define MY_D3DSIO_COMMENT                   0xFFFEu
#define MY_D3DSIO_END                       0xFFFFu

#define MY_D3DSP_REGNUM_MASK                0x000007FFUL
#define MY_D3DSP_REGTYPE_SHIFT              28u
#define MY_D3DSP_REGTYPE_MASK               (0x7UL << 28)
#define MY_D3DSPR_TEMP                      0u
#define MY_D3DSPR_INPUT                     1u
#define MY_D3DSPR_CONST                     2u
#define MY_D3DSPR_ADDR                      3u
#define MY_D3DSPR_TEXTURE                   3u
#define MY_D3DSPR_RASTOUT                   4u
#define MY_D3DSPR_ATTROUT                   5u
#define MY_D3DSPR_TEXCRDOUT                 6u

#define MY_D3DSRO_POSITION                  0u
#define MY_D3DSRO_FOG                       1u
#define MY_D3DSRO_POINT_SIZE                2u

#define MY_D3DSP_WRITEMASK_0                0x00010000UL
#define MY_D3DSP_WRITEMASK_1                0x00020000UL
#define MY_D3DSP_WRITEMASK_2                0x00040000UL
#define MY_D3DSP_WRITEMASK_3                0x00080000UL
#define MY_D3DSP_WRITEMASK_ALL              0x000F0000UL

#define MY_D3DSP_DSTMOD_SHIFT               20u
#define MY_D3DSP_DSTMOD_MASK                (0xFUL << 20)
#define MY_D3DSPDM_SATURATE                 (1UL << 20)

#define MY_D3DSP_DSTSHIFT_SHIFT             24u
#define MY_D3DSP_DSTSHIFT_MASK              (0xFUL << 24)

#define MY_D3DVS_ADDRESSMODE_RELATIVE       (1UL << 13)
#define MY_D3DSP_SWIZZLE_SHIFT              16u
#define MY_D3DSP_SWIZZLE_MASK               (0xFFUL << 16)
#define MY_D3DSP_SRCMOD_SHIFT               24u
#define MY_D3DSP_SRCMOD_MASK                (0xFUL << 24)
#define MY_D3DSPSM_NONE                     0u
#define MY_D3DSPSM_NEG                      1u
#define MY_D3DSPSM_BIAS                     2u
#define MY_D3DSPSM_BIASNEG                  3u
#define MY_D3DSPSM_SIGN                     4u
#define MY_D3DSPSM_SIGNNEG                  5u
#define MY_D3DSPSM_COMP                     6u
#define MY_D3DSPSM_X2                       7u
#define MY_D3DSPSM_X2NEG                    8u
#define MY_D3DSPSM_DZ                       9u
#define MY_D3DSPSM_DW                       10u

/* ============================================================================
 * DX8 Capability Bits (exact d3d8caps.h & DDK d3dhal.h)
 * ============================================================================ */
#define MY_D3DCAPS_READ_SCANLINE                  0x00020000UL

#define MY_D3DCAPS2_FULLSCREENGAMMA               0x00020000UL
#define MY_D3DCAPS2_CANRENDERWINDOWED             0x00080000UL
#define MY_D3DCAPS2_CANCALIBRATEGAMMA             0x00100000UL
#define MY_DDCAPS2_FLIPINTERVAL                   0x00200000UL
#define MY_DDCAPS2_FLIPNOVSYNC                    0x00400000UL
#define MY_D3DCAPS2_CANMANAGERESOURCE             0x10000000UL
#define MY_D3DCAPS2_DYNAMICTEXTURES               0x20000000UL

#define MY_D3DCAPS3_ALPHA_FULLSCREEN_FLIP_OR_DISCARD 0x00000020UL

#define MY_D3DPRESENT_INTERVAL_DEFAULT            0x00000000UL
#define MY_D3DPRESENT_INTERVAL_ONE                0x00000001UL
#define MY_D3DPRESENT_INTERVAL_IMMEDIATE          0x80000000UL

#define MY_D3DCURSORCAPS_COLOR                    0x00000001UL

/* DDK-only DevCaps (d3dhal.h) for HW VB/IB & SubVolumeLock */
#define MY_D3DDEVCAPS_PUREDEVICE                  0x00100000UL
#define MY_D3DDEVCAPS_HWVERTEXBUFFER              0x02000000UL
#define MY_D3DDEVCAPS_HWINDEXBUFFER               0x04000000UL
#define MY_D3DDEVCAPS_SUBVOLUMELOCK               0x08000000UL

#define MY_D3DPTADDRESSCAPS_MIRRORONCE            0x00000020UL
#define MY_D3DCLEAR_COMPUTERECTS                  0x00000008UL

/* DX8 PrimitiveMiscCaps additions */
#define MY_D3DPMISCCAPS_COLORWRITEENABLE          0x00000080UL
#define MY_D3DPMISCCAPS_CLIPPLANESCALEDPOINTS     0x00000100UL
#define MY_D3DPMISCCAPS_CLIPTLVERTS               0x00000200UL
#define MY_D3DPMISCCAPS_TSSARGTEMP                0x00000400UL
#define MY_D3DPMISCCAPS_BLENDOP                   0x00000800UL

/* DX8 RasterCaps additions */
#define MY_D3DPRASTERCAPS_COLORPERSPECTIVE        0x00400000UL

/* DX8 TextureCaps additions (exact d3d8caps.h bits!) */
#define MY_D3DPTEXTURECAPS_VOLUMEMAP              0x00002000UL
#define MY_D3DPTEXTURECAPS_MIPMAP                 0x00004000UL
#define MY_D3DPTEXTURECAPS_MIPVOLUMEMAP           0x00008000UL
#define MY_D3DPTEXTURECAPS_MIPCUBEMAP             0x00010000UL
#define MY_D3DPTEXTURECAPS_CUBEMAP_POW2           0x00020000UL
#define MY_D3DPTEXTURECAPS_VOLUMEMAP_POW2         0x00040000UL

/* DX8 TextureFilterCaps (d3d8caps.h) */
#define MY_D3DPTFILTERCAPS_MINFPOINT              0x00000100UL
#define MY_D3DPTFILTERCAPS_MINFLINEAR             0x00000200UL
#define MY_D3DPTFILTERCAPS_MINFANISOTROPIC        0x00000400UL
#define MY_D3DPTFILTERCAPS_MIPFPOINT              0x00010000UL
#define MY_D3DPTFILTERCAPS_MIPFLINEAR             0x00020000UL
#define MY_D3DPTFILTERCAPS_MAGFPOINT              0x01000000UL
#define MY_D3DPTFILTERCAPS_MAGFLINEAR             0x02000000UL
#define MY_D3DPTFILTERCAPS_MAGFANISOTROPIC        0x04000000UL

/* DX8 TextureOpCaps additions */
#define MY_D3DPTEXOPCAPS_MULTIPLYADD              0x01000000UL
#define MY_D3DPTEXOPCAPS_LERP                     0x02000000UL

/* DX8 LineCaps */
#define MY_D3DLINECAPS_TEXTURE                    0x00000001UL
#define MY_D3DLINECAPS_ZTEST                      0x00000002UL
#define MY_D3DLINECAPS_BLEND                      0x00000004UL
#define MY_D3DLINECAPS_ALPHACMP                   0x00000008UL
#define MY_D3DLINECAPS_FOG                        0x00000010UL

/* DX8 FVFCaps / VertexProcessingCaps */
#define MY_D3DFVFCAPS_DONOTSTRIPELEMENTS          0x00080000UL
#define MY_D3DFVFCAPS_PSIZE                       0x00100000UL
#define MY_D3DVTXPCAPS_VERTEXFOG                  0x00000004UL
#define MY_D3DVTXPCAPS_TWEENING                   0x00000040UL
#define MY_D3DVTXPCAPS_NO_VSDT_UBYTE4             0x00000080UL

/* ============================================================================
 * DX8 DP2 Opcodes (45..67, exact d3dhal.h values)
 * ============================================================================ */
#define MY_D3DDP2OP_CREATEVERTEXSHADER            45u
#define MY_D3DDP2OP_DELETEVERTEXSHADER            46u
#define MY_D3DDP2OP_SETVERTEXSHADER               47u
#define MY_D3DDP2OP_SETVERTEXSHADERCONST          48u
#define MY_D3DDP2OP_SETSTREAMSOURCE               49u
#define MY_D3DDP2OP_SETSTREAMSOURCEUM             50u
#define MY_D3DDP2OP_SETINDICES                    51u
#define MY_D3DDP2OP_DRAWPRIMITIVE                 52u
#define MY_D3DDP2OP_DRAWINDEXEDPRIMITIVE          53u
#define MY_D3DDP2OP_CREATEPIXELSHADER             54u
#define MY_D3DDP2OP_DELETEPIXELSHADER             55u
#define MY_D3DDP2OP_SETPIXELSHADER                56u
#define MY_D3DDP2OP_SETPIXELSHADERCONST           57u
#define MY_D3DDP2OP_CLIPPEDTRIANGLEFAN            58u
#define MY_D3DDP2OP_DRAWPRIMITIVE2                59u
#define MY_D3DDP2OP_DRAWINDEXEDPRIMITIVE2         60u
#define MY_D3DDP2OP_DRAWRECTPATCH                 61u
#define MY_D3DDP2OP_DRAWTRIPATCH                  62u
#define MY_D3DDP2OP_VOLUMEBLT                     63u
#define MY_D3DDP2OP_BUFFERBLT                     64u
#define MY_D3DDP2OP_MULTIPLYTRANSFORM             65u
#define MY_D3DDP2OP_ADDDIRTYRECT                  66u
#define MY_D3DDP2OP_ADDDIRTYBOX                   67u

#define MY_RTPATCHFLAG_HASSEGS                    0x00000001UL
#define MY_RTPATCHFLAG_HASINFO                    0x00000002UL

/* ============================================================================
 * Exact Packed DX8 DDI Structures (32-bit x86 ABI, #pragma pack(push, 4))
 * ============================================================================ */
#pragma pack(push, 4)

typedef struct _MY_DD_GETDRIVERINFO2DATA {
    DWORD dwReserved;
    DWORD dwMagic;
    DWORD dwType;
    DWORD dwExpectedSize;
} MY_DD_GETDRIVERINFO2DATA;

typedef struct _MY_DD_GETFORMATCOUNTDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwFormatCount;
    DWORD                    dwReserved;
} MY_DD_GETFORMATCOUNTDATA;

typedef struct _MY_DD_GETFORMATDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwFormatIndex;
    DDPIXELFORMAT            format;
} MY_DD_GETFORMATDATA;

typedef struct _MY_DD_DXVERSION {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwDXVersion;
    DWORD                    dwReserved;
} MY_DD_DXVERSION;

/* Exact 53-DWORD / 212-byte D3DCAPS8 layout (d3d8caps.h) */
typedef struct _MY_D3DCAPS8 {
    DWORD DeviceType;
    UINT  AdapterOrdinal;

    DWORD Caps;
    DWORD Caps2;
    DWORD Caps3;
    DWORD PresentationIntervals;

    DWORD CursorCaps;

    DWORD DevCaps;

    DWORD PrimitiveMiscCaps;
    DWORD RasterCaps;
    DWORD ZCmpCaps;
    DWORD SrcBlendCaps;
    DWORD DestBlendCaps;
    DWORD AlphaCmpCaps;
    DWORD ShadeCaps;
    DWORD TextureCaps;
    DWORD TextureFilterCaps;
    DWORD CubeTextureFilterCaps;
    DWORD VolumeTextureFilterCaps;
    DWORD TextureAddressCaps;
    DWORD VolumeTextureAddressCaps;

    DWORD LineCaps;

    DWORD MaxTextureWidth;
    DWORD MaxTextureHeight;
    DWORD MaxVolumeExtent;

    DWORD MaxTextureRepeat;
    DWORD MaxTextureAspectRatio;
    DWORD MaxAnisotropy;
    float MaxVertexW;

    float GuardBandLeft;
    float GuardBandTop;
    float GuardBandRight;
    float GuardBandBottom;

    float ExtentsAdjust;
    DWORD StencilCaps;

    DWORD FVFCaps;
    DWORD TextureOpCaps;
    DWORD MaxTextureBlendStages;
    DWORD MaxSimultaneousTextures;

    DWORD VertexProcessingCaps;
    DWORD MaxActiveLights;
    DWORD MaxUserClipPlanes;
    DWORD MaxVertexBlendMatrices;
    DWORD MaxVertexBlendMatrixIndex;

    float MaxPointSize;

    DWORD MaxPrimitiveCount;
    DWORD MaxVertexIndex;
    DWORD MaxStreams;
    DWORD MaxStreamStride;

    DWORD VertexShaderVersion;
    DWORD MaxVertexShaderConst;

    DWORD PixelShaderVersion;
    float MaxPixelShaderValue;
} MY_D3DCAPS8;

typedef struct _MY_D3DRANGE {
    UINT Offset;
    UINT Size;
} MY_D3DRANGE;

typedef struct _MY_D3DBOX {
    UINT Left;
    UINT Top;
    UINT Right;
    UINT Bottom;
    UINT Front;
    UINT Back;
} MY_D3DBOX;

typedef struct _MY_D3DRECTPATCH_INFO {
    UINT  StartVertexOffsetWidth;
    UINT  StartVertexOffsetHeight;
    UINT  Width;
    UINT  Height;
    UINT  Stride;
    DWORD Basis;
    DWORD Order;
} MY_D3DRECTPATCH_INFO;

typedef struct _MY_D3DTRIPATCH_INFO {
    UINT  StartVertexOffset;
    UINT  NumVertices;
    DWORD Basis;
    DWORD Order;
} MY_D3DTRIPATCH_INFO;

typedef struct _MY_DP2CREATEVERTEXSHADER {
    DWORD dwHandle;
    DWORD dwDeclSize;
    DWORD dwCodeSize;
} MY_DP2CREATEVERTEXSHADER;

typedef struct _MY_DP2VERTEXSHADER {
    DWORD dwHandle;
} MY_DP2VERTEXSHADER;

typedef struct _MY_DP2SETVERTEXSHADERCONST {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETVERTEXSHADERCONST;

typedef struct _MY_DP2SETSTREAMSOURCE {
    DWORD dwStream;
    DWORD dwVBHandle;
    DWORD dwStride;
} MY_DP2SETSTREAMSOURCE;

typedef struct _MY_DP2SETSTREAMSOURCEUM {
    DWORD dwStream;
    DWORD dwStride;
} MY_DP2SETSTREAMSOURCEUM;

typedef struct _MY_DP2SETINDICES {
    DWORD dwVBHandle;
    DWORD dwStride;
} MY_DP2SETINDICES;

typedef struct _MY_DP2DRAWPRIMITIVE {
    DWORD primType;
    DWORD VStart;
    DWORD PrimitiveCount;
} MY_DP2DRAWPRIMITIVE;

typedef struct _MY_DP2DRAWINDEXEDPRIMITIVE {
    DWORD primType;
    INT   BaseVertexIndex;
    DWORD MinIndex;
    DWORD NumVertices;
    DWORD StartIndex;
    DWORD PrimitiveCount;
} MY_DP2DRAWINDEXEDPRIMITIVE;

typedef struct _MY_DP2CREATEPIXELSHADER {
    DWORD dwHandle;
    DWORD dwCodeSize;
} MY_DP2CREATEPIXELSHADER;

typedef struct _MY_DP2PIXELSHADER {
    DWORD dwHandle;
} MY_DP2PIXELSHADER;

typedef struct _MY_DP2SETPIXELSHADERCONST {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETPIXELSHADERCONST;

typedef struct _MY_DP2CLIPPEDTRIANGLEFAN {
    DWORD FirstVertexOffset;
    DWORD dwEdgeFlags;
    DWORD PrimitiveCount;
} MY_DP2CLIPPEDTRIANGLEFAN;

typedef struct _MY_DP2DRAWPRIMITIVE2 {
    DWORD primType;
    DWORD FirstVertexOffset;
    DWORD PrimitiveCount;
} MY_DP2DRAWPRIMITIVE2;

typedef struct _MY_DP2DRAWINDEXEDPRIMITIVE2 {
    DWORD primType;
    INT   BaseVertexOffset;
    DWORD MinIndex;
    DWORD NumVertices;
    DWORD StartIndexOffset;
    DWORD PrimitiveCount;
} MY_DP2DRAWINDEXEDPRIMITIVE2;

typedef struct _MY_DP2DRAWRECTPATCH {
    DWORD Handle;
    DWORD Flags;
} MY_DP2DRAWRECTPATCH;

typedef struct _MY_DP2DRAWTRIPATCH {
    DWORD Handle;
    DWORD Flags;
} MY_DP2DRAWTRIPATCH;

typedef struct _MY_DP2VOLUMEBLT {
    DWORD     dwDDDestSurface;
    DWORD     dwDDSrcSurface;
    DWORD     dwDestX;
    DWORD     dwDestY;
    DWORD     dwDestZ;
    MY_D3DBOX srcBox;
    DWORD     dwFlags;
} MY_DP2VOLUMEBLT;

typedef struct _MY_DP2BUFFERBLT {
    DWORD       dwDDDestSurface;
    DWORD       dwDDSrcSurface;
    DWORD       dwOffset;
    MY_D3DRANGE rSrc;
    DWORD       dwFlags;
} MY_DP2BUFFERBLT;

typedef struct _MY_DP2MULTIPLYTRANSFORM {
    DWORD xfrmType;
    float matrix[16];
} MY_DP2MULTIPLYTRANSFORM;

typedef struct _MY_DP2ADDDIRTYRECT {
    DWORD dwSurface;
    RECTL rDirtyArea;
} MY_DP2ADDDIRTYRECT;

typedef struct _MY_DP2ADDDIRTYBOX {
    DWORD     dwSurface;
    MY_D3DBOX DirtyBox;
} MY_DP2ADDDIRTYBOX;

#pragma pack(pop)

/* Compile-time ABI size verification against Microsoft DX8.1 DDK */
typedef char viogpu_assert_d3dcaps8_size[(sizeof(MY_D3DCAPS8) == 212u) ? 1 : -1];
typedef char viogpu_assert_gdi2_size[(sizeof(MY_DD_GETDRIVERINFO2DATA) == 16u) ? 1 : -1];
typedef char viogpu_assert_fmtcnt_size[(sizeof(MY_DD_GETFORMATCOUNTDATA) == 24u) ? 1 : -1];
typedef char viogpu_assert_fmtdata_size[(sizeof(MY_DD_GETFORMATDATA) == 52u) ? 1 : -1];
typedef char viogpu_assert_dxver_size[(sizeof(MY_DD_DXVERSION) == 24u) ? 1 : -1];
typedef char viogpu_assert_dip_size[(sizeof(MY_DP2DRAWINDEXEDPRIMITIVE) == 24u) ? 1 : -1];
typedef char viogpu_assert_dip2_size[(sizeof(MY_DP2DRAWINDEXEDPRIMITIVE2) == 24u) ? 1 : -1];
typedef char viogpu_assert_bufblt_size[(sizeof(MY_DP2BUFFERBLT) == 24u) ? 1 : -1];
typedef char viogpu_assert_mulxfrm_size[(sizeof(MY_DP2MULTIPLYTRANSFORM) == 68u) ? 1 : -1];

#endif /* VIOGPU_D3D8_DDI_H */
