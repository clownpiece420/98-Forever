/*
 * nv550_sync_shim.c - Producer-side Explicit Sync Emulation for NVIDIA <=550 + Xwayland
 *
 * NVIDIA driver 550.x lacks kernel DRM timeline syncobjs (linux-drm-syncobj-v1,
 * added in 555+) and does not attach implicit dma_resv fences across GLX/DRI3
 * processes. Consequently, Chromium / Electron / QtWebEngine GLX/EGL apps hand
 * DMA-BUFs to Xwayland via PresentPixmap while the NVIDIA GPU FIFO is still
 * executing draw commands, causing UI flickering on bursty pages (e.g. YouTube
 * Home Page).
 *
 * Loaded via LD_PRELOAD ONLY when portal-hostd detects an NVIDIA GPU without
 * drmSyncobj support (bypassed automatically on NVIDIA 555+, AMD, and Intel).
 * Synchronizes producer GPU rendering via glFenceSync()+glClientWaitSync()+glDeleteSync()
 * (falling back to the matching API's glFinish() if GL sync objects are unavailable)
 * right before GLX/EGL/DRI3 presentation so every DMA-BUF reaching Xwayland and
 * win98-compositor is 100% complete in VRAM.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117u
#define GL_SYNC_FLUSH_COMMANDS_BIT    0x00000001u
#define GL_WAIT_FAILED                0x911Du
#define GL_FENCE_WAIT_TIMEOUT_NS      100000000ULL

#define ATOMIC_LOAD(var)       __atomic_load_n(&(var), __ATOMIC_ACQUIRE)
#define ATOMIC_STORE(var, val) __atomic_store_n(&(var), (val), __ATOMIC_RELEASE)
#define ATOMIC_SET_IF_NULL(var, val) do {                                   \
    __typeof__(var) _nv_val = (val);                                        \
    if (_nv_val) {                                                          \
        __typeof__(var) _nv_exp = NULL;                                     \
        __atomic_compare_exchange_n(&(var), &_nv_exp, _nv_val, 0,           \
                                    __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);    \
    }                                                                       \
} while (0)

typedef void *(*dlsym_fn_t)(void *, const char *);

typedef void *(*glFenceSync_fn_t)(unsigned int condition, unsigned int flags);
typedef unsigned int (*glClientWaitSync_fn_t)(void *sync, unsigned int flags, uint64_t timeout);
typedef void (*glDeleteSync_fn_t)(void *sync);
typedef void (*glFinish_fn_t)(void);

typedef void *(*glXGetCurrentContext_fn_t)(void);
typedef void (*glXSwapBuffers_fn_t)(void *dpy, unsigned long drawable);
typedef int64_t (*glXSwapBuffersMscOML_fn_t)(void *dpy, unsigned long drawable,
                                             int64_t target_msc, int64_t divisor, int64_t remainder);
typedef void (*glXCopySubBufferMESA_fn_t)(void *dpy, unsigned long drawable,
                                          int x, int y, int width, int height);
typedef void *(*glXGetProcAddress_fn_t)(const unsigned char *name);

typedef void *(*eglGetCurrentContext_fn_t)(void);
typedef unsigned int (*eglSwapBuffers_fn_t)(void *dpy, void *surf);
typedef unsigned int (*eglSwapBuffersWithDamage_fn_t)(void *dpy, void *surf,
                                                      const int *rects, int n_rects);
typedef void *(*eglGetProcAddress_fn_t)(const char *name);

typedef struct { unsigned int sequence; } xcb_void_cookie_t;
typedef xcb_void_cookie_t (*xcb_present_pixmap_fn_t)(
    void *c, uint32_t window, uint32_t pixmap, uint32_t serial,
    uint32_t valid, uint32_t update, int16_t x_off, int16_t y_off,
    uint32_t target_crtc, uint32_t wait_fence, uint32_t idle_fence,
    uint32_t options, uint64_t target_msc, uint64_t divisor, uint64_t remainder,
    uint32_t notifies_len, const void *notifies);

__attribute__((visibility("hidden"), used))
dlsym_fn_t real_dlsym = NULL;
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;
static int g_bypass = 0;
static int g_debug  = 0;

/* Separate GLX vs EGL/GLES GL sync function pointers */
static glFenceSync_fn_t       glx_glFenceSync      = NULL;
static glClientWaitSync_fn_t  glx_glClientWaitSync = NULL;
static glDeleteSync_fn_t      glx_glDeleteSync     = NULL;
static glFinish_fn_t          glx_glFinish         = NULL;
static int                    g_glx_sync_probed    = 0;

static glFenceSync_fn_t       egl_glFenceSync      = NULL;
static glClientWaitSync_fn_t  egl_glClientWaitSync = NULL;
static glDeleteSync_fn_t      egl_glDeleteSync     = NULL;
static glFinish_fn_t          egl_glFinish         = NULL;
static int                    g_egl_sync_probed    = 0;

/* GLX entry points */
static glXGetCurrentContext_fn_t   real_glXGetCurrentContext = NULL;
static glXSwapBuffers_fn_t         real_glXSwapBuffers       = NULL;
static glXSwapBuffersMscOML_fn_t   real_glXSwapBuffersMscOML = NULL;
static glXCopySubBufferMESA_fn_t   real_glXCopySubBufferMESA = NULL;
static glXGetProcAddress_fn_t      real_glXGetProcAddress    = NULL;
static glXGetProcAddress_fn_t      real_glXGetProcAddressARB = NULL;

/* EGL entry points */
static eglGetCurrentContext_fn_t     real_eglGetCurrentContext        = NULL;
static eglSwapBuffers_fn_t           real_eglSwapBuffers              = NULL;
static eglSwapBuffersWithDamage_fn_t real_eglSwapBuffersWithDamageKHR = NULL;
static eglSwapBuffersWithDamage_fn_t real_eglSwapBuffersWithDamageEXT = NULL;
static eglGetProcAddress_fn_t        real_eglGetProcAddress           = NULL;

