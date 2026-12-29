/*
 * viogpu_gl_state.c - OpenGL 1.5 State Machine, Matrices, Immediate Mode,
 *                     Vertex Arrays/CVA/VBO, Display Lists, FBO, Queries & Queries
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_gl.h"

/* =========================================================================
 * Matrix Math (Column-Major 4x4: m[col * 4 + row])
 * ========================================================================= */
void vgl_mat_identity(float m[16]) {
    vgl_memset(m, 0, 64u);
    m[0] = 1.0f; m[5] = 1.0f; m[10] = 1.0f; m[15] = 1.0f;
}

void vgl_mat_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    int col, row;
    for (col = 0; col < 4; col++) {
        for (row = 0; row < 4; row++) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    vgl_memcpy(out, r, 64u);
}

void vgl_mat_mul_vec4(float out[4], const float m[16], const float v[4]) {
    float r[4];
    int row;
    for (row = 0; row < 4; row++) {
        r[row] = m[0 * 4 + row] * v[0] +
                 m[1 * 4 + row] * v[1] +
                 m[2 * 4 + row] * v[2] +
                 m[3 * 4 + row] * v[3];
    }
    out[0] = r[0]; out[1] = r[1]; out[2] = r[2]; out[3] = r[3];
}

int vgl_mat_invert(float out[16], const float m[16]) {
    float inv[16], det;
    int i;

    inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];

    inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];

    inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
    inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
    inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];

    inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
    inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
    inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

    det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (det > -1e-12f && det < 1e-12f) return 0;
    det = 1.0f / det;
    for (i = 0; i < 16; i++) out[i] = inv[i] * det;
    return 1;
}

static float *cur_matrix_ptr(vgl_ctx_t *c) {
    if (c->st.matrix_mode == GL_PROJECTION) return c->st.proj_stack[c->st.proj_top];
    if (c->st.matrix_mode == GL_TEXTURE)    return c->st.tu[c->st.active_tex].mat_stack[c->st.tu[c->st.active_tex].mat_top];
    return c->st.mv_stack[c->st.mv_top];
}

/* =========================================================================
 * Shared Namespace, Context State Init/Destroy/Copy & Errors
 * ========================================================================= */
void vgl_set_error(vgl_ctx_t *c, GLenum err) {
    if (c && c->gl_error == GL_NO_ERROR) c->gl_error = err;
}

vgl_share_t *vgl_share_create(void) {
    vgl_share_t *sh = (vgl_share_t *)vgl_alloc(sizeof(vgl_share_t));
    if (!sh) return NULL;
    sh->refcount = 1;
    InitializeCriticalSection(&sh->cs);
    sh->tex   = (vgl_tex_obj_t *)vgl_alloc(VGL_MAX_TEXTURES * sizeof(vgl_tex_obj_t));
    sh->vbo   = (vgl_vbo_obj_t *)vgl_alloc(VGL_MAX_VBOS * sizeof(vgl_vbo_obj_t));
    sh->dlist = (vgl_dlist_obj_t *)vgl_alloc(VGL_MAX_DLISTS * sizeof(vgl_dlist_obj_t));
    sh->rbo   = (vgl_rbo_obj_t *)vgl_alloc(VGL_MAX_RBOS * sizeof(vgl_rbo_obj_t));
    if (!sh->tex || !sh->vbo || !sh->dlist || !sh->rbo) {
        if (sh->tex)   vgl_free(sh->tex);
        if (sh->vbo)   vgl_free(sh->vbo);
        if (sh->dlist) vgl_free(sh->dlist);
        if (sh->rbo)   vgl_free(sh->rbo);
        DeleteCriticalSection(&sh->cs);
        vgl_free(sh);
        return NULL;
    }
    return sh;
}

void vgl_share_addref(vgl_share_t *sh) {
    if (sh) InterlockedIncrement(&sh->refcount);
}

void vgl_share_release(vgl_ctx_t *c, vgl_share_t *sh) {
    uint32_t i;
    if (!sh) return;
    if (InterlockedDecrement(&sh->refcount) > 0) return;

    vgl_hw_destroy_tex(c, &sh->def_1d);
    vgl_hw_destroy_tex(c, &sh->def_2d);
    vgl_hw_destroy_tex(c, &sh->def_cube);
    if (sh->tex) {
        for (i = 0u; i < VGL_MAX_TEXTURES; i++) {
            if (sh->tex[i].used) vgl_hw_destroy_tex(c, &sh->tex[i]);
        }
        vgl_free(sh->tex);
    }
    if (sh->vbo) {
        for (i = 0u; i < VGL_MAX_VBOS; i++) {
            if (sh->vbo[i].data) vgl_free(sh->vbo[i].data);
        }
        vgl_free(sh->vbo);
    }
    if (sh->dlist) {
        for (i = 0u; i < VGL_MAX_DLISTS; i++) {
            if (sh->dlist[i].cmds) vgl_free(sh->dlist[i].cmds);
        }
        vgl_free(sh->dlist);
    }
    if (sh->rbo) {
        for (i = 0u; i < VGL_MAX_RBOS; i++) {
            if (sh->rbo[i].used) vgl_hw_rbo_free(c, &sh->rbo[i]);
        }
        vgl_free(sh->rbo);
    }
    DeleteCriticalSection(&sh->cs);
    vgl_free(sh);
}

void vgl_state_init(vgl_ctx_t *c) {
    vgl_state_t *s = &c->st;
    uint32_t i;

    vgl_memset(s, 0, sizeof(*s));
    vgl_memset(&c->cst, 0, sizeof(c->cst));
    c->gl_error = GL_NO_ERROR;

    /* Clear & Color / Blend */
    s->clear_depth   = 1.0;
    s->dither_en     = 1u;
    s->color_mask[0] = s->color_mask[1] = s->color_mask[2] = s->color_mask[3] = 1u;
    s->blend_src_rgb = s->blend_src_a = GL_ONE;
    s->blend_dst_rgb = s->blend_dst_a = GL_ZERO;
    s->blend_eq_rgb  = s->blend_eq_a  = GL_FUNC_ADD;
    s->logicop_mode  = GL_COPY;

    /* Depth / Alpha / Stencil */
    s->depth_mask    = 1u;
    s->depth_func    = GL_LESS;
    s->alpha_func    = GL_ALWAYS;
    s->alpha_ref     = 0.0f;
    for (i = 0u; i < 2u; i++) {
        s->stencil_func[i]   = GL_ALWAYS;
        s->stencil_mask[i]   = 0xFFFFFFFFu;
        s->stencil_wmask[i]  = 0xFFFFFFFFu;
        s->stencil_sfail[i]  = GL_KEEP;
        s->stencil_dpfail[i] = GL_KEEP;
        s->stencil_dppass[i] = GL_KEEP;
    }

    /* Rasterizer / Viewport / Scissor */
    s->cull_mode     = GL_BACK;
    s->front_face    = GL_CCW;
    s->poly_mode[0]  = s->poly_mode[1] = GL_FILL;
    s->shade_model   = GL_SMOOTH;
    s->line_width    = 1.0f;
    s->point_size    = 1.0f;
    s->point_size_min = 0.0f;
    s->point_size_max = 64.0f;
    s->point_atten[0] = 1.0f;
    s->line_stipple_factor = 1;
    s->line_stipple_pat    = 0xFFFFu;
    s->depth_near    = 0.0;
    s->depth_far     = 1.0;

    /* Lighting & Materials */
    s->color_mat_face = GL_FRONT_AND_BACK;
    s->color_mat_mode = GL_AMBIENT_AND_DIFFUSE;
    s->light_ambient[0] = s->light_ambient[1] = s->light_ambient[2] = 0.2f;
    s->light_ambient[3] = 1.0f;
    for (i = 0u; i < VGL_MAX_LIGHTS; i++) {
        s->lights[i].ambient[3] = 1.0f;
        if (i == 0u) {
            s->lights[i].diffuse[0]  = s->lights[i].diffuse[1]  = s->lights[i].diffuse[2]  = s->lights[i].diffuse[3]  = 1.0f;
            s->lights[i].specular[0] = s->lights[i].specular[1] = s->lights[i].specular[2] = s->lights[i].specular[3] = 1.0f;
        } else {
            s->lights[i].diffuse[3]  = 1.0f;
            s->lights[i].specular[3] = 1.0f;
        }
        s->lights[i].position[2]     = 1.0f;
        s->lights[i].spot_dir[2]     = -1.0f;
        s->lights[i].spot_cutoff     = 180.0f;
        s->lights[i].spot_cos_cutoff = -1.0f;
        s->lights[i].atten_const     = 1.0f;
    }
    for (i = 0u; i < 2u; i++) {
        s->mat[i].ambient[0] = s->mat[i].ambient[1] = s->mat[i].ambient[2] = 0.2f; s->mat[i].ambient[3] = 1.0f;
        s->mat[i].diffuse[0] = s->mat[i].diffuse[1] = s->mat[i].diffuse[2] = 0.8f; s->mat[i].diffuse[3] = 1.0f;
        s->mat[i].specular[3] = 1.0f;
        s->mat[i].emission[3] = 1.0f;
        s->mat[i].shininess   = 0.0f;
    }

    /* Fog */
    s->fog_mode      = GL_EXP;
    s->fog_coord_src = GL_FRAGMENT_DEPTH;
    s->fog_density   = 1.0f;
    s->fog_start     = 0.0f;
    s->fog_end       = 1.0f;

    /* Buffers */
    s->draw_buffer   = c->double_buffered ? GL_BACK : GL_FRONT;
    s->read_buffer   = c->double_buffered ? GL_BACK : GL_FRONT;

    /* Texture Units */
    for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
        vgl_tex_unit_t *tu = &s->tu[i];
        tu->env_mode     = GL_MODULATE;
        tu->comb_rgb     = GL_MODULATE;
        tu->comb_alpha   = GL_MODULATE;
        tu->src_rgb[0]   = GL_TEXTURE; tu->src_rgb[1]   = GL_PREVIOUS; tu->src_rgb[2]   = GL_CONSTANT;
        tu->src_alpha[0] = GL_TEXTURE; tu->src_alpha[1] = GL_PREVIOUS; tu->src_alpha[2] = GL_CONSTANT;
        tu->op_rgb[0]    = GL_SRC_COLOR; tu->op_rgb[1]   = GL_SRC_COLOR; tu->op_rgb[2]   = GL_SRC_ALPHA;
        tu->op_alpha[0]  = GL_SRC_ALPHA; tu->op_alpha[1] = GL_SRC_ALPHA; tu->op_alpha[2] = GL_SRC_ALPHA;
        tu->rgb_scale    = 1.0f;
        tu->alpha_scale  = 1.0f;
        tu->gen_mode[0] = tu->gen_mode[1] = tu->gen_mode[2] = tu->gen_mode[3] = GL_EYE_LINEAR;
        tu->gen_obj[0][0] = 1.0f; tu->gen_obj[1][1] = 1.0f;
        tu->gen_eye[0][0] = 1.0f; tu->gen_eye[1][1] = 1.0f;
        vgl_mat_identity(tu->mat_stack[0]);
        s->cur_tc[i][3] = 1.0f;
    }

    /* Current vertex attribs & raster pos */
    s->cur_col[0]  = s->cur_col[1]  = s->cur_col[2]  = s->cur_col[3]  = 1.0f;
    s->cur_scol[3] = 1.0f;
    s->cur_norm[2] = 1.0f;
    s->cur_edge    = 1u;
    s->rpos[3]     = 1.0f;
    s->rpos_col[0] = s->rpos_col[1] = s->rpos_col[2] = s->rpos_col[3] = 1.0f;
    s->rpos_valid  = 1u;
    s->pixel_zoom_x = 1.0f;
    s->pixel_zoom_y = 1.0f;

    /* Matrix stacks */
    s->matrix_mode = GL_MODELVIEW;
    vgl_mat_identity(s->mv_stack[0]);
    vgl_mat_identity(s->proj_stack[0]);

    /* Pixel store & Client state */
    s->pack.alignment = 4; s->unpack.alignment = 4;
    c->cst.pack.alignment = 4; c->cst.unpack.alignment = 4;
    c->cst.pos.size = 4;  c->cst.pos.type  = GL_FLOAT;
    c->cst.norm.size = 3; c->cst.norm.type = GL_FLOAT;
    c->cst.col.size = 4;  c->cst.col.type  = GL_FLOAT;
    c->cst.scol.size = 3; c->cst.scol.type = GL_FLOAT;
    c->cst.fogc.size = 1; c->cst.fogc.type = GL_FLOAT;
    for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
        c->cst.tc[i].size = 4;
        c->cst.tc[i].type = GL_FLOAT;
    }

    c->imm_cap = 4096u;
    c->imm_buf = (vgl_vertex_t *)vgl_alloc(c->imm_cap * sizeof(vgl_vertex_t));
    c->fbos    = (vgl_fbo_obj_t *)vgl_alloc(VGL_MAX_FBOS * sizeof(vgl_fbo_obj_t));
    c->queries = (vgl_query_obj_t *)vgl_alloc(VGL_MAX_QUERIES * sizeof(vgl_query_obj_t));
    c->dirty_state = c->dirty_vp = c->dirty_scissor = c->dirty_fb = 1u;
    c->dirty_blend_col = c->dirty_stencil_ref = c->dirty_clip = 1u;
}

void vgl_state_destroy(vgl_ctx_t *c) {
    uint32_t i;
    if (!c) return;
    if (c->fbos) {
        /* Destroy FBO surfaces before VirGL context teardown */
        for (i = 0u; i < VGL_MAX_FBOS; i++) {
            if (c->fbos[i].used) {
                c->fbos[i].col_id = 0u;
                c->fbos[i].ds_id  = 0u;
                vgl_hw_fbo_update(c, &c->fbos[i]);
            }
        }
        vgl_free(c->fbos);
        c->fbos = NULL;
    }
    if (c->queries) {
        for (i = 0u; i < VGL_MAX_QUERIES; i++) {
            if (c->queries[i].used) vgl_hw_query_free(c, &c->queries[i]);
        }
        vgl_free(c->queries);
        c->queries = NULL;
    }
    if (c->imm_buf)      { vgl_free(c->imm_buf);      c->imm_buf = NULL; }
    if (c->attrib_stack) { vgl_free(c->attrib_stack); c->attrib_stack = NULL; }
    if (c->client_stack) { vgl_free(c->client_stack); c->client_stack = NULL; }
}

static void apply_attrib_copy(vgl_state_t *dst, const vgl_state_t *src, GLbitfield mask) {
    uint32_t i;
    if (mask == GL_ALL_ATTRIB_BITS) {
        /* Preserve all matrix stacks (MV, PROJ, TEX[0..3]) when copying via glPopAttrib! */
        uint32_t mv_top = dst->mv_top, proj_top = dst->proj_top;
        uint32_t t_top[VGL_MAX_TEX_UNITS];
        float *mv_save = (float *)vgl_alloc(sizeof(dst->mv_stack));
        float *pr_save = (float *)vgl_alloc(sizeof(dst->proj_stack));
        float *tx_save = (float *)vgl_alloc(VGL_MAX_TEX_UNITS * sizeof(dst->tu[0].mat_stack));
        for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
            t_top[i] = dst->tu[i].mat_top;
            if (tx_save) vgl_memcpy(tx_save + i * VGL_MAX_TEX_STACK * 16u, dst->tu[i].mat_stack, sizeof(dst->tu[i].mat_stack));
        }
        if (mv_save) vgl_memcpy(mv_save, dst->mv_stack, sizeof(dst->mv_stack));
        if (pr_save) vgl_memcpy(pr_save, dst->proj_stack, sizeof(dst->proj_stack));
        vgl_memcpy(dst, src, sizeof(*dst));
        if (mv_save) { vgl_memcpy(dst->mv_stack, mv_save, sizeof(dst->mv_stack)); dst->mv_top = mv_top; vgl_free(mv_save); }
        if (pr_save) { vgl_memcpy(dst->proj_stack, pr_save, sizeof(dst->proj_stack)); dst->proj_top = proj_top; vgl_free(pr_save); }
        for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
            dst->tu[i].mat_top = t_top[i];
            if (tx_save) vgl_memcpy(dst->tu[i].mat_stack, tx_save + i * VGL_MAX_TEX_STACK * 16u, sizeof(dst->tu[i].mat_stack));
        }
        if (tx_save) vgl_free(tx_save);
        return;
    }
    if (mask & GL_CURRENT_BIT) {
        vgl_memcpy(dst->cur_col, src->cur_col, 16u);
        vgl_memcpy(dst->cur_scol, src->cur_scol, 16u);
        vgl_memcpy(dst->cur_norm, src->cur_norm, 12u);
        vgl_memcpy(dst->cur_tc, src->cur_tc, sizeof(dst->cur_tc));
        dst->cur_fogc = src->cur_fogc;
        dst->cur_edge = src->cur_edge;
        vgl_memcpy(dst->rpos, src->rpos, 16u);
        vgl_memcpy(dst->rpos_col, src->rpos_col, 16u);
        dst->rpos_valid = src->rpos_valid;
    }
    if (mask & GL_POINT_BIT) {
        dst->point_size = src->point_size;
        dst->point_smooth = src->point_smooth;
        dst->point_sprite_en = src->point_sprite_en;
        dst->point_sprite_replace = src->point_sprite_replace;
    }
    if (mask & GL_LINE_BIT) {
        dst->line_width = src->line_width;
        dst->line_smooth = src->line_smooth;
        dst->line_stipple_en = src->line_stipple_en;
        dst->line_stipple_factor = src->line_stipple_factor;
        dst->line_stipple_pat = src->line_stipple_pat;
    }
    if (mask & GL_POLYGON_BIT) {
        dst->cull_en = src->cull_en;
        dst->cull_mode = src->cull_mode;
        dst->front_face = src->front_face;
        dst->poly_mode[0] = src->poly_mode[0];
        dst->poly_mode[1] = src->poly_mode[1];
        dst->poly_off_fill = src->poly_off_fill;
        dst->poly_off_line = src->poly_off_line;
        dst->poly_off_point = src->poly_off_point;
        dst->poly_off_factor = src->poly_off_factor;
        dst->poly_off_units = src->poly_off_units;
        dst->poly_stipple_en = src->poly_stipple_en;
    }
    if (mask & GL_LIGHTING_BIT) {
        dst->lighting_en = src->lighting_en;
        dst->color_mat_en = src->color_mat_en;
        dst->color_mat_face = src->color_mat_face;
        dst->color_mat_mode = src->color_mat_mode;
        dst->light_local_viewer = src->light_local_viewer;
        dst->light_two_side = src->light_two_side;
        dst->sep_specular = src->sep_specular;
        dst->shade_model = src->shade_model;
        vgl_memcpy(dst->light_ambient, src->light_ambient, 16u);
        vgl_memcpy(dst->lights, src->lights, sizeof(dst->lights));
        vgl_memcpy(dst->mat, src->mat, sizeof(dst->mat));
    }
    if (mask & GL_FOG_BIT) {
        dst->fog_en = src->fog_en;
        dst->fog_mode = src->fog_mode;
        dst->fog_coord_src = src->fog_coord_src;
        dst->fog_density = src->fog_density;
        dst->fog_start = src->fog_start;
        dst->fog_end = src->fog_end;
        vgl_memcpy(dst->fog_color, src->fog_color, 16u);
    }
    if (mask & GL_DEPTH_BUFFER_BIT) {
        dst->depth_test = src->depth_test;
        dst->depth_mask = src->depth_mask;
        dst->depth_func = src->depth_func;
        dst->clear_depth = src->clear_depth;
    }
    if (mask & GL_STENCIL_BUFFER_BIT) {
        dst->stencil_test = src->stencil_test;
        dst->clear_stencil = src->clear_stencil;
        for (i = 0u; i < 2u; i++) {
            dst->stencil_func[i]   = src->stencil_func[i];
            dst->stencil_ref[i]    = src->stencil_ref[i];
            dst->stencil_mask[i]   = src->stencil_mask[i];
            dst->stencil_wmask[i]  = src->stencil_wmask[i];
            dst->stencil_sfail[i]  = src->stencil_sfail[i];
            dst->stencil_dpfail[i] = src->stencil_dpfail[i];
            dst->stencil_dppass[i] = src->stencil_dppass[i];
        }
    }
    if (mask & GL_COLOR_BUFFER_BIT) {
        dst->alpha_test = src->alpha_test;
        dst->alpha_func = src->alpha_func;
        dst->alpha_ref  = src->alpha_ref;
        dst->blend_en   = src->blend_en;
        dst->blend_src_rgb = src->blend_src_rgb; dst->blend_dst_rgb = src->blend_dst_rgb;
        dst->blend_src_a   = src->blend_src_a;   dst->blend_dst_a   = src->blend_dst_a;
        dst->blend_eq_rgb  = src->blend_eq_rgb;  dst->blend_eq_a    = src->blend_eq_a;
        vgl_memcpy(dst->blend_color, src->blend_color, 16u);
        dst->dither_en = src->dither_en;
        dst->logicop_en = src->logicop_en;
        dst->logicop_mode = src->logicop_mode;
        dst->draw_buffer = src->draw_buffer;
        vgl_memcpy(dst->color_mask, src->color_mask, 4u);
        vgl_memcpy(dst->clear_color, src->clear_color, 16u);
    }
    if (mask & GL_VIEWPORT_BIT) {
        dst->vp_x = src->vp_x; dst->vp_y = src->vp_y;
        dst->vp_w = src->vp_w; dst->vp_h = src->vp_h;
        dst->depth_near = src->depth_near; dst->depth_far = src->depth_far;
    }
    if (mask & GL_SCISSOR_BIT) {
        dst->scissor_en = src->scissor_en;
        dst->sc_x = src->sc_x; dst->sc_y = src->sc_y;
        dst->sc_w = src->sc_w; dst->sc_h = src->sc_h;
    }
    if (mask & GL_TRANSFORM_BIT) {
        dst->matrix_mode = src->matrix_mode;
        dst->normalize_en = src->normalize_en;
        dst->rescale_normal_en = src->rescale_normal_en;
        vgl_memcpy(dst->clip_en, src->clip_en, sizeof(dst->clip_en));
        vgl_memcpy(dst->clip_plane, src->clip_plane, sizeof(dst->clip_plane));
    }
    if (mask & GL_TEXTURE_BIT) {
        dst->active_tex = src->active_tex;
        for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
            dst->tu[i].bound_1d   = src->tu[i].bound_1d;
            dst->tu[i].bound_2d   = src->tu[i].bound_2d;
            dst->tu[i].bound_cube = src->tu[i].bound_cube;
            dst->tu[i].en_1d      = src->tu[i].en_1d;
            dst->tu[i].en_2d      = src->tu[i].en_2d;
            dst->tu[i].en_cube    = src->tu[i].en_cube;
            dst->tu[i].env_mode   = src->tu[i].env_mode;
            vgl_memcpy(dst->tu[i].env_color, src->tu[i].env_color, 16u);
            dst->tu[i].comb_rgb   = src->tu[i].comb_rgb;
            dst->tu[i].comb_alpha = src->tu[i].comb_alpha;
            vgl_memcpy(dst->tu[i].src_rgb, src->tu[i].src_rgb, 12u);
            vgl_memcpy(dst->tu[i].src_alpha, src->tu[i].src_alpha, 12u);
            vgl_memcpy(dst->tu[i].op_rgb, src->tu[i].op_rgb, 12u);
            vgl_memcpy(dst->tu[i].op_alpha, src->tu[i].op_alpha, 12u);
            dst->tu[i].rgb_scale   = src->tu[i].rgb_scale;
            dst->tu[i].alpha_scale = src->tu[i].alpha_scale;
            dst->tu[i].lod_bias    = src->tu[i].lod_bias;
            vgl_memcpy(dst->tu[i].gen_en, src->tu[i].gen_en, 4u);
            vgl_memcpy(dst->tu[i].gen_mode, src->tu[i].gen_mode, 16u);
            vgl_memcpy(dst->tu[i].gen_obj, src->tu[i].gen_obj, sizeof(dst->tu[i].gen_obj));
            vgl_memcpy(dst->tu[i].gen_eye, src->tu[i].gen_eye, sizeof(dst->tu[i].gen_eye));
        }
    }
    if (mask & GL_ENABLE_BIT) {
        dst->alpha_test = src->alpha_test;
        dst->blend_en = src->blend_en;
        dst->cull_en = src->cull_en;
        dst->depth_test = src->depth_test;
        dst->dither_en = src->dither_en;
        dst->fog_en = src->fog_en;
        dst->lighting_en = src->lighting_en;
        dst->color_mat_en = src->color_mat_en;
        dst->line_smooth = src->line_smooth;
        dst->line_stipple_en = src->line_stipple_en;
        dst->logicop_en = src->logicop_en;
        dst->normalize_en = src->normalize_en;
        dst->rescale_normal_en = src->rescale_normal_en;
        dst->point_smooth = src->point_smooth;
        dst->poly_off_fill = src->poly_off_fill;
        dst->poly_off_line = src->poly_off_line;
        dst->poly_off_point = src->poly_off_point;
        dst->poly_stipple_en = src->poly_stipple_en;
        dst->scissor_en = src->scissor_en;
        dst->stencil_test = src->stencil_test;
        dst->color_sum_en = src->color_sum_en;
        dst->point_sprite_en = src->point_sprite_en;
        vgl_memcpy(dst->clip_en, src->clip_en, sizeof(dst->clip_en));
        for (i = 0u; i < VGL_MAX_LIGHTS; i++) dst->lights[i].enabled = src->lights[i].enabled;
        for (i = 0u; i < VGL_MAX_TEX_UNITS; i++) {
            dst->tu[i].en_1d = src->tu[i].en_1d;
            dst->tu[i].en_2d = src->tu[i].en_2d;
            dst->tu[i].en_cube = src->tu[i].en_cube;
            vgl_memcpy(dst->tu[i].gen_en, src->tu[i].gen_en, 4u);
        }
    }
    if (mask & GL_LIST_BIT) dst->list_base = src->list_base;
    if (mask & GL_PIXEL_MODE_BIT) {
        dst->read_buffer = src->read_buffer;
        dst->pixel_zoom_x = src->pixel_zoom_x;
        dst->pixel_zoom_y = src->pixel_zoom_y;
    }
}

