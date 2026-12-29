/*
 * viogpu_gl_icd.c - Windows 98 SE OPENGL32.DLL Installable Client Driver (ICD) Shell
 *
 * Implements:
 *   - All 18 Win98 SE Drv* ICD exports (undecorated __stdcall)
 *   - Verified 336-entry GLCLTPROCTABLE dispatch table (zero NULL slots)
 *   - Hardware-accelerated PIXELFORMATDESCRIPTOR table (never sets PFD_GENERIC_*)
 *   - Thread-local current context via OPENGL32 DrvSetCallbackProcs + TlsAlloc fallback
 *   - WGL ARB/EXT extensions (wglSwapIntervalEXT, wglGetExtensionsStringARB/EXT,
 *     wglChoosePixelFormatARB, wglGetPixelFormatAttrib*ARB, wglCreateContextAttribsARB)
 *   - DrvGetProcAddress table for OpenGL 1.2 - 1.5 + ARB/EXT functions
 *
 * SPDX-License-Identifier: MIT
 */
#include "viogpu_gl.h"

#define VGL_MAX_CONTEXTS 64u
#define VGL_MAX_WND_PFDS 256u

typedef struct vgl_pfd_desc {
    uint8_t color_bits;
    uint8_t r_bits, r_shift;
    uint8_t g_bits, g_shift;
    uint8_t b_bits, b_shift;
    uint8_t a_bits, a_shift;
    uint8_t depth_bits;
    uint8_t stencil_bits;
    uint8_t dbl_buf;
    uint8_t swap_copy;
} vgl_pfd_desc_t;

/* 12 clean hardware ICD pixel formats (1-based indices 1..12).
 * NEVER set PFD_GENERIC_FORMAT (0x40) or PFD_GENERIC_ACCELERATED (0x1000)! */
static const vgl_pfd_desc_t g_pfds[] = {
    /* 1: 32-bit RGBA, DB, Z24S8 (primary default for Quake3/HL/Gears/Wine) */
    { 32, 8,16, 8,8, 8,0, 8,24, 24, 8, 1, 0 },
    /* 2: 32-bit RGBA, DB, Z24S8, SWAP_COPY */
    { 32, 8,16, 8,8, 8,0, 8,24, 24, 8, 1, 1 },
    /* 3: 32-bit RGBA, DB, Z24S0 */
    { 32, 8,16, 8,8, 8,0, 8,24, 24, 0, 1, 0 },
    /* 4: 32-bit RGBA, DB, Z16S0 */
    { 32, 8,16, 8,8, 8,0, 8,24, 16, 0, 1, 0 },
    /* 5: 32-bit RGBA, DB, Z0S0 */
    { 32, 8,16, 8,8, 8,0, 8,24,  0, 0, 1, 0 },
    /* 6: 32-bit RGB (no alpha), DB, Z24S8 */
    { 24, 8,16, 8,8, 8,0, 0, 0, 24, 8, 1, 0 },
    /* 7: 32-bit RGB (no alpha), DB, Z24S0 */
    { 24, 8,16, 8,8, 8,0, 0, 0, 24, 0, 1, 0 },
    /* 8: 32-bit RGB (no alpha), DB, Z16S0 */
    { 24, 8,16, 8,8, 8,0, 0, 0, 16, 0, 1, 0 },
    /* 9: 32-bit RGBA, Single-buffered, Z24S8 */
    { 32, 8,16, 8,8, 8,0, 8,24, 24, 8, 0, 0 },
    /* 10: 32-bit RGBA, Single-buffered, Z0S0 */
    { 32, 8,16, 8,8, 8,0, 8,24,  0, 0, 0, 0 },
    /* 11: 16-bit RGB565 compat, DB, Z16S0 */
    { 16, 5,11, 6,5, 5,0, 0, 0, 16, 0, 1, 0 },
    /* 12: 16-bit RGB565 compat, DB, Z24S8 */
    { 16, 5,11, 6,5, 5,0, 0, 0, 24, 8, 1, 0 },
};
#define VGL_NUM_PFDS ((int)(sizeof(g_pfds) / sizeof(g_pfds[0])))

typedef struct vgl_wnd_pfd {
    HWND hwnd;
    HDC  hdc;
    int  pfd;
} vgl_wnd_pfd_t;

static CRITICAL_SECTION    g_icd_cs;
static int                 g_icd_cs_init = 0;
static DWORD               g_tls_idx = TLS_OUT_OF_INDEXES;
static PFN_SETCURRENTVALUE g_pfn_set_cur = NULL;
static PFN_GETCURRENTVALUE g_pfn_get_cur = NULL;
static PFN_GETDHGLRC       g_pfn_get_dhglrc = NULL;
static vgl_ctx_t          *g_ctxs[VGL_MAX_CONTEXTS];
static vgl_wnd_pfd_t       g_wnd_pfds[VGL_MAX_WND_PFDS];
static GLCLTPROCTABLE      g_dispatch_table;
static int                 g_dispatch_init = 0;

