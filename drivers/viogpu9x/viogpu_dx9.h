/*
 * viogpu_dx9.h - Native DirectX 9.0c Hardware HAL Module for viogpu9x
 *
 * Modular DX9 extension attached lazily to d3d_ctx_t::dx9 (NULL on DX1-DX8.1!).
 * Owns DX9 GetDriverInfo2 queries, DX9 DP2 opcodes 71..96, decoupled Vertex
 * Declarations (D3DVERTEXELEMENT9) & VS Functions, MRTs, sRGB RT/Samplers,
 * Scissor, Stream Offsets/Instancing, Blt/SurfaceBlt/ColorFill/AutoGenMips,
 * Hardware Queries (Occlusion/Event/Timestamp), DX9 Render/Sampler States,
 * and DX9 StateBlock extensions.
 */
#ifndef VIOGPU_DX9_H
#define VIOGPU_DX9_H

#include "viogpu_d3d_int.h"

#define DX9_MAX_MRTS            4u
#define DX9_MAX_VDECLS          1024u
#define DX9_VDECL_HT_SIZE       2048u
#define DX9_VDECL_HT_MASK       (DX9_VDECL_HT_SIZE - 1u)
#define DX9_MAX_VSFUNCS         1024u
#define DX9_VSFUNC_HT_SIZE      2048u
#define DX9_VSFUNC_HT_MASK      (DX9_VSFUNC_HT_SIZE - 1u)
#define DX9_VE_PAIR_CACHE_SIZE  256u
#define DX9_VE_PAIR_HT_SIZE     512u
#define DX9_VE_PAIR_HT_MASK     (DX9_VE_PAIR_HT_SIZE - 1u)
#define DX9_MAX_QUERIES         256u
#define DX9_MAX_SRGB_AUX        512u
#define DX9_EXT_CSO_CACHE_SIZE  64u
#define DX9_MAX_VS_CONSTF       256u
#define DX9_MAX_PS_CONSTF       224u
#define DX9_MAX_CONSTI          16u
#define DX9_MAX_CONSTB          16u
#define DX9_STAGING_BYTES       (4u * 1024u * 1024u)

/* Parsed DX9 Vertex Declaration (D3DVERTEXELEMENT9 array + FFP mapping) */
typedef struct {
    int                  used;
    DWORD                handle;
    uint32_t             num_elems;
    MY_D3DVERTEXELEMENT9 elems[VS8_MAX_ELEMS];
    uint32_t             elem_pipe_fmt[VS8_MAX_ELEMS];
    uint16_t             stream_used_mask;
    uint16_t             stream_min_stride[VS8_MAX_STREAMS];
    fvf_layout_t         ff_layout;
    uint32_t             ff_ve_handle;   /* FFP non-instanced VE object */
} dx9_vdecl_t;

/* Compiled DX9 Vertex Shader Function (decoupled from Vertex Declaration!) */
typedef struct {
    int                used;
    DWORD              handle;
    uint32_t           version;
    uint8_t            is_vs9;           /* 1 for vs_2_0 / vs_2_x / vs_3_0 */
    uint32_t          *code;
    uint32_t           code_dwords;
    uint32_t           num_dcls;
    uint8_t            dcl_vreg[VS8_MAX_ELEMS];
    uint8_t            dcl_usage[VS8_MAX_ELEMS];
    uint8_t            dcl_uindex[VS8_MAX_ELEMS];
    vs8_decl_t         synth_decl;       /* identity mapping vreg -> IN[k] for vs_1_1 compile */
    vs8_info_t         info;
    vs8_decl_consts_t *def_consts;
    vs9_info_t         info9;
    vs9_def_consts_t  *def_consts9;
    uint32_t           virgl_vs_handle;  /* compiled TGSI VERT shader handle (default targets) */
    /* Runtime VTF target-matched variants (only used when info9.vtf_samp_mask != 0!) */
    struct { uint32_t used, key, virgl_vs_handle; } vtf_vars[4];
    /* Cached wrapper dx8_vs_t so existing bind_dx8_prog_vs/sync_dx8_vs_ubo_consts work unmodified! */
    dx8_vs_t           vs8_bridge;
} dx9_vsfunc_t;

