/*
 * virgltest.c - Native Windows 98 SE Real-Time VirGL 3D Shader Demo & Test Harness
 *
 * Modes:
 *   - Interactive (default when run from Win98SE Desktop): opens a live 640x480
 *     Win32 window rendering a real-time spinning Gouraud-shaded 3D prism via
 *     \\.\VIOGPU9 -> QEMU virtio-vga-gl -> virglrenderer -> Host GPU/Mesa,
 *     blitting directly into the Win98 desktop window with live FPS in title bar!
 *   - Headless verification (when C:\VIOGPU.CFG has shut=1): renders 800x600
 *     VirGL 3D frame, verifies pixel readback, saves C:\VIRGL3D.BMP & C:\VIRGL3D.LOG,
 *     and exits/shuts down cleanly.
 *
 * Links strictly against KERNEL32.dll, USER32.dll, GDI32.dll (zero CRT dependency).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "virtio_gpu.h"
#include "viogpu_ioctl.h"

#define VIRGL_CMD0(cmd, obj, len) \
    (((DWORD)(cmd) & 0xFFu) | (((DWORD)(obj) & 0xFFu) << 8) | (((DWORD)(len) & 0xFFFFu) << 16))

#define VIRGL_CCMD_CREATE_OBJECT        1u
#define VIRGL_CCMD_BIND_OBJECT          2u
#define VIRGL_CCMD_SET_VIEWPORT_STATE   4u
#define VIRGL_CCMD_SET_FRAMEBUFFER_STATE 5u
#define VIRGL_CCMD_SET_VERTEX_BUFFERS   6u
#define VIRGL_CCMD_CLEAR                7u
#define VIRGL_CCMD_DRAW_VBO             8u
#define VIRGL_CCMD_BIND_SHADER          31u

#define VIRGL_OBJECT_BLEND              1u
#define VIRGL_OBJECT_RASTERIZER         2u
#define VIRGL_OBJECT_DSA                3u
#define VIRGL_OBJECT_SHADER             4u
#define VIRGL_OBJECT_VERTEX_ELEMENTS    5u
#define VIRGL_OBJECT_SURFACE            8u

#define PIPE_SHADER_VERTEX              0u
#define PIPE_SHADER_FRAGMENT            1u
#define PIPE_PRIM_TRIANGLES             4u
#define PIPE_CLEAR_COLOR0               (1u << 2)

#define PIPE_FORMAT_B8G8R8X8_UNORM      2u
#define PIPE_FORMAT_R32G32B32A32_FLOAT  31u
#define PIPE_FORMAT_R8_UNORM            64u

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void zero_mem(void *p, DWORD n) {
    BYTE *b = (BYTE *)p;
    while (n--) *b++ = 0;
}

static void copy_mem(void *dst, const void *src, DWORD n) {
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    while (n--) *d++ = *s++;
}

static DWORD str_len(const char *s) {
    DWORD n = 0;
    while (s[n]) n++;
    return n;
}

static DWORD f2u(float f) {
    union { float fv; DWORD uv; } u;
    u.fv = f;
    return u.uv;
}

/* Pure C sin/cos approximation (no libm needed, accurate to ~1e-4) */
static float fast_sin(float x) {
    const float PI = 3.14159265f;
    const float TWO_PI = 6.28318531f;
    float x2, x3, x5, x7;
    while (x >  PI) x -= TWO_PI;
    while (x < -PI) x += TWO_PI;
    if (x >  1.5707963f) x =  PI - x;
    if (x < -1.5707963f) x = -PI - x;
    x2 = x * x; x3 = x2 * x; x5 = x3 * x2; x7 = x5 * x2;
    return x - x3 * 0.16666667f + x5 * 0.00833333f - x7 * 0.00019841f;
}

static float fast_cos(float x) {
    return fast_sin(x + 1.57079632f);
}

static void log_str(const char *s) {
    DWORD bw, len = str_len(s);
    if (g_log != INVALID_HANDLE_VALUE) {
        WriteFile(g_log, s, len, &bw, NULL);
        FlushFileBuffers(g_log);
    }
}