void vgl_copy_context_state(vgl_ctx_t *dst, const vgl_ctx_t *src, UINT mask) {
    if (!dst || !src) return;
    apply_attrib_copy(&dst->st, &src->st, (GLbitfield)mask);
    dst->dirty_state = dst->dirty_vp = dst->dirty_scissor = 1u;
    dst->dirty_blend_col = dst->dirty_stencil_ref = dst->dirty_clip = 1u;
}

/* =========================================================================
 * Display Lists (Compact Bytecode Recorder & Replayer)
 * ========================================================================= */
enum {
    DL_OP_BEGIN = 1,
    DL_OP_END,
    DL_OP_VERTEX,
    DL_OP_COLOR,
    DL_OP_SCOLOR,
    DL_OP_NORMAL,
    DL_OP_TEXCOORD,
    DL_OP_FOGCOORD,
    DL_OP_EDGEFLAG,
    DL_OP_MAT_MODE,
    DL_OP_LOAD_ID,
    DL_OP_LOAD_MAT,
    DL_OP_MULT_MAT,
    DL_OP_PUSH_MAT,
    DL_OP_POP_MAT,
    DL_OP_ENABLE,
    DL_OP_DISABLE,
    DL_OP_SHADE_MODEL,
    DL_OP_FRONT_FACE,
    DL_OP_CULL_FACE,
    DL_OP_POLY_MODE,
    DL_OP_BLEND_FUNC,
    DL_OP_DEPTH_FUNC,
    DL_OP_DEPTH_MASK,
    DL_OP_ALPHA_FUNC,
    DL_OP_COLOR_MASK,
    DL_OP_LINE_WIDTH,
    DL_OP_POINT_SIZE,
    DL_OP_CLEAR,
    DL_OP_CLEAR_COLOR,
    DL_OP_VIEWPORT,
    DL_OP_SCISSOR,
    DL_OP_MATERIAL,
    DL_OP_LIGHT,
    DL_OP_COLOR_MAT,
    DL_OP_FOG,
    DL_OP_CLIP_PLANE,
    DL_OP_BIND_TEX,
    DL_OP_TEXENV,
    DL_OP_ACTIVE_TEX,
    DL_OP_PUSH_ATTRIB,
    DL_OP_POP_ATTRIB,
    DL_OP_CALL_LIST,
    DL_OP_LIST_BASE,
    DL_OP_DRAW_BATCH,
    DL_OP_RASTER_POS,
    DL_OP_BITMAP
};

static vgl_dlist_obj_t *dl_slot(vgl_ctx_t *c, GLuint id) {
    if (!c || !c->share || !c->share->dlist || id == 0u || id > VGL_MAX_DLISTS) return NULL;
    return &c->share->dlist[id - 1u];
}

static void dl_emit(vgl_ctx_t *c, uint8_t op, const void *payload, uint32_t sz) {
    vgl_dlist_obj_t *dl;
    uint32_t need;
    if (!c || !c->rec_list || c->list_nest > 0u) return;
    EnterCriticalSection(&c->share->cs);
    dl = dl_slot(c, c->rec_list);
    if (dl && dl->used) {
        need = dl->len + 4u + sz;
        if (need > dl->cap) {
            uint32_t ncap = dl->cap ? (dl->cap * 2u) : 1024u;
            while (ncap < need) ncap *= 2u;
            dl->cmds = (uint8_t *)vgl_realloc(dl->cmds, ncap);
            if (dl->cmds) dl->cap = ncap;
            else { dl->cap = 0u; dl->len = 0u; LeaveCriticalSection(&c->share->cs); return; }
        }
        dl->cmds[dl->len + 0u] = op;
        dl->cmds[dl->len + 1u] = 0u;
        dl->cmds[dl->len + 2u] = (uint8_t)(sz & 0xFFu);
        dl->cmds[dl->len + 3u] = (uint8_t)((sz >> 8) & 0xFFu);
        if (sz && payload) vgl_memcpy(dl->cmds + dl->len + 4u, payload, sz);
        dl->len += 4u + sz;
    }
    LeaveCriticalSection(&c->share->cs);
}

static void dl_emit_u1(vgl_ctx_t *c, uint8_t op, uint32_t a) { dl_emit(c, op, &a, 4u); }
static void dl_emit_u2(vgl_ctx_t *c, uint8_t op, uint32_t a, uint32_t b) { uint32_t p[2] = { a, b }; dl_emit(c, op, p, 8u); }
static void dl_emit_f1(vgl_ctx_t *c, uint8_t op, float a) { dl_emit(c, op, &a, 4u); }

void vgl_dl_rec_bind_tex(vgl_ctx_t *c, GLenum target, GLuint tex) {
    dl_emit_u2(c, DL_OP_BIND_TEX, target, tex);
}

void vgl_dl_rec_texenv(vgl_ctx_t *c, GLenum target, GLenum pname, const GLfloat *params) {
    struct { uint32_t t, p; float v[4]; } pkt;
    pkt.t = target; pkt.p = pname;
    pkt.v[0] = params[0];
    if (pname == GL_TEXTURE_ENV_COLOR) { pkt.v[1]=params[1]; pkt.v[2]=params[2]; pkt.v[3]=params[3]; }
    else { pkt.v[1]=pkt.v[2]=pkt.v[3]=0.0f; }
    dl_emit(c, DL_OP_TEXENV, &pkt, sizeof(pkt));
}

void vgl_dl_rec_bitmap(vgl_ctx_t *c, GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig,
                       GLfloat xmove, GLfloat ymove, const GLubyte *bitmap) {
    uint32_t align = (c->cst.unpack.alignment > 0) ? (uint32_t)c->cst.unpack.alignment : 4u;
    uint32_t row_b = (w > 0) ? ((((uint32_t)(w + 7) >> 3) + align - 1u) & ~(align - 1u)) : 0u;
    uint32_t bsz   = (bitmap && w > 0 && h > 0) ? (row_b * (uint32_t)h) : 0u;
    uint32_t hdr_sz = 28u;
    uint8_t *pkt;
    if (hdr_sz + bsz > 60000u) return;
    pkt = (uint8_t *)vgl_alloc(hdr_sz + bsz);
    if (!pkt) return;
    *(int32_t *)(pkt + 0)  = w;
    *(int32_t *)(pkt + 4)  = h;
    *(float *)(pkt + 8)    = xorig;
    *(float *)(pkt + 12)   = yorig;
    *(float *)(pkt + 16)   = xmove;
    *(float *)(pkt + 20)   = ymove;
    *(uint32_t *)(pkt + 24) = bsz;
    if (bsz) vgl_memcpy(pkt + 28, bitmap, bsz);
    dl_emit(c, DL_OP_BITMAP, pkt, hdr_sz + bsz);
    vgl_free(pkt);
}

GLuint APIENTRY vgl_glGenLists(GLsizei range) {
    vgl_ctx_t *c = vgl_get_current();
    uint32_t i, run = 0u, start = 0u;
    if (!c) return 0u;
    if (range < 0) { vgl_set_error(c, GL_INVALID_VALUE); return 0u; }
    if (range == 0) return 0u;
    EnterCriticalSection(&c->share->cs);
    for (i = 0u; i < VGL_MAX_DLISTS; i++) {
        if (!c->share->dlist[i].used) {
            if (run == 0u) start = i;
            run++;
            if (run == (uint32_t)range) {
                uint32_t k;
                for (k = 0u; k < (uint32_t)range; k++) {
                    vgl_memset(&c->share->dlist[start + k], 0, sizeof(vgl_dlist_obj_t));
                    c->share->dlist[start + k].used = 1u;
                }
                LeaveCriticalSection(&c->share->cs);
                return start + 1u;
            }
        } else {
            run = 0u;
        }
    }
    LeaveCriticalSection(&c->share->cs);
    return 0u;
}

GLboolean APIENTRY vgl_glIsList(GLuint list) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_dlist_obj_t *dl = dl_slot(c, list);
    return (dl && dl->used) ? GL_TRUE : GL_FALSE;
}

void APIENTRY vgl_glDeleteLists(GLuint list, GLsizei range) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c) return;
    if (range < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < range; i++) {
        vgl_dlist_obj_t *dl = dl_slot(c, list + (GLuint)i);
        if (dl && dl->used) {
            if (dl->cmds) vgl_free(dl->cmds);
            vgl_memset(dl, 0, sizeof(*dl));
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glListBase(GLuint base) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_LIST_BASE, base);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.list_base = base;
}

void APIENTRY vgl_glNewList(GLuint list, GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_dlist_obj_t *dl;
    if (!c) return;
    if (list == 0u || (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE)) {
        vgl_set_error(c, GL_INVALID_VALUE); return;
    }
    if (c->rec_list || c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    EnterCriticalSection(&c->share->cs);
    dl = dl_slot(c, list);
    if (dl) {
        dl->used = 1u;
        dl->compiled = 0u;
        dl->len = 0u;
    }
    LeaveCriticalSection(&c->share->cs);
    if (!dl) { vgl_set_error(c, GL_OUT_OF_MEMORY); return; }
    c->rec_list = list;
    c->rec_mode = mode;
}

void APIENTRY vgl_glEndList(void) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_dlist_obj_t *dl;
    if (!c || !c->rec_list) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    EnterCriticalSection(&c->share->cs);
    dl = dl_slot(c, c->rec_list);
    if (dl) dl->compiled = 1u;
    LeaveCriticalSection(&c->share->cs);
    c->rec_list = 0u;
    c->rec_mode = 0u;
}

static void dl_exec_list(vgl_ctx_t *c, GLuint list);

void APIENTRY vgl_glCallList(GLuint list) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_CALL_LIST, list);
        if (c->rec_mode == GL_COMPILE) return;
    }
    dl_exec_list(c, list);
}

void APIENTRY vgl_glCallLists(GLsizei n, GLenum type, const GLvoid *lists) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c || !lists) return;
    if (n < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    for (i = 0; i < n; i++) {
        GLint off = 0;
        switch (type) {
            case GL_BYTE:           off = ((const GLbyte *)lists)[i]; break;
            case GL_UNSIGNED_BYTE:  off = ((const GLubyte *)lists)[i]; break;
            case GL_SHORT:          off = ((const GLshort *)lists)[i]; break;
            case GL_UNSIGNED_SHORT: off = ((const GLushort *)lists)[i]; break;
            case GL_INT:            off = ((const GLint *)lists)[i]; break;
            case GL_UNSIGNED_INT:   off = (GLint)((const GLuint *)lists)[i]; break;
            case GL_FLOAT:          off = (GLint)((const GLfloat *)lists)[i]; break;
            case GL_2_BYTES:        { const uint8_t *p = (const uint8_t *)lists + i*2; off = ((int)p[0]<<8)|p[1]; break; }
            case GL_3_BYTES:        { const uint8_t *p = (const uint8_t *)lists + i*3; off = ((int)p[0]<<16)|((int)p[1]<<8)|p[2]; break; }
            case GL_4_BYTES:        { const uint8_t *p = (const uint8_t *)lists + i*4; off = ((int)p[0]<<24)|((int)p[1]<<16)|((int)p[2]<<8)|p[3]; break; }
            default: vgl_set_error(c, GL_INVALID_ENUM); return;
        }
        vgl_glCallList((GLuint)((GLint)c->st.list_base + off));
    }
}

/* =========================================================================
 * Immediate Mode Vertex Builder
 * ========================================================================= */
static void apply_color_material(vgl_ctx_t *c, const float col[4]) {
    if (!c->st.color_mat_en) return;
    int do_f = (c->st.color_mat_face == GL_FRONT || c->st.color_mat_face == GL_FRONT_AND_BACK);
    int do_b = (c->st.color_mat_face == GL_BACK  || c->st.color_mat_face == GL_FRONT_AND_BACK);
    int side;
    for (side = 0; side < 2; side++) {
        if ((side == 0 && !do_f) || (side == 1 && !do_b)) continue;
        switch (c->st.color_mat_mode) {
            case GL_AMBIENT:             vgl_memcpy(c->st.mat[side].ambient, col, 16u); break;
            case GL_DIFFUSE:             vgl_memcpy(c->st.mat[side].diffuse, col, 16u); break;
            case GL_SPECULAR:            vgl_memcpy(c->st.mat[side].specular, col, 16u); break;
            case GL_EMISSION:            vgl_memcpy(c->st.mat[side].emission, col, 16u); break;
            case GL_AMBIENT_AND_DIFFUSE: vgl_memcpy(c->st.mat[side].ambient, col, 16u);
                                         vgl_memcpy(c->st.mat[side].diffuse, col, 16u); break;
            default: break;
        }
    }
}

static void emit_vertex4f(vgl_ctx_t *c, float x, float y, float z, float w) {
    vgl_vertex_t *v;
    uint32_t u;
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        float p[4] = { x, y, z, w };
        dl_emit(c, DL_OP_VERTEX, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (!c->in_begin) return;
    if (c->imm_cnt >= c->imm_cap) {
        uint32_t ncap = c->imm_cap ? (c->imm_cap * 2u) : 4096u;
        vgl_vertex_t *nb = (vgl_vertex_t *)vgl_realloc(c->imm_buf, ncap * sizeof(vgl_vertex_t));
        if (!nb) return;
        c->imm_buf = nb;
        c->imm_cap = ncap;
    }
    v = &c->imm_buf[c->imm_cnt++];
    v->pos[0]  = x; v->pos[1] = y; v->pos[2] = z; v->pos[3] = w;
    v->norm[0] = c->st.cur_norm[0]; v->norm[1] = c->st.cur_norm[1];
    v->norm[2] = c->st.cur_norm[2]; v->norm[3] = c->st.cur_fogc;
    v->col[0]  = c->st.cur_col[0];  v->col[1]  = c->st.cur_col[1];
    v->col[2]  = c->st.cur_col[2];  v->col[3]  = c->st.cur_col[3];
    v->scol[0] = c->st.cur_scol[0]; v->scol[1] = c->st.cur_scol[1];
    v->scol[2] = c->st.cur_scol[2]; v->scol[3] = c->st.cur_scol[3];
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        v->tc[u][0] = c->st.cur_tc[u][0]; v->tc[u][1] = c->st.cur_tc[u][1];
        v->tc[u][2] = c->st.cur_tc[u][2]; v->tc[u][3] = c->st.cur_tc[u][3];
    }
}

void APIENTRY vgl_glBegin(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_BEGIN, mode);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (mode > GL_POLYGON) { vgl_set_error(c, GL_INVALID_ENUM); return; }
    c->in_begin   = 1u;
    c->begin_mode = mode;
    c->imm_cnt    = 0u;
}

