/*
 * viogpu_d3d9_ddi.h - Self-contained DirectX 9.0c DDI Definitions for viogpu9x
 *
 * Avoids header collisions between MinGW's legacy <d3d.h>/<d3dhal.h> (DX7)
 * and <d3d9.h>/<d3d9types.h>/<d3d9caps.h>. Every struct layout, constant,
 * bitmask, and byte size is verified against the Microsoft Windows DDK /
 * DirectX 9.0c 32-bit x86 DDI ABI (ddrawi.h, d3dhal.h, d3d9caps.h, d3d9types.h).
 */
#ifndef VIOGPU_D3D9_DDI_H
#define VIOGPU_D3D9_DDI_H

#include <stdint.h>
#include <stddef.h>
#include "viogpu_d3d8_ddi.h"

/* ============================================================================
 * DirectX 9.0c GetDriverInfo2 Type IDs & DDI Version Constants
 * ============================================================================ */
#define MY_D3DGDI2_TYPE_GETEXTENDEDMODECOUNT         0x00000011UL
#define MY_D3DGDI2_TYPE_GETEXTENDEDMODE              0x00000012UL
#define MY_D3DGDI2_TYPE_GETADAPTERGROUP              0x00000013UL
#define MY_D3DGDI2_TYPE_GETMULTISAMPLEQUALITYLEVELS  0x00000016UL
#define MY_D3DGDI2_TYPE_DEFERRED_AGP_AWARE           0x00000018UL
#define MY_D3DGDI2_TYPE_FREE_DEFERRED_AGP            0x00000019UL
#define MY_D3DGDI2_TYPE_DEFER_AGP_FREES              0x00000020UL
#define MY_D3DGDI2_TYPE_GETD3DQUERYCOUNT             0x00000021UL
#define MY_D3DGDI2_TYPE_GETD3DQUERY                  0x00000022UL
#define MY_D3DGDI2_TYPE_GETDDIVERSION                0x00000023UL

#define MY_DX9_DDI_VERSION                           4UL
#define MY_D3D9_FORMAT_SENTINEL                      0x00000900UL

/* Win9x DDSCAPS3 flags (lcl->lpSurfMore->ddsCapsEx.dwCaps3) */
#define MY_DDSCAPS3_MULTISAMPLE_MASK                 0x0000001FUL
#define MY_DDSCAPS3_MULTISAMPLE_QUALITY_MASK         0x000000E0UL
#define MY_DDSCAPS3_RESERVED1                        0x00000100UL
#define MY_DDSCAPS3_RESERVED2                        0x00000200UL
#define MY_DDSCAPS3_LIGHTWEIGHTMIPMAP                0x00000400UL
#define MY_DDSCAPS3_AUTOGENMIPMAP                    0x00000800UL
#define MY_DDSCAPS3_DMAP                             0x00001000UL

/* ============================================================================
 * DX9 D3DFORMAT Additions (d3d9types.h) & Vendor FourCCs
 * ============================================================================ */
#define MY_D3DFMT_A8B8G8R8                           32UL
#define MY_D3DFMT_X8B8G8R8                           33UL
#define MY_D3DFMT_A2R10G10B10                        35UL
#define MY_D3DFMT_A16B16G16R16                       36UL
#define MY_D3DFMT_L16                                81UL
#define MY_D3DFMT_D32F_LOCKABLE                      82UL
#define MY_D3DFMT_D24FS8                             83UL
#define MY_D3DFMT_Q16W16V16U16                       110UL
#define MY_D3DFMT_R16F                               111UL
#define MY_D3DFMT_G16R16F                            112UL
#define MY_D3DFMT_A16B16G16R16F                      113UL
#define MY_D3DFMT_R32F                               114UL
#define MY_D3DFMT_G32R32F                            115UL
#define MY_D3DFMT_A32B32G32R32F                      116UL
#define MY_D3DFMT_CxV8U8                             117UL

#define MY_D3DFMT_ATI1                               0x31495441UL /* 'ATI1' (BC4 / RGTC1) */
#define MY_D3DFMT_ATI2                               0x32495441UL /* 'ATI2' (BC5 / RGTC2) */
#define MY_D3DFMT_INTZ                               0x5A544E49UL /* 'INTZ' (sampleable Z24S8) */
#define MY_D3DFMT_NULL                               0x4C4C554EUL /* 'NULL' (dummy color RT) */