/* Paired (decl_hdl, func_hdl, inst_sig) -> VirGL VE object cache */
typedef struct {
    uint32_t used;
    DWORD    decl_hdl;
    DWORD    func_hdl;
    uint32_t inst_sig;
    uint32_t ve_handle;
    uint8_t  num_ve_elems;
    uint8_t  one_to_one_vbo;             /* 1 if VirGL 1.1.0 instancing 1:1 VBO binding active */
    uint8_t  has_missing;                /* 1 if any shader input reads dummy {0,0,0,1} VBO */
    uint8_t  dummy_slot;                 /* Compact VBO slot for dummy VBO (when has_missing && !one_to_one_vbo) */
    uint8_t  elem_stream[VS8_MAX_ELEMS]; /* per-VE-slot source stream (or 0xFF = dummy zero VBO) */
    uint32_t last_use;
} dx9_ve_pair_t;

/* Hardware Query slot (Occlusion / Event / Timestamp / VCache / Freq / Disjoint) */
typedef struct {
    int      used;
    DWORD    query_id;
    DWORD    query_type;
    uint32_t virgl_q_handle;
    uint32_t qbo_offset;
    uint8_t  state; /* 0=idle, 1=building(BEGIN), 2=issued(END), 3=ready */
    uint8_t  response_pending;
    uint64_t cached_result;
} dx9_query_t;

/* Auxiliary sRGB VIRGL_OBJECT_SURFACE / VIRGL_OBJECT_SAMPLER_VIEW side-table (0 bytes added to d3d_surf_t!) */
typedef struct {
    uint8_t  used;
    uint8_t  is_sview;       /* 0 = VIRGL_OBJECT_SURFACE (RT), 1 = VIRGL_OBJECT_SAMPLER_VIEW (tex) */
    uint8_t  level;
    uint8_t  layer;
    uint32_t res_id;
    uint32_t pipe_fmt;
    uint32_t swizzle;
    uint32_t handle;
    uint32_t last_use;
} dx9_srgb_aux_t;

/* DX9 StateBlock extension (parallel array indexed identically to ctx->sbs[0..MAX_STATEBLOCKS-1]) */
typedef struct {
    int      has_vdecl;
    DWORD    vdecl_hdl;
    int      has_vsfunc;
    DWORD    vsfunc_hdl;
    int      has_scissor;
    uint8_t  scissor_set;
    RECTL    scissor_rect;
    uint16_t stream_off_mask;
    uint32_t stream_offset[VS8_MAX_STREAMS];
    uint16_t stream_freq_mask;
    uint32_t stream_freq[VS8_MAX_STREAMS];
    uint8_t  tss_const_mask;
    DWORD    tss_const[MAX_TEX_STAGES];
    uint16_t srgb_tex_mask;
    uint8_t  srgb_tex[16];
    uint16_t vs_consti_mask;
    int32_t  vs_consti[DX9_MAX_CONSTI][4];
    uint16_t vs_constb_mask;
    DWORD    vs_constb[DX9_MAX_CONSTB];
    uint16_t ps_consti_mask;
    int32_t  ps_consti[DX9_MAX_CONSTI][4];
    uint16_t ps_constb_mask;
    DWORD    ps_constb[DX9_MAX_CONSTB];
    uint32_t vs_constf_mask[8];
    float    vs_constf[DX9_MAX_VS_CONSTF][4];
    uint32_t ps_constf_mask[7];
    float    ps_constf[DX9_MAX_PS_CONSTF][4];
    uint32_t ext_tss_mask[8];
    DWORD    ext_tss[8][32];
    uint32_t vtx_samp_mask[4];
    DWORD    vtx_samp[4][32];
    uint8_t  vtx_srgb_mask;
    uint8_t  vtx_srgb[4];
} dx9_sb_ext_t;