void APIENTRY vgl_glEnd(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_END, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (!c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    c->in_begin = 0u;
    if (c->imm_cnt > 0u) {
        vgl_hw_draw_vertices(c, c->begin_mode, c->imm_buf, c->imm_cnt, NULL, 0u);
        c->imm_cnt = 0u;
    }
}

static void set_color4f(vgl_ctx_t *c, float r, float g, float b, float a) {
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        float p[4] = { r, g, b, a };
        dl_emit(c, DL_OP_COLOR, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_col[0] = r; c->st.cur_col[1] = g; c->st.cur_col[2] = b; c->st.cur_col[3] = a;
    if (c->st.color_mat_en) apply_color_material(c, c->st.cur_col);
}

static void set_normal3f(vgl_ctx_t *c, float x, float y, float z) {
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        float p[3] = { x, y, z };
        dl_emit(c, DL_OP_NORMAL, p, 12u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_norm[0] = x; c->st.cur_norm[1] = y; c->st.cur_norm[2] = z;
}

static void set_texcoord4f(vgl_ctx_t *c, uint32_t unit, float s, float t, float r, float q) {
    if (!c || unit >= VGL_MAX_TEX_UNITS) return;
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t u; float v[4]; } pkt;
        pkt.u = unit; pkt.v[0]=s; pkt.v[1]=t; pkt.v[2]=r; pkt.v[3]=q;
        dl_emit(c, DL_OP_TEXCOORD, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_tc[unit][0] = s; c->st.cur_tc[unit][1] = t;
    c->st.cur_tc[unit][2] = r; c->st.cur_tc[unit][3] = q;
}

static inline float sb_to_f(GLbyte v)   { return (2.0f * (float)v + 1.0f) / 255.0f; }
static inline float ub_to_f(GLubyte v)  { return (float)v / 255.0f; }
static inline float ss_to_f(GLshort v)  { return (2.0f * (float)v + 1.0f) / 65535.0f; }
static inline float us_to_f(GLushort v) { return (float)v / 65535.0f; }
static inline float si_to_f(GLint v)    { return (float)((2.0 * (double)v + 1.0) / 4294967295.0); }
static inline float ui_to_f(GLuint v)   { return (float)((double)v / 4294967295.0); }

void APIENTRY vgl_glColor3b(GLbyte r, GLbyte g, GLbyte b)       { set_color4f(vgl_get_current(), sb_to_f(r), sb_to_f(g), sb_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3bv(const GLbyte *v)                    { if (v) vgl_glColor3b(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3d(GLdouble r, GLdouble g, GLdouble b)  { set_color4f(vgl_get_current(), (float)r, (float)g, (float)b, 1.0f); }
void APIENTRY vgl_glColor3dv(const GLdouble *v)                  { if (v) vgl_glColor3d(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3f(GLfloat r, GLfloat g, GLfloat b)     { set_color4f(vgl_get_current(), r, g, b, 1.0f); }
void APIENTRY vgl_glColor3fv(const GLfloat *v)                   { if (v) set_color4f(vgl_get_current(), v[0], v[1], v[2], 1.0f); }
void APIENTRY vgl_glColor3i(GLint r, GLint g, GLint b)           { set_color4f(vgl_get_current(), si_to_f(r), si_to_f(g), si_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3iv(const GLint *v)                     { if (v) vgl_glColor3i(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3s(GLshort r, GLshort g, GLshort b)     { set_color4f(vgl_get_current(), ss_to_f(r), ss_to_f(g), ss_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3sv(const GLshort *v)                   { if (v) vgl_glColor3s(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3ub(GLubyte r, GLubyte g, GLubyte b)    { set_color4f(vgl_get_current(), ub_to_f(r), ub_to_f(g), ub_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3ubv(const GLubyte *v)                  { if (v) vgl_glColor3ub(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3ui(GLuint r, GLuint g, GLuint b)       { set_color4f(vgl_get_current(), ui_to_f(r), ui_to_f(g), ui_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3uiv(const GLuint *v)                   { if (v) vgl_glColor3ui(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor3us(GLushort r, GLushort g, GLushort b) { set_color4f(vgl_get_current(), us_to_f(r), us_to_f(g), us_to_f(b), 1.0f); }
void APIENTRY vgl_glColor3usv(const GLushort *v)                 { if (v) vgl_glColor3us(v[0], v[1], v[2]); }
void APIENTRY vgl_glColor4b(GLbyte r, GLbyte g, GLbyte b, GLbyte a)         { set_color4f(vgl_get_current(), sb_to_f(r), sb_to_f(g), sb_to_f(b), sb_to_f(a)); }
void APIENTRY vgl_glColor4bv(const GLbyte *v)                               { if (v) vgl_glColor4b(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4d(GLdouble r, GLdouble g, GLdouble b, GLdouble a) { set_color4f(vgl_get_current(), (float)r, (float)g, (float)b, (float)a); }
void APIENTRY vgl_glColor4dv(const GLdouble *v)                             { if (v) vgl_glColor4d(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)     { set_color4f(vgl_get_current(), r, g, b, a); }
void APIENTRY vgl_glColor4fv(const GLfloat *v)                              { if (v) set_color4f(vgl_get_current(), v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4i(GLint r, GLint g, GLint b, GLint a)             { set_color4f(vgl_get_current(), si_to_f(r), si_to_f(g), si_to_f(b), si_to_f(a)); }
void APIENTRY vgl_glColor4iv(const GLint *v)                                { if (v) vgl_glColor4i(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4s(GLshort r, GLshort g, GLshort b, GLshort a)     { set_color4f(vgl_get_current(), ss_to_f(r), ss_to_f(g), ss_to_f(b), ss_to_f(a)); }
void APIENTRY vgl_glColor4sv(const GLshort *v)                              { if (v) vgl_glColor4s(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)    { set_color4f(vgl_get_current(), ub_to_f(r), ub_to_f(g), ub_to_f(b), ub_to_f(a)); }
void APIENTRY vgl_glColor4ubv(const GLubyte *v)                             { if (v) vgl_glColor4ub(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4ui(GLuint r, GLuint g, GLuint b, GLuint a)        { set_color4f(vgl_get_current(), ui_to_f(r), ui_to_f(g), ui_to_f(b), ui_to_f(a)); }
void APIENTRY vgl_glColor4uiv(const GLuint *v)                              { if (v) vgl_glColor4ui(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glColor4us(GLushort r, GLushort g, GLushort b, GLushort a){ set_color4f(vgl_get_current(), us_to_f(r), us_to_f(g), us_to_f(b), us_to_f(a)); }
void APIENTRY vgl_glColor4usv(const GLushort *v)                            { if (v) vgl_glColor4us(v[0], v[1], v[2], v[3]); }

void APIENTRY vgl_glSecondaryColor3f(GLfloat r, GLfloat g, GLfloat b) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        float p[4] = { r, g, b, 1.0f };
        dl_emit(c, DL_OP_SCOLOR, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_scol[0] = r; c->st.cur_scol[1] = g; c->st.cur_scol[2] = b; c->st.cur_scol[3] = 1.0f;
}
void APIENTRY vgl_glSecondaryColor3fv(const GLfloat *v) { if (v) vgl_glSecondaryColor3f(v[0], v[1], v[2]); }
void APIENTRY vgl_glSecondaryColor3ub(GLubyte r, GLubyte g, GLubyte b) { vgl_glSecondaryColor3f(ub_to_f(r), ub_to_f(g), ub_to_f(b)); }
void APIENTRY vgl_glSecondaryColor3ubv(const GLubyte *v) { if (v) vgl_glSecondaryColor3ub(v[0], v[1], v[2]); }

void APIENTRY vgl_glFogCoordf(GLfloat coord) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_f1(c, DL_OP_FOGCOORD, coord);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_fogc = coord;
}
void APIENTRY vgl_glFogCoordfv(const GLfloat *coord) { if (coord) vgl_glFogCoordf(*coord); }
void APIENTRY vgl_glFogCoordd(GLdouble coord) { vgl_glFogCoordf((float)coord); }
void APIENTRY vgl_glFogCoorddv(const GLdouble *coord) { if (coord) vgl_glFogCoordf((float)*coord); }

void APIENTRY vgl_glEdgeFlag(GLboolean flag) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_EDGEFLAG, flag ? 1u : 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.cur_edge = flag ? 1u : 0u;
}
void APIENTRY vgl_glEdgeFlagv(const GLboolean *flag) { if (flag) vgl_glEdgeFlag(*flag); }

void APIENTRY vgl_glNormal3b(GLbyte x, GLbyte y, GLbyte z)      { set_normal3f(vgl_get_current(), sb_to_f(x), sb_to_f(y), sb_to_f(z)); }
void APIENTRY vgl_glNormal3bv(const GLbyte *v)                  { if (v) vgl_glNormal3b(v[0], v[1], v[2]); }
void APIENTRY vgl_glNormal3d(GLdouble x, GLdouble y, GLdouble z){ set_normal3f(vgl_get_current(), (float)x, (float)y, (float)z); }
void APIENTRY vgl_glNormal3dv(const GLdouble *v)                { if (v) vgl_glNormal3d(v[0], v[1], v[2]); }
void APIENTRY vgl_glNormal3f(GLfloat x, GLfloat y, GLfloat z)   { set_normal3f(vgl_get_current(), x, y, z); }
void APIENTRY vgl_glNormal3fv(const GLfloat *v)                 { if (v) set_normal3f(vgl_get_current(), v[0], v[1], v[2]); }
void APIENTRY vgl_glNormal3i(GLint x, GLint y, GLint z)         { set_normal3f(vgl_get_current(), si_to_f(x), si_to_f(y), si_to_f(z)); }
void APIENTRY vgl_glNormal3iv(const GLint *v)                   { if (v) vgl_glNormal3i(v[0], v[1], v[2]); }
void APIENTRY vgl_glNormal3s(GLshort x, GLshort y, GLshort z)   { set_normal3f(vgl_get_current(), ss_to_f(x), ss_to_f(y), ss_to_f(z)); }
void APIENTRY vgl_glNormal3sv(const GLshort *v)                 { if (v) vgl_glNormal3s(v[0], v[1], v[2]); }

void APIENTRY vgl_glTexCoord1d(GLdouble s) { set_texcoord4f(vgl_get_current(), 0u, (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord1dv(const GLdouble *v) { if (v) vgl_glTexCoord1d(v[0]); }
void APIENTRY vgl_glTexCoord1f(GLfloat s) { set_texcoord4f(vgl_get_current(), 0u, s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord1fv(const GLfloat *v) { if (v) vgl_glTexCoord1f(v[0]); }
void APIENTRY vgl_glTexCoord1i(GLint s) { set_texcoord4f(vgl_get_current(), 0u, (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord1iv(const GLint *v) { if (v) vgl_glTexCoord1i(v[0]); }
void APIENTRY vgl_glTexCoord1s(GLshort s) { set_texcoord4f(vgl_get_current(), 0u, (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord1sv(const GLshort *v) { if (v) vgl_glTexCoord1s(v[0]); }
void APIENTRY vgl_glTexCoord2d(GLdouble s, GLdouble t) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord2dv(const GLdouble *v) { if (v) vgl_glTexCoord2d(v[0], v[1]); }
void APIENTRY vgl_glTexCoord2f(GLfloat s, GLfloat t) { set_texcoord4f(vgl_get_current(), 0u, s, t, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord2fv(const GLfloat *v) { if (v) vgl_glTexCoord2f(v[0], v[1]); }
void APIENTRY vgl_glTexCoord2i(GLint s, GLint t) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord2iv(const GLint *v) { if (v) vgl_glTexCoord2i(v[0], v[1]); }
void APIENTRY vgl_glTexCoord2s(GLshort s, GLshort t) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, 0.f, 1.f); }
void APIENTRY vgl_glTexCoord2sv(const GLshort *v) { if (v) vgl_glTexCoord2s(v[0], v[1]); }
void APIENTRY vgl_glTexCoord3d(GLdouble s, GLdouble t, GLdouble r) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, 1.f); }
void APIENTRY vgl_glTexCoord3dv(const GLdouble *v) { if (v) vgl_glTexCoord3d(v[0], v[1], v[2]); }
void APIENTRY vgl_glTexCoord3f(GLfloat s, GLfloat t, GLfloat r) { set_texcoord4f(vgl_get_current(), 0u, s, t, r, 1.f); }
void APIENTRY vgl_glTexCoord3fv(const GLfloat *v) { if (v) vgl_glTexCoord3f(v[0], v[1], v[2]); }
void APIENTRY vgl_glTexCoord3i(GLint s, GLint t, GLint r) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, 1.f); }
void APIENTRY vgl_glTexCoord3iv(const GLint *v) { if (v) vgl_glTexCoord3i(v[0], v[1], v[2]); }
void APIENTRY vgl_glTexCoord3s(GLshort s, GLshort t, GLshort r) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, 1.f); }
void APIENTRY vgl_glTexCoord3sv(const GLshort *v) { if (v) vgl_glTexCoord3s(v[0], v[1], v[2]); }
void APIENTRY vgl_glTexCoord4d(GLdouble s, GLdouble t, GLdouble r, GLdouble q) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, (float)q); }
void APIENTRY vgl_glTexCoord4dv(const GLdouble *v) { if (v) vgl_glTexCoord4d(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glTexCoord4f(GLfloat s, GLfloat t, GLfloat r, GLfloat q) { set_texcoord4f(vgl_get_current(), 0u, s, t, r, q); }
void APIENTRY vgl_glTexCoord4fv(const GLfloat *v) { if (v) vgl_glTexCoord4f(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glTexCoord4i(GLint s, GLint t, GLint r, GLint q) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, (float)q); }
void APIENTRY vgl_glTexCoord4iv(const GLint *v) { if (v) vgl_glTexCoord4i(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glTexCoord4s(GLshort s, GLshort t, GLshort r, GLshort q) { set_texcoord4f(vgl_get_current(), 0u, (float)s, (float)t, (float)r, (float)q); }
void APIENTRY vgl_glTexCoord4sv(const GLshort *v) { if (v) vgl_glTexCoord4s(v[0], v[1], v[2], v[3]); }

static uint32_t tex_unit_idx(GLenum target) {
    return (target >= GL_TEXTURE0 && target < GL_TEXTURE0 + VGL_MAX_TEX_UNITS) ? (uint32_t)(target - GL_TEXTURE0) : VGL_MAX_TEX_UNITS;
}
void APIENTRY vgl_glMultiTexCoord1f(GLenum t, GLfloat s) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord1fv(GLenum t, const GLfloat *v) { if (v) vgl_glMultiTexCoord1f(t, v[0]); }
void APIENTRY vgl_glMultiTexCoord1d(GLenum t, GLdouble s) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord1dv(GLenum t, const GLdouble *v) { if (v) vgl_glMultiTexCoord1d(t, v[0]); }
void APIENTRY vgl_glMultiTexCoord1i(GLenum t, GLint s) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord1iv(GLenum t, const GLint *v) { if (v) vgl_glMultiTexCoord1i(t, v[0]); }
void APIENTRY vgl_glMultiTexCoord1s(GLenum t, GLshort s) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, 0.f, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord1sv(GLenum t, const GLshort *v) { if (v) vgl_glMultiTexCoord1s(t, v[0]); }
void APIENTRY vgl_glMultiTexCoord2f(GLenum t, GLfloat s, GLfloat u) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), s, u, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord2fv(GLenum t, const GLfloat *v) { if (v) vgl_glMultiTexCoord2f(t, v[0], v[1]); }
void APIENTRY vgl_glMultiTexCoord2d(GLenum t, GLdouble s, GLdouble u) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord2dv(GLenum t, const GLdouble *v) { if (v) vgl_glMultiTexCoord2d(t, v[0], v[1]); }
void APIENTRY vgl_glMultiTexCoord2i(GLenum t, GLint s, GLint u) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord2iv(GLenum t, const GLint *v) { if (v) vgl_glMultiTexCoord2i(t, v[0], v[1]); }
void APIENTRY vgl_glMultiTexCoord2s(GLenum t, GLshort s, GLshort u) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, 0.f, 1.f); }
void APIENTRY vgl_glMultiTexCoord2sv(GLenum t, const GLshort *v) { if (v) vgl_glMultiTexCoord2s(t, v[0], v[1]); }
void APIENTRY vgl_glMultiTexCoord3f(GLenum t, GLfloat s, GLfloat u, GLfloat r) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), s, u, r, 1.f); }
void APIENTRY vgl_glMultiTexCoord3fv(GLenum t, const GLfloat *v) { if (v) vgl_glMultiTexCoord3f(t, v[0], v[1], v[2]); }
void APIENTRY vgl_glMultiTexCoord3d(GLenum t, GLdouble s, GLdouble u, GLdouble r) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, 1.f); }
void APIENTRY vgl_glMultiTexCoord3dv(GLenum t, const GLdouble *v) { if (v) vgl_glMultiTexCoord3d(t, v[0], v[1], v[2]); }
void APIENTRY vgl_glMultiTexCoord3i(GLenum t, GLint s, GLint u, GLint r) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, 1.f); }
void APIENTRY vgl_glMultiTexCoord3iv(GLenum t, const GLint *v) { if (v) vgl_glMultiTexCoord3i(t, v[0], v[1], v[2]); }
void APIENTRY vgl_glMultiTexCoord3s(GLenum t, GLshort s, GLshort u, GLshort r) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, 1.f); }
void APIENTRY vgl_glMultiTexCoord3sv(GLenum t, const GLshort *v) { if (v) vgl_glMultiTexCoord3s(t, v[0], v[1], v[2]); }
void APIENTRY vgl_glMultiTexCoord4f(GLenum t, GLfloat s, GLfloat u, GLfloat r, GLfloat q) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), s, u, r, q); }
void APIENTRY vgl_glMultiTexCoord4fv(GLenum t, const GLfloat *v) { if (v) vgl_glMultiTexCoord4f(t, v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glMultiTexCoord4d(GLenum t, GLdouble s, GLdouble u, GLdouble r, GLdouble q) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, (float)q); }
void APIENTRY vgl_glMultiTexCoord4dv(GLenum t, const GLdouble *v) { if (v) vgl_glMultiTexCoord4d(t, v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glMultiTexCoord4i(GLenum t, GLint s, GLint u, GLint r, GLint q) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, (float)q); }
void APIENTRY vgl_glMultiTexCoord4iv(GLenum t, const GLint *v) { if (v) vgl_glMultiTexCoord4i(t, v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glMultiTexCoord4s(GLenum t, GLshort s, GLshort u, GLshort r, GLshort q) { set_texcoord4f(vgl_get_current(), tex_unit_idx(t), (float)s, (float)u, (float)r, (float)q); }
void APIENTRY vgl_glMultiTexCoord4sv(GLenum t, const GLshort *v) { if (v) vgl_glMultiTexCoord4s(t, v[0], v[1], v[2], v[3]); }

void APIENTRY vgl_glVertex2d(GLdouble x, GLdouble y) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glVertex2dv(const GLdouble *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], 0.f, 1.f); }
void APIENTRY vgl_glVertex2f(GLfloat x, GLfloat y) { emit_vertex4f(vgl_get_current(), x, y, 0.f, 1.f); }
void APIENTRY vgl_glVertex2fv(const GLfloat *v) { if (v) emit_vertex4f(vgl_get_current(), v[0], v[1], 0.f, 1.f); }
void APIENTRY vgl_glVertex2i(GLint x, GLint y) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glVertex2iv(const GLint *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], 0.f, 1.f); }
void APIENTRY vgl_glVertex2s(GLshort x, GLshort y) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glVertex2sv(const GLshort *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], 0.f, 1.f); }
void APIENTRY vgl_glVertex3d(GLdouble x, GLdouble y, GLdouble z) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glVertex3dv(const GLdouble *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], 1.f); }
void APIENTRY vgl_glVertex3f(GLfloat x, GLfloat y, GLfloat z) { emit_vertex4f(vgl_get_current(), x, y, z, 1.f); }
void APIENTRY vgl_glVertex3fv(const GLfloat *v) { if (v) emit_vertex4f(vgl_get_current(), v[0], v[1], v[2], 1.f); }
void APIENTRY vgl_glVertex3i(GLint x, GLint y, GLint z) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glVertex3iv(const GLint *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], 1.f); }
void APIENTRY vgl_glVertex3s(GLshort x, GLshort y, GLshort z) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glVertex3sv(const GLshort *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], 1.f); }
void APIENTRY vgl_glVertex4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glVertex4dv(const GLdouble *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void APIENTRY vgl_glVertex4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { emit_vertex4f(vgl_get_current(), x, y, z, w); }
void APIENTRY vgl_glVertex4fv(const GLfloat *v) { if (v) emit_vertex4f(vgl_get_current(), v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glVertex4i(GLint x, GLint y, GLint z, GLint w) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glVertex4iv(const GLint *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }
void APIENTRY vgl_glVertex4s(GLshort x, GLshort y, GLshort z, GLshort w) { emit_vertex4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glVertex4sv(const GLshort *v) { if (v) emit_vertex4f(vgl_get_current(), (float)v[0], (float)v[1], (float)v[2], (float)v[3]); }

void APIENTRY vgl_glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2) {
    vgl_glBegin(GL_QUADS);
    vgl_glVertex2f(x1, y1);
    vgl_glVertex2f(x2, y1);
    vgl_glVertex2f(x2, y2);
    vgl_glVertex2f(x1, y2);
    vgl_glEnd();
}
void APIENTRY vgl_glRectfv(const GLfloat *v1, const GLfloat *v2) { if (v1 && v2) vgl_glRectf(v1[0], v1[1], v2[0], v2[1]); }
void APIENTRY vgl_glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2) { vgl_glRectf((float)x1, (float)y1, (float)x2, (float)y2); }
void APIENTRY vgl_glRectdv(const GLdouble *v1, const GLdouble *v2) { if (v1 && v2) vgl_glRectd(v1[0], v1[1], v2[0], v2[1]); }
void APIENTRY vgl_glRecti(GLint x1, GLint y1, GLint x2, GLint y2) { vgl_glRectf((float)x1, (float)y1, (float)x2, (float)y2); }
void APIENTRY vgl_glRectiv(const GLint *v1, const GLint *v2) { if (v1 && v2) vgl_glRecti(v1[0], v1[1], v2[0], v2[1]); }
void APIENTRY vgl_glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2) { vgl_glRectf((float)x1, (float)y1, (float)x2, (float)y2); }
void APIENTRY vgl_glRectsv(const GLshort *v1, const GLshort *v2) { if (v1 && v2) vgl_glRects(v1[0], v1[1], v2[0], v2[1]); }

static void set_raster_pos4f(vgl_ctx_t *c, float x, float y, float z, float w) {
    float obj[4] = { x, y, z, w }, eye[4], clip[4];
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_RASTER_POS, obj, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    vgl_mat_mul_vec4(eye, c->st.mv_stack[c->st.mv_top], obj);
    vgl_mat_mul_vec4(clip, c->st.proj_stack[c->st.proj_top], eye);
    if (clip[3] <= 0.0f || clip[0] < -clip[3] || clip[0] > clip[3] ||
        clip[1] < -clip[3] || clip[1] > clip[3] || clip[2] < -clip[3] || clip[2] > clip[3]) {
        c->st.rpos_valid = 0u;
        return;
    }
    {
        float invw = 1.0f / clip[3];
        float ndcx = clip[0] * invw, ndcy = clip[1] * invw, ndcz = clip[2] * invw;
        c->st.rpos[0] = (float)c->st.vp_x + (ndcx * 0.5f + 0.5f) * (float)c->st.vp_w;
        c->st.rpos[1] = (float)c->st.vp_y + (ndcy * 0.5f + 0.5f) * (float)c->st.vp_h;
        c->st.rpos[2] = (float)(c->st.depth_near + (ndcz * 0.5 + 0.5) * (c->st.depth_far - c->st.depth_near));
        c->st.rpos[3] = clip[3];
        vgl_memcpy(c->st.rpos_col, c->st.cur_col, 16u);
        c->st.rpos_valid = 1u;
    }
}

void APIENTRY vgl_glRasterPos2f(GLfloat x, GLfloat y) { set_raster_pos4f(vgl_get_current(), x, y, 0.f, 1.f); }
void APIENTRY vgl_glRasterPos2fv(const GLfloat *v) { if (v) vgl_glRasterPos2f(v[0], v[1]); }
void APIENTRY vgl_glRasterPos2d(GLdouble x, GLdouble y) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glRasterPos2dv(const GLdouble *v) { if (v) vgl_glRasterPos2d(v[0], v[1]); }
void APIENTRY vgl_glRasterPos2i(GLint x, GLint y) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glRasterPos2iv(const GLint *v) { if (v) vgl_glRasterPos2i(v[0], v[1]); }
void APIENTRY vgl_glRasterPos2s(GLshort x, GLshort y) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, 0.f, 1.f); }
void APIENTRY vgl_glRasterPos2sv(const GLshort *v) { if (v) vgl_glRasterPos2s(v[0], v[1]); }
void APIENTRY vgl_glRasterPos3f(GLfloat x, GLfloat y, GLfloat z) { set_raster_pos4f(vgl_get_current(), x, y, z, 1.f); }
void APIENTRY vgl_glRasterPos3fv(const GLfloat *v) { if (v) vgl_glRasterPos3f(v[0], v[1], v[2]); }
void APIENTRY vgl_glRasterPos3d(GLdouble x, GLdouble y, GLdouble z) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glRasterPos3dv(const GLdouble *v) { if (v) vgl_glRasterPos3d(v[0], v[1], v[2]); }
void APIENTRY vgl_glRasterPos3i(GLint x, GLint y, GLint z) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glRasterPos3iv(const GLint *v) { if (v) vgl_glRasterPos3i(v[0], v[1], v[2]); }
void APIENTRY vgl_glRasterPos3s(GLshort x, GLshort y, GLshort z) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, 1.f); }
void APIENTRY vgl_glRasterPos3sv(const GLshort *v) { if (v) vgl_glRasterPos3s(v[0], v[1], v[2]); }
void APIENTRY vgl_glRasterPos4f(GLfloat x, GLfloat y, GLfloat z, GLfloat w) { set_raster_pos4f(vgl_get_current(), x, y, z, w); }
void APIENTRY vgl_glRasterPos4fv(const GLfloat *v) { if (v) vgl_glRasterPos4f(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glRasterPos4d(GLdouble x, GLdouble y, GLdouble z, GLdouble w) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glRasterPos4dv(const GLdouble *v) { if (v) vgl_glRasterPos4d(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glRasterPos4i(GLint x, GLint y, GLint z, GLint w) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glRasterPos4iv(const GLint *v) { if (v) vgl_glRasterPos4i(v[0], v[1], v[2], v[3]); }
void APIENTRY vgl_glRasterPos4s(GLshort x, GLshort y, GLshort z, GLshort w) { set_raster_pos4f(vgl_get_current(), (float)x, (float)y, (float)z, (float)w); }
void APIENTRY vgl_glRasterPos4sv(const GLshort *v) { if (v) vgl_glRasterPos4s(v[0], v[1], v[2], v[3]); }

/* =========================================================================
 * Matrix Stack Operations
 * ========================================================================= */
void APIENTRY vgl_glMatrixMode(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE && mode != GL_COLOR) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_MAT_MODE, mode);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.matrix_mode = mode;
}

void APIENTRY vgl_glLoadIdentity(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_LOAD_ID, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    vgl_mat_identity(cur_matrix_ptr(c));
    c->dirty_state = 1u;
}

void APIENTRY vgl_glLoadMatrixf(const GLfloat *m) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c || !m) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_LOAD_MAT, m, 64u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    vgl_memcpy(cur_matrix_ptr(c), m, 64u);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glLoadMatrixd(const GLdouble *m) {
    float f[16]; int i;
    if (!m) return;
    for (i = 0; i < 16; i++) f[i] = (float)m[i];
    vgl_glLoadMatrixf(f);
}

void APIENTRY vgl_glMultMatrixf(const GLfloat *m) {
    vgl_ctx_t *c = vgl_get_current();
    float *cur;
    if (!c || !m) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_MULT_MAT, m, 64u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    cur = cur_matrix_ptr(c);
    vgl_mat_mul(cur, cur, m);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glMultMatrixd(const GLdouble *m) {
    float f[16]; int i;
    if (!m) return;
    for (i = 0; i < 16; i++) f[i] = (float)m[i];
    vgl_glMultMatrixf(f);
}

void APIENTRY vgl_glLoadTransposeMatrixf(const GLfloat *m) {
    float t[16]; int r, col;
    if (!m) return;
    for (r = 0; r < 4; r++) for (col = 0; col < 4; col++) t[col*4 + r] = m[r*4 + col];
    vgl_glLoadMatrixf(t);
}
void APIENTRY vgl_glLoadTransposeMatrixd(const GLdouble *m) {
    float t[16]; int r, col;
    if (!m) return;
    for (r = 0; r < 4; r++) for (col = 0; col < 4; col++) t[col*4 + r] = (float)m[r*4 + col];
    vgl_glLoadMatrixf(t);
}
void APIENTRY vgl_glMultTransposeMatrixf(const GLfloat *m) {
    float t[16]; int r, col;
    if (!m) return;
    for (r = 0; r < 4; r++) for (col = 0; col < 4; col++) t[col*4 + r] = m[r*4 + col];
    vgl_glMultMatrixf(t);
}
void APIENTRY vgl_glMultTransposeMatrixd(const GLdouble *m) {
    float t[16]; int r, col;
    if (!m) return;
    for (r = 0; r < 4; r++) for (col = 0; col < 4; col++) t[col*4 + r] = (float)m[r*4 + col];
    vgl_glMultMatrixf(t);
}

void APIENTRY vgl_glPushMatrix(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_PUSH_MAT, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (c->st.matrix_mode == GL_PROJECTION) {
        if (c->st.proj_top + 1u >= VGL_MAX_PROJ_STACK) { vgl_set_error(c, GL_STACK_OVERFLOW); return; }
        vgl_memcpy(c->st.proj_stack[c->st.proj_top + 1u], c->st.proj_stack[c->st.proj_top], 64u);
        c->st.proj_top++;
    } else if (c->st.matrix_mode == GL_TEXTURE) {
        vgl_tex_unit_t *tu = &c->st.tu[c->st.active_tex];
        if (tu->mat_top + 1u >= VGL_MAX_TEX_STACK) { vgl_set_error(c, GL_STACK_OVERFLOW); return; }
        vgl_memcpy(tu->mat_stack[tu->mat_top + 1u], tu->mat_stack[tu->mat_top], 64u);
        tu->mat_top++;
    } else {
        if (c->st.mv_top + 1u >= VGL_MAX_MV_STACK) { vgl_set_error(c, GL_STACK_OVERFLOW); return; }
        vgl_memcpy(c->st.mv_stack[c->st.mv_top + 1u], c->st.mv_stack[c->st.mv_top], 64u);
        c->st.mv_top++;
    }
}

void APIENTRY vgl_glPopMatrix(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_POP_MAT, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (c->st.matrix_mode == GL_PROJECTION) {
        if (c->st.proj_top == 0u) { vgl_set_error(c, GL_STACK_UNDERFLOW); return; }
        c->st.proj_top--;
    } else if (c->st.matrix_mode == GL_TEXTURE) {
        vgl_tex_unit_t *tu = &c->st.tu[c->st.active_tex];
        if (tu->mat_top == 0u) { vgl_set_error(c, GL_STACK_UNDERFLOW); return; }
        tu->mat_top--;
    } else {
        if (c->st.mv_top == 0u) { vgl_set_error(c, GL_STACK_UNDERFLOW); return; }
        c->st.mv_top--;
    }
    c->dirty_state = 1u;
}

void APIENTRY vgl_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16];
    if (l == r || b == t || n == f) { vgl_set_error(vgl_get_current(), GL_INVALID_VALUE); return; }
    vgl_mat_identity(m);
    m[0]  = (float)(2.0 / (r - l));
    m[5]  = (float)(2.0 / (t - b));
    m[10] = (float)(-2.0 / (f - n));
    m[12] = (float)(-(r + l) / (r - l));
    m[13] = (float)(-(t + b) / (t - b));
    m[14] = (float)(-(f + n) / (f - n));
    vgl_glMultMatrixf(m);
}

void APIENTRY vgl_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    float m[16];
    if (n <= 0.0 || f <= 0.0 || l == r || b == t || n == f) {
        vgl_set_error(vgl_get_current(), GL_INVALID_VALUE); return;
    }
    vgl_memset(m, 0, sizeof(m));
    m[0]  = (float)(2.0 * n / (r - l));
    m[5]  = (float)(2.0 * n / (t - b));
    m[8]  = (float)((r + l) / (r - l));
    m[9]  = (float)((t + b) / (t - b));
    m[10] = (float)(-(f + n) / (f - n));
    m[11] = -1.0f;
    m[14] = (float)(-2.0 * f * n / (f - n));
    vgl_glMultMatrixf(m);
}

void APIENTRY vgl_glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16];
    vgl_mat_identity(m);
    m[12] = x; m[13] = y; m[14] = z;
    vgl_glMultMatrixf(m);
}
void APIENTRY vgl_glTranslated(GLdouble x, GLdouble y, GLdouble z) { vgl_glTranslatef((float)x, (float)y, (float)z); }

void APIENTRY vgl_glScalef(GLfloat x, GLfloat y, GLfloat z) {
    float m[16];
    vgl_mat_identity(m);
    m[0] = x; m[5] = y; m[10] = z;
    vgl_glMultMatrixf(m);
}
void APIENTRY vgl_glScaled(GLdouble x, GLdouble y, GLdouble z) { vgl_glScalef((float)x, (float)y, (float)z); }

void APIENTRY vgl_glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    float m[16], rad = angle * 0.017453292519943295f;
    float s = vgl_sinf(rad), co = vgl_cosf(rad), omc = 1.0f - co;
    float len = vgl_sqrtf(x*x + y*y + z*z);
    if (len < 1e-8f) return;
    x /= len; y /= len; z /= len;
    vgl_mat_identity(m);
    m[0]  = x*x*omc + co;   m[4] = x*y*omc - z*s; m[8]  = x*z*omc + y*s;
    m[1]  = y*x*omc + z*s;  m[5] = y*y*omc + co;  m[9]  = y*z*omc - x*s;
    m[2]  = z*x*omc - y*s;  m[6] = z*y*omc + x*s; m[10] = z*z*omc + co;
    vgl_glMultMatrixf(m);
}
void APIENTRY vgl_glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z) {
    vgl_glRotatef((float)angle, (float)x, (float)y, (float)z);
}

/* =========================================================================
 * Vertex Buffer Objects (GL 1.5 / GL_ARB_vertex_buffer_object)
 * ========================================================================= */
static vgl_vbo_obj_t *find_or_create_vbo(vgl_ctx_t *c, GLuint name, int create) {
    uint32_t i, free_slot = VGL_MAX_VBOS;
    if (!c || !c->share || !c->share->vbo || name == 0u) return NULL;
    for (i = 0u; i < VGL_MAX_VBOS; i++) {
        if (c->share->vbo[i].used && c->share->vbo[i].name == name) return &c->share->vbo[i];
        if (!c->share->vbo[i].used && free_slot == VGL_MAX_VBOS) free_slot = i;
    }
    if (!create || free_slot >= VGL_MAX_VBOS) return NULL;
    vgl_memset(&c->share->vbo[free_slot], 0, sizeof(vgl_vbo_obj_t));
    c->share->vbo[free_slot].used = 1u;
    c->share->vbo[free_slot].name = name;
    c->share->vbo[free_slot].usage = 0x88E4u; /* GL_STATIC_DRAW */
    c->share->vbo[free_slot].access = GL_READ_WRITE;
    return &c->share->vbo[free_slot];
}

static GLuint get_bound_vbo_id(vgl_ctx_t *c, GLenum target) {
    if (target == GL_ARRAY_BUFFER) return c->cst.array_vbo;
    if (target == GL_ELEMENT_ARRAY_BUFFER) return c->cst.elem_vbo;
    return 0u;
}

void APIENTRY vgl_glGenBuffers(GLsizei n, GLuint *buffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c) return;
    if (n < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (!buffers) return;
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) {
        GLuint id = ++c->share->next_vbo_id;
        if (id == 0u) id = ++c->share->next_vbo_id;
        buffers[i] = id;
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glDeleteBuffers(GLsizei n, const GLuint *buffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i; uint32_t j;
    if (!c || !buffers) return;
    if (n < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) {
        GLuint id = buffers[i];
        if (id == 0u) continue;
        if (c->cst.array_vbo == id) c->cst.array_vbo = 0u;
        if (c->cst.elem_vbo  == id) c->cst.elem_vbo  = 0u;
        for (j = 0u; j < VGL_MAX_VBOS; j++) {
            if (c->share->vbo[j].used && c->share->vbo[j].name == id) {
                if (c->share->vbo[j].data) vgl_free(c->share->vbo[j].data);
                vgl_memset(&c->share->vbo[j], 0, sizeof(vgl_vbo_obj_t));
                break;
            }
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glBindBuffer(GLenum target, GLuint buffer) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    if (buffer != 0u) {
        EnterCriticalSection(&c->share->cs);
        find_or_create_vbo(c, buffer, 1);
        LeaveCriticalSection(&c->share->cs);
    }
    if (target == GL_ARRAY_BUFFER) c->cst.array_vbo = buffer;
    else c->cst.elem_vbo = buffer;
}

GLboolean APIENTRY vgl_glIsBuffer(GLuint buffer) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_vbo_obj_t *v;
    if (!c || buffer == 0u) return GL_FALSE;
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, buffer, 0);
    LeaveCriticalSection(&c->share->cs);
    return v ? GL_TRUE : GL_FALSE;
}

void APIENTRY vgl_glBufferData(GLenum target, GLsizeiptr size, const GLvoid *data, GLenum usage) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v;
    if (!c) return;
    if (size < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    id = get_bound_vbo_id(c, target);
    if (!id) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 1);
    if (v) {
        if (v->data) { vgl_free(v->data); v->data = NULL; }
        v->size = (uint32_t)size;
        v->usage = usage;
        v->mapped = 0u;
        if (size > 0) {
            v->data = (uint8_t *)vgl_alloc((uint32_t)size);
            if (v->data && data) vgl_memcpy(v->data, data, (uint32_t)size);
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v;
    if (!c || !data) return;
    if (offset < 0 || size < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    id = get_bound_vbo_id(c, target);
    if (!id) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v && v->data && (uint32_t)(offset + size) <= v->size) {
        vgl_memcpy(v->data + offset, data, (uint32_t)size);
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, GLvoid *data) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v;
    if (!c || !data) return;
    id = get_bound_vbo_id(c, target);
    if (!id) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v && v->data && offset >= 0 && size >= 0 && (uint32_t)(offset + size) <= v->size) {
        vgl_memcpy(data, v->data + offset, (uint32_t)size);
    }
    LeaveCriticalSection(&c->share->cs);
}

void *APIENTRY vgl_glMapBuffer(GLenum target, GLenum access) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v; void *ret = NULL;
    if (!c) return NULL;
    id = get_bound_vbo_id(c, target);
    if (!id) { vgl_set_error(c, GL_INVALID_OPERATION); return NULL; }
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v && v->data && !v->mapped) {
        v->mapped = 1u;
        v->access = access;
        ret = v->data;
    }
    LeaveCriticalSection(&c->share->cs);
    return ret;
}

GLboolean APIENTRY vgl_glUnmapBuffer(GLenum target) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v; GLboolean ret = GL_FALSE;
    if (!c) return GL_FALSE;
    id = get_bound_vbo_id(c, target);
    if (!id) { vgl_set_error(c, GL_INVALID_OPERATION); return GL_FALSE; }
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v && v->mapped) { v->mapped = 0u; ret = GL_TRUE; }
    LeaveCriticalSection(&c->share->cs);
    return ret;
}

void APIENTRY vgl_glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v;
    if (!c || !params) return;
    id = get_bound_vbo_id(c, target);
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v) {
        switch (pname) {
            case GL_BUFFER_SIZE:   *params = (GLint)v->size; break;
            case GL_BUFFER_USAGE:  *params = (GLint)v->usage; break;
            case GL_BUFFER_ACCESS: *params = (GLint)v->access; break;
            case GL_BUFFER_MAPPED: *params = v->mapped ? 1 : 0; break;
            default: *params = 0; break;
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glGetBufferPointerv(GLenum target, GLenum pname, GLvoid **params) {
    vgl_ctx_t *c = vgl_get_current();
    GLuint id; vgl_vbo_obj_t *v;
    if (!c || !params) return;
    *params = NULL;
    if (pname != GL_BUFFER_MAP_POINTER) return;
    id = get_bound_vbo_id(c, target);
    EnterCriticalSection(&c->share->cs);
    v = find_or_create_vbo(c, id, 0);
    if (v && v->mapped) *params = v->data;
    LeaveCriticalSection(&c->share->cs);
}

/* =========================================================================
 * Vertex Arrays, Interleaved Arrays, CVA & Draw Commands
 * ========================================================================= */
static uint32_t va_type_size(GLenum type) {
    switch (type) {
        case GL_BYTE: case GL_UNSIGNED_BYTE: return 1u;
        case GL_SHORT: case GL_UNSIGNED_SHORT: return 2u;
        case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4u;
        case GL_DOUBLE: return 8u;
        default: return 4u;
    }
}

static const uint8_t *resolve_va_base(vgl_ctx_t *c, const vgl_array_ptr_t *ap) {
    if (!ap->enabled) return NULL;
    if (ap->vbo != 0u) {
        vgl_vbo_obj_t *v = find_or_create_vbo(c, ap->vbo, 0);
        if (!v || !v->data) return NULL;
        return v->data + (uintptr_t)ap->ptr;
    }
    return (const uint8_t *)ap->ptr;
}

static float read_va_comp(const uint8_t *p, GLenum type, int idx, int norm) {
    switch (type) {
        case GL_FLOAT:          return ((const float *)p)[idx];
        case GL_DOUBLE:         return (float)((const double *)p)[idx];
        case GL_UNSIGNED_BYTE:  return norm ? ub_to_f(((const GLubyte *)p)[idx]) : (float)((const GLubyte *)p)[idx];
        case GL_BYTE:           return norm ? sb_to_f(((const GLbyte *)p)[idx]) : (float)((const GLbyte *)p)[idx];
        case GL_UNSIGNED_SHORT: return norm ? us_to_f(((const GLushort *)p)[idx]) : (float)((const GLushort *)p)[idx];
        case GL_SHORT:          return norm ? ss_to_f(((const GLshort *)p)[idx]) : (float)((const GLshort *)p)[idx];
        case GL_UNSIGNED_INT:   return norm ? ui_to_f(((const GLuint *)p)[idx]) : (float)((const GLuint *)p)[idx];
        case GL_INT:            return norm ? si_to_f(((const GLint *)p)[idx]) : (float)((const GLint *)p)[idx];
        default:                return 0.0f;
    }
}

static void fetch_va_vertex(vgl_ctx_t *c, uint32_t idx, vgl_vertex_t *out,
                            const uint8_t *p_pos, uint32_t s_pos,
                            const uint8_t *p_nrm, uint32_t s_nrm,
                            const uint8_t *p_col, uint32_t s_col,
                            const uint8_t *p_scl, uint32_t s_scl,
                            const uint8_t *p_fog, uint32_t s_fog,
                            const uint8_t *p_tc[VGL_MAX_TEX_UNITS], const uint32_t s_tc[VGL_MAX_TEX_UNITS]) {
    uint32_t u;
    int k;
    out->pos[0] = 0.f; out->pos[1] = 0.f; out->pos[2] = 0.f; out->pos[3] = 1.f;
    if (p_pos) {
        const uint8_t *p = p_pos + idx * s_pos;
        if (c->cst.pos.type == GL_FLOAT) {
            const float *f = (const float *)p;
            out->pos[0] = f[0]; out->pos[1] = f[1];
            if (c->cst.pos.size >= 3) out->pos[2] = f[2];
            if (c->cst.pos.size >= 4) out->pos[3] = f[3];
        } else {
            for (k = 0; k < c->cst.pos.size && k < 4; k++) out->pos[k] = read_va_comp(p, c->cst.pos.type, k, 0);
        }
    }

    if (p_nrm) {
        const uint8_t *p = p_nrm + idx * s_nrm;
        if (c->cst.norm.type == GL_FLOAT) {
            const float *f = (const float *)p;
            out->norm[0] = f[0]; out->norm[1] = f[1]; out->norm[2] = f[2];
        } else {
            for (k = 0; k < 3; k++) out->norm[k] = read_va_comp(p, c->cst.norm.type, k, 1);
        }
    } else {
        out->norm[0] = c->st.cur_norm[0]; out->norm[1] = c->st.cur_norm[1]; out->norm[2] = c->st.cur_norm[2];
    }

    out->norm[3] = p_fog ? read_va_comp(p_fog + idx * s_fog, c->cst.fogc.type, 0, 0) : c->st.cur_fogc;

    if (p_col) {
        const uint8_t *p = p_col + idx * s_col;
        out->col[3] = 1.0f;
        if (c->cst.col.type == GL_UNSIGNED_BYTE) {
            out->col[0] = ub_to_f(p[0]); out->col[1] = ub_to_f(p[1]); out->col[2] = ub_to_f(p[2]);
            if (c->cst.col.size >= 4) out->col[3] = ub_to_f(p[3]);
        } else if (c->cst.col.type == GL_FLOAT) {
            const float *f = (const float *)p;
            out->col[0] = f[0]; out->col[1] = f[1]; out->col[2] = f[2];
            if (c->cst.col.size >= 4) out->col[3] = f[3];
        } else {
            for (k = 0; k < c->cst.col.size && k < 4; k++) out->col[k] = read_va_comp(p, c->cst.col.type, k, 1);
        }
    } else {
        vgl_memcpy(out->col, c->st.cur_col, 16u);
    }

    if (p_scl) {
        const uint8_t *p = p_scl + idx * s_scl;
        out->scol[3] = 1.0f;
        for (k = 0; k < c->cst.scol.size && k < 3; k++) out->scol[k] = read_va_comp(p, c->cst.scol.type, k, 1);
    } else {
        vgl_memcpy(out->scol, c->st.cur_scol, 16u);
    }

    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        if (p_tc[u]) {
            const uint8_t *p = p_tc[u] + idx * s_tc[u];
            out->tc[u][0] = 0.f; out->tc[u][1] = 0.f; out->tc[u][2] = 0.f; out->tc[u][3] = 1.f;
            if (c->cst.tc[u].type == GL_FLOAT) {
                const float *f = (const float *)p;
                out->tc[u][0] = f[0];
                if (c->cst.tc[u].size >= 2) out->tc[u][1] = f[1];
                if (c->cst.tc[u].size >= 3) out->tc[u][2] = f[2];
                if (c->cst.tc[u].size >= 4) out->tc[u][3] = f[3];
            } else {
                for (k = 0; k < c->cst.tc[u].size && k < 4; k++) out->tc[u][k] = read_va_comp(p, c->cst.tc[u].type, k, 0);
            }
        } else {
            vgl_memcpy(out->tc[u], c->st.cur_tc[u], 16u);
        }
    }
}

void APIENTRY vgl_glEnableClientState(GLenum array) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    switch (array) {
        case GL_VERTEX_ARRAY:          c->cst.pos.enabled  = 1u; break;
        case GL_NORMAL_ARRAY:          c->cst.norm.enabled = 1u; break;
        case GL_COLOR_ARRAY:           c->cst.col.enabled  = 1u; break;
        case GL_SECONDARY_COLOR_ARRAY: c->cst.scol.enabled = 1u; break;
        case GL_FOG_COORD_ARRAY:       c->cst.fogc.enabled = 1u; break;
        case GL_EDGE_FLAG_ARRAY:       c->cst.edge.enabled = 1u; break;
        case GL_TEXTURE_COORD_ARRAY:   c->cst.tc[c->cst.client_active_tex].enabled = 1u; break;
        default: break;
    }
}

void APIENTRY vgl_glDisableClientState(GLenum array) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    switch (array) {
        case GL_VERTEX_ARRAY:          c->cst.pos.enabled  = 0u; break;
        case GL_NORMAL_ARRAY:          c->cst.norm.enabled = 0u; break;
        case GL_COLOR_ARRAY:           c->cst.col.enabled  = 0u; break;
        case GL_SECONDARY_COLOR_ARRAY: c->cst.scol.enabled = 0u; break;
        case GL_FOG_COORD_ARRAY:       c->cst.fogc.enabled = 0u; break;
        case GL_EDGE_FLAG_ARRAY:       c->cst.edge.enabled = 0u; break;
        case GL_TEXTURE_COORD_ARRAY:   c->cst.tc[c->cst.client_active_tex].enabled = 0u; break;
        default: break;
    }
}

void APIENTRY vgl_glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (size < 2 || size > 4 || stride < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    c->cst.pos.size = size; c->cst.pos.type = type; c->cst.pos.stride = stride;
    c->cst.pos.ptr = ptr; c->cst.pos.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glNormalPointer(GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (stride < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    c->cst.norm.size = 3; c->cst.norm.type = type; c->cst.norm.stride = stride;
    c->cst.norm.ptr = ptr; c->cst.norm.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if ((size != 3 && size != 4) || stride < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    c->cst.col.size = size; c->cst.col.type = type; c->cst.col.stride = stride;
    c->cst.col.ptr = ptr; c->cst.col.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glSecondaryColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->cst.scol.size = size; c->cst.scol.type = type; c->cst.scol.stride = stride;
    c->cst.scol.ptr = ptr; c->cst.scol.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glFogCoordPointer(GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->cst.fogc.size = 1; c->cst.fogc.type = type; c->cst.fogc.stride = stride;
    c->cst.fogc.ptr = ptr; c->cst.fogc.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_array_ptr_t *ap;
    if (!c) return;
    if (size < 1 || size > 4 || stride < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    ap = &c->cst.tc[c->cst.client_active_tex];
    ap->size = size; ap->type = type; ap->stride = stride;
    ap->ptr = ptr; ap->vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glEdgeFlagPointer(GLsizei stride, const GLvoid *ptr) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->cst.edge.size = 1; c->cst.edge.type = GL_UNSIGNED_BYTE; c->cst.edge.stride = stride;
    c->cst.edge.ptr = ptr; c->cst.edge.vbo = c->cst.array_vbo;
}
void APIENTRY vgl_glIndexPointer(GLenum type, GLsizei stride, const GLvoid *ptr) { (void)type; (void)stride; (void)ptr; }

void APIENTRY vgl_glInterleavedArrays(GLenum format, GLsizei stride, const GLvoid *pointer) {
    vgl_ctx_t *c = vgl_get_current();
    const uint8_t *p = (const uint8_t *)pointer;
    uint32_t off = 0u, st = (uint32_t)stride;
    if (!c) return;
    vgl_glDisableClientState(GL_EDGE_FLAG_ARRAY);
    vgl_glDisableClientState(GL_INDEX_ARRAY);
    vgl_glDisableClientState(GL_SECONDARY_COLOR_ARRAY);
    vgl_glDisableClientState(GL_FOG_COORD_ARRAY);
    vgl_glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    vgl_glDisableClientState(GL_COLOR_ARRAY);
    vgl_glDisableClientState(GL_NORMAL_ARRAY);
    vgl_glEnableClientState(GL_VERTEX_ARRAY);
    switch (format) {
        case GL_V2F:
            if (!st) st = 8u;
            vgl_glVertexPointer(2, GL_FLOAT, (GLsizei)st, p); break;
        case GL_V3F:
            if (!st) st = 12u;
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p); break;
        case GL_C4UB_V2F:
            if (!st) st = 12u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)st, p);
            vgl_glVertexPointer(2, GL_FLOAT, (GLsizei)st, p + 4); break;
        case GL_C4UB_V3F:
            if (!st) st = 16u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)st, p);
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + 4); break;
        case GL_C3F_V3F:
            if (!st) st = 24u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(3, GL_FLOAT, (GLsizei)st, p);
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + 12); break;
        case GL_N3F_V3F:
            if (!st) st = 24u;
            vgl_glEnableClientState(GL_NORMAL_ARRAY); vgl_glNormalPointer(GL_FLOAT, (GLsizei)st, p);
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + 12); break;
        case GL_C4F_N3F_V3F:
            if (!st) st = 40u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_FLOAT, (GLsizei)st, p);
            vgl_glEnableClientState(GL_NORMAL_ARRAY); vgl_glNormalPointer(GL_FLOAT, (GLsizei)st, p + 16);
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + 28); break;
        case GL_T2F_V3F:
            if (!st) st = 20u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(2, GL_FLOAT, (GLsizei)st, p);
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + 8); break;
        case GL_T4F_V4F:
            if (!st) st = 32u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(4, GL_FLOAT, (GLsizei)st, p);
            vgl_glVertexPointer(4, GL_FLOAT, (GLsizei)st, p + 16); break;
        case GL_T2F_C4UB_V3F:
            if (!st) st = 24u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(2, GL_FLOAT, (GLsizei)st, p); off = 8u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_UNSIGNED_BYTE, (GLsizei)st, p + off); off += 4u;
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + off); break;
        case GL_T2F_C3F_V3F:
            if (!st) st = 32u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(2, GL_FLOAT, (GLsizei)st, p); off = 8u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(3, GL_FLOAT, (GLsizei)st, p + off); off += 12u;
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + off); break;
        case GL_T2F_N3F_V3F:
            if (!st) st = 32u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(2, GL_FLOAT, (GLsizei)st, p); off = 8u;
            vgl_glEnableClientState(GL_NORMAL_ARRAY); vgl_glNormalPointer(GL_FLOAT, (GLsizei)st, p + off); off += 12u;
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + off); break;
        case GL_T2F_C4F_N3F_V3F:
            if (!st) st = 48u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(2, GL_FLOAT, (GLsizei)st, p); off = 8u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_FLOAT, (GLsizei)st, p + off); off += 16u;
            vgl_glEnableClientState(GL_NORMAL_ARRAY); vgl_glNormalPointer(GL_FLOAT, (GLsizei)st, p + off); off += 12u;
            vgl_glVertexPointer(3, GL_FLOAT, (GLsizei)st, p + off); break;
        case GL_T4F_C4F_N3F_V4F:
            if (!st) st = 60u;
            vgl_glEnableClientState(GL_TEXTURE_COORD_ARRAY); vgl_glTexCoordPointer(4, GL_FLOAT, (GLsizei)st, p); off = 16u;
            vgl_glEnableClientState(GL_COLOR_ARRAY); vgl_glColorPointer(4, GL_FLOAT, (GLsizei)st, p + off); off += 16u;
            vgl_glEnableClientState(GL_NORMAL_ARRAY); vgl_glNormalPointer(GL_FLOAT, (GLsizei)st, p + off); off += 12u;
            vgl_glVertexPointer(4, GL_FLOAT, (GLsizei)st, p + off); break;
        default: vgl_set_error(c, GL_INVALID_ENUM); break;
    }
}