/* DX9 D3DFORMAT_OP_* additions (stored in DDPIXELFORMAT::dwOperations = dwRBitMask, WDK ddrawi.h) */
#define MY_D3DFORMAT_OP_DMAP                         0x00020000UL
#define MY_D3DFORMAT_MEMBEROFGROUP_ARGB              0x00080000UL
#define MY_D3DFORMAT_OP_SRGBWRITE                    0x00100000UL
#define MY_D3DFORMAT_OP_NOALPHABLEND                 0x00200000UL
#define MY_D3DFORMAT_OP_AUTOGENMIPMAP                0x00400000UL
#define MY_D3DFORMAT_OP_VERTEXTEXTURE                0x00800000UL
#define MY_D3DFORMAT_OP_NOTEXCOORDWRAPNORMIP         0x01000000UL

/* ============================================================================
 * DX9 Capability Bits (d3d9caps.h)
 * ============================================================================ */
#define MY_D3DCAPS2_CANAUTOGENMIPMAP                 0x40000000UL
#define MY_D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION      0x00000080UL
#define MY_D3DCAPS3_COPY_TO_VIDMEM                   0x00000100UL
#define MY_D3DCAPS3_COPY_TO_SYSTEMMEM                0x00000200UL

#define MY_D3DDEVCAPS2_STREAMOFFSET                  0x00000001UL
#define MY_D3DDEVCAPS2_DMAPNPATCH                    0x00000002UL
#define MY_D3DDEVCAPS2_ADAPTIVETESSRTPATCH           0x00000004UL
#define MY_D3DDEVCAPS2_ADAPTIVETESSNPATCH            0x00000008UL
#define MY_D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES 0x00000010UL
#define MY_D3DDEVCAPS2_PRESAMPLEDDMAPNPATCH          0x00000020UL
#define MY_D3DDEVCAPS2_VERTEXELEMENTSCANSHARESTREAMOFFSET 0x00000040UL

#define MY_D3DPMISCCAPS_NULLREFERENCE                0x00001000UL
#define MY_D3DPMISCCAPS_FOGINFVF                     0x00002000UL /* Mandatory D3D9 DDI SM 2.0+ bit validated by d3d9.dll! */
#define MY_D3DPMISCCAPS_INDEPENDENTWRITEMASKS        0x00004000UL
#define MY_D3DPMISCCAPS_PERSTAGECONSTANT             0x00008000UL
#define MY_D3DPMISCCAPS_FOGANDSPECULARALPHA          0x00010000UL
#define MY_D3DPMISCCAPS_SEPARATEALPHABLEND           0x00020000UL
#define MY_D3DPMISCCAPS_MRTINDEPENDENTBITDEPTHS      0x00040000UL
#define MY_D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING   0x00080000UL
#define MY_D3DPMISCCAPS_FOGVERTEXCLAMPED             0x00100000UL

#define MY_D3DPRASTERCAPS_SCISSORTEST                0x01000000UL
#define MY_D3DPRASTERCAPS_SLOPESCALEDEPTHBIAS        0x02000000UL
#define MY_D3DPRASTERCAPS_DEPTHBIAS                  0x04000000UL
#define MY_D3DPRASTERCAPS_MULTISAMPLE_TOGGLE         0x08000000UL

#define MY_D3DPBLENDCAPS_BLENDFACTOR                 0x00002000UL
#define MY_D3DSTENCILCAPS_TWOSIDED                   0x00000100UL

#define MY_D3DDTCAPS_UBYTE4                          0x00000001UL
#define MY_D3DDTCAPS_UBYTE4N                         0x00000002UL
#define MY_D3DDTCAPS_SHORT2N                         0x00000004UL
#define MY_D3DDTCAPS_SHORT4N                         0x00000008UL
#define MY_D3DDTCAPS_USHORT2N                        0x00000010UL
#define MY_D3DDTCAPS_USHORT4N                        0x00000020UL
#define MY_D3DDTCAPS_UDEC3                           0x00000040UL
#define MY_D3DDTCAPS_DEC3N                           0x00000080UL
#define MY_D3DDTCAPS_FLOAT16_2                       0x00000100UL
#define MY_D3DDTCAPS_FLOAT16_4                       0x00000200UL