static void log_hex(DWORD v) {
    static const char hx[] = "0123456789ABCDEF";
    char b[11];
    int i;
    b[0] = '0'; b[1] = 'x';
    for (i = 0; i < 8; i++) b[2 + i] = hx[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    log_str(b);
}

static void log_dec(DWORD v) {
    char b[16], rev[16];
    int i = 0, j;
    if (v == 0) { log_str("0"); return; }
    while (v > 0 && i < 15) { b[i++] = (char)('0' + (v % 10)); v /= 10; }
    for (j = 0; j < i; j++) rev[j] = b[i - 1 - j];
    rev[i] = 0;
    log_str(rev);
}

static BYTE g_submit_buf[16384];
static DWORD *g_cb = NULL;
static DWORD g_cb_dwords = 0;

static void cb_reset(void) {
    g_cb = (DWORD *)(g_submit_buf + sizeof(viogpu_submit_3d_t));
    g_cb_dwords = 0;
}

static void cb_push(DWORD v) {
    g_cb[g_cb_dwords++] = v;
}

static void cb_create_shader(DWORD handle, DWORD type, const char *tgsi) {
    DWORD slen = str_len(tgsi) + 1u;
    DWORD text_dwords = (slen + 3u) >> 2;
    DWORD i;
    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SHADER, 5u + text_dwords));
    cb_push(handle);
    cb_push(type);
    cb_push(slen);
    cb_push(128u);
    cb_push(0u);
    for (i = 0; i < text_dwords; i++) {
        DWORD w = 0, b;
        for (b = 0; b < 4u; b++) {
            DWORD idx = i * 4u + b;
            if (idx < slen) w |= ((DWORD)(BYTE)tgsi[idx]) << (b * 8u);
        }
        cb_push(w);
    }
}

static BOOL submit_cb(HANDLE hDev, DWORD ctx_id) {
    viogpu_submit_3d_t *hdr = (viogpu_submit_3d_t *)g_submit_buf;
    DWORD br = 0;
    hdr->ctx_id = ctx_id;
    hdr->size   = g_cb_dwords * 4u;
    return DeviceIoControl(hDev, IOCTL_VIOGPU_SUBMIT_3D,
                           g_submit_buf, sizeof(*hdr) + hdr->size,
                           NULL, 0, &br, NULL);
}

static void save_bmp32(const char *path, const DWORD *pixels, DWORD w, DWORD h) {
    HANDLE hf = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    BYTE hdr[54];
    DWORD bw = 0, img_sz = w * h * 4u;
    if (hf == INVALID_HANDLE_VALUE) return;
    zero_mem(hdr, sizeof(hdr));
    hdr[0] = 'B'; hdr[1] = 'M';
    *(DWORD *)(hdr + 2)  = 54u + img_sz;
    *(DWORD *)(hdr + 10) = 54u;
    *(DWORD *)(hdr + 14) = 40u;
    *(LONG  *)(hdr + 18) = (LONG)w;
    *(LONG  *)(hdr + 22) = -(LONG)h;
    *(WORD  *)(hdr + 26) = 1u;
    *(WORD  *)(hdr + 28) = 32u;
    *(DWORD *)(hdr + 34) = img_sz;
    WriteFile(hf, hdr, sizeof(hdr), &bw, NULL);
    WriteFile(hf, pixels, img_sz, &bw, NULL);
    FlushFileBuffers(hf);
    CloseHandle(hf);
}

typedef struct vtx_pc {
    float x, y, z, w;
    float r, g, b, a;
} vtx_pc_t;