void APIENTRY vgl_glArrayElement(GLint i) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_vertex_t v;
    const uint8_t *p_pos, *p_nrm, *p_col, *p_scl, *p_fog, *p_tc[VGL_MAX_TEX_UNITS];
    uint32_t s_pos, s_nrm, s_col, s_scl, s_fog, s_tc[VGL_MAX_TEX_UNITS], u;
    if (!c || i < 0) return;
    EnterCriticalSection(&c->share->cs);
    p_pos = resolve_va_base(c, &c->cst.pos);  s_pos = c->cst.pos.stride  ? (uint32_t)c->cst.pos.stride  : (uint32_t)c->cst.pos.size  * va_type_size(c->cst.pos.type);
    p_nrm = resolve_va_base(c, &c->cst.norm); s_nrm = c->cst.norm.stride ? (uint32_t)c->cst.norm.stride : 3u * va_type_size(c->cst.norm.type);
    p_col = resolve_va_base(c, &c->cst.col);  s_col = c->cst.col.stride  ? (uint32_t)c->cst.col.stride  : (uint32_t)c->cst.col.size  * va_type_size(c->cst.col.type);
    p_scl = resolve_va_base(c, &c->cst.scol); s_scl = c->cst.scol.stride ? (uint32_t)c->cst.scol.stride : (uint32_t)c->cst.scol.size * va_type_size(c->cst.scol.type);
    p_fog = resolve_va_base(c, &c->cst.fogc); s_fog = c->cst.fogc.stride ? (uint32_t)c->cst.fogc.stride : va_type_size(c->cst.fogc.type);
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        p_tc[u] = resolve_va_base(c, &c->cst.tc[u]);
        s_tc[u] = c->cst.tc[u].stride ? (uint32_t)c->cst.tc[u].stride : (uint32_t)c->cst.tc[u].size * va_type_size(c->cst.tc[u].type);
    }
    fetch_va_vertex(c, (uint32_t)i, &v, p_pos, s_pos, p_nrm, s_nrm, p_col, s_col, p_scl, s_scl, p_fog, s_fog, p_tc, s_tc);
    LeaveCriticalSection(&c->share->cs);
    if (p_col) set_color4f(c, v.col[0], v.col[1], v.col[2], v.col[3]);
    if (p_scl) vgl_glSecondaryColor3f(v.scol[0], v.scol[1], v.scol[2]);
    if (p_nrm) set_normal3f(c, v.norm[0], v.norm[1], v.norm[2]);
    if (p_fog) vgl_glFogCoordf(v.norm[3]);
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) if (p_tc[u]) set_texcoord4f(c, u, v.tc[u][0], v.tc[u][1], v.tc[u][2], v.tc[u][3]);
    if (p_pos) emit_vertex4f(c, v.pos[0], v.pos[1], v.pos[2], v.pos[3]);
}

