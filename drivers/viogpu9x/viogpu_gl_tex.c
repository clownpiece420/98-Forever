/*
 * viogpu_gl_tex.c - OpenGL 1.5 Texture Objects, Pixel Conversion, TexEnv/TexGen & Pixel Ops
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_gl.h"

/* ---- Texture Object Lookup & Lifecycle ---- */
static void init_tex_defaults(vgl_tex_obj_t *t, GLuint name) {
    vgl_memset(t, 0, sizeof(*t));
    t->used       = 1u;
    t->name       = name;
    t->min_filter = GL_NEAREST_MIPMAP_LINEAR;
    t->mag_filter = GL_LINEAR;
    t->wrap_s     = GL_REPEAT;
    t->wrap_t     = GL_REPEAT;
    t->wrap_r     = GL_REPEAT;
    t->max_aniso  = 1.0f;
    t->min_lod    = -1000.0f;
    t->max_lod    = 1000.0f;
    t->max_level  = 1000u;
    t->internal_fmt = GL_RGBA;
    t->pipe_fmt   = PIPE_FORMAT_R8G8B8A8_UNORM;
}

static vgl_tex_obj_t *find_or_create_tex(vgl_ctx_t *c, GLuint name, int create) {
    uint32_t i, free_slot = VGL_MAX_TEXTURES;
    vgl_share_t *sh = c->share;
    if (!sh || name == 0u) return NULL;
    for (i = 0u; i < VGL_MAX_TEXTURES; i++) {
        if (sh->tex[i].used && sh->tex[i].name == name) return &sh->tex[i];
        if (!sh->tex[i].used && free_slot == VGL_MAX_TEXTURES) free_slot = i;
    }
    if (!create || free_slot >= VGL_MAX_TEXTURES) return NULL;
    init_tex_defaults(&sh->tex[free_slot], name);
    return &sh->tex[free_slot];
}

vgl_tex_obj_t *vgl_get_bound_tex(vgl_ctx_t *c, uint32_t unit, GLenum target) {
    uint32_t name;
    if (!c || !c->share || unit >= VGL_MAX_TEX_UNITS) return NULL;
    if (target == GL_TEXTURE_1D) {
        name = c->st.tu[unit].bound_1d;
        if (name == 0u) {
            if (!c->share->def_1d.used) { init_tex_defaults(&c->share->def_1d, 0u); c->share->def_1d.target_kind = 1u; }
            return &c->share->def_1d;
        }
        return find_or_create_tex(c, name, 1);
    }
    if (target == GL_TEXTURE_CUBE_MAP ||
        (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)) {
        name = c->st.tu[unit].bound_cube;
        if (name == 0u) {
            if (!c->share->def_cube.used) { init_tex_defaults(&c->share->def_cube, 0u); c->share->def_cube.target_kind = 3u; }
            return &c->share->def_cube;
        }
        return find_or_create_tex(c, name, 1);
    }
    name = c->st.tu[unit].bound_2d;
    if (name == 0u) {
        if (!c->share->def_2d.used) { init_tex_defaults(&c->share->def_2d, 0u); c->share->def_2d.target_kind = 2u; }
        return &c->share->def_2d;
    }
    return find_or_create_tex(c, name, 1);
}

/* ---- Pixel Unpack -> RGBA8 Converter ---- */
static uint32_t gl_fmt_components(GLenum fmt) {
    switch (fmt) {
        case GL_ALPHA: case GL_LUMINANCE: case GL_INTENSITY:
        case GL_RED: case GL_GREEN: case GL_BLUE: case GL_COLOR_INDEX:
            return 1u;
        case GL_LUMINANCE_ALPHA:
            return 2u;
        case GL_RGB: case GL_BGR:
            return 3u;
        default:
            return 4u;
    }
}

static uint32_t gl_type_bytes(GLenum type, uint32_t comps) {
    switch (type) {
        case GL_UNSIGNED_BYTE: case GL_BYTE: return comps;
        case GL_UNSIGNED_SHORT: case GL_SHORT: return comps * 2u;
        case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return comps * 4u;
        case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV: return 1u;
        case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV:
        case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_4_4_4_4_REV:
        case GL_UNSIGNED_SHORT_5_5_5_1: case GL_UNSIGNED_SHORT_1_5_5_5_REV: return 2u;
        case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV:
        case GL_UNSIGNED_INT_10_10_10_2: case GL_UNSIGNED_INT_2_10_10_10_REV: return 4u;
        default: return comps;
    }
}

static uint8_t u8_from_comp(const uint8_t *p, GLenum type, uint32_t idx) {
    switch (type) {
        case GL_UNSIGNED_BYTE:  return p[idx];
        case GL_BYTE:           { int v = ((const int8_t *)p)[idx]; return (uint8_t)(v < 0 ? 0 : (v * 255) / 127); }
        case GL_UNSIGNED_SHORT: return (uint8_t)(((const uint16_t *)p)[idx] >> 8);
        case GL_SHORT:          { int v = ((const int16_t *)p)[idx]; return (uint8_t)(v < 0 ? 0 : (v >> 7)); }
        case GL_UNSIGNED_INT:   return (uint8_t)(((const uint32_t *)p)[idx] >> 24);
        case GL_INT:            { int32_t v = ((const int32_t *)p)[idx]; return (uint8_t)(v < 0 ? 0 : (v >> 23)); }
        case GL_FLOAT:          { float f = ((const float *)p)[idx]; return (uint8_t)(vgl_clampf(f, 0.0f, 1.0f) * 255.0f + 0.5f); }
        default:                return p[idx];
    }
}