#define MY_D3DVS20CAPS_PREDICATION                   0x00000001UL
#define MY_D3DPS20CAPS_ARBITRARYSWIZZLE              0x00000001UL
#define MY_D3DPS20CAPS_GRADIENTINSTRUCTIONS          0x00000002UL
#define MY_D3DPS20CAPS_PREDICATION                   0x00000004UL
#define MY_D3DPS20CAPS_NODEPENDENTREADLIMIT          0x00000008UL
#define MY_D3DPS20CAPS_NOTEXINSTRUCTIONLIMIT         0x00000010UL

/* ============================================================================
 * DX9 Render States (174..209), Blend Factors, TSS/Sampler States & Enums
 * ============================================================================ */
#define MY_D3DRS_SCISSORTESTENABLE                   174u
#define MY_D3DRS_SLOPESCALEDEPTHBIAS                 175u
#define MY_D3DRS_ANTIALIASEDLINEENABLE               176u
#define MY_D3DRS_MINTESSELLATIONLEVEL                178u
#define MY_D3DRS_MAXTESSELLATIONLEVEL                179u
#define MY_D3DRS_ADAPTIVETESS_X                      180u
#define MY_D3DRS_ADAPTIVETESS_Y                      181u
#define MY_D3DRS_ADAPTIVETESS_Z                      182u
#define MY_D3DRS_ADAPTIVETESS_W                      183u
#define MY_D3DRS_ENABLEADAPTIVETESSELLATION          184u
#define MY_D3DRS_TWOSIDEDSTENCILMODE                 185u
#define MY_D3DRS_CCW_STENCILFAIL                     186u
#define MY_D3DRS_CCW_STENCILZFAIL                    187u
#define MY_D3DRS_CCW_STENCILPASS                     188u
#define MY_D3DRS_CCW_STENCILFUNC                     189u
#define MY_D3DRS_COLORWRITEENABLE1                   190u
#define MY_D3DRS_COLORWRITEENABLE2                   191u
#define MY_D3DRS_COLORWRITEENABLE3                   192u
#define MY_D3DRS_BLENDFACTOR                         193u
#define MY_D3DRS_SRGBWRITEENABLE                     194u
#define MY_D3DRS_DEPTHBIAS                           195u
#define MY_D3DRS_WRAP8                               198u
#define MY_D3DRS_WRAP9                               199u
#define MY_D3DRS_WRAP10                              200u
#define MY_D3DRS_WRAP11                              201u
#define MY_D3DRS_WRAP12                              202u
#define MY_D3DRS_WRAP13                              203u
#define MY_D3DRS_WRAP14                              204u
#define MY_D3DRS_WRAP15                              205u
#define MY_D3DRS_SEPARATEALPHABLENDENABLE            206u
#define MY_D3DRS_SRCBLENDALPHA                       207u
#define MY_D3DRS_DESTBLENDALPHA                      208u
#define MY_D3DRS_BLENDOPALPHA                        209u

/* DX9 Blend Factors */
#define MY_D3DBLEND_BLENDFACTOR                      14u
#define MY_D3DBLEND_INVBLENDFACTOR                   15u

/* DX9 TextureStageState / Sampler State indices sent via D3DDP2OP_TEXTURESTAGESTATE */
#define MY_D3DTSS_SRGBTEXTURE                        29u
#define MY_D3DTSS_ELEMENTINDEX                       30u
#define MY_D3DTSS_DMAPOFFSET                         31u
#define MY_D3DTSS_CONSTANT                           32u

#define MY_D3DTA_CONSTANT                            6u

#define MY_D3DDMAPSAMPLER                            256u
#define MY_D3DVERTEXTEXTURESAMPLER0                  257u
#define MY_D3DVERTEXTEXTURESAMPLER3                  260u

/* DX9 Vertex Declaration Types, Methods & Usages */
#define MY_D3DDECLTYPE_FLOAT1                        0u
#define MY_D3DDECLTYPE_FLOAT2                        1u
#define MY_D3DDECLTYPE_FLOAT3                        2u
#define MY_D3DDECLTYPE_FLOAT4                        3u
#define MY_D3DDECLTYPE_D3DCOLOR                      4u
#define MY_D3DDECLTYPE_UBYTE4                        5u
#define MY_D3DDECLTYPE_SHORT2                        6u
#define MY_D3DDECLTYPE_SHORT4                        7u
#define MY_D3DDECLTYPE_UBYTE4N                       8u
#define MY_D3DDECLTYPE_SHORT2N                       9u
#define MY_D3DDECLTYPE_SHORT4N                       10u
#define MY_D3DDECLTYPE_USHORT2N                      11u
#define MY_D3DDECLTYPE_USHORT4N                      12u
#define MY_D3DDECLTYPE_UDEC3                         13u
#define MY_D3DDECLTYPE_DEC3N                         14u
#define MY_D3DDECLTYPE_FLOAT16_2                     15u
#define MY_D3DDECLTYPE_FLOAT16_4                     16u
#define MY_D3DDECLTYPE_UNUSED                        17u