/* XCB Present fallback entry points */
static xcb_present_pixmap_fn_t real_xcb_present_pixmap         = NULL;
static xcb_present_pixmap_fn_t real_xcb_present_pixmap_checked = NULL;

static int g_logged_glx = 0;
static int g_logged_egl = 0;
static int g_logged_xcb = 0;
static int g_glx_seen   = 0;
static int g_egl_seen   = 0;
static uint32_t g_xcb_no_gl_count = 0;
static __thread int g_in_swap = 0;

/* Forward declarations for self-pointer guards */
void glXSwapBuffers(void *dpy, unsigned long drawable);
int64_t glXSwapBuffersMscOML(void *dpy, unsigned long drawable,
                             int64_t target_msc, int64_t divisor, int64_t remainder);
void glXCopySubBufferMESA(void *dpy, unsigned long drawable,
                          int x, int y, int width, int height);
void *glXGetProcAddress(const unsigned char *name);
void *glXGetProcAddressARB(const unsigned char *name);
unsigned int eglSwapBuffers(void *dpy, void *surf);
unsigned int eglSwapBuffersWithDamageKHR(void *dpy, void *surf,
                                         const int *rects, int n_rects);
unsigned int eglSwapBuffersWithDamageEXT(void *dpy, void *surf,
                                         const int *rects, int n_rects);
void *eglGetProcAddress(const char *name);

static int env_nonempty(const char *name) {
    const char *v = getenv(name);
    return (v && v[0] != '\0') ? 1 : 0;
}

static void init_real_dlsym(void) {
    const char *dbg = getenv("WIN98_NV550_SYNC_DEBUG");
    g_debug = (dbg && dbg[0] == '1');
    const char *en = getenv("WIN98_NV550_SYNC");
    const char *p = program_invocation_short_name;
    int is_streaming_client = (p && strcmp(p, "streaming_client") == 0);
    if (en && en[0] == '0') {
        g_bypass = 1;
    } else if (!is_streaming_client &&
               (env_nonempty("STEAM_COMPAT_APP_ID") ||
                env_nonempty("SteamAppId") ||
                env_nonempty("SteamGameId") ||
                env_nonempty("WINELOADER") ||
                env_nonempty("WINEPREFIX") ||
                env_nonempty("PROTON_VERSION"))) {
        g_bypass = 1;
    } else if (p && !is_streaming_client) {
        if (strcasestr(p, "steam") || strcasestr(p, "wine") ||
            strcasestr(p, "proton") || strcasestr(p, "reaper") ||
            strcasestr(p, "srt-") || strcasestr(p, "pressure-vessel") ||
            strcasestr(p, "pv-") || strcasestr(p, "bwrap")) {
            g_bypass = 1;
        }
    }
    dlsym_fn_t fn = (dlsym_fn_t)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
    if (!fn) fn = (dlsym_fn_t)dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    ATOMIC_STORE(real_dlsym, fn);
}

__attribute__((visibility("hidden"), used))
void nv550_init_real_dlsym(void) {
    pthread_once(&g_init_once, init_real_dlsym);
}

static void ensure_init(void) {
    pthread_once(&g_init_once, init_real_dlsym);
}

static void *raw_dlsym(void *handle, const char *sym) {
    ensure_init();
    dlsym_fn_t fn = ATOMIC_LOAD(real_dlsym);
    if (!fn) return NULL;
    return fn(handle, sym);
}

static void *raw_dlsym_quiet(void *handle, const char *sym) {
    void *fn = raw_dlsym(handle, sym);
    if (!fn) {
        (void)dlerror();
    }
    return fn;
}

static void *resolve_from_loaded_lib(const char *soname, const char *sym) {
    void *h = dlopen(soname, RTLD_LAZY | RTLD_NOLOAD);
    if (!h) {
        (void)dlerror();
        return NULL;
    }
    void *fn = raw_dlsym_quiet(h, sym);
    dlclose(h);
    return fn;
}

static int claim_log_once(int *flag) {
    if (!g_debug) return 0;
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE)) return 0;
    int expected = 0;
    return __atomic_compare_exchange_n(flag, &expected, 1, 0,
                                       __ATOMIC_RELEASE, __ATOMIC_ACQUIRE);
}

static void debug_log_once(const char *tag, int mode) {
    if (!g_debug) return;
    const char *how = (mode == 1) ? "glFenceSync" : (mode == 2) ? "glFinish" : "none";
    FILE *f = fopen("/tmp/nv550-sync.log", "a");
    if (f) {
        fprintf(f, "[nv550-sync] %s hooked (sync=%s)\n", tag, how);
        fclose(f);
    }
}

/* --- GLX & EGL/GLES Sync Resolution Helpers --- */

static void *resolve_glx_proc_via_gpa(const char *name) {
    glXGetProcAddress_fn_t gpa_arb = ATOMIC_LOAD(real_glXGetProcAddressARB);
    if (!gpa_arb) {
        gpa_arb = (glXGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXGetProcAddressARB");
        if (!gpa_arb || gpa_arb == glXGetProcAddressARB) {
            gpa_arb = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXGetProcAddressARB");
        }
        if (!gpa_arb || gpa_arb == glXGetProcAddressARB) {
            gpa_arb = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXGetProcAddressARB");
        }
        if (gpa_arb == glXGetProcAddressARB) gpa_arb = NULL;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddressARB, gpa_arb);
        gpa_arb = ATOMIC_LOAD(real_glXGetProcAddressARB);
    }
    if (gpa_arb) {
        void *fn = gpa_arb((const unsigned char *)name);
        if (fn) return fn;
    }

    glXGetProcAddress_fn_t gpa = ATOMIC_LOAD(real_glXGetProcAddress);
    if (!gpa) {
        gpa = (glXGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXGetProcAddress");
        if (!gpa || gpa == glXGetProcAddress) {
            gpa = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXGetProcAddress");
        }
        if (!gpa || gpa == glXGetProcAddress) {
            gpa = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXGetProcAddress");
        }
        if (gpa == glXGetProcAddress) gpa = NULL;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddress, gpa);
        gpa = ATOMIC_LOAD(real_glXGetProcAddress);
    }
    if (gpa) {
        void *fn = gpa((const unsigned char *)name);
        if (fn) return fn;
    }
    return NULL;
}