static void unpack_to_rgba8(const vgl_pixel_store_t *ps, int w, int h,
                            GLenum fmt, GLenum type, const void *src, uint8_t *dst) {
    uint32_t comps = gl_fmt_components(fmt);
    uint32_t pix_b = gl_type_bytes(type, comps);
    uint32_t align = (ps->alignment > 0) ? (uint32_t)ps->alignment : 4u;
    uint32_t rpix  = (ps->row_length > 0) ? (uint32_t)ps->row_length : (uint32_t)w;
    uint32_t sstride = (rpix * pix_b + align - 1u) & ~(align - 1u);
    int y, x;

    /* Fast path: tightly packed RGBA8! */
    if (fmt == GL_RGBA && type == GL_UNSIGNED_BYTE && ps->skip_pixels == 0 && ps->skip_rows == 0 && sstride == (uint32_t)w * 4u) {
        vgl_memcpy(dst, src, (uint32_t)w * (uint32_t)h * 4u);
        return;
    }

    for (y = 0; y < h; y++) {
        const uint8_t *srow = (const uint8_t *)src + (uint32_t)(y + ps->skip_rows) * sstride +
                              (uint32_t)ps->skip_pixels * pix_b;
        uint8_t *drow = dst + (uint32_t)y * (uint32_t)w * 4u;
        for (x = 0; x < w; x++) {
            const uint8_t *sp = srow + (uint32_t)x * pix_b;
            uint8_t r = 0, g = 0, b = 0, a = 255;

            if (type == GL_UNSIGNED_SHORT_5_6_5) {
                uint16_t v = *(const uint16_t *)sp;
                r = (uint8_t)(((v >> 11) & 31u) * 255u / 31u);
                g = (uint8_t)(((v >>  5) & 63u) * 255u / 63u);
                b = (uint8_t)(( v        & 31u) * 255u / 31u);
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_SHORT_5_6_5_REV) {
                uint16_t v = *(const uint16_t *)sp;
                b = (uint8_t)(((v >> 11) & 31u) * 255u / 31u);
                g = (uint8_t)(((v >>  5) & 63u) * 255u / 63u);
                r = (uint8_t)(( v        & 31u) * 255u / 31u);
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
                uint16_t v = *(const uint16_t *)sp;
                r = (uint8_t)(((v >> 12) & 15u) * 17u);
                g = (uint8_t)(((v >>  8) & 15u) * 17u);
                b = (uint8_t)(((v >>  4) & 15u) * 17u);
                a = (uint8_t)(( v        & 15u) * 17u);
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_SHORT_4_4_4_4_REV) {
                uint16_t v = *(const uint16_t *)sp;
                a = (uint8_t)(((v >> 12) & 15u) * 17u);
                b = (uint8_t)(((v >>  8) & 15u) * 17u);
                g = (uint8_t)(((v >>  4) & 15u) * 17u);
                r = (uint8_t)(( v        & 15u) * 17u);
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_SHORT_5_5_5_1) {
                uint16_t v = *(const uint16_t *)sp;
                r = (uint8_t)(((v >> 11) & 31u) * 255u / 31u);
                g = (uint8_t)(((v >>  6) & 31u) * 255u / 31u);
                b = (uint8_t)(((v >>  1) & 31u) * 255u / 31u);
                a = (v & 1u) ? 255u : 0u;
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_SHORT_1_5_5_5_REV) {
                uint16_t v = *(const uint16_t *)sp;
                a = (v & 0x8000u) ? 255u : 0u;
                b = (uint8_t)(((v >> 10) & 31u) * 255u / 31u);
                g = (uint8_t)(((v >>  5) & 31u) * 255u / 31u);
                r = (uint8_t)(( v        & 31u) * 255u / 31u);
                if (fmt == GL_BGR || fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_INT_8_8_8_8) {
                uint32_t v = *(const uint32_t *)sp;
                r = (uint8_t)(v >> 24); g = (uint8_t)(v >> 16); b = (uint8_t)(v >> 8); a = (uint8_t)v;
                if (fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_INT_8_8_8_8_REV) {
                uint32_t v = *(const uint32_t *)sp;
                r = (uint8_t)v; g = (uint8_t)(v >> 8); b = (uint8_t)(v >> 16); a = (uint8_t)(v >> 24);
                if (fmt == GL_BGRA) { uint8_t t = r; r = b; b = t; }
            } else if (type == GL_UNSIGNED_BYTE_3_3_2) {
                uint8_t v = *sp;
                r = (uint8_t)(((v >> 5) & 7u) * 255u / 7u);
                g = (uint8_t)(((v >> 2) & 7u) * 255u / 7u);
                b = (uint8_t)(( v       & 3u) * 255u / 3u);
            } else {
                switch (fmt) {
                    case GL_RGBA:
                        r = u8_from_comp(sp, type, 0); g = u8_from_comp(sp, type, 1);
                        b = u8_from_comp(sp, type, 2); a = u8_from_comp(sp, type, 3);
                        break;
                    case GL_BGRA:
                        b = u8_from_comp(sp, type, 0); g = u8_from_comp(sp, type, 1);
                        r = u8_from_comp(sp, type, 2); a = u8_from_comp(sp, type, 3);
                        break;
                    case GL_ABGR_EXT:
                        a = u8_from_comp(sp, type, 0); b = u8_from_comp(sp, type, 1);
                        g = u8_from_comp(sp, type, 2); r = u8_from_comp(sp, type, 3);
                        break;
                    case GL_RGB:
                        r = u8_from_comp(sp, type, 0); g = u8_from_comp(sp, type, 1);
                        b = u8_from_comp(sp, type, 2);
                        break;
                    case GL_BGR:
                        b = u8_from_comp(sp, type, 0); g = u8_from_comp(sp, type, 1);
                        r = u8_from_comp(sp, type, 2);
                        break;
                    case GL_LUMINANCE:
                    case GL_INTENSITY:
                        r = g = b = u8_from_comp(sp, type, 0);
                        if (fmt == GL_INTENSITY) a = r;
                        break;
                    case GL_LUMINANCE_ALPHA:
                        r = g = b = u8_from_comp(sp, type, 0);
                        a = u8_from_comp(sp, type, 1);
                        break;
                    case GL_ALPHA:
                        r = g = b = 0; a = u8_from_comp(sp, type, 0);
                        break;
                    case GL_RED:
                        r = u8_from_comp(sp, type, 0); break;
                    case GL_GREEN:
                        g = u8_from_comp(sp, type, 0); break;
                    case GL_BLUE:
                        b = u8_from_comp(sp, type, 0); break;
                    default:
                        r = g = b = a = u8_from_comp(sp, type, 0); break;
                }
            }
            drow[x*4 + 0] = r; drow[x*4 + 1] = g; drow[x*4 + 2] = b; drow[x*4 + 3] = a;
        }
    }
}

/* ---- Texture Management Entrypoints ---- */
void APIENTRY vgl_glGenTextures(GLsizei n, GLuint *textures) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    if (!c) return;
    if (n < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (!textures) return;
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) {
        GLuint id = ++c->share->next_tex_id;
        if (id == 0u) id = ++c->share->next_tex_id;
        textures[i] = id;
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glDeleteTextures(GLsizei n, const GLuint *textures) {
    vgl_ctx_t *c = vgl_get_current();
    GLsizei i;
    uint32_t j, u;
    if (!c) return;
    if (n < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    if (!textures) return;
    EnterCriticalSection(&c->share->cs);
    for (i = 0; i < n; i++) {
        GLuint id = textures[i];
        if (id == 0u) continue;
        for (u = 0u; u < VGL_MAX_TEX_UNITS; u++) {
            if (c->st.tu[u].bound_1d   == id) c->st.tu[u].bound_1d   = 0u;
            if (c->st.tu[u].bound_2d   == id) c->st.tu[u].bound_2d   = 0u;
            if (c->st.tu[u].bound_cube == id) c->st.tu[u].bound_cube = 0u;
        }
        for (j = 0u; j < VGL_MAX_TEXTURES; j++) {
            if (c->share->tex[j].used && c->share->tex[j].name == id) {
                vgl_hw_destroy_tex(c, &c->share->tex[j]);
                c->share->tex[j].used = 0u;
                break;
            }
        }
    }
    LeaveCriticalSection(&c->share->cs);
    c->dirty_state = 1u;
}

GLboolean APIENTRY vgl_glIsTexture(GLuint texture) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    if (!c || texture == 0u) return GL_FALSE;
    EnterCriticalSection(&c->share->cs);
    t = find_or_create_tex(c, texture, 0);
    LeaveCriticalSection(&c->share->cs);
    return (t != NULL) ? GL_TRUE : GL_FALSE;
}

GLboolean APIENTRY vgl_glAreTexturesResident(GLsizei n, const GLuint *textures, GLboolean *residences) {
    GLsizei i;
    (void)textures;
    if (residences) for (i = 0; i < n; i++) residences[i] = GL_TRUE;
    return GL_TRUE;
}

void APIENTRY vgl_glPrioritizeTextures(GLsizei n, const GLuint *textures, const GLclampf *priorities) {
    (void)n; (void)textures; (void)priorities;
}

void APIENTRY vgl_glBindTexture(GLenum target, GLuint texture) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    if (!c) return;
    if (c->in_begin) { vgl_set_error(c, GL_INVALID_OPERATION); return; }
    {
        /* Forward declaration hook for display list recording handled via vgl_dl_record_u2 if needed */
        extern void vgl_dl_rec_bind_tex(vgl_ctx_t *c, GLenum target, GLuint tex);
        if (c->rec_list && c->list_nest == 0u) {
            vgl_dl_rec_bind_tex(c, target, texture);
            if (c->rec_mode == GL_COMPILE) return;
        }
    }
    EnterCriticalSection(&c->share->cs);
    if (texture != 0u) {
        t = find_or_create_tex(c, texture, 1);
        if (t && t->target_kind == 0u) {
            if (target == GL_TEXTURE_1D) t->target_kind = 1u;
            else if (target == GL_TEXTURE_CUBE_MAP) t->target_kind = 3u;
            else t->target_kind = 2u;
        }
    }
    LeaveCriticalSection(&c->share->cs);

    if (target == GL_TEXTURE_1D)            c->st.tu[c->st.active_tex].bound_1d   = texture;
    else if (target == GL_TEXTURE_CUBE_MAP) c->st.tu[c->st.active_tex].bound_cube = texture;
    else if (target == GL_TEXTURE_2D)       c->st.tu[c->st.active_tex].bound_2d   = texture;
    else { vgl_set_error(c, GL_INVALID_ENUM); return; }
    c->dirty_state = 1u;
}

static uint32_t target_to_face(GLenum target) {
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
        return (uint32_t)(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X);
    return 0u;
}

static void upload_tex_image_common(vgl_ctx_t *c, GLenum target, GLint level, GLint internalformat,
                                    GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type,
                                    const GLvoid *pixels) {
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    uint8_t *rgba = NULL;
    uint32_t bytes;

    if (!c) return;
    if (target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_CUBE_MAP) {
        return; /* Proxy accepted up to VGL_MAX_TEX_SIZE */
    }
    if (level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS || w < 0 || h < 0 || border < 0 || border > 1) {
        vgl_set_error(c, GL_INVALID_VALUE); return;
    }
    if (w == 0 || h == 0) return;
    if (w > (GLsizei)VGL_MAX_TEX_SIZE || h > (GLsizei)VGL_MAX_TEX_SIZE) {
        vgl_set_error(c, GL_INVALID_VALUE); return;
    }

    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (!t) { LeaveCriticalSection(&c->share->cs); return; }
    if (target == GL_TEXTURE_1D) t->target_kind = 1u;
    else if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) t->target_kind = 3u;
    else t->target_kind = 2u;

    t->compressed   = 0u;
    t->internal_fmt = (GLenum)internalformat;
    if (internalformat == GL_DEPTH_COMPONENT || internalformat == GL_DEPTH_COMPONENT16 ||
        internalformat == GL_DEPTH_COMPONENT24 || internalformat == GL_DEPTH_COMPONENT32 ||
        internalformat == GL_DEPTH_STENCIL || internalformat == GL_DEPTH24_STENCIL8) {
        t->pipe_fmt = PIPE_FORMAT_S8_UINT_Z24_UNORM;
    } else {
        t->pipe_fmt = PIPE_FORMAT_R8G8B8A8_UNORM;
    }
    if (level == 0) { t->width = (uint32_t)w; t->height = (uint32_t)h; }

    bytes = (uint32_t)w * (uint32_t)h * 4u;
    if (pixels && t->pipe_fmt == PIPE_FORMAT_R8G8B8A8_UNORM) {
        rgba = (uint8_t *)vgl_alloc(bytes);
        if (rgba) {
            unpack_to_rgba8(&c->cst.unpack, w, h, format, type, pixels, rgba);
            if (t->level_data[face][level]) vgl_free(t->level_data[face][level]);
            t->level_data[face][level]  = rgba;
            t->level_w[face][level]     = (uint32_t)w;
            t->level_h[face][level]     = (uint32_t)h;
            t->level_bytes[face][level] = bytes;
        }
    } else {
        t->level_w[face][level]     = (uint32_t)w;
        t->level_h[face][level]     = (uint32_t)h;
        t->level_bytes[face][level] = bytes;
    }

    vgl_hw_upload_tex_level(c, t, face, (uint32_t)level, 0u, 0u, (uint32_t)w, (uint32_t)h,
                            rgba, rgba ? bytes : 0u, 0);
    LeaveCriticalSection(&c->share->cs);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glTexImage1D(GLenum target, GLint level, GLint internalformat, GLsizei width,
                               GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    upload_tex_image_common(vgl_get_current(), target, level, internalformat, width, 1, border, format, type, pixels);
}

void APIENTRY vgl_glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width,
                               GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    upload_tex_image_common(vgl_get_current(), target, level, internalformat, width, height, border, format, type, pixels);
}

static void upload_tex_sub_common(vgl_ctx_t *c, GLenum target, GLint level, GLint xoff, GLint yoff,
                                  GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels) {
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    uint8_t *rgba;
    uint32_t bytes;

    if (!c || !pixels || w <= 0 || h <= 0) return;
    if (level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS || xoff < 0 || yoff < 0) {
        vgl_set_error(c, GL_INVALID_VALUE); return;
    }
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (!t || !t->res_id) { LeaveCriticalSection(&c->share->cs); return; }
    {
        uint32_t mw = (t->res_w >> level) ? (t->res_w >> level) : 1u;
        uint32_t mh = (t->res_h >> level) ? (t->res_h >> level) : 1u;
        if ((uint32_t)level > t->res_last_lvl ||
            (uint32_t)xoff + (uint32_t)w > mw || (uint32_t)yoff + (uint32_t)h > mh) {
            LeaveCriticalSection(&c->share->cs);
            vgl_set_error(c, GL_INVALID_VALUE);
            return;
        }
    }

    bytes = (uint32_t)w * (uint32_t)h * 4u;
    rgba = (uint8_t *)vgl_alloc(bytes);
    if (rgba) {
        unpack_to_rgba8(&c->cst.unpack, w, h, format, type, pixels, rgba);
        /* Update CPU shadow too if present */
        if (t->level_data[face][level] && t->level_w[face][level] >= (uint32_t)(xoff + w) &&
            t->level_h[face][level] >= (uint32_t)(yoff + h)) {
            int row;
            for (row = 0; row < h; row++) {
                vgl_memcpy(t->level_data[face][level] + ((uint32_t)(yoff + row) * t->level_w[face][level] + (uint32_t)xoff) * 4u,
                           rgba + (uint32_t)row * (uint32_t)w * 4u, (uint32_t)w * 4u);
            }
        }
        vgl_hw_upload_tex_level(c, t, face, (uint32_t)level, (uint32_t)xoff, (uint32_t)yoff,
                                (uint32_t)w, (uint32_t)h, rgba, bytes, 1);
        vgl_free(rgba);
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glTexSubImage1D(GLenum target, GLint level, GLint xoff, GLsizei w,
                                  GLenum fmt, GLenum type, const GLvoid *pixels) {
    upload_tex_sub_common(vgl_get_current(), target, level, xoff, 0, w, 1, fmt, type, pixels);
}

void APIENTRY vgl_glTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLsizei w,
                                  GLsizei h, GLenum fmt, GLenum type, const GLvoid *pixels) {
    upload_tex_sub_common(vgl_get_current(), target, level, xoff, yoff, w, h, fmt, type, pixels);
}

static uint32_t s3tc_to_pipe(GLenum fmt) {
    switch (fmt) {
        case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:  return PIPE_FORMAT_DXT1_RGB;
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return PIPE_FORMAT_DXT1_RGBA;
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return PIPE_FORMAT_DXT3_RGBA;
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return PIPE_FORMAT_DXT5_RGBA;
        default: return 0u;
    }
}

void APIENTRY vgl_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                                         GLsizei w, GLsizei h, GLint border, GLsizei imageSize, const GLvoid *data) {
    vgl_ctx_t *c = vgl_get_current();
    uint32_t pfmt = s3tc_to_pipe(internalformat);
    uint32_t face = target_to_face(target);
    vgl_tex_obj_t *t;
    (void)border;
    if (!c) return;
    if (!pfmt || level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS || w <= 0 || h <= 0 || imageSize < 0) {
        vgl_set_error(c, GL_INVALID_ENUM); return;
    }
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) {
        t->target_kind  = (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) ? 3u : 2u;
        t->compressed   = 1u;
        t->internal_fmt = internalformat;
        t->pipe_fmt     = pfmt;
        if (level == 0) { t->width = (uint32_t)w; t->height = (uint32_t)h; }
        t->level_w[face][level]     = (uint32_t)w;
        t->level_h[face][level]     = (uint32_t)h;
        t->level_bytes[face][level] = (uint32_t)imageSize;
        vgl_hw_upload_tex_level(c, t, face, (uint32_t)level, 0u, 0u, (uint32_t)w, (uint32_t)h,
                                (const uint8_t *)data, (uint32_t)imageSize, 0);
    }
    LeaveCriticalSection(&c->share->cs);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                                            GLsizei w, GLsizei h, GLenum format, GLsizei imageSize, const GLvoid *data) {
    vgl_ctx_t *c = vgl_get_current();
    uint32_t face = target_to_face(target);
    vgl_tex_obj_t *t;
    (void)format;
    if (!c || !data || w <= 0 || h <= 0 || imageSize <= 0) return;
    if (level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS || xoff < 0 || yoff < 0) {
        vgl_set_error(c, GL_INVALID_VALUE); return;
    }
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t && t->res_id) {
        uint32_t mw = (t->res_w >> level) ? (t->res_w >> level) : 1u;
        uint32_t mh = (t->res_h >> level) ? (t->res_h >> level) : 1u;
        if ((uint32_t)level <= t->res_last_lvl &&
            (uint32_t)xoff + (uint32_t)w <= mw && (uint32_t)yoff + (uint32_t)h <= mh) {
            vgl_hw_upload_tex_level(c, t, face, (uint32_t)level, (uint32_t)xoff, (uint32_t)yoff,
                                    (uint32_t)w, (uint32_t)h, (const uint8_t *)data, (uint32_t)imageSize, 1);
        } else {
            vgl_set_error(c, GL_INVALID_VALUE);
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glCopyTexImage1D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei w, GLint border) {
    vgl_glCopyTexImage2D(target, level, internalformat, x, y, w, 1, border);
}

void APIENTRY vgl_glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei w, GLsizei h, GLint border) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    if (!c || w <= 0 || h <= 0) return;
    upload_tex_image_common(c, target, level, (GLint)internalformat, w, h, border, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) vgl_hw_copy_tex_sub_image(c, t, face, (uint32_t)level, 0, 0, x, y, w, h);
    LeaveCriticalSection(&c->share->cs);
}