/* Per-context DX9 extension state (heap-allocated via VirtualAlloc lazily on DX9 contexts only) */
typedef struct d3d_dx9_state {
    /* Decoupled Vertex Declaration & VS Function state */
    DWORD           cur_vdecl_hdl;    /* bit 0 set = dx9_vdecl_t; bit 0 clear = FVF or 0 */
    dx9_vdecl_t    *cur_vdecl_obj;
    DWORD           cur_vsfunc_hdl;
    dx9_vsfunc_t   *cur_vsfunc_obj;
    dx9_vdecl_t    *vdecls;           /* lazy pool [DX9_MAX_VDECLS] */
    uint16_t        vdecl_ht[DX9_VDECL_HT_SIZE];
    uint32_t        vdecl_alloc_hint;
    dx9_vsfunc_t   *vsfuncs;          /* lazy pool [DX9_MAX_VSFUNCS] */
    uint16_t        vsfunc_ht[DX9_VSFUNC_HT_SIZE];
    uint32_t        vsfunc_alloc_hint;
    dx9_ve_pair_t   ve_pairs[DX9_VE_PAIR_CACHE_SIZE];
    uint16_t        ve_pair_ht[DX9_VE_PAIR_HT_SIZE];
    dx9_ve_pair_t  *last_ve_pair;     /* O(1) MRU cache for paired VE lookup */
    uint32_t        ve_pair_seq;
    uint32_t        dummy_vbo_res;    /* 16-byte {0,0,0,1} fallback VBO for missing shader inputs */
    /* Cached FVF -> D3DVERTEXELEMENT9 conversion (avoids triple-parsing FVF on FVF+VS draws) */
    DWORD           cached_fvf;
    uint8_t         cached_fvf_idx_en;
    uint8_t         cached_fvf_valid;
    uint16_t        cached_fvf_stride;
    uint32_t        cached_fvf_n_elems;
    MY_D3DVERTEXELEMENT9 cached_fvf_elems[VS8_MAX_ELEMS];
    uint32_t        cached_fvf_pfmt[VS8_MAX_ELEMS];
    fvf_layout_t    cached_fvf_L;
    uint8_t         last_draw_vs_sm3; /* 1 if last drawn VS was vs_3_0 (gates RS unclamp_vtx dirtying) */

    /* Stream byte offsets (SETSTREAMSOURCE2) & Instancing dividers (SETSTREAMSOURCEFREQ) */
    uint32_t        stream_offset[VS8_MAX_STREAMS];
    uint32_t        stream_freq[VS8_MAX_STREAMS];
    uint16_t        stream_off_nonzero_mask;/* streams with stream_offset[s] != 0 */
    uint16_t        instanced_stream_mask;  /* streams with D3DSTREAMSOURCE_INSTANCEDATA */
    uint32_t        indexed_instance_count; /* stream 0 D3DSTREAMSOURCE_INDEXEDDATA count (0 = non-instanced) */

    /* Scissor rectangle (SETSCISSORRECT) */
    RECTL           scissor_rect;
    uint8_t         scissor_set;

    /* Multiple Render Targets (MRT 0..3) & NULL RT tracking */
    d3d_surf_t     *mrt_surf[DX9_MAX_MRTS];
    uint32_t        mrt_res_id[DX9_MAX_MRTS];
    uint32_t        mrt_surf_h[DX9_MAX_MRTS];       /* linear VIRGL_OBJECT_SURFACE */
    uint32_t        mrt_pipe_fmt[DX9_MAX_MRTS];
    uint8_t         mrt_is_null[DX9_MAX_MRTS];
    uint8_t         mrt_bound_mask;                 /* bits 0..3 active non-NULL RTs */
    uint8_t         mrt_needs_upload_mask;          /* bits 1..3 MRTs needing CPU->GPU upload */
    uint8_t         bound_srgb_write;
    uint8_t         any_float_rt;

    /* Separate Blend Factor / Extended Blend / Two-Sided Stencil / Depth Bias cache state */
    DWORD           bound_blend_factor;
    uint8_t         blend_factor_valid;
    uint32_t        last_rs_depth_bias;
    uint32_t        last_rs_slope_bias;

    /* Per-stage DX9 Sampler / TSS extensions */
    DWORD           tss_const[MAX_TEX_STAGES];
    uint8_t         tss_const_dirty;
    uint8_t         last_fs_has_const;
    uint8_t         srgb_tex[16];                   /* D3DTSS_SRGBTEXTURE for samplers 0..15 */
    DWORD           ext_tss[8][32];                 /* Samplers 8..15 state (for SM 2.0/3.0) */
    uint32_t        bound_ext_sview[8];             /* Bound VirGL sampler views for slots 8..15 */
    uint32_t        bound_ext_samp[8];              /* Bound VirGL sampler states for slots 8..15 */
    uint8_t         ext_samp_dirty_mask;            /* Dirty bitmask for samplers 8..15 */
    uint8_t         ext_sview_active;               /* 1 if slots 8..15 currently bound on VirGL */
    uint8_t         last_ext_tex_kind[8];           /* Cached tex_kind for stages 8..15 */
    DWORD           vtx_samp[4][32];                /* Vertex texture samplers 257..260 (SM 3.0 VTF) */
    uint8_t         vtx_srgb[4];                    /* D3DTSS_SRGBTEXTURE for VTF samplers 0..3 */
    uint32_t        bound_vtx_sview[4];             /* Bound VirGL VERT sampler views 0..3 */
    uint32_t        bound_vtx_samp[4];              /* Bound VirGL VERT sampler states 0..3 */
    uint8_t         vtx_samp_dirty_mask;            /* Dirty bitmask for VTF sampler states 0..3 */
    uint8_t         vtx_tex_dirty;                  /* 1 if any VTF texture/sRGB changed */
    uint8_t         vtx_sview_active;               /* 1 if VTF sampler views bound on VirGL */
    uint8_t         any_bound_sysmem_vtx_tex;       /* 1 if any active VTF texture is sysmem */
    uint8_t         last_vtx_tex_kind[4];           /* Cached tex_kind for VTF slots 0..3 */
    uint32_t        last_np2_mask;                  /* 20-bit per-stage (0..15 PS, 16..19 VTF) NP2 2D flag */

    /* Extended Shader Constant Banks (float/int/bool for SM 1/2/3 + StateBlocks!) */
    float           vs_constf[DX9_MAX_VS_CONSTF][4];
    float           ps_constf[DX9_MAX_PS_CONSTF][4];
    int32_t         vs_consti[DX9_MAX_CONSTI][4];
    DWORD           vs_constb[DX9_MAX_CONSTB];
    int32_t         ps_consti[DX9_MAX_CONSTI][4];
    DWORD           ps_constb[DX9_MAX_CONSTB];
    uint8_t         vs_constf_dirty;
    uint8_t         ps_constf_dirty;
    uint16_t        vs_constf_dirty_min;
    uint16_t        ps_constf_dirty_min;
    uint8_t         vs_constib_dirty;
    uint8_t         ps_constib_dirty;
    uint8_t         last_vs9_const0_n;
    uint8_t         last_vs9_c0_flags;
    uint8_t         last_vs9_had_defs;
    dx9_vsfunc_t   *last_vs9_def_obj;
    uint32_t        bound_ps_ubo_res;
    uint32_t        bound_ps_ubo_off;
    uint32_t        bound_ps_ubo_len;
    uint16_t        last_ps9_max_constf;
    uint8_t         last_ps9_const0_n;
    uint8_t         last_ps9_c0_flags;
    uint8_t         last_ps9_had_fog;

    /* Lazy heap buffers for SM 2.0/3.0 TGSI compiler (32 KB scratch + 64 KB TGSI text) */
    void           *shader_scratch;
    char           *tgsi_buf;

    /* Hardware Queries (Occlusion / Event / Timestamp) + dual VirGL buffers (CUSTOM + QBO) */
    dx9_query_t    *queries;          /* lazy pool [DX9_MAX_QUERIES] */
    uint32_t        q_host_res_id;    /* VIRGL_BIND_CUSTOM resource required by VIRGL_OBJECT_QUERY */
    uint8_t        *q_host_backing;   /* linear backing for q_host_res_id (also legacy fallback) */
    uint32_t        qbo_res_id;       /* VIRGL_BIND_QUERY_BUFFER resource for GET_QUERY_RESULT_QBO */
    uint8_t        *qbo_backing;      /* 4 KB linear backing for qbo_res_id */
    uint32_t        pending_resp_count;

    /* Lazy 4 MB shared staging buffer for host-VRAM (backing_size=0) texture transfers */
    uint32_t        staging_res_id;
    uint8_t        *staging_ptr;
    uint32_t        staging_sz;
    /* Cached 2D BGRA8 temp texture for YUY2/UYVY -> RGB StretchRect conversion */
    uint32_t        yuv_res_id;
    uint32_t        yuv_w;
    uint32_t        yuv_h;

    /* Auxiliary sRGB surface & sampler-view cache */
    dx9_srgb_aux_t  srgb_aux[DX9_MAX_SRGB_AUX];
    uint32_t        srgb_aux_seq;
    uint16_t        srgb_aux_count;   /* Active count -> O(1) fast bailout when 0! */

    /* Bounded LRU extended CSO caches + 1-entry MRU indices (prevent VirGL handle leaks & O(64) scans) */
    struct { uint32_t used, s0, s2[4], handle, last_use; } ext_blend[DX9_EXT_CSO_CACHE_SIZE];
    struct { uint32_t used, s0, s1, s2, af_u, handle, last_use; } ext_dsa[DX9_EXT_CSO_CACHE_SIZE];
    struct { uint32_t used, s0, pts_u, sp_m, s3, ou_u, os_u, handle, last_use; } ext_rs[DX9_EXT_CSO_CACHE_SIZE];
    uint32_t        ext_cso_seq;
    uint8_t         ext_blend_mru;
    uint8_t         ext_dsa_mru;
    uint8_t         ext_rs_mru;

    /* Heap-resident bridge struct for FFP D3DVERTEXELEMENT9 draws (zero Win98 stack pressure!) */
    dx8_vs_t        ff_decl_bridge;

    /* Lazy DX9 StateBlock extensions parallel to ctx->sbs[] */
    dx9_sb_ext_t   *sb_ext;
} d3d_dx9_state_t;