void APIENTRY vgl_glLockArraysEXT(GLint first, GLsizei count) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->cva_locked = 1u; c->cva_first = first; c->cva_count = count;
}

void APIENTRY vgl_glUnlockArraysEXT(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->cva_locked = 0u;
}

static void record_or_draw_batch(vgl_ctx_t *c, GLenum mode, const vgl_vertex_t *verts, uint32_t vcount,
                                 const uint32_t *indices, uint32_t icount) {
    const uint32_t max_vb_verts = VGL_VB_RING_BYTES / (uint32_t)sizeof(vgl_vertex_t);
    if (c->rec_list && c->list_nest == 0u) {
        /* Snapshot array vertices into display list as explicit Begin/Vertex/End sequence! */
        uint32_t k, n = indices ? icount : vcount;
        dl_emit_u1(c, DL_OP_BEGIN, mode);
        for (k = 0u; k < n; k++) {
            const vgl_vertex_t *v = &verts[indices ? indices[k] : k];
            uint32_t u;
            dl_emit(c, DL_OP_COLOR, v->col, 16u);
            dl_emit(c, DL_OP_NORMAL, v->norm, 12u);
            for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
                struct { uint32_t u; float t[4]; } tp;
                tp.u = u; vgl_memcpy(tp.t, v->tc[u], 16u);
                dl_emit(c, DL_OP_TEXCOORD, &tp, sizeof(tp));
            }
            dl_emit(c, DL_OP_VERTEX, v->pos, 16u);
        }
        dl_emit(c, DL_OP_END, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    /* Chunk oversized non-indexed draws (> 16,384 verts) on independent primitives */
    if (!indices && vcount > max_vb_verts) {
        uint32_t step = 0u;
        if (mode == GL_POINTS) step = max_vb_verts;
        else if (mode == GL_LINES) step = (max_vb_verts / 2u) * 2u;
        else if (mode == GL_TRIANGLES) step = (max_vb_verts / 3u) * 3u;
        else if (mode == GL_QUADS) step = (max_vb_verts / 4u) * 4u;
        if (step > 0u) {
            uint32_t off = 0u;
            while (off < vcount) {
                uint32_t chunk = (vcount - off > step) ? step : (vcount - off);
                vgl_hw_draw_vertices(c, mode, verts + off, chunk, NULL, 0u);
                off += chunk;
            }
            return;
        }
    }
    vgl_hw_draw_vertices(c, mode, verts, vcount, indices, icount);
}

void APIENTRY vgl_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    vgl_ctx_t *c = vgl_get_current();
    const uint8_t *p_pos, *p_nrm, *p_col, *p_scl, *p_fog, *p_tc[VGL_MAX_TEX_UNITS];
    uint32_t s_pos, s_nrm, s_col, s_scl, s_fog, s_tc[VGL_MAX_TEX_UNITS], u, i;
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (count < 0 || first < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (count == 0 || !c->cst.pos.enabled) return;

    if ((uint32_t)count > c->imm_cap) {
        uint32_t ncap = (uint32_t)count;
        vgl_vertex_t *nb = (vgl_vertex_t *)vgl_realloc(c->imm_buf, ncap * sizeof(vgl_vertex_t));
        if (!nb) return;
        c->imm_buf = nb; c->imm_cap = ncap;
    }

    EnterCriticalSection(&c->share->cs);
    p_pos = resolve_va_base(c, &c->cst.pos);  s_pos = c->cst.pos.stride  ? (uint32_t)c->cst.pos.stride  : (uint32_t)c->cst.pos.size  * va_type_size(c->cst.pos.type);
    p_nrm = resolve_va_base(c, &c->cst.norm); s_nrm = c->cst.norm.stride ? (uint32_t)c->cst.norm.stride : 3u * va_type_size(c->cst.norm.type);
    p_col = resolve_va_base(c, &c->cst.col);  s_col = c->cst.col.stride  ? (uint32_t)c->cst.col.stride  : (uint32_t)c->cst.col.size  * va_type_size(c->cst.col.type);
    p_scl = resolve_va_base(c, &c->cst.scol); s_scl = c->cst.scol.stride ? (uint32_t)c->cst.scol.stride : (uint32_t)c->cst.scol.size * va_type_size(c->cst.scol.type);
    p_fog = resolve_va_base(c, &c->cst.fogc); s_fog = c->cst.fogc.stride ? (uint32_t)c->cst.fogc.stride : va_type_size(c->cst.fogc.type);
    for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
        p_tc[u] = resolve_va_base(c, &c->cst.tc[u]);
        s_tc[u] = c->cst.tc[u].stride ? (uint32_t)c->cst.tc[u].stride : (uint32_t)c->cst.tc[u].size * va_type_size(c->cst.tc[u].type);
    }
    if (!p_pos) { LeaveCriticalSection(&c->share->cs); return; }
    for (i = 0u; i < (uint32_t)count; i++) {
        fetch_va_vertex(c, (uint32_t)first + i, &c->imm_buf[i],
                        p_pos, s_pos, p_nrm, s_nrm, p_col, s_col, p_scl, s_scl, p_fog, s_fog, p_tc, s_tc);
    }
    LeaveCriticalSection(&c->share->cs);

    record_or_draw_batch(c, mode, c->imm_buf, (uint32_t)count, NULL, 0u);
}

void APIENTRY vgl_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    vgl_ctx_t *c = vgl_get_current();
    const uint8_t *idx_base;
    uint32_t *idx32, i, min_idx = 0xFFFFFFFFu, max_idx = 0u, vspan, u;
    const uint8_t *p_pos, *p_nrm, *p_col, *p_scl, *p_fog, *p_tc[VGL_MAX_TEX_UNITS];
    uint32_t s_pos, s_nrm, s_col, s_scl, s_fog, s_tc[VGL_MAX_TEX_UNITS];

    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (count < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (count == 0 || !c->cst.pos.enabled) return;
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }

    idx32 = (uint32_t *)vgl_alloc((uint32_t)count * 4u);
    if (!idx32) return;

    EnterCriticalSection(&c->share->cs);
    if (c->cst.elem_vbo != 0u) {
        vgl_vbo_obj_t *eb = find_or_create_vbo(c, c->cst.elem_vbo, 0);
        if (!eb || !eb->data) { LeaveCriticalSection(&c->share->cs); vgl_free(idx32); return; }
        idx_base = eb->data + (uintptr_t)indices;
    } else {
        if (!indices) { LeaveCriticalSection(&c->share->cs); vgl_free(idx32); return; }
        idx_base = (const uint8_t *)indices;
    }

    for (i = 0u; i < (uint32_t)count; i++) {
        uint32_t id;
        if (type == GL_UNSIGNED_BYTE)       id = idx_base[i];
        else if (type == GL_UNSIGNED_SHORT) id = ((const uint16_t *)idx_base)[i];
        else                                id = ((const uint32_t *)idx_base)[i];
        idx32[i] = id;
        if (id < min_idx) min_idx = id;
        if (id > max_idx) max_idx = id;
    }

    {
        uint64_t vspan64 = (uint64_t)max_idx - (uint64_t)min_idx + 1ull;
        const uint32_t max_vb_verts = VGL_VB_RING_BYTES / (uint32_t)sizeof(vgl_vertex_t);
        int use_dense = (vspan64 <= (uint64_t)max_vb_verts && vspan64 <= (uint64_t)(uint32_t)count * 4ull + 256ull);
        uint32_t need_verts = use_dense ? (uint32_t)vspan64 : (uint32_t)count;

        if (need_verts > c->imm_cap) {
            vgl_vertex_t *nb = (vgl_vertex_t *)vgl_realloc(c->imm_buf, need_verts * sizeof(vgl_vertex_t));
            if (!nb) { LeaveCriticalSection(&c->share->cs); vgl_free(idx32); return; }
            c->imm_buf = nb; c->imm_cap = need_verts;
        }

        p_pos = resolve_va_base(c, &c->cst.pos);  s_pos = c->cst.pos.stride  ? (uint32_t)c->cst.pos.stride  : (uint32_t)c->cst.pos.size  * va_type_size(c->cst.pos.type);
        p_nrm = resolve_va_base(c, &c->cst.norm); s_nrm = c->cst.norm.stride ? (uint32_t)c->cst.norm.stride : 3u * va_type_size(c->cst.norm.type);
        p_col = resolve_va_base(c, &c->cst.col);  s_col = c->cst.col.stride  ? (uint32_t)c->cst.col.stride  : (uint32_t)c->cst.col.size  * va_type_size(c->cst.col.type);
        p_scl = resolve_va_base(c, &c->cst.scol); s_scl = c->cst.scol.stride ? (uint32_t)c->cst.scol.stride : (uint32_t)c->cst.scol.size * va_type_size(c->cst.scol.type);
        p_fog = resolve_va_base(c, &c->cst.fogc); s_fog = c->cst.fogc.stride ? (uint32_t)c->cst.fogc.stride : va_type_size(c->cst.fogc.type);
        for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
            p_tc[u] = resolve_va_base(c, &c->cst.tc[u]);
            s_tc[u] = c->cst.tc[u].stride ? (uint32_t)c->cst.tc[u].stride : (uint32_t)c->cst.tc[u].size * va_type_size(c->cst.tc[u].type);
        }
        if (!p_pos) { LeaveCriticalSection(&c->share->cs); vgl_free(idx32); return; }

        if (use_dense) {
            vspan = (uint32_t)vspan64;
            for (i = 0u; i < vspan; i++) {
                fetch_va_vertex(c, min_idx + i, &c->imm_buf[i],
                                p_pos, s_pos, p_nrm, s_nrm, p_col, s_col, p_scl, s_scl, p_fog, s_fog, p_tc, s_tc);
            }
            LeaveCriticalSection(&c->share->cs);
            for (i = 0u; i < (uint32_t)count; i++) idx32[i] -= min_idx;
            record_or_draw_batch(c, mode, c->imm_buf, vspan, idx32, (uint32_t)count);
        } else {
            for (i = 0u; i < (uint32_t)count; i++) {
                fetch_va_vertex(c, idx32[i], &c->imm_buf[i],
                                p_pos, s_pos, p_nrm, s_nrm, p_col, s_col, p_scl, s_scl, p_fog, s_fog, p_tc, s_tc);
            }
            LeaveCriticalSection(&c->share->cs);
            record_or_draw_batch(c, mode, c->imm_buf, (uint32_t)count, NULL, 0u);
        }
    }
    vgl_free(idx32);
}

void APIENTRY vgl_glDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const GLvoid *indices) {
    (void)start; (void)end;
    vgl_glDrawElements(mode, count, type, indices);
}

void APIENTRY vgl_glMultiDrawArrays(GLenum mode, const GLint *first, const GLsizei *count, GLsizei primcount) {
    GLsizei i;
    if (!first || !count) return;
    for (i = 0; i < primcount; i++) if (count[i] > 0) vgl_glDrawArrays(mode, first[i], count[i]);
}

void APIENTRY vgl_glMultiDrawElements(GLenum mode, const GLsizei *count, GLenum type, const GLvoid *const *indices, GLsizei primcount) {
    GLsizei i;
    if (!count || !indices) return;
    for (i = 0; i < primcount; i++) if (count[i] > 0) vgl_glDrawElements(mode, count[i], type, indices[i]);
}

/* =========================================================================
 * Enable / Disable / IsEnabled & Render State Setters
 * ========================================================================= */
static void set_cap(vgl_ctx_t *c, GLenum cap, uint8_t on) {
    vgl_state_t *s = &c->st;
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + VGL_MAX_LIGHTS) {
        s->lights[cap - GL_LIGHT0].enabled = on; c->dirty_state = 1u; return;
    }
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + VGL_MAX_CLIP_PLANES) {
        s->clip_en[cap - GL_CLIP_PLANE0] = on; c->dirty_state = 1u; c->dirty_clip = 1u; return;
    }
    switch (cap) {
        case GL_BLEND:            s->blend_en = on; break;
        case GL_COLOR_LOGIC_OP:   s->logicop_en = on; break;
        case GL_DITHER:           s->dither_en = on; break;
        case GL_DEPTH_TEST:       s->depth_test = on; break;
        case GL_ALPHA_TEST:       s->alpha_test = on; break;
        case GL_STENCIL_TEST:     s->stencil_test = on; break;
        case GL_CULL_FACE:        s->cull_en = on; break;
        case GL_SCISSOR_TEST:     s->scissor_en = on; c->dirty_scissor = 1u; break;
        case GL_POLYGON_OFFSET_FILL:  s->poly_off_fill = on; break;
        case GL_POLYGON_OFFSET_LINE:  s->poly_off_line = on; break;
        case GL_POLYGON_OFFSET_POINT: s->poly_off_point = on; break;
        case GL_LINE_SMOOTH:      s->line_smooth = on; break;
        case GL_POINT_SMOOTH:     s->point_smooth = on; break;
        case GL_LINE_STIPPLE:     s->line_stipple_en = on; break;
        case GL_POLYGON_STIPPLE:  s->poly_stipple_en = on; break;
        case GL_POINT_SPRITE:     s->point_sprite_en = on; break;
        case GL_LIGHTING:         s->lighting_en = on; break;
        case GL_NORMALIZE:        s->normalize_en = on; break;
        case GL_RESCALE_NORMAL:   s->rescale_normal_en = on; break;
        case GL_COLOR_MATERIAL:
            s->color_mat_en = on;
            if (on) apply_color_material(c, s->cur_col);
            break;
        case GL_COLOR_SUM:        s->color_sum_en = on; break;
        case GL_FOG:              s->fog_en = on; break;
        case GL_TEXTURE_1D:       s->tu[s->active_tex].en_1d = on; break;
        case GL_TEXTURE_2D:       s->tu[s->active_tex].en_2d = on; break;
        case GL_TEXTURE_CUBE_MAP: s->tu[s->active_tex].en_cube = on; break;
        case GL_TEXTURE_GEN_S:    s->tu[s->active_tex].gen_en[0] = on; break;
        case GL_TEXTURE_GEN_T:    s->tu[s->active_tex].gen_en[1] = on; break;
        case GL_TEXTURE_GEN_R:    s->tu[s->active_tex].gen_en[2] = on; break;
        case GL_TEXTURE_GEN_Q:    s->tu[s->active_tex].gen_en[3] = on; break;
        case GL_MULTISAMPLE:
        case GL_POLYGON_SMOOTH:   break;
        default: break;
    }
    c->dirty_state = 1u;
}

void APIENTRY vgl_glEnable(GLenum cap) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_ENABLE, cap);
        if (c->rec_mode == GL_COMPILE) return;
    }
    set_cap(c, cap, 1u);
}

void APIENTRY vgl_glDisable(GLenum cap) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_DISABLE, cap);
        if (c->rec_mode == GL_COMPILE) return;
    }
    set_cap(c, cap, 0u);
}

GLboolean APIENTRY vgl_glIsEnabled(GLenum cap) {
    vgl_ctx_t *c = vgl_get_current();
    const vgl_state_t *s;
    if (!c) return GL_FALSE;
    s = &c->st;
    if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + VGL_MAX_LIGHTS) return s->lights[cap - GL_LIGHT0].enabled ? GL_TRUE : GL_FALSE;
    if (cap >= GL_CLIP_PLANE0 && cap < GL_CLIP_PLANE0 + VGL_MAX_CLIP_PLANES) return s->clip_en[cap - GL_CLIP_PLANE0] ? GL_TRUE : GL_FALSE;
    switch (cap) {
        case GL_BLEND:            return s->blend_en ? GL_TRUE : GL_FALSE;
        case GL_COLOR_LOGIC_OP:   return s->logicop_en ? GL_TRUE : GL_FALSE;
        case GL_DITHER:           return s->dither_en ? GL_TRUE : GL_FALSE;
        case GL_DEPTH_TEST:       return s->depth_test ? GL_TRUE : GL_FALSE;
        case GL_ALPHA_TEST:       return s->alpha_test ? GL_TRUE : GL_FALSE;
        case GL_STENCIL_TEST:     return s->stencil_test ? GL_TRUE : GL_FALSE;
        case GL_CULL_FACE:        return s->cull_en ? GL_TRUE : GL_FALSE;
        case GL_SCISSOR_TEST:     return s->scissor_en ? GL_TRUE : GL_FALSE;
        case GL_POLYGON_OFFSET_FILL:  return s->poly_off_fill ? GL_TRUE : GL_FALSE;
        case GL_POLYGON_OFFSET_LINE:  return s->poly_off_line ? GL_TRUE : GL_FALSE;
        case GL_POLYGON_OFFSET_POINT: return s->poly_off_point ? GL_TRUE : GL_FALSE;
        case GL_LINE_SMOOTH:      return s->line_smooth ? GL_TRUE : GL_FALSE;
        case GL_POINT_SMOOTH:     return s->point_smooth ? GL_TRUE : GL_FALSE;
        case GL_LINE_STIPPLE:     return s->line_stipple_en ? GL_TRUE : GL_FALSE;
        case GL_POLYGON_STIPPLE:  return s->poly_stipple_en ? GL_TRUE : GL_FALSE;
        case GL_POINT_SPRITE:     return s->point_sprite_en ? GL_TRUE : GL_FALSE;
        case GL_LIGHTING:         return s->lighting_en ? GL_TRUE : GL_FALSE;
        case GL_NORMALIZE:        return s->normalize_en ? GL_TRUE : GL_FALSE;
        case GL_RESCALE_NORMAL:   return s->rescale_normal_en ? GL_TRUE : GL_FALSE;
        case GL_COLOR_MATERIAL:   return s->color_mat_en ? GL_TRUE : GL_FALSE;
        case GL_COLOR_SUM:        return s->color_sum_en ? GL_TRUE : GL_FALSE;
        case GL_FOG:              return s->fog_en ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_1D:       return s->tu[s->active_tex].en_1d ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_2D:       return s->tu[s->active_tex].en_2d ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_CUBE_MAP: return s->tu[s->active_tex].en_cube ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_GEN_S:    return s->tu[s->active_tex].gen_en[0] ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_GEN_T:    return s->tu[s->active_tex].gen_en[1] ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_GEN_R:    return s->tu[s->active_tex].gen_en[2] ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_GEN_Q:    return s->tu[s->active_tex].gen_en[3] ? GL_TRUE : GL_FALSE;
        case GL_VERTEX_ARRAY:     return c->cst.pos.enabled ? GL_TRUE : GL_FALSE;
        case GL_NORMAL_ARRAY:     return c->cst.norm.enabled ? GL_TRUE : GL_FALSE;
        case GL_COLOR_ARRAY:      return c->cst.col.enabled ? GL_TRUE : GL_FALSE;
        case GL_TEXTURE_COORD_ARRAY: return c->cst.tc[c->cst.client_active_tex].enabled ? GL_TRUE : GL_FALSE;
        default:                  return GL_FALSE;
    }
}