void APIENTRY vgl_glCopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y, GLsizei w) {
    vgl_glCopyTexSubImage2D(target, level, xoff, 0, x, y, w, 1);
}

void APIENTRY vgl_glCopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    if (!c || w <= 0 || h <= 0) return;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) vgl_hw_copy_tex_sub_image(c, t, face, (uint32_t)level, xoff, yoff, x, y, w, h);
    LeaveCriticalSection(&c->share->cs);
}

/* ---- TexParameter / TexEnv / TexGen ---- */
void APIENTRY vgl_glTexParameterfv(GLenum target, GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    if (!c || !params) return;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) {
        switch (pname) {
            case GL_TEXTURE_MIN_FILTER: t->min_filter = (GLenum)(GLint)params[0]; break;
            case GL_TEXTURE_MAG_FILTER: t->mag_filter = (GLenum)(GLint)params[0]; break;
            case GL_TEXTURE_WRAP_S:     t->wrap_s     = (GLenum)(GLint)params[0]; break;
            case GL_TEXTURE_WRAP_T:     t->wrap_t     = (GLenum)(GLint)params[0]; break;
            case GL_TEXTURE_WRAP_R:     t->wrap_r     = (GLenum)(GLint)params[0]; break;
            case GL_TEXTURE_BORDER_COLOR: vgl_memcpy(t->border_color, params, 16u); break;
            case GL_TEXTURE_MAX_ANISOTROPY_EXT: t->max_aniso = vgl_clampf(params[0], 1.0f, 16.0f); break;
            case GL_TEXTURE_LOD_BIAS:   t->lod_bias   = params[0]; break;
            case GL_TEXTURE_MIN_LOD:    t->min_lod    = params[0]; break;
            case GL_TEXTURE_MAX_LOD:    t->max_lod    = params[0]; break;
            case GL_TEXTURE_BASE_LEVEL: t->base_level = (params[0] >= 0.0f) ? (uint32_t)params[0] : 0u; break;
            case GL_TEXTURE_MAX_LEVEL:  t->max_level  = (params[0] >= 0.0f) ? (uint32_t)params[0] : 0u; break;
            case GL_GENERATE_MIPMAP:    t->gen_mipmap = (params[0] != 0.0f) ? 1u : 0u; break;
            default: break;
        }
    }
    LeaveCriticalSection(&c->share->cs);
    c->dirty_state = 1u;
}

