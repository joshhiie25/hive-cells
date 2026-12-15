/*
 * surface_cell.c - throwaway cell that draws by itself (HIVE_VIDEO_SURFACE) with EGL + GLES2.
 * It exists only to prove Hive's surface mode before the N64 cell needs it: a square moves over
 * a colour that cycles, turns white while A is held, and the cell pushes 1/60 s of silence per
 * frame so the audio clock paces the loop. Not a real cell: it is never published.
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <android/native_window.h>
#include <stdio.h>
#include <string.h>

#include "hive_abi.h"

#define W 640
#define H 480

static hive_host host_copy; /* the host struct is only valid during init(): keep a copy */
static const hive_host *host = &host_copy;
static EGLDisplay dpy = EGL_NO_DISPLAY;
static EGLContext ctx = EGL_NO_CONTEXT;
static EGLSurface surf = EGL_NO_SURFACE;
static int sw, sh;
static unsigned frame, pad_buttons;

static void say(hive_log_level l, const char *fmt, int a, int b) {
    char m[160];
    snprintf(m, sizeof m, fmt, a, b);
    host->log(host->user, l, m);
}

static void teardown(void) {
    if (dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
        if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
        eglTerminate(dpy);
    }
    dpy = EGL_NO_DISPLAY;
    ctx = EGL_NO_CONTEXT;
    surf = EGL_NO_SURFACE;
}

static hive_result s_init(const hive_host *h, const hive_init_params *p) {
    (void) p;
    host_copy = *h;
    return HIVE_OK;
}

static hive_result s_load(const hive_content *c) {
    (void) c;
    frame = 0;
    return HIVE_OK;
}

static hive_result s_av(hive_av_info *out) {
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SURFACE;
    out->base_width = W;
    out->base_height = H;
    out->fps = 60.0;
    out->sample_rate = 48000.0;
    return HIVE_OK;
}

static hive_result s_surface(const hive_surface *s) {
    teardown(); /* new window, resized window or lost window: always start clean */
    if (s->type != HIVE_SURFACE_ANDROID_NATIVE_WINDOW) {
        say(HIVE_LOG_INFO, "surface lost%d%d", 0, 0);
        return HIVE_OK;
    }
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major, minor;
    if (!eglInitialize(dpy, &major, &minor)) return HIVE_ERR_INTERNAL;
    const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) return HIVE_ERR_INTERNAL;
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType) s->handle, NULL);
    if (ctx == EGL_NO_CONTEXT || surf == EGL_NO_SURFACE || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        teardown();
        return HIVE_ERR_INTERNAL;
    }
    sw = (int) s->width;
    sh = (int) s->height;
    say(HIVE_LOG_INFO, "surface %dx%d with EGL/GLES2", sw, sh);
    return HIVE_OK;
}

static hive_result s_run(void) {
    if (surf != EGL_NO_SURFACE) {
        float t = (float) (frame % 240) / 240.0f;
        glViewport(0, 0, sw, sh);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(t, 0.25f, 1.0f - t, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        int box = sh / 5;
        glEnable(GL_SCISSOR_TEST);
        glScissor((int) ((sw - box) * t), (sh - box) / 2, box, box);
        if (pad_buttons & HIVE_BTN_A) glClearColor(1, 1, 1, 1); else glClearColor(0.1f, 0.9f, 0.3f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        eglSwapBuffers(dpy, surf);
    }
    static int16_t silence[800 * 2];
    host->audio_push(host->user, silence, 800);
    frame++;
    return HIVE_OK;
}

static void s_pad(uint32_t port, const hive_pad_state *p) {
    if (port == 0) pad_buttons = p->buttons;
}

static hive_result s_unsupported(const char *path) { (void) path; return HIVE_ERR_UNSUPPORTED; }
static hive_result s_reset(void) { frame = 0; return HIVE_OK; }
static hive_result s_flush(void) { return HIVE_OK; }
static void s_unload(void) { teardown(); }
static void s_shutdown(void) { teardown(); }

static const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "surface_test", "0.0.0",
    s_init, s_load, s_av, s_surface, s_run, s_pad, s_unsupported, s_unsupported, NULL, NULL, s_reset, s_flush, s_unload, s_shutdown,
};

HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t v) { return v == HIVE_ABI_VERSION ? &API : NULL; }