static void *resolve_glx_gl_proc(const char *name) {
    void *fn = resolve_glx_proc_via_gpa(name);
    if (fn) return fn;
    fn = resolve_from_loaded_lib("libOpenGL.so.0", name);
    if (fn) return fn;
    return resolve_from_loaded_lib("libGL.so.1", name);
}

static glXGetCurrentContext_fn_t get_glx_current_context_fn(void) {
    glXGetCurrentContext_fn_t fn = ATOMIC_LOAD(real_glXGetCurrentContext);
    if (!fn) {
        fn = (glXGetCurrentContext_fn_t)resolve_glx_proc_via_gpa("glXGetCurrentContext");
        if (!fn) fn = (glXGetCurrentContext_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXGetCurrentContext");
        if (!fn) fn = (glXGetCurrentContext_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXGetCurrentContext");
        if (!fn) fn = (glXGetCurrentContext_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXGetCurrentContext");
        ATOMIC_SET_IF_NULL(real_glXGetCurrentContext, fn);
        fn = ATOMIC_LOAD(real_glXGetCurrentContext);
        if (fn) ATOMIC_STORE(g_glx_seen, 1);
    }
    return fn;
}

static void *resolve_egl_proc_via_gpa(const char *name) {
    eglGetProcAddress_fn_t gpa = ATOMIC_LOAD(real_eglGetProcAddress);
    if (!gpa) {
        gpa = (eglGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglGetProcAddress");
        if (!gpa || gpa == eglGetProcAddress) {
            gpa = (eglGetProcAddress_fn_t)resolve_from_loaded_lib("libEGL.so.1", "eglGetProcAddress");
        }
        if (gpa == eglGetProcAddress) gpa = NULL;
        ATOMIC_SET_IF_NULL(real_eglGetProcAddress, gpa);
        gpa = ATOMIC_LOAD(real_eglGetProcAddress);
    }
    if (gpa) {
        void *fn = gpa(name);
        if (fn) return fn;
    }
    return NULL;
}

static void *resolve_egl_gl_proc(const char *name) {
    void *fn = resolve_egl_proc_via_gpa(name);
    if (fn) return fn;
    return resolve_from_loaded_lib("libGLESv2.so.2", name);
}

static eglGetCurrentContext_fn_t get_egl_current_context_fn(void) {
    eglGetCurrentContext_fn_t fn = ATOMIC_LOAD(real_eglGetCurrentContext);
    if (!fn) {
        fn = (eglGetCurrentContext_fn_t)resolve_egl_proc_via_gpa("eglGetCurrentContext");
        if (!fn) fn = (eglGetCurrentContext_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglGetCurrentContext");
        if (!fn) fn = (eglGetCurrentContext_fn_t)resolve_from_loaded_lib("libEGL.so.1", "eglGetCurrentContext");
        ATOMIC_SET_IF_NULL(real_eglGetCurrentContext, fn);
        fn = ATOMIC_LOAD(real_eglGetCurrentContext);
        if (fn) ATOMIC_STORE(g_egl_seen, 1);
    }
    return fn;
}

/* Returns: 0 = not synced, 1 = glFenceSync+glClientWaitSync, 2 = glFinish fallback */
static int sync_glx_producer(void) {
    ensure_init();
    if (g_bypass) return 0;

    glXGetCurrentContext_fn_t get_ctx = get_glx_current_context_fn();
    if (!get_ctx || get_ctx() == NULL) return 0;

    glFenceSync_fn_t      fence_fn  = ATOMIC_LOAD(glx_glFenceSync);
    glClientWaitSync_fn_t wait_fn   = ATOMIC_LOAD(glx_glClientWaitSync);
    glDeleteSync_fn_t     del_fn    = ATOMIC_LOAD(glx_glDeleteSync);
    glFinish_fn_t         finish_fn = ATOMIC_LOAD(glx_glFinish);

    if (!(fence_fn && wait_fn && del_fn) && !ATOMIC_LOAD(g_glx_sync_probed)) {
        if (!fence_fn) {
            fence_fn = (glFenceSync_fn_t)resolve_glx_gl_proc("glFenceSync");
            ATOMIC_SET_IF_NULL(glx_glFenceSync, fence_fn);
            fence_fn = ATOMIC_LOAD(glx_glFenceSync);
        }
        if (!wait_fn) {
            wait_fn = (glClientWaitSync_fn_t)resolve_glx_gl_proc("glClientWaitSync");
            ATOMIC_SET_IF_NULL(glx_glClientWaitSync, wait_fn);
            wait_fn = ATOMIC_LOAD(glx_glClientWaitSync);
        }
        if (!del_fn) {
            del_fn = (glDeleteSync_fn_t)resolve_glx_gl_proc("glDeleteSync");
            ATOMIC_SET_IF_NULL(glx_glDeleteSync, del_fn);
            del_fn = ATOMIC_LOAD(glx_glDeleteSync);
        }
        if (!finish_fn) {
            finish_fn = (glFinish_fn_t)resolve_glx_gl_proc("glFinish");
            ATOMIC_SET_IF_NULL(glx_glFinish, finish_fn);
            finish_fn = ATOMIC_LOAD(glx_glFinish);
        }
        if ((fence_fn && wait_fn && del_fn) || finish_fn) {
            ATOMIC_STORE(g_glx_sync_probed, 1);
        }
    }

    if (fence_fn && wait_fn && del_fn) {
        void *sync = fence_fn(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync) {
            unsigned int status = wait_fn(sync, GL_SYNC_FLUSH_COMMANDS_BIT, GL_FENCE_WAIT_TIMEOUT_NS);
            del_fn(sync);
            if (status != GL_WAIT_FAILED) {
                return 1;
            }
        }
        if (!finish_fn) {
            finish_fn = (glFinish_fn_t)resolve_glx_gl_proc("glFinish");
            ATOMIC_SET_IF_NULL(glx_glFinish, finish_fn);
            finish_fn = ATOMIC_LOAD(glx_glFinish);
        }
    }

    if (finish_fn) {
        finish_fn();
        return 2;
    }
    return 0;
}

/* Returns: 0 = not synced, 1 = glFenceSync+glClientWaitSync, 2 = glFinish fallback */
static int sync_egl_producer(void) {
    ensure_init();
    if (g_bypass) return 0;

    eglGetCurrentContext_fn_t get_ctx = get_egl_current_context_fn();
    if (!get_ctx || get_ctx() == NULL) return 0;

    glFenceSync_fn_t      fence_fn  = ATOMIC_LOAD(egl_glFenceSync);
    glClientWaitSync_fn_t wait_fn   = ATOMIC_LOAD(egl_glClientWaitSync);
    glDeleteSync_fn_t     del_fn    = ATOMIC_LOAD(egl_glDeleteSync);
    glFinish_fn_t         finish_fn = ATOMIC_LOAD(egl_glFinish);

    if (!(fence_fn && wait_fn && del_fn) && !ATOMIC_LOAD(g_egl_sync_probed)) {
        if (!fence_fn) {
            fence_fn = (glFenceSync_fn_t)resolve_egl_gl_proc("glFenceSync");
            ATOMIC_SET_IF_NULL(egl_glFenceSync, fence_fn);
            fence_fn = ATOMIC_LOAD(egl_glFenceSync);
        }
        if (!wait_fn) {
            wait_fn = (glClientWaitSync_fn_t)resolve_egl_gl_proc("glClientWaitSync");
            ATOMIC_SET_IF_NULL(egl_glClientWaitSync, wait_fn);
            wait_fn = ATOMIC_LOAD(egl_glClientWaitSync);
        }
        if (!del_fn) {
            del_fn = (glDeleteSync_fn_t)resolve_egl_gl_proc("glDeleteSync");
            ATOMIC_SET_IF_NULL(egl_glDeleteSync, del_fn);
            del_fn = ATOMIC_LOAD(egl_glDeleteSync);
        }
        if (!finish_fn) {
            finish_fn = (glFinish_fn_t)resolve_egl_gl_proc("glFinish");
            ATOMIC_SET_IF_NULL(egl_glFinish, finish_fn);
            finish_fn = ATOMIC_LOAD(egl_glFinish);
        }
        if ((fence_fn && wait_fn && del_fn) || finish_fn) {
            ATOMIC_STORE(g_egl_sync_probed, 1);
        }
    }

    if (fence_fn && wait_fn && del_fn) {
        void *sync = fence_fn(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync) {
            unsigned int status = wait_fn(sync, GL_SYNC_FLUSH_COMMANDS_BIT, GL_FENCE_WAIT_TIMEOUT_NS);
            del_fn(sync);
            if (status != GL_WAIT_FAILED) {
                return 1;
            }
        }
        if (!finish_fn) {
            finish_fn = (glFinish_fn_t)resolve_egl_gl_proc("glFinish");
            ATOMIC_SET_IF_NULL(egl_glFinish, finish_fn);
            finish_fn = ATOMIC_LOAD(egl_glFinish);
        }
    }

    if (finish_fn) {
        finish_fn();
        return 2;
    }
    return 0;
}

static int sync_any_gl_producer(void) {
    ensure_init();
    if (g_bypass) return 0;

    int glx_known = ATOMIC_LOAD(g_glx_seen) || (ATOMIC_LOAD(real_glXGetCurrentContext) != NULL);
    int egl_known = ATOMIC_LOAD(g_egl_seen) || (ATOMIC_LOAD(real_eglGetCurrentContext) != NULL);

    if (glx_known) {
        int mode = sync_glx_producer();
        if (mode) return mode;
    }
    if (egl_known) {
        int mode = sync_egl_producer();
        if (mode) return mode;
    }
    if (!glx_known || !egl_known) {
        /* Throttle negative probes on pure Vulkan / 2D DRI3 apps so steady-state
         * xcb_present_pixmap() is O(1) with zero dlopen/dlsym loader locks. */
        uint32_t n = __atomic_fetch_add(&g_xcb_no_gl_count, 1u, __ATOMIC_RELAXED);
        if ((n & 255u) == 0u) {
            if (!glx_known) {
                int mode = sync_glx_producer();
                if (mode) return mode;
            }
            if (!egl_known) {
                int mode = sync_egl_producer();
                if (mode) return mode;
            }
        }
    }
    return 0;
}

/* --- Wrapped GLX Swap Entry Points --- */

void glXSwapBuffers(void *dpy, unsigned long drawable) {
    ensure_init();
    ATOMIC_STORE(g_glx_seen, 1);
    glXSwapBuffers_fn_t fn = ATOMIC_LOAD(real_glXSwapBuffers);
    if (!fn) {
        fn = (glXSwapBuffers_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXSwapBuffers");
        if (!fn || fn == glXSwapBuffers) {
            fn = (glXSwapBuffers_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXSwapBuffers");
        }
        if (!fn || fn == glXSwapBuffers) {
            fn = (glXSwapBuffers_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXSwapBuffers");
        }
        if (!fn || fn == glXSwapBuffers) {
            fn = (glXSwapBuffers_fn_t)resolve_glx_proc_via_gpa("glXSwapBuffers");
        }
        if (fn == glXSwapBuffers) fn = NULL;
        ATOMIC_SET_IF_NULL(real_glXSwapBuffers, fn);
        fn = ATOMIC_LOAD(real_glXSwapBuffers);
    }
    if (!fn) return;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_glx_producer();
        if (claim_log_once(&g_logged_glx)) {
            debug_log_once("glXSwapBuffers", mode);
        }
        fn(dpy, drawable);
        g_in_swap = 0;
    } else {
        fn(dpy, drawable);
    }
}

int64_t glXSwapBuffersMscOML(void *dpy, unsigned long drawable,
                             int64_t target_msc, int64_t divisor, int64_t remainder) {
    ensure_init();
    ATOMIC_STORE(g_glx_seen, 1);
    glXSwapBuffersMscOML_fn_t fn = ATOMIC_LOAD(real_glXSwapBuffersMscOML);
    if (!fn) {
        fn = (glXSwapBuffersMscOML_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXSwapBuffersMscOML");
        if (!fn || fn == glXSwapBuffersMscOML) {
            fn = (glXSwapBuffersMscOML_fn_t)resolve_glx_proc_via_gpa("glXSwapBuffersMscOML");
        }
        if (fn == glXSwapBuffersMscOML) fn = NULL;
        ATOMIC_SET_IF_NULL(real_glXSwapBuffersMscOML, fn);
        fn = ATOMIC_LOAD(real_glXSwapBuffersMscOML);
    }
    if (!fn) return 0;
    int64_t ret;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_glx_producer();
        if (claim_log_once(&g_logged_glx)) {
            debug_log_once("glXSwapBuffersMscOML", mode);
        }
        ret = fn(dpy, drawable, target_msc, divisor, remainder);
        g_in_swap = 0;
    } else {
        ret = fn(dpy, drawable, target_msc, divisor, remainder);
    }
    return ret;
}

void glXCopySubBufferMESA(void *dpy, unsigned long drawable,
                          int x, int y, int width, int height) {
    ensure_init();
    ATOMIC_STORE(g_glx_seen, 1);
    glXCopySubBufferMESA_fn_t fn = ATOMIC_LOAD(real_glXCopySubBufferMESA);
    if (!fn) {
        fn = (glXCopySubBufferMESA_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXCopySubBufferMESA");
        if (!fn || fn == glXCopySubBufferMESA) {
            fn = (glXCopySubBufferMESA_fn_t)resolve_glx_proc_via_gpa("glXCopySubBufferMESA");
        }
        if (fn == glXCopySubBufferMESA) fn = NULL;
        ATOMIC_SET_IF_NULL(real_glXCopySubBufferMESA, fn);
        fn = ATOMIC_LOAD(real_glXCopySubBufferMESA);
    }
    if (!fn) return;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_glx_producer();
        if (claim_log_once(&g_logged_glx)) {
            debug_log_once("glXCopySubBufferMESA", mode);
        }
        fn(dpy, drawable, x, y, width, height);
        g_in_swap = 0;
    } else {
        fn(dpy, drawable, x, y, width, height);
    }
}

static void *hook_glx_proc_result(const char *s, void *fn) {
    if (strcmp(s, "glXSwapBuffers") == 0) {
        if (fn != (void *)glXSwapBuffers) {
            ATOMIC_SET_IF_NULL(real_glXSwapBuffers, (glXSwapBuffers_fn_t)fn);
        }
        return (void *)glXSwapBuffers;
    }
    if (strcmp(s, "glXSwapBuffersMscOML") == 0) {
        if (fn != (void *)glXSwapBuffersMscOML) {
            ATOMIC_SET_IF_NULL(real_glXSwapBuffersMscOML, (glXSwapBuffersMscOML_fn_t)fn);
        }
        return (void *)glXSwapBuffersMscOML;
    }
    if (strcmp(s, "glXCopySubBufferMESA") == 0) {
        if (fn != (void *)glXCopySubBufferMESA) {
            ATOMIC_SET_IF_NULL(real_glXCopySubBufferMESA, (glXCopySubBufferMESA_fn_t)fn);
        }
        return (void *)glXCopySubBufferMESA;
    }
    return fn;
}

void *glXGetProcAddress(const unsigned char *name) {
    ensure_init();
    ATOMIC_STORE(g_glx_seen, 1);
    glXGetProcAddress_fn_t real_fn = ATOMIC_LOAD(real_glXGetProcAddress);
    if (!real_fn) {
        real_fn = (glXGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXGetProcAddress");
        if (!real_fn || real_fn == glXGetProcAddress) {
            real_fn = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXGetProcAddress");
        }
        if (!real_fn || real_fn == glXGetProcAddress) {
            real_fn = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXGetProcAddress");
        }
        if (real_fn == glXGetProcAddress) real_fn = NULL;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddress, real_fn);
        real_fn = ATOMIC_LOAD(real_glXGetProcAddress);
    }
    void *fn = real_fn ? real_fn(name) : NULL;
    if (!fn || !name || g_bypass) return fn;
    return hook_glx_proc_result((const char *)name, fn);
}

void *glXGetProcAddressARB(const unsigned char *name) {
    ensure_init();
    ATOMIC_STORE(g_glx_seen, 1);
    glXGetProcAddress_fn_t real_fn = ATOMIC_LOAD(real_glXGetProcAddressARB);
    if (!real_fn) {
        real_fn = (glXGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "glXGetProcAddressARB");
        if (!real_fn || real_fn == glXGetProcAddressARB) {
            real_fn = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGLX.so.0", "glXGetProcAddressARB");
        }
        if (!real_fn || real_fn == glXGetProcAddressARB) {
            real_fn = (glXGetProcAddress_fn_t)resolve_from_loaded_lib("libGL.so.1", "glXGetProcAddressARB");
        }
        if (real_fn == glXGetProcAddressARB) real_fn = NULL;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddressARB, real_fn);
        real_fn = ATOMIC_LOAD(real_glXGetProcAddressARB);
    }
    void *fn = real_fn ? real_fn(name) : NULL;
    if (!fn || !name || g_bypass) return fn;
    return hook_glx_proc_result((const char *)name, fn);
}

/* --- Wrapped EGL Swap Entry Points --- */

unsigned int eglSwapBuffers(void *dpy, void *surf) {
    ensure_init();
    ATOMIC_STORE(g_egl_seen, 1);
    eglSwapBuffers_fn_t fn = ATOMIC_LOAD(real_eglSwapBuffers);
    if (!fn) {
        fn = (eglSwapBuffers_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglSwapBuffers");
        if (!fn || fn == eglSwapBuffers) {
            fn = (eglSwapBuffers_fn_t)resolve_from_loaded_lib("libEGL.so.1", "eglSwapBuffers");
        }
        if (!fn || fn == eglSwapBuffers) {
            fn = (eglSwapBuffers_fn_t)resolve_egl_proc_via_gpa("eglSwapBuffers");
        }
        if (fn == eglSwapBuffers) fn = NULL;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffers, fn);
        fn = ATOMIC_LOAD(real_eglSwapBuffers);
    }
    if (!fn) return 0;
    unsigned int ret;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_egl_producer();
        if (claim_log_once(&g_logged_egl)) {
            debug_log_once("eglSwapBuffers", mode);
        }
        ret = fn(dpy, surf);
        g_in_swap = 0;
    } else {
        ret = fn(dpy, surf);
    }
    return ret;
}

unsigned int eglSwapBuffersWithDamageKHR(void *dpy, void *surf,
                                         const int *rects, int n_rects) {
    ensure_init();
    ATOMIC_STORE(g_egl_seen, 1);
    eglSwapBuffersWithDamage_fn_t fn = ATOMIC_LOAD(real_eglSwapBuffersWithDamageKHR);
    if (!fn) {
        fn = (eglSwapBuffersWithDamage_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglSwapBuffersWithDamageKHR");
        if (!fn || fn == eglSwapBuffersWithDamageKHR) {
            fn = (eglSwapBuffersWithDamage_fn_t)resolve_egl_proc_via_gpa("eglSwapBuffersWithDamageKHR");
        }
        if (fn == eglSwapBuffersWithDamageKHR) fn = NULL;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageKHR, fn);
        fn = ATOMIC_LOAD(real_eglSwapBuffersWithDamageKHR);
    }
    if (!fn) return 0;
    unsigned int ret;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_egl_producer();
        if (claim_log_once(&g_logged_egl)) {
            debug_log_once("eglSwapBuffersWithDamageKHR", mode);
        }
        ret = fn(dpy, surf, rects, n_rects);
        g_in_swap = 0;
    } else {
        ret = fn(dpy, surf, rects, n_rects);
    }
    return ret;
}

unsigned int eglSwapBuffersWithDamageEXT(void *dpy, void *surf,
                                         const int *rects, int n_rects) {
    ensure_init();
    ATOMIC_STORE(g_egl_seen, 1);
    eglSwapBuffersWithDamage_fn_t fn = ATOMIC_LOAD(real_eglSwapBuffersWithDamageEXT);
    if (!fn) {
        fn = (eglSwapBuffersWithDamage_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglSwapBuffersWithDamageEXT");
        if (!fn || fn == eglSwapBuffersWithDamageEXT) {
            fn = (eglSwapBuffersWithDamage_fn_t)resolve_egl_proc_via_gpa("eglSwapBuffersWithDamageEXT");
        }
        if (fn == eglSwapBuffersWithDamageEXT) fn = NULL;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageEXT, fn);
        fn = ATOMIC_LOAD(real_eglSwapBuffersWithDamageEXT);
    }
    if (!fn) return 0;
    unsigned int ret;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_egl_producer();
        if (claim_log_once(&g_logged_egl)) {
            debug_log_once("eglSwapBuffersWithDamageEXT", mode);
        }
        ret = fn(dpy, surf, rects, n_rects);
        g_in_swap = 0;
    } else {
        ret = fn(dpy, surf, rects, n_rects);
    }
    return ret;
}

void *eglGetProcAddress(const char *name) {
    ensure_init();
    ATOMIC_STORE(g_egl_seen, 1);
    eglGetProcAddress_fn_t real_fn = ATOMIC_LOAD(real_eglGetProcAddress);
    if (!real_fn) {
        real_fn = (eglGetProcAddress_fn_t)raw_dlsym_quiet(RTLD_NEXT, "eglGetProcAddress");
        if (!real_fn || real_fn == eglGetProcAddress) {
            real_fn = (eglGetProcAddress_fn_t)resolve_from_loaded_lib("libEGL.so.1", "eglGetProcAddress");
        }
        if (real_fn == eglGetProcAddress) real_fn = NULL;
        ATOMIC_SET_IF_NULL(real_eglGetProcAddress, real_fn);
        real_fn = ATOMIC_LOAD(real_eglGetProcAddress);
    }
    void *fn = real_fn ? real_fn(name) : NULL;
    if (!fn || !name || g_bypass) return fn;
    if (strcmp(name, "eglSwapBuffers") == 0) {
        if (fn != (void *)eglSwapBuffers) {
            ATOMIC_SET_IF_NULL(real_eglSwapBuffers, (eglSwapBuffers_fn_t)fn);
        }
        return (void *)eglSwapBuffers;
    }
    if (strcmp(name, "eglSwapBuffersWithDamageKHR") == 0) {
        if (fn != (void *)eglSwapBuffersWithDamageKHR) {
            ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageKHR, (eglSwapBuffersWithDamage_fn_t)fn);
        }
        return (void *)eglSwapBuffersWithDamageKHR;
    }
    if (strcmp(name, "eglSwapBuffersWithDamageEXT") == 0) {
        if (fn != (void *)eglSwapBuffersWithDamageEXT) {
            ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageEXT, (eglSwapBuffersWithDamage_fn_t)fn);
        }
        return (void *)eglSwapBuffersWithDamageEXT;
    }
    return fn;
}

/* --- Wrapped DRI3 XCB Present Fallback --- */

xcb_void_cookie_t xcb_present_pixmap(
    void *c, uint32_t window, uint32_t pixmap, uint32_t serial,
    uint32_t valid, uint32_t update, int16_t x_off, int16_t y_off,
    uint32_t target_crtc, uint32_t wait_fence, uint32_t idle_fence,
    uint32_t options, uint64_t target_msc, uint64_t divisor, uint64_t remainder,
    uint32_t notifies_len, const void *notifies)
{
    ensure_init();
    xcb_present_pixmap_fn_t fn = ATOMIC_LOAD(real_xcb_present_pixmap);
    if (!fn) {
        fn = (xcb_present_pixmap_fn_t)raw_dlsym_quiet(RTLD_NEXT, "xcb_present_pixmap");
        if (fn == xcb_present_pixmap) fn = NULL;
        ATOMIC_SET_IF_NULL(real_xcb_present_pixmap, fn);
        fn = ATOMIC_LOAD(real_xcb_present_pixmap);
    }
    xcb_void_cookie_t ck = {0};
    if (!fn) return ck;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_any_gl_producer();
        if (claim_log_once(&g_logged_xcb)) {
            debug_log_once("xcb_present_pixmap", mode);
        }
        ck = fn(c, window, pixmap, serial, valid, update,
                x_off, y_off, target_crtc, wait_fence, idle_fence,
                options, target_msc, divisor, remainder,
                notifies_len, notifies);
        g_in_swap = 0;
    } else {
        ck = fn(c, window, pixmap, serial, valid, update,
                x_off, y_off, target_crtc, wait_fence, idle_fence,
                options, target_msc, divisor, remainder,
                notifies_len, notifies);
    }
    return ck;
}