/* Lifecycle */
d3d_dx9_state_t *viogpu_dx9_ensure_ctx(d3d_ctx_t *ctx);
void             viogpu_dx9_init_defaults(d3d_ctx_t *ctx);
void             viogpu_dx9_destroy_ctx(d3d_ctx_t *ctx);
void             viogpu_dx9_on_surf_release(d3d_ctx_t *ctx, d3d_surf_t *s, uint32_t old_res_id);

/* GetDriverInfo2 DX9 Handler (returns DDHAL_DRIVER_HANDLED if handled, 0 if fallthrough to DX8) */
int   viogpu_dx9_handle_gdi2(LPDDHAL_GETDRIVERINFODATA pd,
                             const MY_DD_GETDRIVERINFO2DATA *pgdi2,
                             DWORD *out_ret);
void  viogpu_dx9_note_non_dx9_gdi2(DWORD pid);
void  viogpu_dx9_upload_dirty_mrts(d3d_ctx_t *ctx);

/* DX9 DP2 Command Execution (opcodes 71..96) */
HRESULT viogpu_dx9_exec_dp2_op(d3d_ctx_t *ctx,
                               const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                               uint8_t op, uint16_t cnt,
                               const uint8_t *body, uint32_t avail,
                               uint32_t *out_consumed);