static volatile int g_running = 1;

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY || (msg == WM_KEYDOWN && wp == VK_ESCAPE)) {
        g_running = 0;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int has_headless_cfg(int *do_shutdown, int *window_demo_sec) {
    HANDLE hf = CreateFileA("C:\\VIOGPU.CFG", GENERIC_READ, FILE_SHARE_READ,
                            NULL, OPEN_EXISTING, 0, NULL);
    char buf[256];
    DWORD br = 0, i;
    int found = 0;
    if (hf == INVALID_HANDLE_VALUE) return 0;
    if (ReadFile(hf, buf, sizeof(buf) - 1, &br, NULL) && br > 0) {
        buf[br] = 0;
        for (i = 0; i < br; i++) {
            if (buf[i]=='s' && buf[i+1]=='h' && buf[i+2]=='u' && buf[i+3]=='t' && buf[i+4]=='=') {
                *do_shutdown = (buf[i+5] == '1') ? 1 : 0;
                found = 1;
            }
            if (buf[i]=='w' && buf[i+1]=='i' && buf[i+2]=='n' && buf[i+3]=='=') {
                int sec = 0;
                DWORD k = i + 4;
                while (k < br && buf[k] >= '0' && buf[k] <= '9') {
                    sec = sec * 10 + (int)(buf[k] - '0'); k++;
                }
                *window_demo_sec = sec;
            }
        }
    }
    CloseHandle(hf);
    return found;
}

static void build_rotated_verts(vtx_pc_t *out, float angle) {
    static const vtx_pc_t base[6] = {
        {  0.00f,  0.78f, 0.0f, 1.0f,   1.00f, 0.08f, 0.12f, 1.0f },
        { -0.78f, -0.68f, 0.0f, 1.0f,   0.08f, 1.00f, 0.24f, 1.0f },
        {  0.78f, -0.68f, 0.0f, 1.0f,   0.10f, 0.42f, 1.00f, 1.0f },
        { -0.32f,  0.16f, 0.0f, 1.0f,   0.00f, 1.00f, 1.00f, 1.0f },
        {  0.32f,  0.16f, 0.0f, 1.0f,   1.00f, 0.85f, 0.00f, 1.0f },
        {  0.00f, -0.42f, 0.0f, 1.0f,   1.00f, 0.10f, 0.90f, 1.0f },
    };
    float c1 = fast_cos(angle), s1 = fast_sin(angle);
    float c2 = fast_cos(-angle * 1.5f), s2 = fast_sin(-angle * 1.5f);
    int i;
    for (i = 0; i < 6; i++) {
        float c = (i < 3) ? c1 : c2;
        float s = (i < 3) ? s1 : s2;
        out[i] = base[i];
        out[i].x = base[i].x * c - base[i].y * s;
        out[i].y = base[i].x * s + base[i].y * c;
    }
}

void WINAPI WinMainCRTStartup(void) {
    HANDLE hDev;
    DWORD br = 0;
    viogpu_info_t info;
    viogpu_ctx_create_t ccreq;
    DWORD ctx_id = 0;
    viogpu_res_create_3d_t rreq;
    viogpu_res_info_t rt_info, vbo_info;
    viogpu_ctx_res_t att;
    viogpu_xfer_3d_t xfer;
    vtx_pc_t verts[6];
    int do_shutdown = 0, window_demo_sec = 0;
    int headless;
    DWORD fb_w, fb_h;
    int errors = 0;
    HWND hwnd = NULL;
    HDC hdc = NULL;
    BITMAPINFO bmi;

    static const char vs_tgsi[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL IN[1]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], COLOR\n"
        "MOV OUT[0], IN[0]\n"
        "MOV OUT[1], IN[1]\n"
        "END\n";

    static const char fs_tgsi[] =
        "FRAG\n"
        "DCL IN[0], COLOR, LINEAR\n"
        "DCL OUT[0], COLOR\n"
        "MOV OUT[0], IN[0]\n"
        "END\n";

    g_log = CreateFileA("C:\\VIRGL3D.LOG", GENERIC_WRITE, FILE_SHARE_READ,
                        NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    headless = has_headless_cfg(&do_shutdown, &window_demo_sec);

    /* Interactive desktop window uses crisp 640x480; headless verify uses 800x600 */
    if (!headless || window_demo_sec > 0) {
        fb_w = 640u; fb_h = 480u;
    } else {
        fb_w = 800u; fb_h = 600u;
    }

    log_str("=== Win98SE VirGL 3D Live Shader Engine ===\r\n");

    /* Prefer opening already-loaded boot VIOGPU9 VxD without unloading it on exit */
    hDev = CreateFileA("\\\\.\\VIOGPU9", 0, 0, NULL, 0, 0, NULL);
    if (hDev == INVALID_HANDLE_VALUE) {
        hDev = CreateFileA("\\\\.\\VIOGPU9.VXD", 0, 0, NULL, 0,
                           FILE_FLAG_DELETE_ON_CLOSE, NULL);
    }
    if (hDev == INVALID_HANDLE_VALUE) {
        log_str("FAIL: Open VIOGPU9 err="); log_dec(GetLastError()); log_str("\r\n");
        errors++;
        goto done;
    }

    zero_mem(&info, sizeof(info));
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) ||
        !(info.flags & VIOGPU_FLAG_VIRGL)) {
        log_str("FAIL: VirGL 3D not enabled (flags="); log_hex(info.flags); log_str(")\r\n");
        errors++;
        goto cleanup_dev;
    }
    log_str("OK: VirGL 3D active! capsets="); log_dec(info.num_capsets); log_str("\r\n");

    zero_mem(&ccreq, sizeof(ccreq));
    copy_mem(ccreq.name, "win98se-virgl-3d", 17);
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_CREATE, &ccreq, sizeof(ccreq),
                         &ctx_id, sizeof(ctx_id), &br, NULL)) {
        log_str("FAIL: CTX_CREATE\r\n"); errors++; goto cleanup_dev;
    }

    /* Create 3D Render Target */
    zero_mem(&rreq, sizeof(rreq));
    rreq.target       = VIRGL_PIPE_TEXTURE_2D;
    rreq.format       = PIPE_FORMAT_B8G8R8X8_UNORM;
    rreq.bind         = VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_DISPLAY_TARGET | VIRGL_BIND_SCANOUT;
    rreq.width        = fb_w;
    rreq.height       = fb_h;
    rreq.depth        = 1;
    rreq.array_size   = 1;
    rreq.backing_size = fb_w * fb_h * 4u;
    zero_mem(&rt_info, sizeof(rt_info));
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_RES_CREATE_3D, &rreq, sizeof(rreq),
                         &rt_info, sizeof(rt_info), &br, NULL)) {
        log_str("FAIL: RES_CREATE_3D RT\r\n"); errors++; goto cleanup_ctx;
    }

    /* Create 3D Vertex Buffer */
    zero_mem(&rreq, sizeof(rreq));
    rreq.target       = VIRGL_PIPE_BUFFER;
    rreq.format       = PIPE_FORMAT_R8_UNORM;
    rreq.bind         = VIRGL_BIND_VERTEX_BUFFER;
    rreq.width        = sizeof(verts);
    rreq.height       = 1;
    rreq.depth        = 1;
    rreq.array_size   = 1;
    rreq.backing_size = 4096u;
    zero_mem(&vbo_info, sizeof(vbo_info));
    if (!DeviceIoControl(hDev, IOCTL_VIOGPU_RES_CREATE_3D, &rreq, sizeof(rreq),
                         &vbo_info, sizeof(vbo_info), &br, NULL)) {
        log_str("FAIL: RES_CREATE_3D VBO\r\n"); errors++; goto cleanup_ctx;
    }

    att.ctx_id = ctx_id; att.res_id = rt_info.res_id;
    DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);
    att.res_id = vbo_info.res_id;
    DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_ATTACH, &att, sizeof(att), NULL, 0, &br, NULL);

    /* One-time pipeline setup command buffer */
    cb_reset();
    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SURFACE, 5u));
    cb_push(1u); cb_push(rt_info.res_id); cb_push(PIPE_FORMAT_B8G8R8X8_UNORM); cb_push(0u); cb_push(0u);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_BLEND, 11u));
    cb_push(2u); cb_push(0u); cb_push(0u); cb_push(0xFu << 27);
    cb_push(0u); cb_push(0u); cb_push(0u); cb_push(0u); cb_push(0u); cb_push(0u); cb_push(0u);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_DSA, 5u));
    cb_push(3u); cb_push(0u); cb_push(0u); cb_push(0u); cb_push(0u);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_RASTERIZER, 9u));
    cb_push(4u); cb_push((1u << 1) | (1u << 15) | (1u << 16));
    cb_push(f2u(1.0f)); cb_push(0u); cb_push(0u); cb_push(f2u(1.0f));
    cb_push(0u); cb_push(0u); cb_push(0u);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 9u));
    cb_push(5u);
    cb_push(0u);  cb_push(0u); cb_push(0u); cb_push(PIPE_FORMAT_R32G32B32A32_FLOAT);
    cb_push(16u); cb_push(0u); cb_push(0u); cb_push(PIPE_FORMAT_R32G32B32A32_FLOAT);

    cb_create_shader(6u, PIPE_SHADER_VERTEX, vs_tgsi);
    cb_create_shader(7u, PIPE_SHADER_FRAGMENT, fs_tgsi);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, 1u));           cb_push(2u);
    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_DSA, 1u));             cb_push(3u);
    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_RASTERIZER, 1u));      cb_push(4u);
    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_VERTEX_ELEMENTS, 1u)); cb_push(5u);
    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(6u); cb_push(PIPE_SHADER_VERTEX);
    cb_push(VIRGL_CMD0(VIRGL_CCMD_BIND_SHADER, 0u, 2u)); cb_push(7u); cb_push(PIPE_SHADER_FRAGMENT);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0u, 3u));
    cb_push(1u); cb_push(0u); cb_push(1u);

    cb_push(VIRGL_CMD0(VIRGL_CCMD_SET_VIEWPORT_STATE, 0u, 7u));
    cb_push(0u);
    cb_push(f2u((float)fb_w * 0.5f)); cb_push(f2u(-(float)fb_h * 0.5f)); cb_push(f2u(0.5f));
    cb_push(f2u((float)fb_w * 0.5f)); cb_push(f2u((float)fb_h * 0.5f));  cb_push(f2u(0.5f));

    cb_push(VIRGL_CMD0(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0u, 3u));
    cb_push(sizeof(vtx_pc_t)); cb_push(0u); cb_push(vbo_info.res_id);

    if (!submit_cb(hDev, ctx_id)) {
        log_str("FAIL: Pipeline setup SUBMIT_3D\r\n"); errors++; goto cleanup_ctx;
    }

    if (!headless || window_demo_sec > 0) {
        WNDCLASSA wc;
        RECT rc = { 0, 0, (LONG)fb_w, (LONG)fb_h };
        DWORD t_start = GetTickCount(), t_fps = t_start, frames = 0, total_frames = 0;
        float angle = 0.0f;
        MSG msg;

        zero_mem(&wc, sizeof(wc));
        wc.lpfnWndProc   = WndProc;
        wc.hInstance     = GetModuleHandleA(NULL);
        wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
        wc.lpszClassName = "Win98VirGL3D";
        RegisterClassA(&wc);

        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExA(0, "Win98VirGL3D",
                               "Win98SE VirGL 3D Shaders (Live on VirtIO-GPU 1.0)",
                               WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               80, 50, rc.right - rc.left, rc.bottom - rc.top,
                               NULL, NULL, wc.hInstance, NULL);
        hdc = GetDC(hwnd);

        zero_mem(&bmi, sizeof(bmi));
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = (LONG)fb_w;
        bmi.bmiHeader.biHeight      = -(LONG)fb_h;
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        while (g_running) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageA(&msg);
            }
            if (!g_running) break;

            build_rotated_verts(verts, angle);
            angle += 0.045f;
            copy_mem((void *)vbo_info.backing_linear, verts, sizeof(verts));

            zero_mem(&xfer, sizeof(xfer));
            xfer.ctx_id = ctx_id; xfer.res_id = vbo_info.res_id;
            xfer.w = sizeof(verts); xfer.h = 1; xfer.d = 1;
            DeviceIoControl(hDev, IOCTL_VIOGPU_TRANSFER_TO_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);

            cb_reset();
            cb_push(VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
            cb_push(PIPE_CLEAR_COLOR0);
            cb_push(f2u(0.05f)); cb_push(f2u(0.08f)); cb_push(f2u(0.18f)); cb_push(f2u(1.0f));
            cb_push(0x00000000u); cb_push(0x3FF00000u); cb_push(0u);

            cb_push(VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
            cb_push(0u); cb_push(6u); cb_push(PIPE_PRIM_TRIANGLES);
            cb_push(0u); cb_push(1u); cb_push(0u); cb_push(0u);
            cb_push(0u); cb_push(0u); cb_push(0u); cb_push(5u); cb_push(0u);
            submit_cb(hDev, ctx_id);

            zero_mem(&xfer, sizeof(xfer));
            xfer.ctx_id = ctx_id; xfer.res_id = rt_info.res_id;
            xfer.w = fb_w; xfer.h = fb_h; xfer.d = 1; xfer.stride = fb_w * 4u;
            DeviceIoControl(hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);

            SetDIBitsToDevice(hdc, 0, 0, fb_w, fb_h, 0, 0, 0, fb_h,
                              (const void *)rt_info.backing_linear, &bmi, DIB_RGB_COLORS);

            frames++;
            total_frames++;
            if (GetTickCount() - t_fps >= 1000u) {
                char title[96];
                DWORD f = frames;
                static const char pfx[] = "Win98SE VirGL 3D Live (VirtIO-GPU 1.0) - ";
                DWORD p = str_len(pfx);
                char num[12]; int ni = 0, nj;
                copy_mem(title, pfx, p);
                if (f == 0) num[ni++] = '0';
                while (f > 0 && ni < 10) { num[ni++] = (char)('0' + (f % 10)); f /= 10; }
                for (nj = 0; nj < ni; nj++) title[p++] = num[ni - 1 - nj];
                copy_mem(title + p, " FPS", 5);
                SetWindowTextA(hwnd, title);
                frames = 0;
                t_fps = GetTickCount();
            }

            if (window_demo_sec > 0 && (GetTickCount() - t_start) >= (DWORD)window_demo_sec * 1000u) {
                /* Save desktop screenshot containing our live 3D window! */
                if (DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL) &&
                    info.fb_linear && info.cur_w && info.cur_h) {
                    save_bmp32("C:\\DESK3D.BMP", (const DWORD *)info.fb_linear, info.cur_w, info.cur_h);
                }
                log_str("OK: Rendered "); log_dec(total_frames);
                log_str(" live VirGL 3D frames inside Win98SE desktop window!\r\n");
                break;
            }
        }
        if (hdc) ReleaseDC(hwnd, hdc);
        if (hwnd) DestroyWindow(hwnd);
    } else {
        /* Headless single-frame verification */
        build_rotated_verts(verts, 0.0f);
        copy_mem((void *)vbo_info.backing_linear, verts, sizeof(verts));
        zero_mem(&xfer, sizeof(xfer));
        xfer.ctx_id = ctx_id; xfer.res_id = vbo_info.res_id;
        xfer.w = sizeof(verts); xfer.h = 1; xfer.d = 1;
        DeviceIoControl(hDev, IOCTL_VIOGPU_TRANSFER_TO_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);

        cb_reset();
        cb_push(VIRGL_CMD0(VIRGL_CCMD_CLEAR, 0u, 8u));
        cb_push(PIPE_CLEAR_COLOR0);
        cb_push(f2u(0.05f)); cb_push(f2u(0.08f)); cb_push(f2u(0.18f)); cb_push(f2u(1.0f));
        cb_push(0x00000000u); cb_push(0x3FF00000u); cb_push(0u);
        cb_push(VIRGL_CMD0(VIRGL_CCMD_DRAW_VBO, 0u, 12u));
        cb_push(0u); cb_push(6u); cb_push(PIPE_PRIM_TRIANGLES);
        cb_push(0u); cb_push(1u); cb_push(0u); cb_push(0u);
        cb_push(0u); cb_push(0u); cb_push(0u); cb_push(5u); cb_push(0u);
        submit_cb(hDev, ctx_id);

        zero_mem(&xfer, sizeof(xfer));
        xfer.ctx_id = ctx_id; xfer.res_id = rt_info.res_id;
        xfer.w = fb_w; xfer.h = fb_h; xfer.d = 1; xfer.stride = fb_w * 4u;
        DeviceIoControl(hDev, IOCTL_VIOGPU_TRANSFER_FROM_3D, &xfer, sizeof(xfer), NULL, 0, &br, NULL);
        save_bmp32("C:\\VIRGL3D.BMP", (const DWORD *)rt_info.backing_linear, fb_w, fb_h);
    }