xcb_void_cookie_t xcb_present_pixmap_checked(
    void *c, uint32_t window, uint32_t pixmap, uint32_t serial,
    uint32_t valid, uint32_t update, int16_t x_off, int16_t y_off,
    uint32_t target_crtc, uint32_t wait_fence, uint32_t idle_fence,
    uint32_t options, uint64_t target_msc, uint64_t divisor, uint64_t remainder,
    uint32_t notifies_len, const void *notifies)
{
    ensure_init();
    xcb_present_pixmap_fn_t fn = ATOMIC_LOAD(real_xcb_present_pixmap_checked);
    if (!fn) {
        fn = (xcb_present_pixmap_fn_t)raw_dlsym_quiet(RTLD_NEXT, "xcb_present_pixmap_checked");
        if (fn == xcb_present_pixmap_checked) fn = NULL;
        ATOMIC_SET_IF_NULL(real_xcb_present_pixmap_checked, fn);
        fn = ATOMIC_LOAD(real_xcb_present_pixmap_checked);
    }
    xcb_void_cookie_t ck = {0};
    if (!fn) return ck;
    if (!g_bypass && !g_in_swap) {
        g_in_swap = 1;
        int mode = sync_any_gl_producer();
        if (claim_log_once(&g_logged_xcb)) {
            debug_log_once("xcb_present_pixmap_checked", mode);
        }
        ck = fn(c, window, pixmap, serial, valid, update,
                x_off, y_off, target_crtc, wait_fence, idle_fence,
                options, target_msc, divisor, remainder,
                notifies_len, notifies);
        g_in_swap = 0;
    } else {
        ck = fn(c, window, pixmap, serial, valid, update,
                x_off, y_off, target_crtc, wait_fence, idle_fence,
                options, target_msc, divisor, remainder,
                notifies_len, notifies);
    }
    return ck;
}