#define MY_D3DDECLMETHOD_DEFAULT                     0u

#define MY_D3DDECLUSAGE_POSITION                     0u
#define MY_D3DDECLUSAGE_BLENDWEIGHT                  1u
#define MY_D3DDECLUSAGE_BLENDINDICES                 2u
#define MY_D3DDECLUSAGE_NORMAL                       3u
#define MY_D3DDECLUSAGE_PSIZE                        4u
#define MY_D3DDECLUSAGE_TEXCOORD                     5u
#define MY_D3DDECLUSAGE_TANGENT                      6u
#define MY_D3DDECLUSAGE_BINORMAL                     7u
#define MY_D3DDECLUSAGE_TESSFACTOR                   8u
#define MY_D3DDECLUSAGE_POSITIONT                    9u
#define MY_D3DDECLUSAGE_COLOR                        10u
#define MY_D3DDECLUSAGE_FOG                          11u
#define MY_D3DDECLUSAGE_DEPTH                        12u
#define MY_D3DDECLUSAGE_SAMPLE                       13u

/* DX9 Stream Source Frequency Flags */
#define MY_D3DSTREAMSOURCE_INDEXEDDATA               (1UL << 30)
#define MY_D3DSTREAMSOURCE_INSTANCEDATA              (2UL << 30)
#define MY_D3DSTREAMSOURCE_MASK                      0xC0000000UL
#define MY_D3DSTREAMSOURCE_COUNTMASK                 0x3FFFFFFFUL

/* DX9 DP2BLT Filter Flags */
#define MY_DP2BLT_POINT                              0x00000001UL
#define MY_DP2BLT_LINEAR                             0x00000002UL

/* DX9 Query Types & Issue Flags */
#define MY_D3DQUERYTYPE_VCACHE                       4u
#define MY_D3DQUERYTYPE_RESOURCEMANAGER              5u
#define MY_D3DQUERYTYPE_VERTEXSTATS                  6u
#define MY_D3DQUERYTYPE_EVENT                        8u
#define MY_D3DQUERYTYPE_OCCLUSION                    9u
#define MY_D3DQUERYTYPE_TIMESTAMP                    10u
#define MY_D3DQUERYTYPE_TIMESTAMPDISJOINT            11u
#define MY_D3DQUERYTYPE_TIMESTAMPFREQ                12u
#define MY_D3DQUERYTYPE_PIPELINETIMINGS              13u
#define MY_D3DQUERYTYPE_INTERFACETIMINGS             14u
#define MY_D3DQUERYTYPE_VERTEXTIMINGS                15u
#define MY_D3DQUERYTYPE_PIXELTIMINGS                 16u
#define MY_D3DQUERYTYPE_BANDWIDTHTIMINGS             17u
#define MY_D3DQUERYTYPE_CACHEUTILIZATION             18u

#define MY_D3DISSUE_END                              (1UL << 0)
#define MY_D3DISSUE_BEGIN                            (1UL << 1)

/* ============================================================================
 * DX9 DP2 Opcodes (71..96, exact d3dhal.h values; gaps 68..70, 78, 92)
 * ============================================================================ */