void APIENTRY vgl_glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    GLfloat v[4] = { param, 0.0f, 0.0f, 0.0f };
    vgl_glTexParameterfv(target, pname, v);
}

void APIENTRY vgl_glTexParameteriv(GLenum target, GLenum pname, const GLint *params) {
    float fp[4];
    if (!params) return;
    if (pname == GL_TEXTURE_BORDER_COLOR) {
        fp[0] = (float)params[0] / 2147483647.0f; fp[1] = (float)params[1] / 2147483647.0f;
        fp[2] = (float)params[2] / 2147483647.0f; fp[3] = (float)params[3] / 2147483647.0f;
        vgl_glTexParameterfv(target, pname, fp);
    } else {
        fp[0] = (float)params[0];
        vgl_glTexParameterfv(target, pname, fp);
    }
}

void APIENTRY vgl_glTexParameteri(GLenum target, GLenum pname, GLint param) {
    GLint v[4] = { param, 0, 0, 0 };
    vgl_glTexParameteriv(target, pname, v);
}

void APIENTRY vgl_glTexEnvfv(GLenum target, GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_unit_t *tu;
    if (!c || !params) return;
    {
        extern void vgl_dl_rec_texenv(vgl_ctx_t *c, GLenum target, GLenum pname, const GLfloat *params);
        if (c->rec_list && c->list_nest == 0u) {
            vgl_dl_rec_texenv(c, target, pname, params);
            if (c->rec_mode == GL_COMPILE) return;
        }
    }
    tu = &c->st.tu[c->st.active_tex];
    if (target == GL_TEXTURE_FILTER_CONTROL && pname == GL_TEXTURE_LOD_BIAS) {
        tu->lod_bias = params[0]; c->dirty_state = 1u; return;
    }
    if (target == GL_POINT_SPRITE && pname == GL_COORD_REPLACE) {
        c->st.point_sprite_replace = (params[0] != 0.0f) ? 1u : 0u; c->dirty_state = 1u; return;
    }
    if (target != GL_TEXTURE_ENV) return;
    switch (pname) {
        case GL_TEXTURE_ENV_MODE:  tu->env_mode     = (GLenum)(GLint)params[0]; break;
        case GL_TEXTURE_ENV_COLOR: vgl_memcpy(tu->env_color, params, 16u); break;
        case GL_COMBINE_RGB:       tu->comb_rgb     = (GLenum)(GLint)params[0]; break;
        case GL_COMBINE_ALPHA:     tu->comb_alpha   = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE0_RGB:       tu->src_rgb[0]   = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE1_RGB:       tu->src_rgb[1]   = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE2_RGB:       tu->src_rgb[2]   = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE0_ALPHA:     tu->src_alpha[0] = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE1_ALPHA:     tu->src_alpha[1] = (GLenum)(GLint)params[0]; break;
        case GL_SOURCE2_ALPHA:     tu->src_alpha[2] = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND0_RGB:      tu->op_rgb[0]    = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND1_RGB:      tu->op_rgb[1]    = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND2_RGB:      tu->op_rgb[2]    = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND0_ALPHA:    tu->op_alpha[0]  = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND1_ALPHA:    tu->op_alpha[1]  = (GLenum)(GLint)params[0]; break;
        case GL_OPERAND2_ALPHA:    tu->op_alpha[2]  = (GLenum)(GLint)params[0]; break;
        case GL_RGB_SCALE:         tu->rgb_scale    = params[0]; break;
        case GL_ALPHA_SCALE:       tu->alpha_scale  = params[0]; break;
        default: break;
    }
    c->dirty_state = 1u;
}