void APIENTRY vgl_glClear(GLbitfield mask) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_CLEAR, mask);
        if (c->rec_mode == GL_COMPILE) return;
    }
    vgl_hw_clear(c, mask);
}

void APIENTRY vgl_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        float p[4] = { r, g, b, a };
        dl_emit(c, DL_OP_CLEAR_COLOR, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.clear_color[0] = vgl_clampf(r, 0.0f, 1.0f);
    c->st.clear_color[1] = vgl_clampf(g, 0.0f, 1.0f);
    c->st.clear_color[2] = vgl_clampf(b, 0.0f, 1.0f);
    c->st.clear_color[3] = vgl_clampf(a, 0.0f, 1.0f);
}
void APIENTRY vgl_glClearDepth(GLclampd d) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (d < 0.0) d = 0.0; else if (d > 1.0) d = 1.0;
    c->st.clear_depth = d;
}
void APIENTRY vgl_glClearStencil(GLint s) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) c->st.clear_stencil = s;
}

void APIENTRY vgl_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        uint8_t p[4] = { r?1u:0u, g?1u:0u, b?1u:0u, a?1u:0u };
        dl_emit(c, DL_OP_COLOR_MASK, p, 4u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.color_mask[0] = r ? 1u : 0u; c->st.color_mask[1] = g ? 1u : 0u;
    c->st.color_mask[2] = b ? 1u : 0u; c->st.color_mask[3] = a ? 1u : 0u;
    c->dirty_state = 1u;
}
void APIENTRY vgl_glDepthMask(GLboolean flag) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_DEPTH_MASK, flag ? 1u : 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.depth_mask = flag ? 1u : 0u; c->dirty_state = 1u;
}
void APIENTRY vgl_glDepthFunc(GLenum func) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_DEPTH_FUNC, func);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.depth_func = func; c->dirty_state = 1u;
}
void APIENTRY vgl_glAlphaFunc(GLenum func, GLclampf ref) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t fn; float r; } pkt = { func, ref };
        dl_emit(c, DL_OP_ALPHA_FUNC, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.alpha_func = func; c->st.alpha_ref = vgl_clampf(ref, 0.0f, 1.0f); c->dirty_state = 1u;
}
void APIENTRY vgl_glBlendFunc(GLenum sf, GLenum df) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u2(c, DL_OP_BLEND_FUNC, sf, df);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.blend_src_rgb = c->st.blend_src_a = sf;
    c->st.blend_dst_rgb = c->st.blend_dst_a = df;
    c->dirty_state = 1u;
}
void APIENTRY vgl_glBlendFuncSeparate(GLenum sRGB, GLenum dRGB, GLenum sA, GLenum dA) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->st.blend_src_rgb = sRGB; c->st.blend_dst_rgb = dRGB;
    c->st.blend_src_a   = sA;   c->st.blend_dst_a   = dA;
    c->dirty_state = 1u;
}
void APIENTRY vgl_glBlendEquation(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->st.blend_eq_rgb = c->st.blend_eq_a = mode; c->dirty_state = 1u;
}
void APIENTRY vgl_glBlendEquationSeparate(GLenum modeRGB, GLenum modeAlpha) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->st.blend_eq_rgb = modeRGB; c->st.blend_eq_a = modeAlpha; c->dirty_state = 1u;
}
void APIENTRY vgl_glBlendColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->st.blend_color[0] = vgl_clampf(r, 0.f, 1.f); c->st.blend_color[1] = vgl_clampf(g, 0.f, 1.f);
    c->st.blend_color[2] = vgl_clampf(b, 0.f, 1.f); c->st.blend_color[3] = vgl_clampf(a, 0.f, 1.f);
    c->dirty_blend_col = 1u;
}
void APIENTRY vgl_glLogicOp(GLenum op) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) { c->st.logicop_mode = op; c->dirty_state = 1u; }
}

void APIENTRY vgl_glStencilFuncSeparate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
        c->st.stencil_func[0] = func; c->st.stencil_ref[0] = ref; c->st.stencil_mask[0] = mask;
    }
    if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
        c->st.stencil_func[1] = func; c->st.stencil_ref[1] = ref; c->st.stencil_mask[1] = mask;
    }
    c->dirty_state = 1u; c->dirty_stencil_ref = 1u;
}
void APIENTRY vgl_glStencilFunc(GLenum func, GLint ref, GLuint mask) {
    vgl_glStencilFuncSeparate(GL_FRONT_AND_BACK, func, ref, mask);
}
void APIENTRY vgl_glStencilOpSeparate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) {
        c->st.stencil_sfail[0] = sfail; c->st.stencil_dpfail[0] = dpfail; c->st.stencil_dppass[0] = dppass;
    }
    if (face == GL_BACK || face == GL_FRONT_AND_BACK) {
        c->st.stencil_sfail[1] = sfail; c->st.stencil_dpfail[1] = dpfail; c->st.stencil_dppass[1] = dppass;
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glStencilOp(GLenum sfail, GLenum dpfail, GLenum dppass) {
    vgl_glStencilOpSeparate(GL_FRONT_AND_BACK, sfail, dpfail, dppass);
}
void APIENTRY vgl_glStencilMaskSeparate(GLenum face, GLuint mask) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) c->st.stencil_wmask[0] = mask;
    if (face == GL_BACK  || face == GL_FRONT_AND_BACK) c->st.stencil_wmask[1] = mask;
    c->dirty_state = 1u;
}
void APIENTRY vgl_glStencilMask(GLuint mask) { vgl_glStencilMaskSeparate(GL_FRONT_AND_BACK, mask); }

void APIENTRY vgl_glCullFace(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) { dl_emit_u1(c, DL_OP_CULL_FACE, mode); if (c->rec_mode == GL_COMPILE) return; }
    c->st.cull_mode = mode; c->dirty_state = 1u;
}
void APIENTRY vgl_glFrontFace(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) { dl_emit_u1(c, DL_OP_FRONT_FACE, mode); if (c->rec_mode == GL_COMPILE) return; }
    c->st.front_face = mode; c->dirty_state = 1u;
}
void APIENTRY vgl_glPolygonMode(GLenum face, GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) { dl_emit_u2(c, DL_OP_POLY_MODE, face, mode); if (c->rec_mode == GL_COMPILE) return; }
    if (face == GL_FRONT || face == GL_FRONT_AND_BACK) c->st.poly_mode[0] = mode;
    if (face == GL_BACK  || face == GL_FRONT_AND_BACK) c->st.poly_mode[1] = mode;
    c->dirty_state = 1u;
}
void APIENTRY vgl_glPolygonOffset(GLfloat factor, GLfloat units) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) { c->st.poly_off_factor = factor; c->st.poly_off_units = units; c->dirty_state = 1u; }
}
void APIENTRY vgl_glPolygonStipple(const GLubyte *mask) { (void)mask; }
void APIENTRY vgl_glShadeModel(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) { dl_emit_u1(c, DL_OP_SHADE_MODEL, mode); if (c->rec_mode == GL_COMPILE) return; }
    c->st.shade_model = mode; c->dirty_state = 1u;
}
void APIENTRY vgl_glLineWidth(GLfloat w) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w <= 0.0f) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (c->rec_list && c->list_nest == 0u) { dl_emit_f1(c, DL_OP_LINE_WIDTH, w); if (c->rec_mode == GL_COMPILE) return; }
    c->st.line_width = w; c->dirty_state = 1u;
}
void APIENTRY vgl_glLineStipple(GLint factor, GLushort pattern) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (factor < 1) factor = 1; else if (factor > 256) factor = 256;
    c->st.line_stipple_factor = factor; c->st.line_stipple_pat = pattern; c->dirty_state = 1u;
}
void APIENTRY vgl_glPointSize(GLfloat sz) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (sz <= 0.0f) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (c->rec_list && c->list_nest == 0u) { dl_emit_f1(c, DL_OP_POINT_SIZE, sz); if (c->rec_mode == GL_COMPILE) return; }
    c->st.point_size = sz; c->dirty_state = 1u;
}
void APIENTRY vgl_glPointParameterfv(GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c || !params) return;
    if (pname == GL_POINT_SIZE_MIN) c->st.point_size_min = params[0];
    else if (pname == GL_POINT_SIZE_MAX) c->st.point_size_max = params[0];
    else if (pname == GL_POINT_DISTANCE_ATTENUATION) vgl_memcpy(c->st.point_atten, params, 12u);
}
void APIENTRY vgl_glPointParameterf(GLenum pname, GLfloat param) { vgl_glPointParameterfv(pname, &param); }
void APIENTRY vgl_glPointParameteriv(GLenum pname, const GLint *params) { float f = params ? (float)params[0] : 0.f; vgl_glPointParameterfv(pname, &f); }
void APIENTRY vgl_glPointParameteri(GLenum pname, GLint param) { float f = (float)param; vgl_glPointParameterfv(pname, &f); }

void APIENTRY vgl_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (c->rec_list && c->list_nest == 0u) {
        int32_t p[4] = { x, y, w, h };
        dl_emit(c, DL_OP_VIEWPORT, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.vp_x = x; c->st.vp_y = y; c->st.vp_w = w; c->st.vp_h = h;
    c->dirty_vp = 1u;
}
void APIENTRY vgl_glDepthRange(GLclampd zNear, GLclampd zFar) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (zNear < 0.0) zNear = 0.0; else if (zNear > 1.0) zNear = 1.0;
    if (zFar  < 0.0) zFar  = 0.0; else if (zFar  > 1.0) zFar  = 1.0;
    c->st.depth_near = zNear; c->st.depth_far = zFar;
    c->dirty_vp = 1u;
}
void APIENTRY vgl_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (c->rec_list && c->list_nest == 0u) {
        int32_t p[4] = { x, y, w, h };
        dl_emit(c, DL_OP_SCISSOR, p, 16u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.sc_x = x; c->st.sc_y = y; c->st.sc_w = w; c->st.sc_h = h;
    c->dirty_scissor = 1u;
}

void APIENTRY vgl_glDrawBuffer(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) c->st.draw_buffer = mode;
}
void APIENTRY vgl_glReadBuffer(GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) c->st.read_buffer = mode;
}
void APIENTRY vgl_glHint(GLenum target, GLenum mode) { (void)target; (void)mode; }

void APIENTRY vgl_glActiveTexture(GLenum texture) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + VGL_MAX_TEX_UNITS) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_ACTIVE_TEX, texture);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.active_tex = texture - GL_TEXTURE0;
}

void APIENTRY vgl_glClientActiveTexture(GLenum texture) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (texture < GL_TEXTURE0 || texture >= GL_TEXTURE0 + VGL_MAX_TEX_UNITS) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    c->cst.client_active_tex = texture - GL_TEXTURE0;
    c->st.client_active_tex  = c->cst.client_active_tex;
}