#define MY_D3DDP2OP_CREATEVERTEXSHADERDECL           71u
#define MY_D3DDP2OP_DELETEVERTEXSHADERDECL           72u
#define MY_D3DDP2OP_SETVERTEXSHADERDECL              73u
#define MY_D3DDP2OP_CREATEVERTEXSHADERFUNC           74u
#define MY_D3DDP2OP_DELETEVERTEXSHADERFUNC           75u
#define MY_D3DDP2OP_SETVERTEXSHADERFUNC              76u
#define MY_D3DDP2OP_SETVERTEXSHADERCONSTI            77u
#define MY_D3DDP2OP_SETSCISSORRECT                   79u
#define MY_D3DDP2OP_SETSTREAMSOURCE2                 80u
#define MY_D3DDP2OP_BLT                              81u
#define MY_D3DDP2OP_COLORFILL                        82u
#define MY_D3DDP2OP_SETVERTEXSHADERCONSTB            83u
#define MY_D3DDP2OP_CREATEQUERY                      84u
#define MY_D3DDP2OP_SETRENDERTARGET2                 85u
#define MY_D3DDP2OP_SETDEPTHSTENCIL                  86u
#define MY_D3DDP2OP_RESPONSECONTINUE                 87u
#define MY_D3DDP2OP_RESPONSEQUERY                    88u
#define MY_D3DDP2OP_GENERATEMIPSUBLEVELS             89u
#define MY_D3DDP2OP_DELETEQUERY                      90u
#define MY_D3DDP2OP_ISSUEQUERY                       91u
#define MY_D3DDP2OP_SETPIXELSHADERCONSTI             93u
#define MY_D3DDP2OP_SETPIXELSHADERCONSTB             94u
#define MY_D3DDP2OP_SETSTREAMSOURCEFREQ              95u
#define MY_D3DDP2OP_SURFACEBLT                       96u

/* ============================================================================
 * Exact Packed DX9 DDI Structures (32-bit x86 ABI, #pragma pack(push, 4))
 * ============================================================================ */
#pragma pack(push, 4)

typedef struct _MY_D3DVSHADERCAPS2_0 {
    DWORD Caps;
    INT   DynamicFlowControlDepth;
    INT   NumTemps;
    INT   StaticFlowControlDepth;
} MY_D3DVSHADERCAPS2_0;

typedef struct _MY_D3DPSHADERCAPS2_0 {
    DWORD Caps;
    INT   DynamicFlowControlDepth;
    INT   NumTemps;
    INT   StaticFlowControlDepth;
    INT   NumInstructionSlots;
} MY_D3DPSHADERCAPS2_0;

/* Exact 76-DWORD / 304-byte D3DCAPS9 layout (d3d9caps.h) */
typedef struct _MY_D3DCAPS9 {
    /* First 53 DWORDs (212 bytes) are byte-for-byte identical to MY_D3DCAPS8 */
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
    float PixelShader1xMaxValue;

    /* DX9 Extensions (+212 .. +303) */
    DWORD                DevCaps2;
    float                MaxNpatchTessellationLevel;
    DWORD                Reserved5;
    UINT                 MasterAdapterOrdinal;
    UINT                 AdapterOrdinalInGroup;
    UINT                 NumberOfAdaptersInGroup;
    DWORD                DeclTypes;
    DWORD                NumSimultaneousRTs;
    DWORD                StretchRectFilterCaps;
    MY_D3DVSHADERCAPS2_0 VS20Caps;
    MY_D3DPSHADERCAPS2_0 PS20Caps;
    DWORD                VertexTextureFilterCaps;
    DWORD                MaxVShaderInstructionsExecuted;
    DWORD                MaxPShaderInstructionsExecuted;
    DWORD                MaxVertexShader30InstructionSlots;
    DWORD                MaxPixelShader30InstructionSlots;
} MY_D3DCAPS9;

typedef struct _MY_DD_GETEXTENDEDMODECOUNTDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwModeCount;
    DWORD                    dwReserved;
} MY_DD_GETEXTENDEDMODECOUNTDATA;

typedef struct _MY_D3DDISPLAYMODE {
    UINT  Width;
    UINT  Height;
    UINT  RefreshRate;
    DWORD Format;
} MY_D3DDISPLAYMODE;

typedef struct _MY_DD_GETEXTENDEDMODEDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwModeIndex;
    MY_D3DDISPLAYMODE        mode;
} MY_DD_GETEXTENDEDMODEDATA;

typedef struct _MY_DD_GETADAPTERGROUPDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    ulUniqueAdapterGroupId;
    DWORD                    dwReserved1;
    DWORD                    dwReserved2;
} MY_DD_GETADAPTERGROUPDATA;

typedef struct _MY_DD_GETMULTISAMPLEQUALITYLEVELSDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    Format;
    DWORD                    bFlip_MSType; /* bit 0 = bFlip, bits 31:1 = D3DMULTISAMPLE_TYPE */
    DWORD                    QualityLevels;
} MY_DD_GETMULTISAMPLEQUALITYLEVELSDATA;