void APIENTRY vgl_glTexEnvf(GLenum target, GLenum pname, GLfloat param) {
    GLfloat v[4] = { param, 0.0f, 0.0f, 0.0f };
    vgl_glTexEnvfv(target, pname, v);
}
void APIENTRY vgl_glTexEnviv(GLenum target, GLenum pname, const GLint *params) {
    float fp[4];
    if (!params) return;
    if (pname == GL_TEXTURE_ENV_COLOR) {
        fp[0] = (float)params[0] / 2147483647.0f; fp[1] = (float)params[1] / 2147483647.0f;
        fp[2] = (float)params[2] / 2147483647.0f; fp[3] = (float)params[3] / 2147483647.0f;
        vgl_glTexEnvfv(target, pname, fp);
    } else {
        fp[0] = (float)params[0];
        vgl_glTexEnvfv(target, pname, fp);
    }
}
void APIENTRY vgl_glTexEnvi(GLenum target, GLenum pname, GLint param) {
    GLint v[4] = { param, 0, 0, 0 };
    vgl_glTexEnviv(target, pname, v);
}

void APIENTRY vgl_glTexGenfv(GLenum coord, GLenum pname, const GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    uint32_t ci;
    vgl_tex_unit_t *tu;
    if (!c || !params) return;
    if (coord < GL_S || coord > GL_Q) { vgl_set_error(c, GL_INVALID_ENUM); return; }
    ci = coord - GL_S;
    tu = &c->st.tu[c->st.active_tex];
    if (pname == GL_TEXTURE_GEN_MODE) {
        tu->gen_mode[ci] = (GLenum)(GLint)params[0];
    } else if (pname == GL_OBJECT_PLANE) {
        vgl_memcpy(tu->gen_obj[ci], params, 16u);
    } else if (pname == GL_EYE_PLANE) {
        /* Per GL spec: eye plane is multiplied by inverse(MV) transpose at call time! */
        float inv[16];
        if (vgl_mat_invert(inv, c->st.mv_stack[c->st.mv_top])) {
            int k;
            for (k = 0; k < 4; k++) {
                tu->gen_eye[ci][k] = params[0] * inv[k*4+0] + params[1] * inv[k*4+1] +
                                     params[2] * inv[k*4+2] + params[3] * inv[k*4+3];
            }
        } else {
            vgl_memcpy(tu->gen_eye[ci], params, 16u);
        }
    }
    c->dirty_state = 1u;
}
void APIENTRY vgl_glTexGenf(GLenum coord, GLenum pname, GLfloat param) {
    GLfloat v[4] = { param, 0.0f, 0.0f, 0.0f };
    vgl_glTexGenfv(coord, pname, v);
}
void APIENTRY vgl_glTexGendv(GLenum coord, GLenum pname, const GLdouble *params) {
    float fp[4];
    if (!params) return;
    if (pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE) {
        fp[0]=(float)params[0]; fp[1]=(float)params[1]; fp[2]=(float)params[2]; fp[3]=(float)params[3];
    } else { fp[0] = (float)params[0]; }
    vgl_glTexGenfv(coord, pname, fp);
}
void APIENTRY vgl_glTexGend(GLenum coord, GLenum pname, GLdouble param) {
    GLdouble v[4] = { param, 0.0, 0.0, 0.0 };
    vgl_glTexGendv(coord, pname, v);
}
void APIENTRY vgl_glTexGeniv(GLenum coord, GLenum pname, const GLint *params) {
    float fp[4];
    if (!params) return;
    if (pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE) {
        fp[0]=(float)params[0]; fp[1]=(float)params[1]; fp[2]=(float)params[2]; fp[3]=(float)params[3];
    } else { fp[0] = (float)params[0]; }
    vgl_glTexGenfv(coord, pname, fp);
}
void APIENTRY vgl_glTexGeni(GLenum coord, GLenum pname, GLint param) {
    GLint v[4] = { param, 0, 0, 0 };
    vgl_glTexGeniv(coord, pname, v);
}