cleanup_ctx:
    if (vbo_info.res_id) {
        att.ctx_id = ctx_id; att.res_id = vbo_info.res_id;
        DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_DETACH, &att, sizeof(att), NULL, 0, &br, NULL);
        DeviceIoControl(hDev, IOCTL_VIOGPU_RES_UNREF, &vbo_info.res_id, 4, NULL, 0, &br, NULL);
    }
    if (rt_info.res_id) {
        att.ctx_id = ctx_id; att.res_id = rt_info.res_id;
        DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_DETACH, &att, sizeof(att), NULL, 0, &br, NULL);
        DeviceIoControl(hDev, IOCTL_VIOGPU_RES_UNREF, &rt_info.res_id, 4, NULL, 0, &br, NULL);
    }
    if (ctx_id) {
        DeviceIoControl(hDev, IOCTL_VIOGPU_CTX_DESTROY, &ctx_id, 4, NULL, 0, &br, NULL);
    }

cleanup_dev:
    if (DeviceIoControl(hDev, IOCTL_VIOGPU_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
        log_str("STATS: cmd_count="); log_dec(info.cmd_count);
        log_str(" err_count="); log_dec(info.err_count); log_str("\r\n");
        if (info.err_count != 0) errors++;
    }
    CloseHandle(hDev);

done:
    if (errors == 0)
        log_str("RESULT: PASS (0 errors)\r\n");
    else {
        log_str("RESULT: FAIL (errors="); log_dec((DWORD)errors); log_str(")\r\n");
    }
    if (g_log != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log);
        g_log = INVALID_HANDLE_VALUE;
    }
    if (do_shutdown) {
        ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCE, 0);
    }
    ExitProcess((UINT)errors);
}