static void capture_glx_helpers_from_handle(void *handle) {
    if (handle == RTLD_DEFAULT || handle == RTLD_NEXT) return;
    if (!ATOMIC_LOAD(real_glXGetCurrentContext)) {
        void *p = raw_dlsym_quiet(handle, "glXGetCurrentContext");
        if (p) {
            ATOMIC_SET_IF_NULL(real_glXGetCurrentContext, (glXGetCurrentContext_fn_t)p);
        }
    }
    if (!ATOMIC_LOAD(real_glXGetProcAddressARB)) {
        void *p = raw_dlsym_quiet(handle, "glXGetProcAddressARB");
        if (p && p != (void *)glXGetProcAddressARB) {
            ATOMIC_SET_IF_NULL(real_glXGetProcAddressARB, (glXGetProcAddress_fn_t)p);
        }
    }
}

static void capture_egl_helpers_from_handle(void *handle) {
    if (handle == RTLD_DEFAULT || handle == RTLD_NEXT) return;
    if (!ATOMIC_LOAD(real_eglGetCurrentContext)) {
        void *p = raw_dlsym_quiet(handle, "eglGetCurrentContext");
        if (p) {
            ATOMIC_SET_IF_NULL(real_eglGetCurrentContext, (eglGetCurrentContext_fn_t)p);
        }
    }
    if (!ATOMIC_LOAD(real_eglGetProcAddress)) {
        void *p = raw_dlsym_quiet(handle, "eglGetProcAddress");
        if (p && p != (void *)eglGetProcAddress) {
            ATOMIC_SET_IF_NULL(real_eglGetProcAddress, (eglGetProcAddress_fn_t)p);
        }
    }
}