/* ---- Texture Queries ---- */
void APIENTRY vgl_glGetTexEnvfv(GLenum target, GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    const vgl_tex_unit_t *tu;
    (void)target;
    if (!c || !params) return;
    tu = &c->st.tu[c->st.active_tex];
    switch (pname) {
        case GL_TEXTURE_ENV_MODE:  params[0] = (float)tu->env_mode; break;
        case GL_TEXTURE_ENV_COLOR: vgl_memcpy(params, tu->env_color, 16u); break;
        case GL_COMBINE_RGB:       params[0] = (float)tu->comb_rgb; break;
        case GL_COMBINE_ALPHA:     params[0] = (float)tu->comb_alpha; break;
        case GL_RGB_SCALE:         params[0] = tu->rgb_scale; break;
        case GL_ALPHA_SCALE:       params[0] = tu->alpha_scale; break;
        default: params[0] = 0.0f; break;
    }
}
void APIENTRY vgl_glGetTexEnviv(GLenum target, GLenum pname, GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    vgl_glGetTexEnvfv(target, pname, fp);
    if (pname == GL_TEXTURE_ENV_COLOR) {
        int i; for (i = 0; i < 4; i++) params[i] = (GLint)(fp[i] * 2147483647.0f);
    } else { params[0] = (GLint)fp[0]; }
}
void APIENTRY vgl_glGetTexGenfv(GLenum coord, GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    const vgl_tex_unit_t *tu;
    if (!c || !params || coord < GL_S || coord > GL_Q) return;
    tu = &c->st.tu[c->st.active_tex];
    if (pname == GL_TEXTURE_GEN_MODE) params[0] = (float)tu->gen_mode[coord - GL_S];
    else if (pname == GL_OBJECT_PLANE) vgl_memcpy(params, tu->gen_obj[coord - GL_S], 16u);
    else if (pname == GL_EYE_PLANE)    vgl_memcpy(params, tu->gen_eye[coord - GL_S], 16u);
}
void APIENTRY vgl_glGetTexGendv(GLenum coord, GLenum pname, GLdouble *params) {
    float fp[4] = {0};
    if (!params) return;
    vgl_glGetTexGenfv(coord, pname, fp);
    if (pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE) {
        int i; for (i = 0; i < 4; i++) params[i] = fp[i];
    } else params[0] = fp[0];
}
void APIENTRY vgl_glGetTexGeniv(GLenum coord, GLenum pname, GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    vgl_glGetTexGenfv(coord, pname, fp);
    if (pname == GL_OBJECT_PLANE || pname == GL_EYE_PLANE) {
        int i; for (i = 0; i < 4; i++) params[i] = (GLint)fp[i];
    } else params[0] = (GLint)fp[0];
}
void APIENTRY vgl_glGetTexParameterfv(GLenum target, GLenum pname, GLfloat *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    if (!c || !params) return;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) {
        switch (pname) {
            case GL_TEXTURE_MIN_FILTER: params[0] = (float)t->min_filter; break;
            case GL_TEXTURE_MAG_FILTER: params[0] = (float)t->mag_filter; break;
            case GL_TEXTURE_WRAP_S:     params[0] = (float)t->wrap_s; break;
            case GL_TEXTURE_WRAP_T:     params[0] = (float)t->wrap_t; break;
            case GL_TEXTURE_WRAP_R:     params[0] = (float)t->wrap_r; break;
            case GL_TEXTURE_BORDER_COLOR: vgl_memcpy(params, t->border_color, 16u); break;
            case GL_TEXTURE_MAX_ANISOTROPY_EXT: params[0] = t->max_aniso; break;
            case GL_GENERATE_MIPMAP:    params[0] = (float)t->gen_mipmap; break;
            default: params[0] = 0.0f; break;
        }
    }
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glGetTexParameteriv(GLenum target, GLenum pname, GLint *params) {
    float fp[4] = {0};
    if (!params) return;
    vgl_glGetTexParameterfv(target, pname, fp);
    if (pname == GL_TEXTURE_BORDER_COLOR) {
        int i; for (i = 0; i < 4; i++) params[i] = (GLint)(fp[i] * 2147483647.0f);
    } else params[0] = (GLint)fp[0];
}
void APIENTRY vgl_glGetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *params) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    if (!c || !params || level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS) return;
    *params = 0;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t) {
        switch (pname) {
            case GL_TEXTURE_WIDTH:           *params = (GLint)t->level_w[face][level]; break;
            case GL_TEXTURE_HEIGHT:          *params = (GLint)t->level_h[face][level]; break;
            case GL_TEXTURE_INTERNAL_FORMAT: *params = (GLint)t->internal_fmt; break;
            case GL_TEXTURE_COMPRESSED:      *params = t->compressed ? 1 : 0; break;
            case GL_TEXTURE_COMPRESSED_IMAGE_SIZE: *params = (GLint)t->level_bytes[face][level]; break;
            case GL_TEXTURE_RED_SIZE:
            case GL_TEXTURE_GREEN_SIZE:
            case GL_TEXTURE_BLUE_SIZE:
            case GL_TEXTURE_ALPHA_SIZE:      *params = 8; break;
            default: break;
        }
    }
    LeaveCriticalSection(&c->share->cs);
}
void APIENTRY vgl_glGetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *params) {
    GLint iv = 0;
    if (!params) return;
    vgl_glGetTexLevelParameteriv(target, level, pname, &iv);
    *params = (GLfloat)iv;
}
void APIENTRY vgl_glGetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels) {
    vgl_ctx_t *c = vgl_get_current();
    vgl_tex_obj_t *t;
    uint32_t face = target_to_face(target);
    if (!c || !pixels || level < 0 || level >= (GLint)VGL_MAX_MIP_LEVELS) return;
    EnterCriticalSection(&c->share->cs);
    t = vgl_get_bound_tex(c, c->st.active_tex, target);
    if (t && t->level_data[face][level]) {
        uint32_t w = t->level_w[face][level], h = t->level_h[face][level], y, x;
        const uint8_t *src = t->level_data[face][level];
        uint32_t dbpp = (format == GL_RGB || format == GL_BGR) ? 3u : (format == GL_ALPHA || format == GL_LUMINANCE) ? 1u : 4u;
        uint32_t align = (c->cst.pack.alignment > 0) ? (uint32_t)c->cst.pack.alignment : 4u;
        uint32_t stride = (w * dbpp * (type == GL_FLOAT ? 4u : 1u) + align - 1u) & ~(align - 1u);
        for (y = 0u; y < h; y++) {
            uint8_t *drow = (uint8_t *)pixels + y * stride;
            for (x = 0u; x < w; x++) {
                const uint8_t *sp = src + (y * w + x) * 4u;
                if (type == GL_FLOAT) {
                    float *fp = (float *)(drow + x * dbpp * 4u);
                    if (format == GL_RGBA)      { fp[0]=sp[0]/255.f; fp[1]=sp[1]/255.f; fp[2]=sp[2]/255.f; fp[3]=sp[3]/255.f; }
                    else if (format == GL_BGRA) { fp[0]=sp[2]/255.f; fp[1]=sp[1]/255.f; fp[2]=sp[0]/255.f; fp[3]=sp[3]/255.f; }
                    else if (format == GL_RGB)  { fp[0]=sp[0]/255.f; fp[1]=sp[1]/255.f; fp[2]=sp[2]/255.f; }
                    else                        { fp[0]=sp[0]/255.f; }
                } else {
                    uint8_t *dp = drow + x * dbpp;
                    if (format == GL_RGBA)      { dp[0]=sp[0]; dp[1]=sp[1]; dp[2]=sp[2]; dp[3]=sp[3]; }
                    else if (format == GL_BGRA) { dp[0]=sp[2]; dp[1]=sp[1]; dp[2]=sp[0]; dp[3]=sp[3]; }
                    else if (format == GL_RGB)  { dp[0]=sp[0]; dp[1]=sp[1]; dp[2]=sp[2]; }
                    else if (format == GL_BGR)  { dp[0]=sp[2]; dp[1]=sp[1]; dp[2]=sp[0]; }
                    else if (format == GL_ALPHA){ dp[0]=sp[3]; }
                    else                        { dp[0]=sp[0]; }
                }
            }
        }
    }
    LeaveCriticalSection(&c->share->cs);
}