/* Query Response Buffer Writer (returns dwErrorOffset byte count written to lpDDCommands) */
DWORD viogpu_dx9_flush_query_responses(d3d_ctx_t *ctx, LPD3DHAL_DRAWPRIMITIVES2DATA pd);

/* Extended TSS / Sampler State Handler (stages >= 8 or TSState >= 29) */
void  viogpu_dx9_handle_tss(d3d_ctx_t *ctx, WORD stage, WORD state, DWORD val);

/* DX9 Pipeline Integration Hooks (only invoked when ctx->dx9 != NULL!) */
void  viogpu_dx9_compute_scissor(const d3d_ctx_t *ctx, int32_t *x0, int32_t *y0,
                                 int32_t *x1, int32_t *y1);
int   viogpu_dx9_bind_fb(d3d_ctx_t *ctx);
uint32_t viogpu_dx9_get_rt_clear_mask(const d3d_ctx_t *ctx);
int   viogpu_dx9_bind_blend_state(d3d_ctx_t *ctx, int any_ck_active);
int   viogpu_dx9_bind_dsa_state(d3d_ctx_t *ctx, int any_ck_active);
int   viogpu_dx9_bind_rs_state(d3d_ctx_t *ctx, int is_rhw, int prog_vs_active,
                               int is_pts, int per_vtx_psize, int sprite_en);