typedef struct _MY_DD_GETD3DQUERYCOUNTDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwNumQueries;
} MY_DD_GETD3DQUERYCOUNTDATA;

typedef struct _MY_DD_GETD3DQUERYDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    union {
        DWORD dwQueryIndex;
        DWORD QueryType;
    };
} MY_DD_GETD3DQUERYDATA;

typedef struct _MY_DD_GETDDIVERSIONDATA {
    MY_DD_GETDRIVERINFO2DATA gdi2;
    DWORD                    dwDXVersion;
    DWORD                    dwDDIVersion;
} MY_DD_GETDDIVERSIONDATA;

typedef struct _MY_D3DVERTEXELEMENT9 {
    uint16_t Stream;
    uint16_t Offset;
    uint8_t  Type;
    uint8_t  Method;
    uint8_t  Usage;
    uint8_t  UsageIndex;
} MY_D3DVERTEXELEMENT9;

typedef struct _MY_DP2CREATEVERTEXSHADERDECL {
    DWORD dwHandle;
    DWORD dwNumVertexElements;
} MY_DP2CREATEVERTEXSHADERDECL;

typedef struct _MY_DP2VERTEXSHADERDECL {
    DWORD dwHandle;
} MY_DP2VERTEXSHADERDECL;

typedef struct _MY_DP2CREATEVERTEXSHADERFUNC {
    DWORD dwHandle;
    DWORD dwSize;
} MY_DP2CREATEVERTEXSHADERFUNC;

typedef struct _MY_DP2VERTEXSHADERFUNC {
    DWORD dwHandle;
} MY_DP2VERTEXSHADERFUNC;