/* ---- Lighting, Materials, Fog, Clip Planes ---- */
void APIENTRY vgl_glLightfv(GLenum light, GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_light_t *lt;
    if (!c || !params) return;
    if (light < GL_LIGHT0 || light >= GL_LIGHT0 + VGL_MAX_LIGHTS) { vgl_set_error(c, GL_INVALID_ENUM); return; }
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t l, p; float v[4]; } pkt;
        pkt.l = light; pkt.p = pname;
        pkt.v[0]=params[0]; pkt.v[1]=pkt.v[2]=pkt.v[3]=0.f;
        if (pname==GL_AMBIENT||pname==GL_DIFFUSE||pname==GL_SPECULAR||pname==GL_POSITION) vgl_memcpy(pkt.v, params, 16u);
        else if (pname==GL_SPOT_DIRECTION) vgl_memcpy(pkt.v, params, 12u);
        dl_emit(c, DL_OP_LIGHT, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    lt = &c->st.lights[light - GL_LIGHT0];
    switch (pname) {
        case GL_AMBIENT:  vgl_memcpy(lt->ambient, params, 16u); break;
        case GL_DIFFUSE:  vgl_memcpy(lt->diffuse, params, 16u); break;
        case GL_SPECULAR: vgl_memcpy(lt->specular, params, 16u); break;
        case GL_POSITION:
            /* Per GL spec: transform light position into eye space using current MV! */
            vgl_mat_mul_vec4(lt->position, c->st.mv_stack[c->st.mv_top], params);
            break;
        case GL_SPOT_DIRECTION: {
            float d[4] = { params[0], params[1], params[2], 0.0f }, ed[4], len;
            vgl_mat_mul_vec4(ed, c->st.mv_stack[c->st.mv_top], d);
            len = vgl_sqrtf(ed[0]*ed[0] + ed[1]*ed[1] + ed[2]*ed[2]);
            if (len > 1e-8f) { ed[0]/=len; ed[1]/=len; ed[2]/=len; }
            lt->spot_dir[0]=ed[0]; lt->spot_dir[1]=ed[1]; lt->spot_dir[2]=ed[2]; lt->spot_dir[3]=0.f;
            break;
        }
        case GL_SPOT_EXPONENT:   lt->spot_exp = vgl_clampf(params[0], 0.0f, 128.0f); break;
        case GL_SPOT_CUTOFF:
            lt->spot_cutoff = params[0];
            lt->spot_cos_cutoff = (params[0] >= 180.0f) ? -1.0f : vgl_cosf(params[0] * 0.017453292519943295f);
            break;
        case GL_CONSTANT_ATTENUATION:  lt->atten_const  = params[0]; break;
        case GL_LINEAR_ATTENUATION:    lt->atten_linear = params[0]; break;
        case GL_QUADRATIC_ATTENUATION: lt->atten_quad   = params[0]; break;
        default: vgl_set_error(c, GL_INVALID_ENUM); break;
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glLightf(GLenum light, GLenum pname, GLfloat param) { GLfloat v[4] = { param, 0.f, 0.f, 0.f }; vgl_glLightfv(light, pname, v); }
void APIENTRY vgl_glLightiv(GLenum light, GLenum pname, const GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    if (pname == GL_AMBIENT || pname == GL_DIFFUSE || pname == GL_SPECULAR) {
        int i; for (i = 0; i < 4; i++) fp[i] = si_to_f(params[i]);
    } else if (pname == GL_POSITION) {
        int i; for (i = 0; i < 4; i++) fp[i] = (float)params[i];
    } else if (pname == GL_SPOT_DIRECTION) {
        int i; for (i = 0; i < 3; i++) fp[i] = (float)params[i];
    } else fp[0] = (float)params[0];
    vgl_glLightfv(light, pname, fp);
}
void APIENTRY vgl_glLighti(GLenum light, GLenum pname, GLint param) { GLint v[4] = { param, 0, 0, 0 }; vgl_glLightiv(light, pname, v); }

void APIENTRY vgl_glLightModelfv(GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c || !params) return;
    switch (pname) {
        case GL_LIGHT_MODEL_AMBIENT:       vgl_memcpy(c->st.light_ambient, params, 16u); break;
        case GL_LIGHT_MODEL_LOCAL_VIEWER:  c->st.light_local_viewer = (params[0] != 0.0f) ? 1u : 0u; break;
        case GL_LIGHT_MODEL_TWO_SIDE:      c->st.light_two_side     = (params[0] != 0.0f) ? 1u : 0u; break;
        case GL_LIGHT_MODEL_COLOR_CONTROL: c->st.sep_specular       = ((GLenum)(GLint)params[0] == GL_SEPARATE_SPECULAR_COLOR) ? 1u : 0u; break;
        default: vgl_set_error(c, GL_INVALID_ENUM); break;
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glLightModelf(GLenum pname, GLfloat param) { GLfloat v[4] = { param, 0.f, 0.f, 0.f }; vgl_glLightModelfv(pname, v); }
void APIENTRY vgl_glLightModeliv(GLenum pname, const GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    if (pname == GL_LIGHT_MODEL_AMBIENT) { int i; for (i=0;i<4;i++) fp[i]=si_to_f(params[i]); }
    else fp[0] = (float)params[0];
    vgl_glLightModelfv(pname, fp);
}
void APIENTRY vgl_glLightModeli(GLenum pname, GLint param) { GLint v[4] = { param, 0, 0, 0 }; vgl_glLightModeliv(pname, v); }

void APIENTRY vgl_glMaterialfv(GLenum face, GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    int side;
    if (!c || !params) return;
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t f, p; float v[4]; } pkt;
        pkt.f = face; pkt.p = pname;
        pkt.v[0]=params[0]; pkt.v[1]=pkt.v[2]=pkt.v[3]=0.f;
        if (pname != GL_SHININESS) vgl_memcpy(pkt.v, params, 16u);
        dl_emit(c, DL_OP_MATERIAL, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    for (side = 0; side < 2; side++) {
        if ((side == 0 && face != GL_FRONT && face != GL_FRONT_AND_BACK) ||
            (side == 1 && face != GL_BACK  && face != GL_FRONT_AND_BACK)) continue;
        switch (pname) {
            case GL_AMBIENT:             vgl_memcpy(c->st.mat[side].ambient, params, 16u); break;
            case GL_DIFFUSE:             vgl_memcpy(c->st.mat[side].diffuse, params, 16u); break;
            case GL_SPECULAR:            vgl_memcpy(c->st.mat[side].specular, params, 16u); break;
            case GL_EMISSION:            vgl_memcpy(c->st.mat[side].emission, params, 16u); break;
            case GL_AMBIENT_AND_DIFFUSE: vgl_memcpy(c->st.mat[side].ambient, params, 16u);
                                         vgl_memcpy(c->st.mat[side].diffuse, params, 16u); break;
            case GL_SHININESS:           c->st.mat[side].shininess = vgl_clampf(params[0], 0.0f, 128.0f); break;
            default: break;
        }
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glMaterialf(GLenum face, GLenum pname, GLfloat param) { GLfloat v[4] = { param, 0.f, 0.f, 0.f }; vgl_glMaterialfv(face, pname, v); }
void APIENTRY vgl_glMaterialiv(GLenum face, GLenum pname, const GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    if (pname == GL_SHININESS) fp[0] = (float)params[0];
    else { int i; for (i = 0; i < 4; i++) fp[i] = si_to_f(params[i]); }
    vgl_glMaterialfv(face, pname, fp);
}
void APIENTRY vgl_glMateriali(GLenum face, GLenum pname, GLint param) { GLint v[4] = { param, 0, 0, 0 }; vgl_glMaterialiv(face, pname, v); }

void APIENTRY vgl_glColorMaterial(GLenum face, GLenum mode) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u2(c, DL_OP_COLOR_MAT, face, mode);
        if (c->rec_mode == GL_COMPILE) return;
    }
    c->st.color_mat_face = face;
    c->st.color_mat_mode = mode;
    if (c->st.color_mat_en) apply_color_material(c, c->st.cur_col);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glFogfv(GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c || !params) return;
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t p; float v[4]; } pkt;
        pkt.p = pname; pkt.v[0]=params[0]; pkt.v[1]=pkt.v[2]=pkt.v[3]=0.f;
        if (pname == GL_FOG_COLOR) vgl_memcpy(pkt.v, params, 16u);
        dl_emit(c, DL_OP_FOG, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    switch (pname) {
        case GL_FOG_MODE:      c->st.fog_mode      = (GLenum)(GLint)params[0]; break;
        case GL_FOG_DENSITY:   c->st.fog_density   = (params[0] >= 0.0f) ? params[0] : 0.0f; break;
        case GL_FOG_START:     c->st.fog_start     = params[0]; break;
        case GL_FOG_END:       c->st.fog_end       = params[0]; break;
        case GL_FOG_COLOR:     vgl_memcpy(c->st.fog_color, params, 16u); break;
        case GL_FOG_COORD_SRC: c->st.fog_coord_src = (GLenum)(GLint)params[0]; break;
        default: break;
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glFogf(GLenum pname, GLfloat param) { GLfloat v[4] = { param, 0.f, 0.f, 0.f }; vgl_glFogfv(pname, v); }
void APIENTRY vgl_glFogiv(GLenum pname, const GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    if (pname == GL_FOG_COLOR) { int i; for (i=0;i<4;i++) fp[i]=si_to_f(params[i]); }
    else fp[0] = (float)params[0];
    vgl_glFogfv(pname, fp);
}
void APIENTRY vgl_glFogi(GLenum pname, GLint param) { GLint v[4] = { param, 0, 0, 0 }; vgl_glFogiv(pname, v); }

void APIENTRY vgl_glClipPlane(GLenum plane, const GLdouble *eq) {
    vgl_ctx_t *c = vgl_get_current();
    uint32_t idx;
    float p[4], inv[16];
    int k;
    if (!c || !eq) return;
    if (plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + VGL_MAX_CLIP_PLANES) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    idx = plane - GL_CLIP_PLANE0;
    p[0]=(float)eq[0]; p[1]=(float)eq[1]; p[2]=(float)eq[2]; p[3]=(float)eq[3];
    if (c->rec_list && c->list_nest == 0u) {
        struct { uint32_t pl; float v[4]; } pkt;
        pkt.pl = plane; vgl_memcpy(pkt.v, p, 16u);
        dl_emit(c, DL_OP_CLIP_PLANE, &pkt, sizeof(pkt));
        if (c->rec_mode == GL_COMPILE) return;
    }
    /* Per GL spec: transform clip plane by inverse-transpose of current MV into eye space! */
    if (vgl_mat_invert(inv, c->st.mv_stack[c->st.mv_top])) {
        for (k = 0; k < 4; k++) {
            c->st.clip_plane[idx][k] = p[0]*inv[k*4+0] + p[1]*inv[k*4+1] +
                                       p[2]*inv[k*4+2] + p[3]*inv[k*4+3];
        }
    } else {
        vgl_memcpy(c->st.clip_plane[idx], p, 16u);
    }
    c->dirty_clip = 1u;
    c->dirty_state = 1u;
}

/* ---- PushAttrib / PopAttrib / PushClientAttrib / PopClientAttrib ---- */
void APIENTRY vgl_glPushAttrib(GLbitfield mask) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit_u1(c, DL_OP_PUSH_ATTRIB, mask);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (c->attrib_top >= VGL_MAX_ATTRIB_STACK) { vgl_set_error(c, GL_STACK_OVERFLOW); return; }
    if (!c->attrib_stack) {
        c->attrib_stack = (vgl_state_t *)vgl_alloc(VGL_MAX_ATTRIB_STACK * sizeof(vgl_state_t));
        if (!c->attrib_stack) { vgl_set_error(c, GL_OUT_OF_MEMORY); return; }
    }
    vgl_memcpy(&c->attrib_stack[c->attrib_top], &c->st, sizeof(vgl_state_t));
    c->attrib_mask_stack[c->attrib_top] = mask;
    c->attrib_top++;
}

void APIENTRY vgl_glPopAttrib(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->rec_list && c->list_nest == 0u) {
        dl_emit(c, DL_OP_POP_ATTRIB, NULL, 0u);
        if (c->rec_mode == GL_COMPILE) return;
    }
    if (c->attrib_top == 0u || !c->attrib_stack) { vgl_set_error(c, GL_STACK_UNDERFLOW); return; }
    c->attrib_top--;
    apply_attrib_copy(&c->st, &c->attrib_stack[c->attrib_top], c->attrib_mask_stack[c->attrib_top]);
    c->dirty_state = c->dirty_vp = c->dirty_scissor = 1u;
    c->dirty_blend_col = c->dirty_stencil_ref = c->dirty_clip = 1u;
}

void APIENTRY vgl_glPushClientAttrib(GLbitfield mask) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (c->client_top >= VGL_MAX_CLIENT_STACK) { vgl_set_error(c, GL_STACK_OVERFLOW); return; }
    if (!c->client_stack) {
        c->client_stack = (vgl_client_state_t *)vgl_alloc(VGL_MAX_CLIENT_STACK * sizeof(vgl_client_state_t));
        if (!c->client_stack) { vgl_set_error(c, GL_OUT_OF_MEMORY); return; }
    }
    vgl_memcpy(&c->client_stack[c->client_top], &c->cst, sizeof(vgl_client_state_t));
    c->client_mask_stack[c->client_top] = mask;
    c->client_top++;
}

void APIENTRY vgl_glPopClientAttrib(void) {
    vgl_ctx_t *c = vgl_get_current();
    GLbitfield mask;
    const vgl_client_state_t *src;
    if (!c) return;
    if (c->client_top == 0u || !c->client_stack) { vgl_set_error(c, GL_STACK_UNDERFLOW); return; }
    c->client_top--;
    mask = c->client_mask_stack[c->client_top];
    src = &c->client_stack[c->client_top];
    if (mask & GL_CLIENT_PIXEL_STORE_BIT) {
        c->cst.pack = src->pack; c->cst.unpack = src->unpack;
    }
    if (mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        c->cst.pos = src->pos; c->cst.norm = src->norm; c->cst.col = src->col;
        c->cst.scol = src->scol; c->cst.fogc = src->fogc; c->cst.edge = src->edge;
        vgl_memcpy(c->cst.tc, src->tc, sizeof(c->cst.tc));
        c->cst.array_vbo = src->array_vbo; c->cst.elem_vbo = src->elem_vbo;
        c->cst.client_active_tex = src->client_active_tex;
        c->st.client_active_tex = src->client_active_tex;
    }
}

void APIENTRY vgl_glFlush(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) vgl_hw_flush(c, 0);
}

void APIENTRY vgl_glFinish(void) {
    vgl_ctx_t *c = vgl_get_current();
    if (c) vgl_hw_flush(c, 1);
}

/* =========================================================================
 * Display List Executor (placed here so it can dispatch directly to GL fns)
 * ========================================================================= */
static void dl_exec_list(vgl_ctx_t *c, GLuint list) {
    vgl_dlist_obj_t *dl;
    uint8_t *buf = NULL;
    uint32_t len = 0u, pos = 0u;

    if (!c || c->list_nest >= 64u) return;
    EnterCriticalSection(&c->share->cs);
    dl = dl_slot(c, list);
    if (dl && dl->used && dl->len > 0u && dl->cmds) {
        len = dl->len;
        buf = (uint8_t *)vgl_alloc(len);
        if (buf) vgl_memcpy(buf, dl->cmds, len);
    }
    LeaveCriticalSection(&c->share->cs);
    if (!buf) return;

    c->list_nest++;
    while (pos + 4u <= len) {
        uint8_t op = buf[pos];
        uint32_t sz = (uint32_t)buf[pos + 2u] | ((uint32_t)buf[pos + 3u] << 8);
        const uint8_t *p = buf + pos + 4u;
        pos += 4u + sz;
        if (pos > len) break;

        switch (op) {
            case DL_OP_BEGIN:       vgl_glBegin(*(const uint32_t *)p); break;
            case DL_OP_END:         vgl_glEnd(); break;
            case DL_OP_VERTEX:      { const float *f = (const float *)p; emit_vertex4f(c, f[0], f[1], f[2], f[3]); break; }
            case DL_OP_COLOR:       { const float *f = (const float *)p; set_color4f(c, f[0], f[1], f[2], f[3]); break; }
            case DL_OP_SCOLOR:      { const float *f = (const float *)p; vgl_glSecondaryColor3f(f[0], f[1], f[2]); break; }
            case DL_OP_NORMAL:      { const float *f = (const float *)p; set_normal3f(c, f[0], f[1], f[2]); break; }
            case DL_OP_TEXCOORD:    { const struct { uint32_t u; float v[4]; } *t = (const void *)p; set_texcoord4f(c, t->u, t->v[0], t->v[1], t->v[2], t->v[3]); break; }
            case DL_OP_FOGCOORD:    vgl_glFogCoordf(*(const float *)p); break;
            case DL_OP_EDGEFLAG:    vgl_glEdgeFlag((GLboolean)*(const uint32_t *)p); break;
            case DL_OP_MAT_MODE:    vgl_glMatrixMode(*(const uint32_t *)p); break;
            case DL_OP_LOAD_ID:     vgl_glLoadIdentity(); break;
            case DL_OP_LOAD_MAT:    vgl_glLoadMatrixf((const float *)p); break;
            case DL_OP_MULT_MAT:    vgl_glMultMatrixf((const float *)p); break;
            case DL_OP_PUSH_MAT:    vgl_glPushMatrix(); break;
            case DL_OP_POP_MAT:     vgl_glPopMatrix(); break;
            case DL_OP_ENABLE:      vgl_glEnable(*(const uint32_t *)p); break;
            case DL_OP_DISABLE:     vgl_glDisable(*(const uint32_t *)p); break;
            case DL_OP_SHADE_MODEL: vgl_glShadeModel(*(const uint32_t *)p); break;
            case DL_OP_FRONT_FACE:  vgl_glFrontFace(*(const uint32_t *)p); break;
            case DL_OP_CULL_FACE:   vgl_glCullFace(*(const uint32_t *)p); break;
            case DL_OP_POLY_MODE:   { const uint32_t *u = (const uint32_t *)p; vgl_glPolygonMode(u[0], u[1]); break; }
            case DL_OP_BLEND_FUNC:  { const uint32_t *u = (const uint32_t *)p; vgl_glBlendFunc(u[0], u[1]); break; }
            case DL_OP_DEPTH_FUNC:  vgl_glDepthFunc(*(const uint32_t *)p); break;
            case DL_OP_DEPTH_MASK:  vgl_glDepthMask((GLboolean)*(const uint32_t *)p); break;
            case DL_OP_ALPHA_FUNC:  { const struct { uint32_t fn; float r; } *a = (const void *)p; vgl_glAlphaFunc(a->fn, a->r); break; }
            case DL_OP_COLOR_MASK:  vgl_glColorMask(p[0], p[1], p[2], p[3]); break;
            case DL_OP_LINE_WIDTH:  vgl_glLineWidth(*(const float *)p); break;
            case DL_OP_POINT_SIZE:  vgl_glPointSize(*(const float *)p); break;
            case DL_OP_CLEAR:       vgl_glClear(*(const uint32_t *)p); break;
            case DL_OP_CLEAR_COLOR: { const float *f = (const float *)p; vgl_glClearColor(f[0], f[1], f[2], f[3]); break; }
            case DL_OP_VIEWPORT:    { const int32_t *iv = (const int32_t *)p; vgl_glViewport(iv[0], iv[1], iv[2], iv[3]); break; }
            case DL_OP_SCISSOR:     { const int32_t *iv = (const int32_t *)p; vgl_glScissor(iv[0], iv[1], iv[2], iv[3]); break; }
            case DL_OP_MATERIAL:    { const struct { uint32_t f, pn; float v[4]; } *m = (const void *)p; vgl_glMaterialfv(m->f, m->pn, m->v); break; }
            case DL_OP_LIGHT:       { const struct { uint32_t l, pn; float v[4]; } *l = (const void *)p; vgl_glLightfv(l->l, l->pn, l->v); break; }
            case DL_OP_COLOR_MAT:   { const uint32_t *u = (const uint32_t *)p; vgl_glColorMaterial(u[0], u[1]); break; }
            case DL_OP_FOG:         { const struct { uint32_t pn; float v[4]; } *fg = (const void *)p; vgl_glFogfv(fg->pn, fg->v); break; }
            case DL_OP_CLIP_PLANE:  { const struct { uint32_t pl; float v[4]; } *cp = (const void *)p; double d[4] = { cp->v[0], cp->v[1], cp->v[2], cp->v[3] }; vgl_glClipPlane(cp->pl, d); break; }
            case DL_OP_BIND_TEX:    { const uint32_t *u = (const uint32_t *)p; vgl_glBindTexture(u[0], u[1]); break; }
            case DL_OP_TEXENV:      { const struct { uint32_t t, pn; float v[4]; } *te = (const void *)p; vgl_glTexEnvfv(te->t, te->pn, te->v); break; }
            case DL_OP_ACTIVE_TEX:  vgl_glActiveTexture(*(const uint32_t *)p); break;
            case DL_OP_PUSH_ATTRIB: vgl_glPushAttrib(*(const uint32_t *)p); break;
            case DL_OP_POP_ATTRIB:  vgl_glPopAttrib(); break;
            case DL_OP_CALL_LIST:   dl_exec_list(c, *(const uint32_t *)p); break;
            case DL_OP_LIST_BASE:   c->st.list_base = *(const uint32_t *)p; break;
            case DL_OP_RASTER_POS:  { const float *f = (const float *)p; set_raster_pos4f(c, f[0], f[1], f[2], f[3]); break; }
            case DL_OP_BITMAP:      {
                int32_t bw = *(const int32_t *)(p + 0);
                int32_t bh = *(const int32_t *)(p + 4);
                float xo = *(const float *)(p + 8), yo = *(const float *)(p + 12);
                float xm = *(const float *)(p + 16), ym = *(const float *)(p + 20);
                uint32_t bsz = *(const uint32_t *)(p + 24);
                vgl_glBitmap(bw, bh, xo, yo, xm, ym, bsz ? (p + 28) : NULL);
                break;
            }
            default: break;
        }
    }
    c->list_nest--;
    vgl_free(buf);
}

/* =========================================================================
 * Framebuffer Objects (GL_EXT_framebuffer_object) & Renderbuffers
 * ========================================================================= */
static vgl_fbo_obj_t *find_or_create_fbo(vgl_ctx_t *c, GLuint name, int create) {
    uint32_t i, free_slot = VGL_MAX_FBOS;
    if (!c || !c->fbos || name == 0u) return NULL;
    for (i = 0u; i < VGL_MAX_FBOS; i++) {
        if (c->fbos[i].used && c->fbos[i].name == name) return &c->fbos[i];
        if (!c->fbos[i].used && free_slot == VGL_MAX_FBOS) free_slot = i;
    }
    if (!create || free_slot >= VGL_MAX_FBOS) return NULL;
    vgl_memset(&c->fbos[free_slot], 0, sizeof(vgl_fbo_obj_t));
    c->fbos[free_slot].used = 1u;
    c->fbos[free_slot].name = name;
    return &c->fbos[free_slot];
}

static vgl_rbo_obj_t *find_or_create_rbo(vgl_ctx_t *c, GLuint name, int create) {
    uint32_t i, free_slot = VGL_MAX_RBOS;
    if (!c || !c->share || !c->share->rbo || name == 0u) return NULL;
    for (i = 0u; i < VGL_MAX_RBOS; i++) {
        if (c->share->rbo[i].used && c->share->rbo[i].name == name) return &c->share->rbo[i];
        if (!c->share->rbo[i].used && free_slot == VGL_MAX_RBOS) free_slot = i;
    }
    if (!create || free_slot >= VGL_MAX_RBOS) return NULL;
    vgl_memset(&c->share->rbo[free_slot], 0, sizeof(vgl_rbo_obj_t));
    c->share->rbo[free_slot].used = 1u;
    c->share->rbo[free_slot].name = name;
    return &c->share->rbo[free_slot];
}

int vgl_is_fbo_complete(vgl_ctx_t *c, vgl_fbo_obj_t *fbo) {
    (void)c;
    if (!fbo) return 0;
    return (fbo->col_surf_h != 0u || fbo->ds_surf_h != 0u) && fbo->width > 0u && fbo->height > 0u;
}

void APIENTRY vgl_glGenFramebuffersEXT(GLsizei n, GLuint *framebuffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c || !framebuffers || n < 0) return;
    for (i = 0; i < n; i++) framebuffers[i] = ++c->next_fbo_id;
}
void APIENTRY vgl_glDeleteFramebuffersEXT(GLsizei n, const GLuint *framebuffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i; uint32_t j;
    if (!c || !framebuffers || !c->fbos) return;
    for (i = 0; i < n; i++) {
        if (c->bound_fbo == framebuffers[i]) { c->bound_fbo = 0u; c->dirty_fb = c->dirty_vp = c->dirty_scissor = 1u; }
        for (j = 0u; j < VGL_MAX_FBOS; j++) {
            if (c->fbos[j].used && c->fbos[j].name == framebuffers[i]) {
                c->fbos[j].col_id = 0u; c->fbos[j].ds_id = 0u;
                vgl_hw_fbo_update(c, &c->fbos[j]);
                c->fbos[j].used = 0u;
                break;
            }
        }
    }
}
void APIENTRY vgl_glBindFramebufferEXT(GLenum target, GLuint framebuffer) {
    vgl_ctx_t *c = vgl_get_current();
    (void)target;
    if (!c) return;
    if (framebuffer != 0u) find_or_create_fbo(c, framebuffer, 1);
    c->bound_fbo = framebuffer;
    c->dirty_fb = c->dirty_vp = c->dirty_scissor = c->dirty_state = 1u;
}
GLboolean APIENTRY vgl_glIsFramebufferEXT(GLuint framebuffer) {
    return find_or_create_fbo(vgl_get_current(), framebuffer, 0) ? GL_TRUE : GL_FALSE;
}
GLenum APIENTRY vgl_glCheckFramebufferStatusEXT(GLenum target) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_fbo_obj_t *fbo;
    (void)target;
    if (!c || c->bound_fbo == 0u) return GL_FRAMEBUFFER_COMPLETE_EXT;
    fbo = find_or_create_fbo(c, c->bound_fbo, 0);
    if (!fbo) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT;
    vgl_hw_fbo_update(c, fbo);
    if (!fbo->col_id && !fbo->ds_id) return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_EXT;
    return vgl_is_fbo_complete(c, fbo) ? GL_FRAMEBUFFER_COMPLETE_EXT : GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT;
}
void APIENTRY vgl_glFramebufferTexture2DEXT(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_fbo_obj_t *fbo;
    uint32_t layer = (textarget >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && textarget <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
                   ? (uint32_t)(textarget - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0u;
    (void)target;
    if (!c || c->bound_fbo == 0u) return;
    fbo = find_or_create_fbo(c, c->bound_fbo, 1);
    if (!fbo) return;
    if (attachment == GL_COLOR_ATTACHMENT0_EXT) {
        fbo->col_is_tex = 1u; fbo->col_id = texture; fbo->col_level = (uint32_t)level; fbo->col_layer = layer;
    } else if (attachment == GL_DEPTH_ATTACHMENT_EXT || attachment == GL_STENCIL_ATTACHMENT_EXT) {
        fbo->ds_is_tex = 1u; fbo->ds_id = texture; fbo->ds_level = (uint32_t)level; fbo->ds_layer = layer;
    }
    vgl_hw_fbo_update(c, fbo);
    c->dirty_fb = c->dirty_vp = c->dirty_scissor = 1u;
}
void APIENTRY vgl_glFramebufferRenderbufferEXT(GLenum target, GLenum attachment, GLenum rbtarget, GLuint renderbuffer) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_fbo_obj_t *fbo;
    (void)target; (void)rbtarget;
    if (!c || c->bound_fbo == 0u) return;
    fbo = find_or_create_fbo(c, c->bound_fbo, 1);
    if (!fbo) return;
    if (attachment == GL_COLOR_ATTACHMENT0_EXT) {
        fbo->col_is_tex = 0u; fbo->col_id = renderbuffer; fbo->col_level = 0u;
    } else if (attachment == GL_DEPTH_ATTACHMENT_EXT || attachment == GL_STENCIL_ATTACHMENT_EXT) {
        fbo->ds_is_tex = 0u; fbo->ds_id = renderbuffer; fbo->ds_level = 0u;
    }
    vgl_hw_fbo_update(c, fbo);
    c->dirty_fb = c->dirty_vp = c->dirty_scissor = 1u;
}

void APIENTRY vgl_glGenRenderbuffersEXT(GLsizei n, GLuint *renderbuffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c || !renderbuffers || n < 0) return;
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) renderbuffers[i] = ++c->share->next_rbo_id;
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glDeleteRenderbuffersEXT(GLsizei n, const GLuint *renderbuffers) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i; uint32_t j;
    if (!c || !renderbuffers) return;
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) {
        if (c->bound_rbo == renderbuffers[i]) c->bound_rbo = 0u;
        for (j = 0u; j < VGL_MAX_RBOS; j++) {
            if (c->share->rbo[j].used && c->share->rbo[j].name == renderbuffers[i]) {
                vgl_hw_rbo_free(c, &c->share->rbo[j]);
                c->share->rbo[j].used = 0u;
                break;
            }
        }
    }
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glBindRenderbufferEXT(GLenum target, GLuint renderbuffer) {
    vgl_ctx_t *c = vgl_get_current();
    (void)target;
    if (!c) return;
    if (renderbuffer != 0u) {
        EnterCriticalSection(&c->share->cs);
        find_or_create_rbo(c, renderbuffer, 1);
        LeaveCriticalSection(&c->share->cs);
    }
    c->bound_rbo = renderbuffer;
}
GLboolean APIENTRY vgl_glIsRenderbufferEXT(GLuint renderbuffer) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_rbo_obj_t *r;
    if (!c || renderbuffer == 0u) return GL_FALSE;
    EnterCriticalSection(&c->share->cs);
    r = find_or_create_rbo(c, renderbuffer, 0);
    LeaveCriticalSection(&c->share->cs);
    return r ? GL_TRUE : GL_FALSE;
}
void APIENTRY vgl_glRenderbufferStorageEXT(GLenum target, GLenum internalformat, GLsizei w, GLsizei h) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_rbo_obj_t *r;
    (void)target;
    if (!c || c->bound_rbo == 0u || w <= 0 || h <= 0) return;
    EnterCriticalSection(&c->share->cs);
    r = find_or_create_rbo(c, c->bound_rbo, 1);
    if (r) {
        r->internal_fmt = internalformat;
        r->width = (uint32_t)w; r->height = (uint32_t)h;
        if (internalformat == GL_DEPTH_COMPONENT || internalformat == GL_DEPTH_COMPONENT16 ||
            internalformat == GL_DEPTH_COMPONENT24 || internalformat == GL_DEPTH_COMPONENT32 ||
            internalformat == GL_DEPTH_STENCIL || internalformat == GL_DEPTH24_STENCIL8 ||
            internalformat == GL_STENCIL_INDEX) {
            r->is_depth = 1u;
            r->pipe_fmt = PIPE_FORMAT_S8_UINT_Z24_UNORM;
        } else {
            r->is_depth = 0u;
            r->pipe_fmt = PIPE_FORMAT_R8G8B8A8_UNORM;
        }
        vgl_hw_rbo_alloc(c, r);
    }
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glGetRenderbufferParameterivEXT(GLenum target, GLenum pname, GLint *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_rbo_obj_t *r;
    (void)target;
    if (!c || !params || c->bound_rbo == 0u) return;
    EnterCriticalSection(&c->share->cs);
    r = find_or_create_rbo(c, c->bound_rbo, 0);
    if (r) {
        switch (pname) {
            case GL_RENDERBUFFER_WIDTH_EXT:           *params = (GLint)r->width; break;
            case GL_RENDERBUFFER_HEIGHT_EXT:          *params = (GLint)r->height; break;
            case GL_RENDERBUFFER_INTERNAL_FORMAT_EXT: *params = (GLint)r->internal_fmt; break;
            default: *params = 0; break;
        }
    }
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glGenerateMipmapEXT(GLenum target) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    if (!c) return;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) vgl_hw_gen_mipmaps(c, t);
    LeaveCriticalSection(&c->share->cs);
    c->dirty_state = 1u;
}

/* =========================================================================
 * Occlusion Queries (GL 1.5 / GL_ARB_occlusion_query)
 * ========================================================================= */
static vgl_query_obj_t *find_or_create_query(vgl_ctx_t *c, GLuint id, int create) {
    uint32_t i, free_slot = VGL_MAX_QUERIES;
    if (!c || !c->queries || id == 0u) return NULL;
    for (i = 0u; i < VGL_MAX_QUERIES; i++) {
        if (c->queries[i].used && c->queries[i].name == id) return &c->queries[i];
        if (!c->queries[i].used && free_slot == VGL_MAX_QUERIES) free_slot = i;
    }
    if (!create || free_slot >= VGL_MAX_QUERIES) return NULL;
    vgl_memset(&c->queries[free_slot], 0, sizeof(vgl_query_obj_t));
    c->queries[free_slot].used = 1u;
    c->queries[free_slot].name = id;
    return &c->queries[free_slot];
}