uint32_t viogpu_dx9_get_srgb_sview(d3d_ctx_t *ctx, d3d_surf_t *ts, int lvl0_only);
int      viogpu_dx9_sview_matches_res(const d3d_dx9_state_t *dx9, uint32_t res_id, uint32_t sv_h);
uint32_t viogpu_dx9_pipe_fmt_to_srgb(uint32_t pipe_fmt);
int      viogpu_dx9_pipe_fmt_is_float(uint32_t pipe_fmt);
void     viogpu_dx9_generate_mips(d3d_ctx_t *ctx, d3d_surf_t *ts, DWORD filter);

/* DX9 Decoupled Draw Paths (decl + func + stream offsets + hardware instancing) */
int   viogpu_dx9_try_draw_primitive(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                    const MY_DP2DRAWPRIMITIVE *dp, WORD cnt);
int   viogpu_dx9_try_draw_indexed_primitive(d3d_ctx_t *ctx, const D3DHAL_DRAWPRIMITIVES2DATA *pd,
                                            const MY_DP2DRAWINDEXEDPRIMITIVE *dip, WORD cnt);
int   viogpu_dx9_has_active_decl_or_func(const d3d_ctx_t *ctx);

/* DX9 StateBlock Extension Hooks */
void  viogpu_dx9_sb_init(d3d_ctx_t *ctx, uint32_t sb_idx);
void  viogpu_dx9_sb_create_typed(d3d_ctx_t *ctx, uint32_t sb_idx, D3DSTATEBLOCKTYPE sbType);
void  viogpu_dx9_sb_capture(d3d_ctx_t *ctx, uint32_t sb_idx);
void  viogpu_dx9_sb_execute(d3d_ctx_t *ctx, uint32_t sb_idx);
void  viogpu_dx9_sb_record_stream_off0(d3d_ctx_t *ctx, uint32_t stream);

/* DX9 Shader Model 2.0 / 3.0 Runtime Hooks */
void  viogpu_dx9_set_vs_constf(d3d_ctx_t *ctx, uint32_t reg, uint32_t count, const float *vals);
void  viogpu_dx9_set_ps_constf(d3d_ctx_t *ctx, uint32_t reg, uint32_t count, const float *vals);
void  viogpu_dx9_sync_vs9_consts(d3d_ctx_t *ctx, dx9_vsfunc_t *vf, int force_const0,
                                 uint32_t pmin_u, uint32_t pmax_u);
void  viogpu_dx9_sync_ps9_consts(d3d_ctx_t *ctx);
uint32_t viogpu_dx9_sync_vtf(d3d_ctx_t *ctx, dx9_vsfunc_t *vf);
int   viogpu_dx9_bind_ps9(d3d_ctx_t *ctx, dx8_ps_t *ps, const uint32_t tex_kind[16],
                          uint32_t fs_fog_mode, uint32_t fs_fog_use_z, int is_pts,
                          const dx9_vsfunc_t *active_vf);

/* DX9 Format Helper shared by viogpud3d.c & viogpu_dx9.c */
int   viogpu_dx9_ddpf_to_virgl(const DDPIXELFORMAT *pf, int is_rtt, int is_vol, int ck_en,
                               uint32_t *out_pipe_fmt, uint32_t *out_swizzle,
                               uint32_t *out_elem_or_blk, int *out_is_dxt,
                               int *out_is_snorm);

#endif /* VIOGPU_DX9_H */