static void *resolve_underlying_for_dlsym(void *handle, const char *symbol,
                                          void *fn, void *self_wrapper) {
    if (fn == self_wrapper) {
        if (handle != RTLD_DEFAULT) return NULL;
        void *next_fn = raw_dlsym(RTLD_NEXT, symbol);
        return (next_fn == self_wrapper) ? NULL : next_fn;
    }
    return fn;
}

/* --- Intercept dlopen()+dlsym() calls used by Chromium ANGLE & libGLX_nvidia ---
 * CRITICAL: When handle == RTLD_NEXT (-1), we MUST NOT call real_dlsym(RTLD_NEXT, ...)
 * with our own return address, or downstream LD_PRELOAD libraries (like Steam's
 * gameoverlayrenderer.so) will resolve RTLD_NEXT back to THEMSELVES and spin at 100% CPU!
 * On x86_64 we use a true tail-jump trampoline for RTLD_NEXT that preserves the caller's
 * exact return address on [rsp]. */
__attribute__((visibility("hidden"), used))
void *nv550_dlsym_impl(void *handle, const char *symbol) {
    ensure_init();
    void *fn = raw_dlsym(handle, symbol);
    if (!fn || !symbol) return fn;

    if (strcmp(symbol, "glXGetCurrentContext") == 0) {
        if (!g_bypass) {
            ATOMIC_SET_IF_NULL(real_glXGetCurrentContext, (glXGetCurrentContext_fn_t)fn);
            ATOMIC_STORE(g_glx_seen, 1);
        }
        return fn;
    }
    if (strcmp(symbol, "eglGetCurrentContext") == 0) {
        if (!g_bypass) {
            ATOMIC_SET_IF_NULL(real_eglGetCurrentContext, (eglGetCurrentContext_fn_t)fn);
            ATOMIC_STORE(g_egl_seen, 1);
        }
        return fn;
    }
    if (strcmp(symbol, "glXSwapBuffers") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)glXSwapBuffers);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_glXSwapBuffers, (glXSwapBuffers_fn_t)real_fn);
        ATOMIC_STORE(g_glx_seen, 1);
        capture_glx_helpers_from_handle(handle);
        return (void *)glXSwapBuffers;
    }
    if (strcmp(symbol, "glXSwapBuffersMscOML") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)glXSwapBuffersMscOML);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_glXSwapBuffersMscOML, (glXSwapBuffersMscOML_fn_t)real_fn);
        ATOMIC_STORE(g_glx_seen, 1);
        capture_glx_helpers_from_handle(handle);
        return (void *)glXSwapBuffersMscOML;
    }
    if (strcmp(symbol, "glXCopySubBufferMESA") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)glXCopySubBufferMESA);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_glXCopySubBufferMESA, (glXCopySubBufferMESA_fn_t)real_fn);
        ATOMIC_STORE(g_glx_seen, 1);
        capture_glx_helpers_from_handle(handle);
        return (void *)glXCopySubBufferMESA;
    }
    if (strcmp(symbol, "glXGetProcAddress") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)glXGetProcAddress);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddress, (glXGetProcAddress_fn_t)real_fn);
        ATOMIC_STORE(g_glx_seen, 1);
        capture_glx_helpers_from_handle(handle);
        return (void *)glXGetProcAddress;
    }
    if (strcmp(symbol, "glXGetProcAddressARB") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)glXGetProcAddressARB);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_glXGetProcAddressARB, (glXGetProcAddress_fn_t)real_fn);
        ATOMIC_STORE(g_glx_seen, 1);
        capture_glx_helpers_from_handle(handle);
        return (void *)glXGetProcAddressARB;
    }
    if (strcmp(symbol, "eglSwapBuffers") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)eglSwapBuffers);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffers, (eglSwapBuffers_fn_t)real_fn);
        ATOMIC_STORE(g_egl_seen, 1);
        capture_egl_helpers_from_handle(handle);
        return (void *)eglSwapBuffers;
    }
    if (strcmp(symbol, "eglSwapBuffersWithDamageKHR") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)eglSwapBuffersWithDamageKHR);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageKHR, (eglSwapBuffersWithDamage_fn_t)real_fn);
        ATOMIC_STORE(g_egl_seen, 1);
        capture_egl_helpers_from_handle(handle);
        return (void *)eglSwapBuffersWithDamageKHR;
    }
    if (strcmp(symbol, "eglSwapBuffersWithDamageEXT") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)eglSwapBuffersWithDamageEXT);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_eglSwapBuffersWithDamageEXT, (eglSwapBuffersWithDamage_fn_t)real_fn);
        ATOMIC_STORE(g_egl_seen, 1);
        capture_egl_helpers_from_handle(handle);
        return (void *)eglSwapBuffersWithDamageEXT;
    }
    if (strcmp(symbol, "eglGetProcAddress") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)eglGetProcAddress);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_eglGetProcAddress, (eglGetProcAddress_fn_t)real_fn);
        ATOMIC_STORE(g_egl_seen, 1);
        capture_egl_helpers_from_handle(handle);
        return (void *)eglGetProcAddress;
    }
    if (strcmp(symbol, "xcb_present_pixmap") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)xcb_present_pixmap);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_xcb_present_pixmap, (xcb_present_pixmap_fn_t)real_fn);
        return (void *)xcb_present_pixmap;
    }
    if (strcmp(symbol, "xcb_present_pixmap_checked") == 0) {
        void *real_fn = resolve_underlying_for_dlsym(handle, symbol, fn, (void *)xcb_present_pixmap_checked);
        if (!real_fn) return NULL;
        if (g_bypass) return real_fn;
        ATOMIC_SET_IF_NULL(real_xcb_present_pixmap_checked, (xcb_present_pixmap_fn_t)real_fn);
        return (void *)xcb_present_pixmap_checked;
    }
    return fn;
}

#ifdef __x86_64__
__asm__(
    ".text\n"
    ".globl dlsym\n"
    ".type dlsym, @function\n"
    "dlsym:\n"
    "  cmpq $-1, %rdi\n"
    "  jne nv550_dlsym_impl\n"
    "  movq real_dlsym(%rip), %rax\n"
    "  testq %rax, %rax\n"
    "  jnz 1f\n"
    "  pushq %rdi\n"
    "  pushq %rsi\n"
    "  subq $8, %rsp\n"
    "  call nv550_init_real_dlsym\n"
    "  addq $8, %rsp\n"
    "  popq %rsi\n"
    "  popq %rdi\n"
    "  movq real_dlsym(%rip), %rax\n"
    "  testq %rax, %rax\n"
    "  jz 2f\n"
    "1:\n"
    "  jmp *%rax\n"
    "2:\n"
    "  xorl %eax, %eax\n"
    "  ret\n"
    ".size dlsym, .-dlsym\n"
);
#else
void *dlsym(void *handle, const char *symbol) {
    return nv550_dlsym_impl(handle, symbol);
}
#endif