/* ---- No-op Stubs for Rarely Used GL 1.0 Legacy Slots (exact __stdcall stacks!) ---- */
static void APIENTRY stub_indexd(GLdouble c) { (void)c; }
static void APIENTRY stub_indexdv(const GLdouble *c) { (void)c; }
static void APIENTRY stub_indexf(GLfloat c) { (void)c; }
static void APIENTRY stub_indexfv(const GLfloat *c) { (void)c; }
static void APIENTRY stub_indexi(GLint c) { (void)c; }
static void APIENTRY stub_indexiv(const GLint *c) { (void)c; }
static void APIENTRY stub_indexs(GLshort c) { (void)c; }
static void APIENTRY stub_indexsv(const GLshort *c) { (void)c; }
static void APIENTRY stub_indexub(GLubyte c) { (void)c; }
static void APIENTRY stub_indexubv(const GLubyte *c) { (void)c; }
static void APIENTRY stub_clear_accum(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { (void)r;(void)g;(void)b;(void)a; }
static void APIENTRY stub_clear_index(GLfloat c) { (void)c; }
static void APIENTRY stub_index_mask(GLuint m) { (void)m; }
static void APIENTRY stub_accum(GLenum op, GLfloat val) { (void)op;(void)val; }
static void APIENTRY stub_feedback_buf(GLsizei sz, GLenum type, GLfloat *buf) { (void)sz;(void)type;(void)buf; }
static void APIENTRY stub_select_buf(GLsizei sz, GLuint *buf) { (void)sz;(void)buf; }
static GLint APIENTRY stub_render_mode(GLenum mode) { (void)mode; return 0; }
static void APIENTRY stub_init_names(void) {}
static void APIENTRY stub_load_name(GLuint n) { (void)n; }
static void APIENTRY stub_pass_through(GLfloat t) { (void)t; }
static void APIENTRY stub_pop_name(void) {}
static void APIENTRY stub_push_name(GLuint n) { (void)n; }
static void APIENTRY stub_map1d(GLenum t, GLdouble u1, GLdouble u2, GLint s, GLint o, const GLdouble *p) { (void)t;(void)u1;(void)u2;(void)s;(void)o;(void)p; }
static void APIENTRY stub_map1f(GLenum t, GLfloat u1, GLfloat u2, GLint s, GLint o, const GLfloat *p) { (void)t;(void)u1;(void)u2;(void)s;(void)o;(void)p; }
static void APIENTRY stub_map2d(GLenum t, GLdouble u1, GLdouble u2, GLint us, GLint uo, GLdouble v1, GLdouble v2, GLint vs, GLint vo, const GLdouble *p) { (void)t;(void)u1;(void)u2;(void)us;(void)uo;(void)v1;(void)v2;(void)vs;(void)vo;(void)p; }
static void APIENTRY stub_map2f(GLenum t, GLfloat u1, GLfloat u2, GLint us, GLint uo, GLfloat v1, GLfloat v2, GLint vs, GLint vo, const GLfloat *p) { (void)t;(void)u1;(void)u2;(void)us;(void)uo;(void)v1;(void)v2;(void)vs;(void)vo;(void)p; }
static void APIENTRY stub_mapgrid1d(GLint n, GLdouble u1, GLdouble u2) { (void)n;(void)u1;(void)u2; }
static void APIENTRY stub_mapgrid1f(GLint n, GLfloat u1, GLfloat u2) { (void)n;(void)u1;(void)u2; }
static void APIENTRY stub_mapgrid2d(GLint un, GLdouble u1, GLdouble u2, GLint vn, GLdouble v1, GLdouble v2) { (void)un;(void)u1;(void)u2;(void)vn;(void)v1;(void)v2; }
static void APIENTRY stub_mapgrid2f(GLint un, GLfloat u1, GLfloat u2, GLint vn, GLfloat v1, GLfloat v2) { (void)un;(void)u1;(void)u2;(void)vn;(void)v1;(void)v2; }
static void APIENTRY stub_eval_c1d(GLdouble u) { (void)u; }
static void APIENTRY stub_eval_c1dv(const GLdouble *u) { (void)u; }
static void APIENTRY stub_eval_c1f(GLfloat u) { (void)u; }
static void APIENTRY stub_eval_c1fv(const GLfloat *u) { (void)u; }
static void APIENTRY stub_eval_c2d(GLdouble u, GLdouble v) { (void)u;(void)v; }
static void APIENTRY stub_eval_c2dv(const GLdouble *u) { (void)u; }
static void APIENTRY stub_eval_c2f(GLfloat u, GLfloat v) { (void)u;(void)v; }
static void APIENTRY stub_eval_c2fv(const GLfloat *u) { (void)u; }
static void APIENTRY stub_eval_m1(GLenum m, GLint i1, GLint i2) { (void)m;(void)i1;(void)i2; }
static void APIENTRY stub_eval_p1(GLint i) { (void)i; }
static void APIENTRY stub_eval_m2(GLenum m, GLint i1, GLint i2, GLint j1, GLint j2) { (void)m;(void)i1;(void)i2;(void)j1;(void)j2; }
static void APIENTRY stub_eval_p2(GLint i, GLint j) { (void)i;(void)j; }
static void APIENTRY stub_pixel_xferf(GLenum p, GLfloat v) { (void)p;(void)v; }
static void APIENTRY stub_pixel_xferi(GLenum p, GLint v) { (void)p;(void)v; }
static void APIENTRY stub_pixel_mapfv(GLenum m, GLsizei sz, const GLfloat *v) { (void)m;(void)sz;(void)v; }
static void APIENTRY stub_pixel_mapuiv(GLenum m, GLsizei sz, const GLuint *v) { (void)m;(void)sz;(void)v; }
static void APIENTRY stub_pixel_mapusv(GLenum m, GLsizei sz, const GLushort *v) { (void)m;(void)sz;(void)v; }
static void APIENTRY stub_get_mapdv(GLenum t, GLenum q, GLdouble *v) { (void)t;(void)q; if (v) *v = 0.0; }
static void APIENTRY stub_get_mapfv(GLenum t, GLenum q, GLfloat *v) { (void)t;(void)q; if (v) *v = 0.0f; }
static void APIENTRY stub_get_mapiv(GLenum t, GLenum q, GLint *v) { (void)t;(void)q; if (v) *v = 0; }
static void APIENTRY stub_get_pmapfv(GLenum m, GLfloat *v) { (void)m; if (v) *v = 0.0f; }
static void APIENTRY stub_get_pmapuiv(GLenum m, GLuint *v) { (void)m; if (v) *v = 0u; }
static void APIENTRY stub_get_pmapusv(GLenum m, GLushort *v) { (void)m; if (v) *v = 0u; }
static void APIENTRY stub_get_polystip(GLubyte *m) { if (m) vgl_memset(m, 0xFFu, 128u); }

void vgl_fill_dispatch_table(PGLCLTPROCTABLE tbl) {
    GLDISPATCHTABLE *d = &tbl->glDispatchTable;
    vgl_memset(tbl, 0, sizeof(*tbl));
    tbl->cEntries = OPENGL_VERSION_110_ENTRIES;

    d->glNewList               = vgl_glNewList;
    d->glEndList               = vgl_glEndList;
    d->glCallList              = vgl_glCallList;
    d->glCallLists             = vgl_glCallLists;
    d->glDeleteLists           = vgl_glDeleteLists;
    d->glGenLists              = vgl_glGenLists;
    d->glListBase              = vgl_glListBase;
    d->glBegin                 = vgl_glBegin;
    d->glBitmap                = vgl_glBitmap;
    d->glColor3b               = vgl_glColor3b;
    d->glColor3bv              = vgl_glColor3bv;
    d->glColor3d               = vgl_glColor3d;
    d->glColor3dv              = vgl_glColor3dv;
    d->glColor3f               = vgl_glColor3f;
    d->glColor3fv              = vgl_glColor3fv;
    d->glColor3i               = vgl_glColor3i;
    d->glColor3iv              = vgl_glColor3iv;
    d->glColor3s               = vgl_glColor3s;
    d->glColor3sv              = vgl_glColor3sv;
    d->glColor3ub              = vgl_glColor3ub;
    d->glColor3ubv             = vgl_glColor3ubv;
    d->glColor3ui              = vgl_glColor3ui;
    d->glColor3uiv             = vgl_glColor3uiv;
    d->glColor3us              = vgl_glColor3us;
    d->glColor3usv             = vgl_glColor3usv;
    d->glColor4b               = vgl_glColor4b;
    d->glColor4bv              = vgl_glColor4bv;
    d->glColor4d               = vgl_glColor4d;
    d->glColor4dv              = vgl_glColor4dv;
    d->glColor4f               = vgl_glColor4f;
    d->glColor4fv              = vgl_glColor4fv;
    d->glColor4i               = vgl_glColor4i;
    d->glColor4iv              = vgl_glColor4iv;
    d->glColor4s               = vgl_glColor4s;
    d->glColor4sv              = vgl_glColor4sv;
    d->glColor4ub              = vgl_glColor4ub;
    d->glColor4ubv             = vgl_glColor4ubv;
    d->glColor4ui              = vgl_glColor4ui;
    d->glColor4uiv             = vgl_glColor4uiv;
    d->glColor4us              = vgl_glColor4us;
    d->glColor4usv             = vgl_glColor4usv;
    d->glEdgeFlag              = vgl_glEdgeFlag;
    d->glEdgeFlagv             = vgl_glEdgeFlagv;
    d->glEnd                   = vgl_glEnd;
    d->glIndexd                = stub_indexd;
    d->glIndexdv               = stub_indexdv;
    d->glIndexf                = stub_indexf;
    d->glIndexfv               = stub_indexfv;
    d->glIndexi                = stub_indexi;
    d->glIndexiv               = stub_indexiv;
    d->glIndexs                = stub_indexs;
    d->glIndexsv               = stub_indexsv;
    d->glNormal3b              = vgl_glNormal3b;
    d->glNormal3bv             = vgl_glNormal3bv;
    d->glNormal3d              = vgl_glNormal3d;
    d->glNormal3dv             = vgl_glNormal3dv;
    d->glNormal3f              = vgl_glNormal3f;
    d->glNormal3fv             = vgl_glNormal3fv;
    d->glNormal3i              = vgl_glNormal3i;
    d->glNormal3iv             = vgl_glNormal3iv;
    d->glNormal3s              = vgl_glNormal3s;
    d->glNormal3sv             = vgl_glNormal3sv;
    d->glRasterPos2d           = vgl_glRasterPos2d;
    d->glRasterPos2dv          = vgl_glRasterPos2dv;
    d->glRasterPos2f           = vgl_glRasterPos2f;
    d->glRasterPos2fv          = vgl_glRasterPos2fv;
    d->glRasterPos2i           = vgl_glRasterPos2i;
    d->glRasterPos2iv          = vgl_glRasterPos2iv;
    d->glRasterPos2s           = vgl_glRasterPos2s;
    d->glRasterPos2sv          = vgl_glRasterPos2sv;
    d->glRasterPos3d           = vgl_glRasterPos3d;
    d->glRasterPos3dv          = vgl_glRasterPos3dv;
    d->glRasterPos3f           = vgl_glRasterPos3f;
    d->glRasterPos3fv          = vgl_glRasterPos3fv;
    d->glRasterPos3i           = vgl_glRasterPos3i;
    d->glRasterPos3iv          = vgl_glRasterPos3iv;
    d->glRasterPos3s           = vgl_glRasterPos3s;
    d->glRasterPos3sv          = vgl_glRasterPos3sv;
    d->glRasterPos4d           = vgl_glRasterPos4d;
    d->glRasterPos4dv          = vgl_glRasterPos4dv;
    d->glRasterPos4f           = vgl_glRasterPos4f;
    d->glRasterPos4fv          = vgl_glRasterPos4fv;
    d->glRasterPos4i           = vgl_glRasterPos4i;
    d->glRasterPos4iv          = vgl_glRasterPos4iv;
    d->glRasterPos4s           = vgl_glRasterPos4s;
    d->glRasterPos4sv          = vgl_glRasterPos4sv;
    d->glRectd                 = vgl_glRectd;
    d->glRectdv                = vgl_glRectdv;
    d->glRectf                 = vgl_glRectf;
    d->glRectfv                = vgl_glRectfv;
    d->glRecti                 = vgl_glRecti;
    d->glRectiv                = vgl_glRectiv;
    d->glRects                 = vgl_glRects;
    d->glRectsv                = vgl_glRectsv;
    d->glTexCoord1d            = vgl_glTexCoord1d;
    d->glTexCoord1dv           = vgl_glTexCoord1dv;
    d->glTexCoord1f            = vgl_glTexCoord1f;
    d->glTexCoord1fv           = vgl_glTexCoord1fv;
    d->glTexCoord1i            = vgl_glTexCoord1i;
    d->glTexCoord1iv           = vgl_glTexCoord1iv;
    d->glTexCoord1s            = vgl_glTexCoord1s;
    d->glTexCoord1sv           = vgl_glTexCoord1sv;
    d->glTexCoord2d            = vgl_glTexCoord2d;
    d->glTexCoord2dv           = vgl_glTexCoord2dv;
    d->glTexCoord2f            = vgl_glTexCoord2f;
    d->glTexCoord2fv           = vgl_glTexCoord2fv;
    d->glTexCoord2i            = vgl_glTexCoord2i;
    d->glTexCoord2iv           = vgl_glTexCoord2iv;
    d->glTexCoord2s            = vgl_glTexCoord2s;
    d->glTexCoord2sv           = vgl_glTexCoord2sv;
    d->glTexCoord3d            = vgl_glTexCoord3d;
    d->glTexCoord3dv           = vgl_glTexCoord3dv;
    d->glTexCoord3f            = vgl_glTexCoord3f;
    d->glTexCoord3fv           = vgl_glTexCoord3fv;
    d->glTexCoord3i            = vgl_glTexCoord3i;
    d->glTexCoord3iv           = vgl_glTexCoord3iv;
    d->glTexCoord3s            = vgl_glTexCoord3s;
    d->glTexCoord3sv           = vgl_glTexCoord3sv;
    d->glTexCoord4d            = vgl_glTexCoord4d;
    d->glTexCoord4dv           = vgl_glTexCoord4dv;
    d->glTexCoord4f            = vgl_glTexCoord4f;
    d->glTexCoord4fv           = vgl_glTexCoord4fv;
    d->glTexCoord4i            = vgl_glTexCoord4i;
    d->glTexCoord4iv           = vgl_glTexCoord4iv;
    d->glTexCoord4s            = vgl_glTexCoord4s;
    d->glTexCoord4sv           = vgl_glTexCoord4sv;
    d->glVertex2d              = vgl_glVertex2d;
    d->glVertex2dv             = vgl_glVertex2dv;
    d->glVertex2f              = vgl_glVertex2f;
    d->glVertex2fv             = vgl_glVertex2fv;
    d->glVertex2i              = vgl_glVertex2i;
    d->glVertex2iv             = vgl_glVertex2iv;
    d->glVertex2s              = vgl_glVertex2s;
    d->glVertex2sv             = vgl_glVertex2sv;
    d->glVertex3d              = vgl_glVertex3d;
    d->glVertex3dv             = vgl_glVertex3dv;
    d->glVertex3f              = vgl_glVertex3f;
    d->glVertex3fv             = vgl_glVertex3fv;
    d->glVertex3i              = vgl_glVertex3i;
    d->glVertex3iv             = vgl_glVertex3iv;
    d->glVertex3s              = vgl_glVertex3s;
    d->glVertex3sv             = vgl_glVertex3sv;
    d->glVertex4d              = vgl_glVertex4d;
    d->glVertex4dv             = vgl_glVertex4dv;
    d->glVertex4f              = vgl_glVertex4f;
    d->glVertex4fv             = vgl_glVertex4fv;
    d->glVertex4i              = vgl_glVertex4i;
    d->glVertex4iv             = vgl_glVertex4iv;
    d->glVertex4s              = vgl_glVertex4s;
    d->glVertex4sv             = vgl_glVertex4sv;
    d->glClipPlane             = vgl_glClipPlane;
    d->glColorMaterial         = vgl_glColorMaterial;
    d->glCullFace              = vgl_glCullFace;
    d->glFogf                  = vgl_glFogf;
    d->glFogfv                 = vgl_glFogfv;
    d->glFogi                  = vgl_glFogi;
    d->glFogiv                 = vgl_glFogiv;
    d->glFrontFace             = vgl_glFrontFace;
    d->glHint                  = vgl_glHint;
    d->glLightf                = vgl_glLightf;
    d->glLightfv               = vgl_glLightfv;
    d->glLighti                = vgl_glLighti;
    d->glLightiv               = vgl_glLightiv;
    d->glLightModelf           = vgl_glLightModelf;
    d->glLightModelfv          = vgl_glLightModelfv;
    d->glLightModeli           = vgl_glLightModeli;
    d->glLightModeliv          = vgl_glLightModeliv;
    d->glLineStipple           = vgl_glLineStipple;
    d->glLineWidth             = vgl_glLineWidth;
    d->glMaterialf             = vgl_glMaterialf;
    d->glMaterialfv            = vgl_glMaterialfv;
    d->glMateriali             = vgl_glMateriali;
    d->glMaterialiv            = vgl_glMaterialiv;
    d->glPointSize             = vgl_glPointSize;
    d->glPolygonMode           = vgl_glPolygonMode;
    d->glPolygonStipple        = vgl_glPolygonStipple;
    d->glScissor               = vgl_glScissor;
    d->glShadeModel            = vgl_glShadeModel;
    d->glTexParameterf         = vgl_glTexParameterf;
    d->glTexParameterfv        = vgl_glTexParameterfv;
    d->glTexParameteri         = vgl_glTexParameteri;
    d->glTexParameteriv        = vgl_glTexParameteriv;
    d->glTexImage1D            = vgl_glTexImage1D;
    d->glTexImage2D            = vgl_glTexImage2D;
    d->glTexEnvf               = vgl_glTexEnvf;
    d->glTexEnvfv              = vgl_glTexEnvfv;
    d->glTexEnvi               = vgl_glTexEnvi;
    d->glTexEnviv              = vgl_glTexEnviv;
    d->glTexGend               = vgl_glTexGend;
    d->glTexGendv              = vgl_glTexGendv;
    d->glTexGenf               = vgl_glTexGenf;
    d->glTexGenfv              = vgl_glTexGenfv;
    d->glTexGeni               = vgl_glTexGeni;
    d->glTexGeniv              = vgl_glTexGeniv;
    d->glFeedbackBuffer        = stub_feedback_buf;
    d->glSelectBuffer          = stub_select_buf;
    d->glRenderMode            = stub_render_mode;
    d->glInitNames             = stub_init_names;
    d->glLoadName              = stub_load_name;
    d->glPassThrough           = stub_pass_through;
    d->glPopName               = stub_pop_name;
    d->glPushName              = stub_push_name;
    d->glDrawBuffer            = vgl_glDrawBuffer;
    d->glClear                 = vgl_glClear;
    d->glClearAccum            = stub_clear_accum;
    d->glClearIndex            = stub_clear_index;
    d->glClearColor            = vgl_glClearColor;
    d->glClearStencil          = vgl_glClearStencil;
    d->glClearDepth            = vgl_glClearDepth;
    d->glStencilMask           = vgl_glStencilMask;
    d->glColorMask             = vgl_glColorMask;
    d->glDepthMask             = vgl_glDepthMask;
    d->glIndexMask             = stub_index_mask;
    d->glAccum                 = stub_accum;
    d->glDisable               = vgl_glDisable;
    d->glEnable                = vgl_glEnable;
    d->glFinish                = vgl_glFinish;
    d->glFlush                 = vgl_glFlush;
    d->glPopAttrib             = vgl_glPopAttrib;
    d->glPushAttrib            = vgl_glPushAttrib;
    d->glMap1d                 = stub_map1d;
    d->glMap1f                 = stub_map1f;
    d->glMap2d                 = stub_map2d;
    d->glMap2f                 = stub_map2f;
    d->glMapGrid1d             = stub_mapgrid1d;
    d->glMapGrid1f             = stub_mapgrid1f;
    d->glMapGrid2d             = stub_mapgrid2d;
    d->glMapGrid2f             = stub_mapgrid2f;
    d->glEvalCoord1d           = stub_eval_c1d;
    d->glEvalCoord1dv          = stub_eval_c1dv;
    d->glEvalCoord1f           = stub_eval_c1f;
    d->glEvalCoord1fv          = stub_eval_c1fv;
    d->glEvalCoord2d           = stub_eval_c2d;
    d->glEvalCoord2dv          = stub_eval_c2dv;
    d->glEvalCoord2f           = stub_eval_c2f;
    d->glEvalCoord2fv          = stub_eval_c2fv;
    d->glEvalMesh1             = stub_eval_m1;
    d->glEvalPoint1            = stub_eval_p1;
    d->glEvalMesh2             = stub_eval_m2;
    d->glEvalPoint2            = stub_eval_p2;
    d->glAlphaFunc             = vgl_glAlphaFunc;
    d->glBlendFunc             = vgl_glBlendFunc;
    d->glLogicOp               = vgl_glLogicOp;
    d->glStencilFunc           = vgl_glStencilFunc;
    d->glStencilOp             = vgl_glStencilOp;
    d->glDepthFunc             = vgl_glDepthFunc;
    d->glPixelZoom             = vgl_glPixelZoom;
    d->glPixelTransferf        = stub_pixel_xferf;
    d->glPixelTransferi        = stub_pixel_xferi;
    d->glPixelStoref           = vgl_glPixelStoref;
    d->glPixelStorei           = vgl_glPixelStorei;
    d->glPixelMapfv            = stub_pixel_mapfv;
    d->glPixelMapuiv           = stub_pixel_mapuiv;
    d->glPixelMapusv           = stub_pixel_mapusv;
    d->glReadBuffer            = vgl_glReadBuffer;
    d->glCopyPixels            = vgl_glCopyPixels;
    d->glReadPixels            = vgl_glReadPixels;
    d->glDrawPixels            = vgl_glDrawPixels;
    d->glGetBooleanv           = vgl_glGetBooleanv;
    d->glGetClipPlane          = vgl_glGetClipPlane;
    d->glGetDoublev            = vgl_glGetDoublev;
    d->glGetError              = vgl_glGetError;
    d->glGetFloatv             = vgl_glGetFloatv;
    d->glGetIntegerv           = vgl_glGetIntegerv;
    d->glGetLightfv            = vgl_glGetLightfv;
    d->glGetLightiv            = vgl_glGetLightiv;
    d->glGetMapdv              = stub_get_mapdv;
    d->glGetMapfv              = stub_get_mapfv;
    d->glGetMapiv              = stub_get_mapiv;
    d->glGetMaterialfv         = vgl_glGetMaterialfv;
    d->glGetMaterialiv         = vgl_glGetMaterialiv;
    d->glGetPixelMapfv         = stub_get_pmapfv;
    d->glGetPixelMapuiv        = stub_get_pmapuiv;
    d->glGetPixelMapusv        = stub_get_pmapusv;
    d->glGetPolygonStipple     = stub_get_polystip;
    d->glGetString             = vgl_glGetString;
    d->glGetTexEnvfv           = vgl_glGetTexEnvfv;
    d->glGetTexEnviv           = vgl_glGetTexEnviv;
    d->glGetTexGendv           = vgl_glGetTexGendv;
    d->glGetTexGenfv           = vgl_glGetTexGenfv;
    d->glGetTexGeniv           = vgl_glGetTexGeniv;
    d->glGetTexImage           = vgl_glGetTexImage;
    d->glGetTexParameterfv     = vgl_glGetTexParameterfv;
    d->glGetTexParameteriv     = vgl_glGetTexParameteriv;
    d->glGetTexLevelParameterfv = vgl_glGetTexLevelParameterfv;
    d->glGetTexLevelParameteriv = vgl_glGetTexLevelParameteriv;
    d->glIsEnabled             = vgl_glIsEnabled;
    d->glIsList                = vgl_glIsList;
    d->glDepthRange            = vgl_glDepthRange;
    d->glFrustum               = vgl_glFrustum;
    d->glLoadIdentity          = vgl_glLoadIdentity;
    d->glLoadMatrixf           = vgl_glLoadMatrixf;
    d->glLoadMatrixd           = vgl_glLoadMatrixd;
    d->glMatrixMode            = vgl_glMatrixMode;
    d->glMultMatrixf           = vgl_glMultMatrixf;
    d->glMultMatrixd           = vgl_glMultMatrixd;
    d->glOrtho                 = vgl_glOrtho;
    d->glPopMatrix             = vgl_glPopMatrix;
    d->glPushMatrix            = vgl_glPushMatrix;
    d->glRotated               = vgl_glRotated;
    d->glRotatef               = vgl_glRotatef;
    d->glScaled                = vgl_glScaled;
    d->glScalef                = vgl_glScalef;
    d->glTranslated            = vgl_glTranslated;
    d->glTranslatef            = vgl_glTranslatef;
    d->glViewport              = vgl_glViewport;
    d->glArrayElement          = vgl_glArrayElement;
    d->glBindTexture           = vgl_glBindTexture;
    d->glColorPointer          = vgl_glColorPointer;
    d->glDisableClientState    = vgl_glDisableClientState;
    d->glDrawArrays            = vgl_glDrawArrays;
    d->glDrawElements          = vgl_glDrawElements;
    d->glEdgeFlagPointer       = vgl_glEdgeFlagPointer;
    d->glEnableClientState     = vgl_glEnableClientState;
    d->glIndexPointer          = vgl_glIndexPointer;
    d->glIndexub               = stub_indexub;
    d->glIndexubv              = stub_indexubv;
    d->glInterleavedArrays     = vgl_glInterleavedArrays;
    d->glNormalPointer         = vgl_glNormalPointer;
    d->glPolygonOffset         = vgl_glPolygonOffset;
    d->glTexCoordPointer       = vgl_glTexCoordPointer;
    d->glVertexPointer         = vgl_glVertexPointer;
    d->glAreTexturesResident   = vgl_glAreTexturesResident;
    d->glCopyTexImage1D        = vgl_glCopyTexImage1D;
    d->glCopyTexImage2D        = vgl_glCopyTexImage2D;
    d->glCopyTexSubImage1D     = vgl_glCopyTexSubImage1D;
    d->glCopyTexSubImage2D     = vgl_glCopyTexSubImage2D;
    d->glDeleteTextures        = vgl_glDeleteTextures;
    d->glGenTextures           = vgl_glGenTextures;
    d->glGetPointerv           = vgl_glGetPointerv;
    d->glIsTexture             = vgl_glIsTexture;
    d->glPrioritizeTextures    = vgl_glPrioritizeTextures;
    d->glTexSubImage1D         = vgl_glTexSubImage1D;
    d->glTexSubImage2D         = vgl_glTexSubImage2D;
    d->glPopClientAttrib       = vgl_glPopClientAttrib;
    d->glPushClientAttrib      = vgl_glPushClientAttrib;
}

/* ---- Thread-Local Current Context ---- */
vgl_ctx_t *vgl_get_current(void) {
    vgl_ctx_t *c = NULL;
    if (g_pfn_get_cur) c = (vgl_ctx_t *)g_pfn_get_cur();
    if (!c && g_tls_idx != TLS_OUT_OF_INDEXES) c = (vgl_ctx_t *)TlsGetValue(g_tls_idx);
    if (c && c->magic != VGL_CTX_MAGIC) return NULL;
    return c;
}

static void vgl_set_current_tls(vgl_ctx_t *c) {
    if (g_pfn_set_cur) g_pfn_set_cur(c);
    if (g_tls_idx != TLS_OUT_OF_INDEXES) TlsSetValue(g_tls_idx, c);
}

static vgl_ctx_t *vgl_lookup_ctx(DHGLRC dh) {
    if (dh < 1u || dh > VGL_MAX_CONTEXTS) return NULL;
    vgl_ctx_t *c = g_ctxs[dh - 1u];
    if (c && c->magic == VGL_CTX_MAGIC) return c;
    return NULL;
}

static int vgl_get_wnd_pfd(HDC hdc) {
    HWND hwnd = WindowFromDC(hdc);
    uint32_t i;
    int found = 0;
    EnterCriticalSection(&g_icd_cs);
    for (i = 0u; i < VGL_MAX_WND_PFDS; i++) {
        if ((hwnd && g_wnd_pfds[i].hwnd == hwnd) || (!hwnd && g_wnd_pfds[i].hdc == hdc)) {
            found = g_wnd_pfds[i].pfd;
            break;
        }
    }
    LeaveCriticalSection(&g_icd_cs);
    return found;
}

static void vgl_store_wnd_pfd(HDC hdc, int pfd) {
    HWND hwnd = WindowFromDC(hdc);
    uint32_t i, empty = VGL_MAX_WND_PFDS;
    EnterCriticalSection(&g_icd_cs);
    for (i = 0u; i < VGL_MAX_WND_PFDS; i++) {
        if ((hwnd && g_wnd_pfds[i].hwnd == hwnd) || (!hwnd && g_wnd_pfds[i].hdc == hdc)) {
            g_wnd_pfds[i].pfd = pfd;
            g_wnd_pfds[i].hdc = hdc;
            LeaveCriticalSection(&g_icd_cs);
            return;
        }
        if (empty == VGL_MAX_WND_PFDS && g_wnd_pfds[i].pfd == 0) empty = i;
        else if (empty == VGL_MAX_WND_PFDS && g_wnd_pfds[i].hwnd && !IsWindow(g_wnd_pfds[i].hwnd)) empty = i;
    }
    if (empty == VGL_MAX_WND_PFDS) empty = 0u;
    g_wnd_pfds[empty].hwnd = hwnd;
    g_wnd_pfds[empty].hdc  = hdc;
    g_wnd_pfds[empty].pfd  = pfd;
    LeaveCriticalSection(&g_icd_cs);
}

/* ---- WGL Extensions ---- */
const char *vgl_get_wgl_extensions_str(void) {
    return "WGL_ARB_extensions_string WGL_EXT_extensions_string "
           "WGL_EXT_swap_control WGL_ARB_pixel_format WGL_ARB_create_context "
           "WGL_ARB_make_current_read";
}

static const char *APIENTRY vgl_wglGetExtensionsStringARB(HDC hdc) {
    (void)hdc;
    return vgl_get_wgl_extensions_str();
}

static const char *APIENTRY vgl_wglGetExtensionsStringEXT(void) {
    return vgl_get_wgl_extensions_str();
}

static BOOL APIENTRY vgl_wglSwapIntervalEXT(int interval) {
    vgl_ctx_t *c = vgl_get_current();
    if (!c) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    if (interval < 0) interval = 0;
    if (interval > 4) interval = 4;
    c->swap_interval = interval;
    return TRUE;
}

static int APIENTRY vgl_wglGetSwapIntervalEXT(void) {
    vgl_ctx_t *c = vgl_get_current();
    return c ? c->swap_interval : 0;
}

static int vgl_query_pfd_attrib(int iPfd, int attr, int *val) {
    const vgl_pfd_desc_t *p;
    if (attr == WGL_NUMBER_PIXEL_FORMATS_ARB) { *val = VGL_NUM_PFDS; return 1; }
    if (iPfd < 1 || iPfd > VGL_NUM_PFDS) return 0;
    p = &g_pfds[iPfd - 1];
    switch (attr) {
        case WGL_DRAW_TO_WINDOW_ARB:     *val = 1; break;
        case WGL_DRAW_TO_BITMAP_ARB:     *val = 0; break;
        case WGL_ACCELERATION_ARB:       *val = WGL_FULL_ACCELERATION_ARB; break;
        case WGL_NEED_PALETTE_ARB:       *val = 0; break;
        case WGL_NEED_SYSTEM_PALETTE_ARB:*val = 0; break;
        case WGL_SWAP_LAYER_BUFFERS_ARB: *val = 0; break;
        case WGL_SWAP_METHOD_ARB:        *val = p->swap_copy ? WGL_SWAP_COPY_ARB : WGL_SWAP_EXCHANGE_ARB; break;
        case WGL_NUMBER_OVERLAYS_ARB:    *val = 0; break;
        case WGL_NUMBER_UNDERLAYS_ARB:   *val = 0; break;
        case WGL_TRANSPARENT_ARB:        *val = 0; break;
        case WGL_SHARE_DEPTH_ARB:        *val = 1; break;
        case WGL_SHARE_STENCIL_ARB:      *val = 1; break;
        case WGL_SHARE_ACCUM_ARB:        *val = 0; break;
        case WGL_SUPPORT_GDI_ARB:        *val = 0; break;
        case WGL_SUPPORT_OPENGL_ARB:     *val = 1; break;
        case WGL_DOUBLE_BUFFER_ARB:      *val = p->dbl_buf; break;
        case WGL_STEREO_ARB:             *val = 0; break;
        case WGL_PIXEL_TYPE_ARB:         *val = WGL_TYPE_RGBA_ARB; break;
        case WGL_COLOR_BITS_ARB:         *val = p->color_bits; break;
        case WGL_RED_BITS_ARB:           *val = p->r_bits; break;
        case WGL_RED_SHIFT_ARB:          *val = p->r_shift; break;
        case WGL_GREEN_BITS_ARB:         *val = p->g_bits; break;
        case WGL_GREEN_SHIFT_ARB:        *val = p->g_shift; break;
        case WGL_BLUE_BITS_ARB:          *val = p->b_bits; break;
        case WGL_BLUE_SHIFT_ARB:         *val = p->b_shift; break;
        case WGL_ALPHA_BITS_ARB:         *val = p->a_bits; break;
        case WGL_ALPHA_SHIFT_ARB:        *val = p->a_shift; break;
        case WGL_ACCUM_BITS_ARB:
        case WGL_ACCUM_RED_BITS_ARB:
        case WGL_ACCUM_GREEN_BITS_ARB:
        case WGL_ACCUM_BLUE_BITS_ARB:
        case WGL_ACCUM_ALPHA_BITS_ARB:   *val = 0; break;
        case WGL_DEPTH_BITS_ARB:         *val = p->depth_bits; break;
        case WGL_STENCIL_BITS_ARB:       *val = p->stencil_bits; break;
        case WGL_AUX_BUFFERS_ARB:        *val = 0; break;
        case WGL_SAMPLE_BUFFERS_ARB:     *val = 0; break;
        case WGL_SAMPLES_ARB:            *val = 0; break;
        default: return 0;
    }
    return 1;
}

static BOOL APIENTRY vgl_wglGetPixelFormatAttribivARB(HDC hdc, int iPixelFormat, int iLayerPlane,
                                                      UINT nAttributes, const int *piAttributes, int *piValues) {
    UINT i;
    (void)hdc;
    if (iLayerPlane != 0 || !piAttributes || !piValues) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    for (i = 0u; i < nAttributes; i++) {
        if (!vgl_query_pfd_attrib(iPixelFormat, piAttributes[i], &piValues[i])) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
    }
    return TRUE;
}

static BOOL APIENTRY vgl_wglGetPixelFormatAttribfvARB(HDC hdc, int iPixelFormat, int iLayerPlane,
                                                      UINT nAttributes, const int *piAttributes, FLOAT *pfValues) {
    UINT i;
    (void)hdc;
    if (iLayerPlane != 0 || !piAttributes || !pfValues) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    for (i = 0u; i < nAttributes; i++) {
        int iv = 0;
        if (!vgl_query_pfd_attrib(iPixelFormat, piAttributes[i], &iv)) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
        pfValues[i] = (FLOAT)iv;
    }
    return TRUE;
}

static BOOL APIENTRY vgl_wglChoosePixelFormatARB(HDC hdc, const int *piAttribIList,
                                                 const FLOAT *pfAttribFList, UINT nMaxFormats,
                                                 int *piFormats, UINT *nNumFormats) {
    int p;
    UINT matched = 0u;
    (void)hdc; (void)pfAttribFList;
    if (!nNumFormats) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *nNumFormats = 0u;
    for (p = 1; p <= VGL_NUM_PFDS; p++) {
        int ok = 1;
        if (piAttribIList) {
            const int *a = piAttribIList;
            while (a[0] != 0) {
                int attr = a[0], req = a[1], got = 0;
                a += 2;
                if (!vgl_query_pfd_attrib(p, attr, &got)) { ok = 0; break; }
                switch (attr) {
                    case WGL_COLOR_BITS_ARB:
                    case WGL_RED_BITS_ARB:
                    case WGL_GREEN_BITS_ARB:
                    case WGL_BLUE_BITS_ARB:
                    case WGL_ALPHA_BITS_ARB:
                    case WGL_DEPTH_BITS_ARB:
                    case WGL_STENCIL_BITS_ARB:
                        if (got < req) ok = 0;
                        break;
                    default:
                        if (got != req) ok = 0;
                        break;
                }
                if (!ok) break;
            }
        }
        if (ok) {
            if (piFormats && matched < nMaxFormats) piFormats[matched] = p;
            matched++;
        }
    }
    *nNumFormats = (piFormats && matched > nMaxFormats) ? nMaxFormats : matched;
    return TRUE;
}

static BOOL APIENTRY vgl_wglMakeContextCurrentARB(HDC hDrawDC, HDC hReadDC, HGLRC hglrc) {
    typedef BOOL (WINAPI *PFN_WGLMC)(HDC, HGLRC);
    HMODULE hgl = GetModuleHandleA("opengl32.dll");
    (void)hReadDC;
    if (hgl) {
        PFN_WGLMC fn = (PFN_WGLMC)(uintptr_t)GetProcAddress(hgl, "wglMakeCurrent");
        if (fn) return fn(hDrawDC, hglrc);
    }
    return FALSE;
}

static HDC APIENTRY vgl_wglGetCurrentReadDCARB(void) {
    vgl_ctx_t *c = vgl_get_current();
    return c ? c->hdc : NULL;
}

static HGLRC APIENTRY vgl_wglCreateContextAttribsARB(HDC hDC, HGLRC hShareContext, const int *attribList) {
    typedef HGLRC (WINAPI *PFN_WGLCC)(HDC);
    typedef BOOL  (WINAPI *PFN_WGLSL)(HGLRC, HGLRC);
    HMODULE hgl = GetModuleHandleA("opengl32.dll");
    int major = 1, minor = 0;
    if (attribList) {
        const int *a = attribList;
        while (a[0] != 0) {
            if (a[0] == WGL_CONTEXT_MAJOR_VERSION_ARB) major = a[1];
            else if (a[0] == WGL_CONTEXT_MINOR_VERSION_ARB) minor = a[1];
            a += 2;
        }
    }
    /* Reject OpenGL 3.0+ core requests cleanly (we are an OpenGL 1.5 ICD) */
    if (major > 2 || (major == 2 && minor > 1) || major < 1) {
        SetLastError(0x2095u); /* ERROR_INVALID_VERSION_ARB */
        return NULL;
    }
    if (hgl) {
        PFN_WGLCC fn_cc = (PFN_WGLCC)(uintptr_t)GetProcAddress(hgl, "wglCreateContext");
        PFN_WGLSL fn_sl = (PFN_WGLSL)(uintptr_t)GetProcAddress(hgl, "wglShareLists");
        if (fn_cc) {
            HGLRC rc = fn_cc(hDC);
            if (rc && hShareContext && fn_sl) fn_sl(hShareContext, rc);
            return rc;
        }
    }
    return NULL;
}

/* ---- Extension Procedure Table (DrvGetProcAddress) ---- */
typedef struct vgl_ext_entry {
    const char *name;
    PROC        fn;
} vgl_ext_entry_t;

#define EXT_FN(nm, sym) { nm, (PROC)(uintptr_t)(sym) }

static const vgl_ext_entry_t g_ext_procs[] = {
    /* WGL extensions */
    EXT_FN("wglGetExtensionsStringARB",       vgl_wglGetExtensionsStringARB),
    EXT_FN("wglGetExtensionsStringEXT",       vgl_wglGetExtensionsStringEXT),
    EXT_FN("wglSwapIntervalEXT",              vgl_wglSwapIntervalEXT),
    EXT_FN("wglGetSwapIntervalEXT",           vgl_wglGetSwapIntervalEXT),
    EXT_FN("wglGetPixelFormatAttribivARB",    vgl_wglGetPixelFormatAttribivARB),
    EXT_FN("wglGetPixelFormatAttribfvARB",    vgl_wglGetPixelFormatAttribfvARB),
    EXT_FN("wglChoosePixelFormatARB",         vgl_wglChoosePixelFormatARB),
    EXT_FN("wglCreateContextAttribsARB",      vgl_wglCreateContextAttribsARB),
    EXT_FN("wglMakeContextCurrentARB",        vgl_wglMakeContextCurrentARB),
    EXT_FN("wglGetCurrentReadDCARB",          vgl_wglGetCurrentReadDCARB),

    /* GL_ARB_multitexture / GL 1.3 core */
    EXT_FN("glActiveTexture",                 vgl_glActiveTexture),
    EXT_FN("glActiveTextureARB",              vgl_glActiveTexture),
    EXT_FN("glClientActiveTexture",           vgl_glClientActiveTexture),
    EXT_FN("glClientActiveTextureARB",        vgl_glClientActiveTexture),
    EXT_FN("glMultiTexCoord1f",               vgl_glMultiTexCoord1f),
    EXT_FN("glMultiTexCoord1fARB",            vgl_glMultiTexCoord1f),
    EXT_FN("glMultiTexCoord1fv",              vgl_glMultiTexCoord1fv),
    EXT_FN("glMultiTexCoord1fvARB",           vgl_glMultiTexCoord1fv),
    EXT_FN("glMultiTexCoord1d",               vgl_glMultiTexCoord1d),
    EXT_FN("glMultiTexCoord1dARB",            vgl_glMultiTexCoord1d),
    EXT_FN("glMultiTexCoord1dv",              vgl_glMultiTexCoord1dv),
    EXT_FN("glMultiTexCoord1dvARB",           vgl_glMultiTexCoord1dv),
    EXT_FN("glMultiTexCoord1i",               vgl_glMultiTexCoord1i),
    EXT_FN("glMultiTexCoord1iARB",            vgl_glMultiTexCoord1i),
    EXT_FN("glMultiTexCoord1iv",              vgl_glMultiTexCoord1iv),
    EXT_FN("glMultiTexCoord1ivARB",           vgl_glMultiTexCoord1iv),
    EXT_FN("glMultiTexCoord1s",               vgl_glMultiTexCoord1s),
    EXT_FN("glMultiTexCoord1sARB",            vgl_glMultiTexCoord1s),
    EXT_FN("glMultiTexCoord1sv",              vgl_glMultiTexCoord1sv),
    EXT_FN("glMultiTexCoord1svARB",           vgl_glMultiTexCoord1sv),
    EXT_FN("glMultiTexCoord2f",               vgl_glMultiTexCoord2f),
    EXT_FN("glMultiTexCoord2fARB",            vgl_glMultiTexCoord2f),
    EXT_FN("glMultiTexCoord2fv",              vgl_glMultiTexCoord2fv),
    EXT_FN("glMultiTexCoord2fvARB",           vgl_glMultiTexCoord2fv),
    EXT_FN("glMultiTexCoord2d",               vgl_glMultiTexCoord2d),
    EXT_FN("glMultiTexCoord2dARB",            vgl_glMultiTexCoord2d),
    EXT_FN("glMultiTexCoord2dv",              vgl_glMultiTexCoord2dv),
    EXT_FN("glMultiTexCoord2dvARB",           vgl_glMultiTexCoord2dv),
    EXT_FN("glMultiTexCoord2i",               vgl_glMultiTexCoord2i),
    EXT_FN("glMultiTexCoord2iARB",            vgl_glMultiTexCoord2i),
    EXT_FN("glMultiTexCoord2iv",              vgl_glMultiTexCoord2iv),
    EXT_FN("glMultiTexCoord2ivARB",           vgl_glMultiTexCoord2iv),
    EXT_FN("glMultiTexCoord2s",               vgl_glMultiTexCoord2s),
    EXT_FN("glMultiTexCoord2sARB",            vgl_glMultiTexCoord2s),
    EXT_FN("glMultiTexCoord2sv",              vgl_glMultiTexCoord2sv),
    EXT_FN("glMultiTexCoord2svARB",           vgl_glMultiTexCoord2sv),
    EXT_FN("glMultiTexCoord3f",               vgl_glMultiTexCoord3f),
    EXT_FN("glMultiTexCoord3fARB",            vgl_glMultiTexCoord3f),
    EXT_FN("glMultiTexCoord3fv",              vgl_glMultiTexCoord3fv),
    EXT_FN("glMultiTexCoord3fvARB",           vgl_glMultiTexCoord3fv),
    EXT_FN("glMultiTexCoord3d",               vgl_glMultiTexCoord3d),
    EXT_FN("glMultiTexCoord3dARB",            vgl_glMultiTexCoord3d),
    EXT_FN("glMultiTexCoord3dv",              vgl_glMultiTexCoord3dv),
    EXT_FN("glMultiTexCoord3dvARB",           vgl_glMultiTexCoord3dv),
    EXT_FN("glMultiTexCoord3i",               vgl_glMultiTexCoord3i),
    EXT_FN("glMultiTexCoord3iARB",            vgl_glMultiTexCoord3i),
    EXT_FN("glMultiTexCoord3iv",              vgl_glMultiTexCoord3iv),
    EXT_FN("glMultiTexCoord3ivARB",           vgl_glMultiTexCoord3iv),
    EXT_FN("glMultiTexCoord3s",               vgl_glMultiTexCoord3s),
    EXT_FN("glMultiTexCoord3sARB",            vgl_glMultiTexCoord3s),
    EXT_FN("glMultiTexCoord3sv",              vgl_glMultiTexCoord3sv),
    EXT_FN("glMultiTexCoord3svARB",           vgl_glMultiTexCoord3sv),
    EXT_FN("glMultiTexCoord4f",               vgl_glMultiTexCoord4f),
    EXT_FN("glMultiTexCoord4fARB",            vgl_glMultiTexCoord4f),
    EXT_FN("glMultiTexCoord4fv",              vgl_glMultiTexCoord4fv),
    EXT_FN("glMultiTexCoord4fvARB",           vgl_glMultiTexCoord4fv),
    EXT_FN("glMultiTexCoord4d",               vgl_glMultiTexCoord4d),
    EXT_FN("glMultiTexCoord4dARB",            vgl_glMultiTexCoord4d),
    EXT_FN("glMultiTexCoord4dv",              vgl_glMultiTexCoord4dv),
    EXT_FN("glMultiTexCoord4dvARB",           vgl_glMultiTexCoord4dv),
    EXT_FN("glMultiTexCoord4i",               vgl_glMultiTexCoord4i),
    EXT_FN("glMultiTexCoord4iARB",            vgl_glMultiTexCoord4i),
    EXT_FN("glMultiTexCoord4iv",              vgl_glMultiTexCoord4iv),
    EXT_FN("glMultiTexCoord4ivARB",           vgl_glMultiTexCoord4iv),
    EXT_FN("glMultiTexCoord4s",               vgl_glMultiTexCoord4s),
    EXT_FN("glMultiTexCoord4sARB",            vgl_glMultiTexCoord4s),
    EXT_FN("glMultiTexCoord4sv",              vgl_glMultiTexCoord4sv),
    EXT_FN("glMultiTexCoord4svARB",           vgl_glMultiTexCoord4sv),

    /* GL_EXT_compiled_vertex_array & draw range/multi */
    EXT_FN("glLockArraysEXT",                 vgl_glLockArraysEXT),
    EXT_FN("glUnlockArraysEXT",               vgl_glUnlockArraysEXT),
    EXT_FN("glDrawRangeElements",             vgl_glDrawRangeElements),
    EXT_FN("glDrawRangeElementsEXT",          vgl_glDrawRangeElements),
    EXT_FN("glMultiDrawArrays",               vgl_glMultiDrawArrays),
    EXT_FN("glMultiDrawArraysEXT",            vgl_glMultiDrawArrays),
    EXT_FN("glMultiDrawElements",             vgl_glMultiDrawElements),
    EXT_FN("glMultiDrawElementsEXT",          vgl_glMultiDrawElements),

    /* Blend & Stencil extensions */
    EXT_FN("glBlendColor",                    vgl_glBlendColor),
    EXT_FN("glBlendColorEXT",                 vgl_glBlendColor),
    EXT_FN("glBlendEquation",                 vgl_glBlendEquation),
    EXT_FN("glBlendEquationEXT",              vgl_glBlendEquation),
    EXT_FN("glBlendEquationSeparate",         vgl_glBlendEquationSeparate),
    EXT_FN("glBlendEquationSeparateEXT",      vgl_glBlendEquationSeparate),
    EXT_FN("glBlendFuncSeparate",             vgl_glBlendFuncSeparate),
    EXT_FN("glBlendFuncSeparateEXT",          vgl_glBlendFuncSeparate),
    EXT_FN("glStencilFuncSeparate",           vgl_glStencilFuncSeparate),
    EXT_FN("glStencilOpSeparate",             vgl_glStencilOpSeparate),
    EXT_FN("glStencilMaskSeparate",           vgl_glStencilMaskSeparate),

    /* Secondary color, Fog coord, Point params, Transpose matrix */
    EXT_FN("glSecondaryColor3f",              vgl_glSecondaryColor3f),
    EXT_FN("glSecondaryColor3fEXT",           vgl_glSecondaryColor3f),
    EXT_FN("glSecondaryColor3fv",             vgl_glSecondaryColor3fv),
    EXT_FN("glSecondaryColor3fvEXT",          vgl_glSecondaryColor3fv),
    EXT_FN("glSecondaryColor3ub",             vgl_glSecondaryColor3ub),
    EXT_FN("glSecondaryColor3ubEXT",          vgl_glSecondaryColor3ub),
    EXT_FN("glSecondaryColor3ubv",            vgl_glSecondaryColor3ubv),
    EXT_FN("glSecondaryColor3ubvEXT",         vgl_glSecondaryColor3ubv),
    EXT_FN("glSecondaryColorPointer",         vgl_glSecondaryColorPointer),
    EXT_FN("glSecondaryColorPointerEXT",      vgl_glSecondaryColorPointer),
    EXT_FN("glFogCoordf",                     vgl_glFogCoordf),
    EXT_FN("glFogCoordfEXT",                  vgl_glFogCoordf),
    EXT_FN("glFogCoordfv",                    vgl_glFogCoordfv),
    EXT_FN("glFogCoordfvEXT",                 vgl_glFogCoordfv),
    EXT_FN("glFogCoordd",                     vgl_glFogCoordd),
    EXT_FN("glFogCoorddEXT",                  vgl_glFogCoordd),
    EXT_FN("glFogCoorddv",                    vgl_glFogCoorddv),
    EXT_FN("glFogCoorddvEXT",                 vgl_glFogCoorddv),
    EXT_FN("glFogCoordPointer",               vgl_glFogCoordPointer),
    EXT_FN("glFogCoordPointerEXT",            vgl_glFogCoordPointer),
    EXT_FN("glPointParameterf",               vgl_glPointParameterf),
    EXT_FN("glPointParameterfARB",            vgl_glPointParameterf),
    EXT_FN("glPointParameterfEXT",            vgl_glPointParameterf),
    EXT_FN("glPointParameterfv",              vgl_glPointParameterfv),
    EXT_FN("glPointParameterfvARB",           vgl_glPointParameterfv),
    EXT_FN("glPointParameterfvEXT",           vgl_glPointParameterfv),
    EXT_FN("glPointParameteri",               vgl_glPointParameteri),
    EXT_FN("glPointParameteriv",              vgl_glPointParameteriv),
    EXT_FN("glLoadTransposeMatrixf",          vgl_glLoadTransposeMatrixf),
    EXT_FN("glLoadTransposeMatrixfARB",       vgl_glLoadTransposeMatrixf),
    EXT_FN("glLoadTransposeMatrixd",          vgl_glLoadTransposeMatrixd),
    EXT_FN("glLoadTransposeMatrixdARB",       vgl_glLoadTransposeMatrixd),
    EXT_FN("glMultTransposeMatrixf",          vgl_glMultTransposeMatrixf),
    EXT_FN("glMultTransposeMatrixfARB",       vgl_glMultTransposeMatrixf),
    EXT_FN("glMultTransposeMatrixd",          vgl_glMultTransposeMatrixd),
    EXT_FN("glMultTransposeMatrixdARB",       vgl_glMultTransposeMatrixd),

    /* Compressed textures (S3TC / ARB) */
    EXT_FN("glCompressedTexImage2D",          vgl_glCompressedTexImage2D),
    EXT_FN("glCompressedTexImage2DARB",       vgl_glCompressedTexImage2D),
    EXT_FN("glCompressedTexSubImage2D",       vgl_glCompressedTexSubImage2D),
    EXT_FN("glCompressedTexSubImage2DARB",    vgl_glCompressedTexSubImage2D),

    /* VBO (GL 1.5 / GL_ARB_vertex_buffer_object) */
    EXT_FN("glGenBuffers",                    vgl_glGenBuffers),
    EXT_FN("glGenBuffersARB",                 vgl_glGenBuffers),
    EXT_FN("glDeleteBuffers",                 vgl_glDeleteBuffers),
    EXT_FN("glDeleteBuffersARB",              vgl_glDeleteBuffers),
    EXT_FN("glBindBuffer",                    vgl_glBindBuffer),
    EXT_FN("glBindBufferARB",                 vgl_glBindBuffer),
    EXT_FN("glIsBuffer",                      vgl_glIsBuffer),
    EXT_FN("glIsBufferARB",                   vgl_glIsBuffer),
    EXT_FN("glBufferData",                    vgl_glBufferData),
    EXT_FN("glBufferDataARB",                 vgl_glBufferData),
    EXT_FN("glBufferSubData",                 vgl_glBufferSubData),
    EXT_FN("glBufferSubDataARB",              vgl_glBufferSubData),
    EXT_FN("glGetBufferSubData",              vgl_glGetBufferSubData),
    EXT_FN("glGetBufferSubDataARB",           vgl_glGetBufferSubData),
    EXT_FN("glMapBuffer",                     vgl_glMapBuffer),
    EXT_FN("glMapBufferARB",                  vgl_glMapBuffer),
    EXT_FN("glUnmapBuffer",                   vgl_glUnmapBuffer),
    EXT_FN("glUnmapBufferARB",                vgl_glUnmapBuffer),
    EXT_FN("glGetBufferParameteriv",          vgl_glGetBufferParameteriv),
    EXT_FN("glGetBufferParameterivARB",       vgl_glGetBufferParameteriv),
    EXT_FN("glGetBufferPointerv",             vgl_glGetBufferPointerv),
    EXT_FN("glGetBufferPointervARB",          vgl_glGetBufferPointerv),

    /* Occlusion queries (GL 1.5 / GL_ARB_occlusion_query) */
    EXT_FN("glGenQueries",                    vgl_glGenQueries),
    EXT_FN("glGenQueriesARB",                 vgl_glGenQueries),
    EXT_FN("glDeleteQueries",                 vgl_glDeleteQueries),
    EXT_FN("glDeleteQueriesARB",              vgl_glDeleteQueries),
    EXT_FN("glIsQuery",                       vgl_glIsQuery),
    EXT_FN("glIsQueryARB",                    vgl_glIsQuery),
    EXT_FN("glBeginQuery",                    vgl_glBeginQuery),
    EXT_FN("glBeginQueryARB",                 vgl_glBeginQuery),
    EXT_FN("glEndQuery",                      vgl_glEndQuery),
    EXT_FN("glEndQueryARB",                   vgl_glEndQuery),
    EXT_FN("glGetQueryiv",                    vgl_glGetQueryiv),
    EXT_FN("glGetQueryivARB",                 vgl_glGetQueryiv),
    EXT_FN("glGetQueryObjectiv",              vgl_glGetQueryObjectiv),
    EXT_FN("glGetQueryObjectivARB",           vgl_glGetQueryObjectiv),
    EXT_FN("glGetQueryObjectuiv",             vgl_glGetQueryObjectuiv),
    EXT_FN("glGetQueryObjectuivARB",          vgl_glGetQueryObjectuiv),

    /* FBO (GL_EXT_framebuffer_object) */
    EXT_FN("glGenFramebuffersEXT",            vgl_glGenFramebuffersEXT),
    EXT_FN("glGenFramebuffers",               vgl_glGenFramebuffersEXT),
    EXT_FN("glDeleteFramebuffersEXT",         vgl_glDeleteFramebuffersEXT),
    EXT_FN("glDeleteFramebuffers",            vgl_glDeleteFramebuffersEXT),
    EXT_FN("glBindFramebufferEXT",            vgl_glBindFramebufferEXT),
    EXT_FN("glBindFramebuffer",               vgl_glBindFramebufferEXT),
    EXT_FN("glIsFramebufferEXT",              vgl_glIsFramebufferEXT),
    EXT_FN("glIsFramebuffer",                 vgl_glIsFramebufferEXT),
    EXT_FN("glCheckFramebufferStatusEXT",     vgl_glCheckFramebufferStatusEXT),
    EXT_FN("glCheckFramebufferStatus",        vgl_glCheckFramebufferStatusEXT),
    EXT_FN("glFramebufferTexture2DEXT",       vgl_glFramebufferTexture2DEXT),
    EXT_FN("glFramebufferTexture2D",          vgl_glFramebufferTexture2DEXT),
    EXT_FN("glFramebufferRenderbufferEXT",    vgl_glFramebufferRenderbufferEXT),
    EXT_FN("glFramebufferRenderbuffer",       vgl_glFramebufferRenderbufferEXT),
    EXT_FN("glGenRenderbuffersEXT",           vgl_glGenRenderbuffersEXT),
    EXT_FN("glGenRenderbuffers",              vgl_glGenRenderbuffersEXT),
    EXT_FN("glDeleteRenderbuffersEXT",        vgl_glDeleteRenderbuffersEXT),
    EXT_FN("glDeleteRenderbuffers",           vgl_glDeleteRenderbuffersEXT),
    EXT_FN("glBindRenderbufferEXT",           vgl_glBindRenderbufferEXT),
    EXT_FN("glBindRenderbuffer",              vgl_glBindRenderbufferEXT),
    EXT_FN("glIsRenderbufferEXT",             vgl_glIsRenderbufferEXT),
    EXT_FN("glIsRenderbuffer",                vgl_glIsRenderbufferEXT),
    EXT_FN("glRenderbufferStorageEXT",        vgl_glRenderbufferStorageEXT),
    EXT_FN("glRenderbufferStorage",           vgl_glRenderbufferStorageEXT),
    EXT_FN("glGetRenderbufferParameterivEXT", vgl_glGetRenderbufferParameterivEXT),
    EXT_FN("glGetRenderbufferParameteriv",    vgl_glGetRenderbufferParameterivEXT),
    EXT_FN("glGenerateMipmapEXT",             vgl_glGenerateMipmapEXT),
    EXT_FN("glGenerateMipmap",                vgl_glGenerateMipmapEXT),
};

PROC vgl_lookup_ext_proc(const char *name) {
    uint32_t i;
    if (!name || !name[0]) return NULL;
    for (i = 0u; i < (uint32_t)(sizeof(g_ext_procs) / sizeof(g_ext_procs[0])); i++) {
        if (vgl_strcmp(g_ext_procs[i].name, name) == 0) {
            return g_ext_procs[i].fn;
        }
    }
    return NULL;
}

/* =========================================================================
 * The 18 Win98 SE OPENGL32.DLL ICD Exports
 * ========================================================================= */

BOOL APIENTRY DrvValidateVersion(ULONG ulDriverVersion) {
    if (ulDriverVersion != VIOGPU_GL_DRIVER_VERSION && ulDriverVersion != 1u) return FALSE;
    return vgl_hw_probe_virgl() ? TRUE : FALSE;
}

VOID APIENTRY DrvSetCallbackProcs(INT nProcs, PROC *pProcs) {
    if (!pProcs) return;
    if (nProcs >= 1) g_pfn_set_cur    = (PFN_SETCURRENTVALUE)(uintptr_t)pProcs[0];
    if (nProcs >= 2) g_pfn_get_cur    = (PFN_GETCURRENTVALUE)(uintptr_t)pProcs[1];
    if (nProcs >= 3) g_pfn_get_dhglrc = (PFN_GETDHGLRC)(uintptr_t)pProcs[2];
}

LONG APIENTRY DrvDescribePixelFormat(HDC hdc, INT iPixelFormat, ULONG cjpfd, PIXELFORMATDESCRIPTOR *ppfd) {
    const vgl_pfd_desc_t *p;
    (void)hdc;
    if (!ppfd || cjpfd == 0u) return VGL_NUM_PFDS;
    if (iPixelFormat < 1 || iPixelFormat > VGL_NUM_PFDS) return 0;
    if (cjpfd < sizeof(PIXELFORMATDESCRIPTOR)) return 0;

    p = &g_pfds[iPixelFormat - 1];
    vgl_memset(ppfd, 0, sizeof(PIXELFORMATDESCRIPTOR));
    ppfd->nSize        = sizeof(PIXELFORMATDESCRIPTOR);
    ppfd->nVersion     = 1;
    ppfd->dwFlags      = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL |
                         (p->dbl_buf ? PFD_DOUBLEBUFFER : 0u) |
                         (p->swap_copy ? PFD_SWAP_COPY : PFD_SWAP_EXCHANGE);
    ppfd->iPixelType   = PFD_TYPE_RGBA;
    ppfd->cColorBits   = p->color_bits;
    ppfd->cRedBits     = p->r_bits;
    ppfd->cRedShift    = p->r_shift;
    ppfd->cGreenBits   = p->g_bits;
    ppfd->cGreenShift  = p->g_shift;
    ppfd->cBlueBits    = p->b_bits;
    ppfd->cBlueShift   = p->b_shift;
    ppfd->cAlphaBits   = p->a_bits;
    ppfd->cAlphaShift  = p->a_shift;
    ppfd->cDepthBits   = p->depth_bits;
    ppfd->cStencilBits = p->stencil_bits;
    ppfd->iLayerType   = PFD_MAIN_PLANE;
    return VGL_NUM_PFDS;
}

BOOL APIENTRY DrvSetPixelFormat(HDC hdc, LONG iPixelFormat) {
    if (iPixelFormat < 1 || iPixelFormat > VGL_NUM_PFDS) return FALSE;
    vgl_store_wnd_pfd(hdc, (int)iPixelFormat);
    return TRUE;
}

DHGLRC APIENTRY DrvCreateLayerContext(HDC hdc, INT iLayerPlane) {
    vgl_ctx_t *c;
    int pfd_idx;
    uint32_t slot = VGL_MAX_CONTEXTS, i;
    const vgl_pfd_desc_t *pd;

    if (iLayerPlane != 0) return 0;

    pfd_idx = vgl_get_wnd_pfd(hdc);
    if (pfd_idx < 1 || pfd_idx > VGL_NUM_PFDS) pfd_idx = 1;
    pd = &g_pfds[pfd_idx - 1];

    c = (vgl_ctx_t *)vgl_alloc(sizeof(vgl_ctx_t));
    if (!c) return 0;
    c->magic           = VGL_CTX_MAGIC;
    c->pfd_index       = pfd_idx;
    c->double_buffered = pd->dbl_buf;
    c->has_depth       = (pd->depth_bits > 0);
    c->has_stencil     = (pd->stencil_bits > 0);
    c->swap_interval   = 1; /* default VSync ON; games can toggle via wglSwapIntervalEXT(0) */
    c->share           = vgl_share_create();
    if (!c->share) { vgl_free(c); return 0; }

    vgl_state_init(c);
    if (!vgl_hw_init(c)) {
        vgl_share_release(c, c->share);
        vgl_state_destroy(c);
        vgl_free(c);
        return 0;
    }

    EnterCriticalSection(&g_icd_cs);
    for (i = 0u; i < VGL_MAX_CONTEXTS; i++) {
        if (g_ctxs[i] == NULL) { slot = i; break; }
    }
    if (slot < VGL_MAX_CONTEXTS) {
        c->dhglrc = slot + 1u;
        g_ctxs[slot] = c;
    }
    LeaveCriticalSection(&g_icd_cs);

    if (slot >= VGL_MAX_CONTEXTS) {
        vgl_hw_destroy(c);
        vgl_share_release(c, c->share);
        vgl_state_destroy(c);
        vgl_free(c);
        return 0;
    }

    vgl_dbg(c, "[viogpugl] Context created (VirGL 3D OpenGL 1.5 ICD)\r\n");
    return c->dhglrc;
}

DHGLRC APIENTRY DrvCreateContext(HDC hdc) {
    return DrvCreateLayerContext(hdc, 0);
}

BOOL APIENTRY DrvDeleteContext(DHGLRC dhglrc) {
    vgl_ctx_t *c = NULL;
    EnterCriticalSection(&g_icd_cs);
    if (dhglrc >= 1u && dhglrc <= VGL_MAX_CONTEXTS) {
        c = g_ctxs[dhglrc - 1u];
        g_ctxs[dhglrc - 1u] = NULL;
    }
    LeaveCriticalSection(&g_icd_cs);
    if (!c || c->magic != VGL_CTX_MAGIC) return FALSE;

    if (vgl_get_current() == c) vgl_set_current_tls(NULL);

    vgl_hw_restore_desktop_scanout(c);
    vgl_share_release(c, c->share);
    c->share = NULL;
    vgl_state_destroy(c);
    vgl_hw_destroy(c);
    c->magic = 0u;
    vgl_free(c);
    return TRUE;
}

PGLCLTPROCTABLE APIENTRY DrvSetContext(HDC hdc, DHGLRC dhglrc, PFN_SETPROCTABLE pfnSetProcTable) {
    vgl_ctx_t *c = vgl_lookup_ctx(dhglrc);
    if (!c) return NULL;
    if (!g_dispatch_init) {
        vgl_fill_dispatch_table(&g_dispatch_table);
        g_dispatch_init = 1;
    }
    vgl_hw_set_drawable(c, hdc, WindowFromDC(hdc));
    vgl_set_current_tls(c);
    if (pfnSetProcTable) pfnSetProcTable(&g_dispatch_table);
    return &g_dispatch_table;
}

BOOL APIENTRY DrvReleaseContext(DHGLRC dhglrc) {
    vgl_ctx_t *c = vgl_lookup_ctx(dhglrc);
    if (c) {
        vgl_hw_flush(c, 0);
        if (vgl_get_current() == c) vgl_set_current_tls(NULL);
    }
    return TRUE;
}

BOOL APIENTRY DrvCopyContext(DHGLRC dhrcSrc, DHGLRC dhrcDst, UINT fuMask) {
    vgl_ctx_t *src = vgl_lookup_ctx(dhrcSrc);
    vgl_ctx_t *dst = vgl_lookup_ctx(dhrcDst);
    if (!src || !dst) return FALSE;
    vgl_copy_context_state(dst, src, fuMask);
    return TRUE;
}

BOOL APIENTRY DrvShareLists(DHGLRC dhglrc1, DHGLRC dhglrc2) {
    vgl_ctx_t *c1 = vgl_lookup_ctx(dhglrc1);
    vgl_ctx_t *c2 = vgl_lookup_ctx(dhglrc2);
    if (!c1 || !c2) return FALSE;
    if (c1->share == c2->share) return TRUE;
    vgl_share_addref(c1->share);
    vgl_share_release(c2, c2->share);
    c2->share = c1->share;
    return TRUE;
}

PROC APIENTRY DrvGetProcAddress(LPCSTR lpszProc) {
    return vgl_lookup_ext_proc(lpszProc);
}

BOOL APIENTRY DrvDescribeLayerPlane(HDC hdc, INT iPixelFormat, INT iLayerPlane, UINT nBytes, LPLAYERPLANEDESCRIPTOR plpd) {
    (void)hdc; (void)iPixelFormat; (void)iLayerPlane; (void)nBytes; (void)plpd;
    return FALSE;
}

INT APIENTRY DrvSetLayerPaletteEntries(HDC hdc, INT iLayerPlane, INT iStart, INT cEntries, CONST COLORREF *pcr) {
    (void)hdc; (void)iLayerPlane; (void)iStart; (void)cEntries; (void)pcr;
    return 0;
}

INT APIENTRY DrvGetLayerPaletteEntries(HDC hdc, INT iLayerPlane, INT iStart, INT cEntries, COLORREF *pcr) {
    (void)hdc; (void)iLayerPlane; (void)iStart; (void)cEntries; (void)pcr;
    return 0;
}

BOOL APIENTRY DrvRealizeLayerPalette(HDC hdc, INT iLayerPlane, BOOL bRealize) {
    (void)hdc; (void)iLayerPlane; (void)bRealize;
    return FALSE;
}

BOOL APIENTRY DrvSwapBuffers(HDC hdc) {
    vgl_ctx_t *c = vgl_get_current();
    HWND hwnd = WindowFromDC(hdc);
    if (!c || (hwnd && c->hwnd && c->hwnd != hwnd)) {
        /* Fallback: find context associated with this HWND */
        uint32_t i;
        EnterCriticalSection(&g_icd_cs);
        for (i = 0u; i < VGL_MAX_CONTEXTS; i++) {
            if (g_ctxs[i] && ((hwnd && g_ctxs[i]->hwnd == hwnd) || g_ctxs[i]->hdc == hdc)) {
                c = g_ctxs[i];
                break;
            }
        }
        LeaveCriticalSection(&g_icd_cs);
    }
    if (!c) return TRUE;
    vgl_hw_swap_buffers(c, hdc);
    return TRUE;
}

BOOL APIENTRY DrvSwapLayerBuffers(HDC hdc, UINT fuPlanes) {
    if (fuPlanes & WGL_SWAP_MAIN_PLANE) return DrvSwapBuffers(hdc);
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
    (void)hinst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        InitializeCriticalSection(&g_icd_cs);
        g_icd_cs_init = 1;
        g_tls_idx = TlsAlloc();
        vgl_fill_dispatch_table(&g_dispatch_table);
        g_dispatch_init = 1;
    } else if (reason == DLL_PROCESS_DETACH) {
        uint32_t i;
        for (i = 0u; i < VGL_MAX_CONTEXTS; i++) {
            if (g_ctxs[i]) {
                vgl_hw_restore_desktop_scanout(g_ctxs[i]);
            }
        }
        if (g_tls_idx != TLS_OUT_OF_INDEXES) {
            TlsFree(g_tls_idx);
            g_tls_idx = TLS_OUT_OF_INDEXES;
        }
        if (g_icd_cs_init) {
            DeleteCriticalSection(&g_icd_cs);
            g_icd_cs_init = 0;
        }
    }
    return TRUE;
}