/* ---- Pixel Store / ReadPixels / DrawPixels / CopyPixels / Bitmap ---- */
void APIENTRY vgl_glPixelStorei(GLenum pname, GLint param) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    switch (pname) {
        case GL_UNPACK_ALIGNMENT:   if (param==1||param==2||param==4||param==8) c->cst.unpack.alignment = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_UNPACK_ROW_LENGTH:  if (param >= 0) c->cst.unpack.row_length = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_UNPACK_SKIP_PIXELS: if (param >= 0) c->cst.unpack.skip_pixels = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_UNPACK_SKIP_ROWS:   if (param >= 0) c->cst.unpack.skip_rows = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_UNPACK_SWAP_BYTES:  c->cst.unpack.swap_bytes = param ? 1u : 0u; break;
        case GL_UNPACK_LSB_FIRST:   c->cst.unpack.lsb_first  = param ? 1u : 0u; break;
        case GL_PACK_ALIGNMENT:     if (param==1||param==2||param==4||param==8) c->cst.pack.alignment = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_PACK_ROW_LENGTH:    if (param >= 0) c->cst.pack.row_length = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_PACK_SKIP_PIXELS:   if (param >= 0) c->cst.pack.skip_pixels = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_PACK_SKIP_ROWS:     if (param >= 0) c->cst.pack.skip_rows = param; else vgl_set_error(c, GL_INVALID_VALUE); break;
        case GL_PACK_SWAP_BYTES:    c->cst.pack.swap_bytes = param ? 1u : 0u; break;
        case GL_PACK_LSB_FIRST:     c->cst.pack.lsb_first  = param ? 1u : 0u; break;
        default: break;
    }
}
void APIENTRY vgl_glPixelStoref(GLenum pname, GLfloat param) { vgl_glPixelStorei(pname, (GLint)(param + (param >= 0.0f ? 0.5f : -0.5f))); }
void APIENTRY vgl_glPixelZoom(GLfloat xfactor, GLfloat yfactor) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    c->st.pixel_zoom_x = xfactor; c->st.pixel_zoom_y = yfactor;
}
void APIENTRY vgl_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, GLvoid *pixels) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    vgl_hw_read_pixels(c, x, y, w, h, fmt, type, pixels);
}
void APIENTRY vgl_glDrawPixels(GLsizei w, GLsizei h, GLenum fmt, GLenum type, const GLvoid *pixels) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    vgl_hw_draw_pixels(c, w, h, fmt, type, pixels);
}
void APIENTRY vgl_glCopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    vgl_hw_copy_pixels(c, x, y, w, h, type);
}
void APIENTRY vgl_glBitmap(GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) return;
    if (w < 0 || h < 0) { vgl_set_error(c, GL_INVALID_VALUE); return; }
    {
        extern void vgl_dl_rec_bitmap(vgl_ctx_t *c, GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig,
                                      GLfloat xmove, GLfloat ymove, const GLubyte *bitmap);
        if (c->rec_list && c->list_nest == 0u) {
            vgl_dl_rec_bitmap(c, w, h, xorig, yorig, xmove, ymove, bitmap);
            if (c->rec_mode == GL_COMPILE) return;
        }
    }
    if (!c->st.rpos_valid) return;
    if (bitmap && w > 0 && h > 0) {
        /* Expand 1-bpp bitmap into RGBA with alpha=255 on set bits, alpha=0 on clear bits */
        uint32_t align = (c->cst.unpack.alignment > 0) ? (uint32_t)c->cst.unpack.alignment : 4u;
        uint32_t row_b = (((uint32_t)(w + 7) >> 3) + align - 1u) & ~(align - 1u);
        uint8_t *rgba = (uint8_t *)vgl_alloc((uint32_t)w * (uint32_t)h * 4u);
        if (rgba) {
            uint8_t cr = (uint8_t)(vgl_clampf(c->st.rpos_col[0], 0, 1) * 255.f);
            uint8_t cg = (uint8_t)(vgl_clampf(c->st.rpos_col[1], 0, 1) * 255.f);
            uint8_t cb = (uint8_t)(vgl_clampf(c->st.rpos_col[2], 0, 1) * 255.f);
            int y, x;
            for (y = 0; y < h; y++) {
                for (x = 0; x < w; x++) {
                    if (bitmap[(uint32_t)y * row_b + (uint32_t)(x >> 3)] & (0x80u >> (x & 7))) {
                        uint8_t *p = rgba + ((uint32_t)y * (uint32_t)w + (uint32_t)x) * 4u;
                        p[0] = cr; p[1] = cg; p[2] = cb; p[3] = 255u;
                    }
                }
            }
            vgl_hw_draw_bitmap(c, w, h, xorig, yorig, rgba);
            vgl_free(rgba);
        }
    }
    c->st.rpos[0] += xmove;
    c->st.rpos[1] += ymove;
}