typedef struct _MY_DP2SETVERTEXSHADERCONSTI {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETVERTEXSHADERCONSTI;

typedef struct _MY_DP2SETVERTEXSHADERCONSTB {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETVERTEXSHADERCONSTB;

typedef struct _MY_DP2SETPIXELSHADERCONSTI {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETPIXELSHADERCONSTI;

typedef struct _MY_DP2SETPIXELSHADERCONSTB {
    DWORD dwRegister;
    DWORD dwCount;
} MY_DP2SETPIXELSHADERCONSTB;

typedef struct _MY_DP2SETSCISSORRECT {
    RECTL r;
} MY_DP2SETSCISSORRECT;

typedef struct _MY_DP2SETSTREAMSOURCE2 {
    DWORD dwStream;
    DWORD dwVBHandle;
    DWORD dwOffset;
    DWORD dwStride;
} MY_DP2SETSTREAMSOURCE2;

typedef struct _MY_DP2SETSTREAMSOURCEFREQ {
    DWORD dwStream;
    DWORD dwDivider;
} MY_DP2SETSTREAMSOURCEFREQ;

typedef struct _MY_DP2BLT {
    DWORD dwSource;
    RECTL rSource;
    DWORD dwSourceMipLevel;
    DWORD dwDest;
    RECTL rDest;
    DWORD dwDestMipLevel;
    DWORD Flags;
} MY_DP2BLT;

typedef struct _MY_DP2COLORFILL {
    DWORD dwSurface;
    RECTL rRect;
    DWORD Color;
} MY_DP2COLORFILL;

typedef struct _MY_DP2SETRENDERTARGET2 {
    DWORD RTIndex;
    DWORD hRenderTarget;
} MY_DP2SETRENDERTARGET2;

typedef struct _MY_DP2SETDEPTHSTENCIL {
    DWORD hZBuffer;
} MY_DP2SETDEPTHSTENCIL;

typedef struct _MY_DP2GENERATEMIPSUBLEVELS {
    DWORD hSurface;
    DWORD Filter;
} MY_DP2GENERATEMIPSUBLEVELS;

typedef struct _MY_DP2CREATEQUERY {
    DWORD dwQueryID;
    DWORD QueryType;
} MY_DP2CREATEQUERY;

typedef struct _MY_DP2DELETEQUERY {
    DWORD dwQueryID;
} MY_DP2DELETEQUERY;

typedef struct _MY_DP2ISSUEQUERY {
    DWORD dwQueryID;
    DWORD dwFlags;
} MY_DP2ISSUEQUERY;

typedef struct _MY_DP2RESPONSE {
    uint8_t  bCommand;
    uint8_t  bReserved;
    uint16_t wStateCount;
    DWORD    dwTotalSize;
} MY_DP2RESPONSE;

typedef struct _MY_DP2RESPONSEQUERY {
    DWORD dwQueryID;
    DWORD dwSize;
} MY_DP2RESPONSEQUERY;

typedef struct _MY_D3DDEVINFO_VCACHE {
    DWORD Pattern;
    DWORD OptMethod;
    DWORD CacheSize;
    DWORD MagicNumber;
} MY_D3DDEVINFO_VCACHE;

#pragma pack(pop)

/* ============================================================================
 * Compile-time 32-bit WDK DX9 DDI ABI Size & Offset Assertions
 * ============================================================================ */
typedef char viogpu_assert_vs20caps_sz[(sizeof(MY_D3DVSHADERCAPS2_0) == 16u) ? 1 : -1];
typedef char viogpu_assert_ps20caps_sz[(sizeof(MY_D3DPSHADERCAPS2_0) == 20u) ? 1 : -1];
typedef char viogpu_assert_d3dcaps9_sz[(sizeof(MY_D3DCAPS9) == 304u) ? 1 : -1];
typedef char viogpu_assert_caps9_dc2_off[(offsetof(MY_D3DCAPS9, DevCaps2) == 212u) ? 1 : -1];
typedef char viogpu_assert_caps9_vs20_off[(offsetof(MY_D3DCAPS9, VS20Caps) == 248u) ? 1 : -1];
typedef char viogpu_assert_caps9_ps20_off[(offsetof(MY_D3DCAPS9, PS20Caps) == 264u) ? 1 : -1];
typedef char viogpu_assert_caps9_ps30_off[(offsetof(MY_D3DCAPS9, MaxPixelShader30InstructionSlots) == 300u) ? 1 : -1];
typedef char viogpu_assert_extmc_sz[(sizeof(MY_DD_GETEXTENDEDMODECOUNTDATA) == 24u) ? 1 : -1];
typedef char viogpu_assert_extmd_sz[(sizeof(MY_DD_GETEXTENDEDMODEDATA) == 36u) ? 1 : -1];
typedef char viogpu_assert_adgrp_sz[(sizeof(MY_DD_GETADAPTERGROUPDATA) == 28u) ? 1 : -1];
typedef char viogpu_assert_msql_sz[(sizeof(MY_DD_GETMULTISAMPLEQUALITYLEVELSDATA) == 28u) ? 1 : -1];
typedef char viogpu_assert_qcnt_sz[(sizeof(MY_DD_GETD3DQUERYCOUNTDATA) == 20u) ? 1 : -1];
typedef char viogpu_assert_qdata_sz[(sizeof(MY_DD_GETD3DQUERYDATA) == 20u) ? 1 : -1];
typedef char viogpu_assert_ddiver_sz[(sizeof(MY_DD_GETDDIVERSIONDATA) == 24u) ? 1 : -1];
typedef char viogpu_assert_velem9_sz[(sizeof(MY_D3DVERTEXELEMENT9) == 8u) ? 1 : -1];
typedef char viogpu_assert_dp2blt_sz[(sizeof(MY_DP2BLT) == 52u) ? 1 : -1];
typedef char viogpu_assert_dp2cfill_sz[(sizeof(MY_DP2COLORFILL) == 24u) ? 1 : -1];
typedef char viogpu_assert_dp2ss2_sz[(sizeof(MY_DP2SETSTREAMSOURCE2) == 16u) ? 1 : -1];
typedef char viogpu_assert_dp2scis_sz[(sizeof(MY_DP2SETSCISSORRECT) == 16u) ? 1 : -1];
typedef char viogpu_assert_dp2resp_sz[(sizeof(MY_DP2RESPONSE) == 8u) ? 1 : -1];
typedef char viogpu_assert_dp2respq_sz[(sizeof(MY_DP2RESPONSEQUERY) == 8u) ? 1 : -1];
typedef char viogpu_assert_dp2rt2_sz[(sizeof(MY_DP2SETRENDERTARGET2) == 8u) ? 1 : -1];
typedef char viogpu_assert_dp2ds_sz[(sizeof(MY_DP2SETDEPTHSTENCIL) == 4u) ? 1 : -1];
typedef char viogpu_assert_vcache_sz[(sizeof(MY_D3DDEVINFO_VCACHE) == 16u) ? 1 : -1];

#endif /* VIOGPU_D3D9_DDI_H */