void APIENTRY vgl_glGenQueries(GLsizei n, GLuint *ids) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c || !ids || n < 0) return;
    for (i = 0; i < n; i++) ids[i] = ++c->next_query_id;
}
void APIENTRY vgl_glDeleteQueries(GLsizei n, const GLuint *ids) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i; uint32_t j;
    if (!c || !ids || !c->queries) return;
    for (i = 0; i < n; i++) {
        if (c->active_query == ids[i]) c->active_query = 0u;
        for (j = 0u; j < VGL_MAX_QUERIES; j++) {
            if (c->queries[j].used && c->queries[j].name == ids[i]) {
                vgl_hw_query_free(c, &c->queries[j]);
                c->queries[j].used = 0u;
                break;
            }
        }
    }
}
GLboolean APIENTRY vgl_glIsQuery(GLuint id) {
    return find_or_create_query(vgl_get_current(), id, 0) ? GL_TRUE : GL_FALSE;
}
void APIENTRY vgl_glBeginQuery(GLenum target, GLuint id) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_query_obj_t *q;
    if (!c || target != GL_SAMPLES_PASSED || id == 0u) return;
    q = find_or_create_query(c, id, 1);
    if (!q) return;
    c->active_query = id;
    vgl_hw_query_begin(c, q);
}
void APIENTRY vgl_glEndQuery(GLenum target) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_query_obj_t *q;
    if (!c || target != GL_SAMPLES_PASSED || !c->active_query) return;
    q = find_or_create_query(c, c->active_query, 0);
    c->active_query = 0u;
    if (q) vgl_hw_query_end(c, q);
}
void APIENTRY vgl_glGetQueryiv(GLenum target, GLenum pname, GLint *params) {
    vgl_ctx_t *c = vgl_get_current();
    (void)target;
    if (!c || !params) return;
    if (pname == GL_QUERY_COUNTER_BITS) *params = 32;
    else if (pname == GL_CURRENT_QUERY) *params = (GLint)c->active_query;
    else *params = 0;
}
void APIENTRY vgl_glGetQueryObjectuiv(GLuint id, GLenum pname, GLuint *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_query_obj_t *q;
    uint32_t res = 0u; int avail = 1;
    if (!c || !params) return;
    q = find_or_create_query(c, id, 0);
    if (!q) { *params = 0u; return; }
    if (pname == GL_QUERY_RESULT) {
        vgl_hw_query_get(c, q, &res, &avail, 1);
        *params = res;
    } else if (pname == GL_QUERY_RESULT_AVAILABLE) {
        vgl_hw_query_get(c, q, &res, &avail, 0);
        *params = avail ? 1u : 0u;
    }
}
void APIENTRY vgl_glGetQueryObjectiv(GLuint id, GLenum pname, GLint *params) {
    GLuint u = 0u;
    if (!params) return;
    vgl_glGetQueryObjectuiv(id, pname, &u);
    *params = (GLint)u;
}

/* =========================================================================
 * State Queries (glGetString / glGetError / glGet*v)
 * ========================================================================= */
GLenum APIENTRY vgl_glGetError(void) {
    vgl_ctx_t *c = vgl_get_current();
    GLenum e;
    if (!c) return GL_NO_ERROR;
    e = c->gl_error;
    c->gl_error = GL_NO_ERROR;
    return e;
}

const GLubyte *APIENTRY vgl_glGetString(GLenum name) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return NULL;
    switch (name) {
        case GL_VENDOR:
            return (const GLubyte *)"98-Forever";
        case GL_RENDERER:
            return (const GLubyte *)"VirtIO-GPU VirGL 3D (98-Forever ICD)";
        case GL_VERSION:
            return (const GLubyte *)"1.5.0 98-Forever";
        case GL_EXTENSIONS:
            return (const GLubyte *)
                "GL_ARB_multitexture "
                "GL_ARB_texture_border_clamp "
                "GL_ARB_texture_compression "
                "GL_ARB_texture_cube_map "
                "GL_ARB_texture_env_add "
                "GL_ARB_texture_env_combine "
                "GL_ARB_texture_env_dot3 "
                "GL_ARB_texture_mirrored_repeat "
                "GL_ARB_transpose_matrix "
                "GL_ARB_vertex_buffer_object "
                "GL_ARB_occlusion_query "
                "GL_ARB_point_parameters "
                "GL_ARB_point_sprite "
                "GL_EXT_abgr "
                "GL_EXT_bgra "
                "GL_EXT_blend_color "
                "GL_EXT_blend_func_separate "
                "GL_EXT_blend_minmax "
                "GL_EXT_blend_subtract "
                "GL_EXT_compiled_vertex_array "
                "GL_EXT_draw_range_elements "
                "GL_EXT_fog_coord "
                "GL_EXT_framebuffer_object "
                "GL_EXT_multi_draw_arrays "
                "GL_EXT_packed_pixels "
                "GL_EXT_point_parameters "
                "GL_EXT_rescale_normal "
                "GL_EXT_secondary_color "
                "GL_EXT_separate_specular_color "
                "GL_EXT_stencil_wrap "
                "GL_EXT_texture_compression_s3tc "
                "GL_EXT_texture_edge_clamp "
                "GL_EXT_texture_env_add "
                "GL_EXT_texture_env_combine "
                "GL_EXT_texture_env_dot3 "
                "GL_EXT_texture_filter_anisotropic "
                "GL_EXT_texture_lod_bias "
                "GL_SGIS_generate_mipmap "
                "GL_SGIS_texture_edge_clamp "
                "GL_SGIS_texture_lod "
                "WGL_EXT_swap_control";
        default:
            vgl_set_error(c, GL_INVALID_ENUM);
            return NULL;
    }
}

static int get_param_double(vgl_ctx_t *c, GLenum pname, double out[16]) {
    const vgl_state_t *s = &c->st;
    int i;
    switch (pname) {
        case GL_MAX_TEXTURE_SIZE:           out[0] = (double)VGL_MAX_TEX_SIZE; return 1;
        case GL_MAX_CUBE_MAP_TEXTURE_SIZE:  out[0] = (double)VGL_MAX_TEX_SIZE; return 1;
        case GL_MAX_RENDERBUFFER_SIZE_EXT:  out[0] = (double)VGL_MAX_TEX_SIZE; return 1;
        case GL_MAX_COLOR_ATTACHMENTS_EXT:  out[0] = 1.0; return 1;
        case GL_MAX_TEXTURE_UNITS:
        case GL_MAX_TEXTURE_COORDS:
        case GL_MAX_TEXTURE_IMAGE_UNITS:    out[0] = (double)VGL_MAX_TEX_UNITS; return 1;
        case GL_MAX_LIGHTS:                 out[0] = (double)VGL_MAX_LIGHTS; return 1;
        case GL_MAX_CLIP_PLANES:            out[0] = (double)VGL_MAX_CLIP_PLANES; return 1;
        case GL_MAX_MODELVIEW_STACK_DEPTH:  out[0] = (double)VGL_MAX_MV_STACK; return 1;
        case GL_MAX_PROJECTION_STACK_DEPTH: out[0] = (double)VGL_MAX_PROJ_STACK; return 1;
        case GL_MAX_TEXTURE_STACK_DEPTH:    out[0] = (double)VGL_MAX_TEX_STACK; return 1;
        case GL_MAX_VIEWPORT_DIMS:          out[0] = 4096.0; out[1] = 4096.0; return 2;
        case GL_MAX_ELEMENTS_VERTICES:      out[0] = 65536.0; return 1;
        case GL_MAX_ELEMENTS_INDICES:       out[0] = 65536.0; return 1;
        case GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT: out[0] = 16.0; return 1;
        case GL_MAX_TEXTURE_LOD_BIAS:       out[0] = 15.0; return 1;
        case GL_SUBPIXEL_BITS:              out[0] = 4.0; return 1;
        case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: case GL_ALPHA_BITS: out[0] = 8.0; return 1;
        case GL_DEPTH_BITS:                 out[0] = c->has_depth ? 24.0 : 0.0; return 1;
        case GL_STENCIL_BITS:               out[0] = c->has_stencil ? 8.0 : 0.0; return 1;
        case GL_DOUBLEBUFFER:               out[0] = c->double_buffered ? 1.0 : 0.0; return 1;
        case GL_STEREO:                     out[0] = 0.0; return 1;
        case GL_NUM_COMPRESSED_TEXTURE_FORMATS: out[0] = 4.0; return 1;
        case GL_COMPRESSED_TEXTURE_FORMATS:
            out[0] = GL_COMPRESSED_RGB_S3TC_DXT1_EXT; out[1] = GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
            out[2] = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT; out[3] = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT; return 4;
        case GL_VIEWPORT:                   out[0]=s->vp_x; out[1]=s->vp_y; out[2]=s->vp_w; out[3]=s->vp_h; return 4;
        case GL_SCISSOR_BOX:                out[0]=s->sc_x; out[1]=s->sc_y; out[2]=s->sc_w; out[3]=s->sc_h; return 4;
        case GL_DEPTH_RANGE:                out[0]=s->depth_near; out[1]=s->depth_far; return 2;
        case GL_MODELVIEW_MATRIX:           for (i=0;i<16;i++) out[i]=s->mv_stack[s->mv_top][i]; return 16;
        case GL_PROJECTION_MATRIX:          for (i=0;i<16;i++) out[i]=s->proj_stack[s->proj_top][i]; return 16;
        case GL_TEXTURE_MATRIX:             for (i=0;i<16;i++) out[i]=s->tu[s->active_tex].mat_stack[s->tu[s->active_tex].mat_top][i]; return 16;
        case GL_MODELVIEW_STACK_DEPTH:      out[0]=(double)(s->mv_top+1u); return 1;
        case GL_PROJECTION_STACK_DEPTH:     out[0]=(double)(s->proj_top+1u); return 1;
        case GL_TEXTURE_STACK_DEPTH:        out[0]=(double)(s->tu[s->active_tex].mat_top+1u); return 1;
        case GL_MATRIX_MODE:                out[0]=(double)s->matrix_mode; return 1;
        case GL_ACTIVE_TEXTURE:             out[0]=(double)(GL_TEXTURE0 + s->active_tex); return 1;
        case GL_CLIENT_ACTIVE_TEXTURE:      out[0]=(double)(GL_TEXTURE0 + c->cst.client_active_tex); return 1;
        case GL_TEXTURE_BINDING_1D:         out[0]=(double)s->tu[s->active_tex].bound_1d; return 1;
        case GL_TEXTURE_BINDING_2D:         out[0]=(double)s->tu[s->active_tex].bound_2d; return 1;
        case GL_TEXTURE_BINDING_CUBE_MAP:   out[0]=(double)s->tu[s->active_tex].bound_cube; return 1;
        case GL_ARRAY_BUFFER_BINDING:       out[0]=(double)c->cst.array_vbo; return 1;
        case GL_ELEMENT_ARRAY_BUFFER_BINDING: out[0]=(double)c->cst.elem_vbo; return 1;
        case GL_FRAMEBUFFER_BINDING_EXT:    out[0]=(double)c->bound_fbo; return 1;
        case GL_RENDERBUFFER_BINDING_EXT:   out[0]=(double)c->bound_rbo; return 1;
        case GL_COLOR_CLEAR_VALUE:          for (i=0;i<4;i++) out[i]=s->clear_color[i]; return 4;
        case GL_DEPTH_CLEAR_VALUE:          out[0]=s->clear_depth; return 1;
        case GL_STENCIL_CLEAR_VALUE:        out[0]=(double)s->clear_stencil; return 1;
        case GL_COLOR_WRITEMASK:            for (i=0;i<4;i++) out[i]=s->color_mask[i]; return 4;
        case GL_DEPTH_WRITEMASK:            out[0]=s->depth_mask; return 1;
        case GL_DEPTH_FUNC:                 out[0]=(double)s->depth_func; return 1;
        case GL_ALPHA_TEST_FUNC:            out[0]=(double)s->alpha_func; return 1;
        case GL_ALPHA_TEST_REF:             out[0]=s->alpha_ref; return 1;
        case GL_BLEND_SRC: case GL_BLEND_SRC_RGB: out[0]=(double)s->blend_src_rgb; return 1;
        case GL_BLEND_DST: case GL_BLEND_DST_RGB: out[0]=(double)s->blend_dst_rgb; return 1;
        case GL_BLEND_SRC_ALPHA:            out[0]=(double)s->blend_src_a; return 1;
        case GL_BLEND_DST_ALPHA:            out[0]=(double)s->blend_dst_a; return 1;
        case GL_BLEND_EQUATION_RGB:         out[0]=(double)s->blend_eq_rgb; return 1;
        case GL_BLEND_EQUATION_ALPHA:       out[0]=(double)s->blend_eq_a; return 1;
        case GL_BLEND_COLOR:                for (i=0;i<4;i++) out[i]=s->blend_color[i]; return 4;
        case GL_STENCIL_FUNC:               out[0]=(double)s->stencil_func[0]; return 1;
        case GL_STENCIL_REF:                out[0]=(double)s->stencil_ref[0]; return 1;
        case GL_STENCIL_VALUE_MASK:         out[0]=(double)s->stencil_mask[0]; return 1;
        case GL_STENCIL_WRITEMASK:          out[0]=(double)s->stencil_wmask[0]; return 1;
        case GL_STENCIL_FAIL:               out[0]=(double)s->stencil_sfail[0]; return 1;
        case GL_STENCIL_PASS_DEPTH_FAIL:    out[0]=(double)s->stencil_dpfail[0]; return 1;
        case GL_STENCIL_PASS_DEPTH_PASS:    out[0]=(double)s->stencil_dppass[0]; return 1;
        case GL_CULL_FACE_MODE:             out[0]=(double)s->cull_mode; return 1;
        case GL_FRONT_FACE:                 out[0]=(double)s->front_face; return 1;
        case GL_POLYGON_MODE:               out[0]=(double)s->poly_mode[0]; out[1]=(double)s->poly_mode[1]; return 2;
        case GL_SHADE_MODEL:                out[0]=(double)s->shade_model; return 1;
        case GL_LINE_WIDTH:                 out[0]=s->line_width; return 1;
        case GL_POINT_SIZE:                 out[0]=s->point_size; return 1;
        case GL_ALIASED_POINT_SIZE_RANGE:
        case GL_SMOOTH_POINT_SIZE_RANGE:    out[0]=1.0; out[1]=64.0; return 2;
        case GL_ALIASED_LINE_WIDTH_RANGE:
        case GL_SMOOTH_LINE_WIDTH_RANGE:    out[0]=1.0; out[1]=16.0; return 2;
        case GL_POLYGON_OFFSET_FACTOR:      out[0]=s->poly_off_factor; return 1;
        case GL_POLYGON_OFFSET_UNITS:       out[0]=s->poly_off_units; return 1;
        case GL_FOG_MODE:                   out[0]=(double)s->fog_mode; return 1;
        case GL_FOG_DENSITY:                out[0]=s->fog_density; return 1;
        case GL_FOG_START:                  out[0]=s->fog_start; return 1;
        case GL_FOG_END:                    out[0]=s->fog_end; return 1;
        case GL_FOG_COLOR:                  for (i=0;i<4;i++) out[i]=s->fog_color[i]; return 4;
        case GL_LIGHT_MODEL_AMBIENT:        for (i=0;i<4;i++) out[i]=s->light_ambient[i]; return 4;
        case GL_LIGHT_MODEL_LOCAL_VIEWER:   out[0]=s->light_local_viewer; return 1;
        case GL_LIGHT_MODEL_TWO_SIDE:       out[0]=s->light_two_side; return 1;
        case GL_LIGHT_MODEL_COLOR_CONTROL:  out[0]=s->sep_specular ? GL_SEPARATE_SPECULAR_COLOR : GL_SINGLE_COLOR; return 1;
        case GL_COLOR_MATERIAL_FACE:        out[0]=(double)s->color_mat_face; return 1;
        case GL_COLOR_MATERIAL_PARAMETER:   out[0]=(double)s->color_mat_mode; return 1;
        case GL_CURRENT_COLOR:              for (i=0;i<4;i++) out[i]=s->cur_col[i]; return 4;
        case GL_CURRENT_NORMAL:             for (i=0;i<3;i++) out[i]=s->cur_norm[i]; return 3;
        case GL_CURRENT_TEXTURE_COORDS:     for (i=0;i<4;i++) out[i]=s->cur_tc[s->active_tex][i]; return 4;
        case GL_CURRENT_RASTER_POSITION:    for (i=0;i<4;i++) out[i]=s->rpos[i]; return 4;
        case GL_CURRENT_RASTER_POSITION_VALID: out[0]=s->rpos_valid; return 1;
        case GL_CURRENT_RASTER_COLOR:       for (i=0;i<4;i++) out[i]=s->rpos_col[i]; return 4;
        case GL_DRAW_BUFFER:                out[0]=(double)s->draw_buffer; return 1;
        case GL_READ_BUFFER:                out[0]=(double)s->read_buffer; return 1;
        case GL_LOGIC_OP_MODE:              out[0]=(double)s->logicop_mode; return 1;
        case GL_LIST_BASE:                  out[0]=(double)s->list_base; return 1;
        case GL_LIST_INDEX:                 out[0]=(double)c->rec_list; return 1;
        case GL_LIST_MODE:                  out[0]=(double)c->rec_mode; return 1;
        case GL_RENDER_MODE:                out[0]=(double)GL_RENDER; return 1;
        case GL_UNPACK_ALIGNMENT:           out[0]=(double)c->cst.unpack.alignment; return 1;
        case GL_UNPACK_ROW_LENGTH:          out[0]=(double)c->cst.unpack.row_length; return 1;
        case GL_UNPACK_SKIP_PIXELS:         out[0]=(double)c->cst.unpack.skip_pixels; return 1;
        case GL_UNPACK_SKIP_ROWS:           out[0]=(double)c->cst.unpack.skip_rows; return 1;
        case GL_PACK_ALIGNMENT:             out[0]=(double)c->cst.pack.alignment; return 1;
        case GL_PACK_ROW_LENGTH:            out[0]=(double)c->cst.pack.row_length; return 1;
        case GL_PACK_SKIP_PIXELS:           out[0]=(double)c->cst.pack.skip_pixels; return 1;
        case GL_PACK_SKIP_ROWS:             out[0]=(double)c->cst.pack.skip_rows; return 1;
        default:
            out[0] = (double)vgl_glIsEnabled(pname);
            return 1;
    }
}

void APIENTRY vgl_glGetDoublev(GLenum pname, GLdouble *params) {
    vgl_ctx_t *c = vgl_get_current();
    double tmp[16]; int n, i;
    if (!c || !params) return;
    n = get_param_double(c, pname, tmp);
    for (i = 0; i < n; i++) params[i] = tmp[i];
}
void APIENTRY vgl_glGetFloatv(GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    double tmp[16]; int n, i;
    if (!c || !params) return;
    n = get_param_double(c, pname, tmp);
    for (i = 0; i < n; i++) params[i] = (GLfloat)tmp[i];
}
void APIENTRY vgl_glGetIntegerv(GLenum pname, GLint *params) {
    vgl_ctx_t *c = vgl_get_current();
    double tmp[16]; int n, i;
    if (!c || !params) return;
    /* Preserve full 32-bit unsigned bitmasks without signed int overflow via double */
    if (pname == GL_STENCIL_VALUE_MASK) { *params = (GLint)c->st.stencil_mask[0]; return; }
    if (pname == GL_STENCIL_WRITEMASK)  { *params = (GLint)c->st.stencil_wmask[0]; return; }
    n = get_param_double(c, pname, tmp);
    for (i = 0; i < n; i++) params[i] = (GLint)tmp[i];
}
void APIENTRY vgl_glGetBooleanv(GLenum pname, GLboolean *params) {
    vgl_ctx_t *c = vgl_get_current();
    double tmp[16]; int n, i;
    if (!c || !params) return;
    n = get_param_double(c, pname, tmp);
    for (i = 0; i < n; i++) params[i] = (tmp[i] != 0.0) ? GL_TRUE : GL_FALSE;
}

void APIENTRY vgl_glGetClipPlane(GLenum plane, GLdouble *eq) {
    vgl_ctx_t *c = vgl_get_current();
    int i;
    if (!c || !eq || plane < GL_CLIP_PLANE0 || plane >= GL_CLIP_PLANE0 + VGL_MAX_CLIP_PLANES) return;
    for (i = 0; i < 4; i++) eq[i] = (double)c->st.clip_plane[plane - GL_CLIP_PLANE0][i];
}

void APIENTRY vgl_glGetLightfv(GLenum light, GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    const vgl_light_t *lt;
    if (!c || !params || light < GL_LIGHT0 || light >= GL_LIGHT0 + VGL_MAX_LIGHTS) return;
    lt = &c->st.lights[light - GL_LIGHT0];
    switch (pname) {
        case GL_AMBIENT:               vgl_memcpy(params, lt->ambient, 16u); break;
        case GL_DIFFUSE:               vgl_memcpy(params, lt->diffuse, 16u); break;
        case GL_SPECULAR:              vgl_memcpy(params, lt->specular, 16u); break;
        case GL_POSITION:              vgl_memcpy(params, lt->position, 16u); break;
        case GL_SPOT_DIRECTION:        vgl_memcpy(params, lt->spot_dir, 12u); break;
        case GL_SPOT_EXPONENT:         params[0] = lt->spot_exp; break;
        case GL_SPOT_CUTOFF:           params[0] = lt->spot_cutoff; break;
        case GL_CONSTANT_ATTENUATION:  params[0] = lt->atten_const; break;
        case GL_LINEAR_ATTENUATION:    params[0] = lt->atten_linear; break;
        case GL_QUADRATIC_ATTENUATION: params[0] = lt->atten_quad; break;
        default: break;
    }
}
void APIENTRY vgl_glGetLightiv(GLenum light, GLenum pname, GLint *params) {
    float fp[4] = {0}; int n = 1, i;
    if (!params) return;
    vgl_glGetLightfv(light, pname, fp);
    if (pname==GL_AMBIENT||pname==GL_DIFFUSE||pname==GL_SPECULAR||pname==GL_POSITION) n = 4;
    else if (pname == GL_SPOT_DIRECTION) n = 3;
    for (i = 0; i < n; i++) params[i] = (GLint)fp[i];
}

void APIENTRY vgl_glGetMaterialfv(GLenum face, GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    const vgl_material_t *m;
    if (!c || !params) return;
    m = &c->st.mat[(face == GL_BACK) ? 1 : 0];
    switch (pname) {
        case GL_AMBIENT:   vgl_memcpy(params, m->ambient, 16u); break;
        case GL_DIFFUSE:   vgl_memcpy(params, m->diffuse, 16u); break;
        case GL_SPECULAR:  vgl_memcpy(params, m->specular, 16u); break;
        case GL_EMISSION:  vgl_memcpy(params, m->emission, 16u); break;
        case GL_SHININESS: params[0] = m->shininess; break;
        default: break;
    }
}
void APIENTRY vgl_glGetMaterialiv(GLenum face, GLenum pname, GLint *params) {
    float fp[4] = {0}; int n = (pname == GL_SHININESS) ? 1 : 4, i;
    if (!params) return;
    vgl_glGetMaterialfv(face, pname, fp);
    for (i = 0; i < n; i++) params[i] = (GLint)fp[i];
}

void APIENTRY vgl_glGetPointerv(GLenum pname, GLvoid **params) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c || !params) return;
    switch (pname) {
        case GL_VERTEX_ARRAY_POINTER:        *params = (void *)c->cst.pos.ptr; break;
        case GL_NORMAL_ARRAY_POINTER:        *params = (void *)c->cst.norm.ptr; break;
        case GL_COLOR_ARRAY_POINTER:         *params = (void *)c->cst.col.ptr; break;
        case GL_TEXTURE_COORD_ARRAY_POINTER: *params = (void *)c->cst.tc[c->cst.client_active_tex].ptr; break;
        case GL_EDGE_FLAG_ARRAY_POINTER:     *params = (void *)c->cst.edge.ptr; break;
        default: *params = NULL; break;
    }
}
