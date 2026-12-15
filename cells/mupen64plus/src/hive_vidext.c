/*
 * hive_vidext.c - the core's "video extension" (VidExt_*), implemented with EGL on the window Hive
 * hands over through set_surface(). A video plugin such as GLideN64 asks the core for a GL context
 * through these functions; upstream they live in vidext.c on top of SDL, which this cell does not have.
 *
 * Threads: hive_vidext_set_window() runs on Hive's emulation thread; everything else runs on the
 * core's thread, which owns the GL context. The two meet through a window pointer and a generation
 * counter: the core thread notices at the next swap that the window changed and rebinds by itself,
 * so no EGL call is ever made from the other thread.
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/native_window.h>
#include <pthread.h>
#include <string.h>

#define M64P_CORE_PROTOTYPES 1
#include "api/m64p_frontend.h"
#include "api/m64p_types.h"
#include "api/m64p_vidext.h"
#include "hive_plugins.h"

static struct {
    pthread_mutex_t lock;
    ANativeWindow *win; /* our own reference to the host's window */
    unsigned gen;       /* bumped whenever win changes */
    EGLDisplay dpy;
    EGLContext ctx;
    EGLConfig cfg;
    EGLSurface surf;    /* window surface, or a 1x1 pbuffer while there is no window */
    int surf_is_window;
    unsigned surf_gen;
} V = { .lock = PTHREAD_MUTEX_INITIALIZER };

void hive_vidext_set_window(void *window) {
    pthread_mutex_lock(&V.lock);
    if (V.win) ANativeWindow_release(V.win);
    V.win = window;
    if (window) ANativeWindow_acquire(window);
    V.gen++;
    pthread_mutex_unlock(&V.lock);
}

int hive_vidext_window_size(int *w, int *h) {
    pthread_mutex_lock(&V.lock);
    int ok = V.win != NULL;
    if (ok) {
        *w = ANativeWindow_getWidth(V.win);
        *h = ANativeWindow_getHeight(V.win);
    }
    pthread_mutex_unlock(&V.lock);
    return ok;
}

/* Core thread. Makes the context current on the host's window, or on a pbuffer if there is none. */
static int bind_surface(void) {
    pthread_mutex_lock(&V.lock);
    ANativeWindow *w = V.win;
    unsigned gen = V.gen;
    if (w) ANativeWindow_acquire(w);
    pthread_mutex_unlock(&V.lock);

    EGLSurface s = EGL_NO_SURFACE;
    int is_win = 0;
    if (w) {
        s = eglCreateWindowSurface(V.dpy, V.cfg, w, NULL);
        is_win = s != EGL_NO_SURFACE;
        ANativeWindow_release(w);
    }
    if (!is_win) {
        const EGLint pb[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
        s = eglCreatePbufferSurface(V.dpy, V.cfg, pb);
    }
    if (s == EGL_NO_SURFACE || !eglMakeCurrent(V.dpy, s, s, V.ctx)) {
        if (s != EGL_NO_SURFACE) eglDestroySurface(V.dpy, s);
        return 0;
    }
    if (V.surf != EGL_NO_SURFACE) eglDestroySurface(V.dpy, V.surf);
    V.surf = s;
    V.surf_is_window = is_win;
    V.surf_gen = gen;
    eglSwapInterval(V.dpy, 0); /* Hive paces the frames with the audio clock */
    return 1;
}

static m64p_error vx_Init(void) {
    V.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (V.dpy == EGL_NO_DISPLAY || !eglInitialize(V.dpy, NULL, NULL)) return M64ERR_SYSTEM_FAIL;
    return M64ERR_SUCCESS;
}

static m64p_error vx_Quit(void) {
    if (V.dpy == EGL_NO_DISPLAY || !V.dpy) return M64ERR_SUCCESS;
    eglMakeCurrent(V.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (V.surf != EGL_NO_SURFACE) eglDestroySurface(V.dpy, V.surf);
    if (V.ctx != EGL_NO_CONTEXT) eglDestroyContext(V.dpy, V.ctx);
    V.surf = EGL_NO_SURFACE;
    V.ctx = EGL_NO_CONTEXT;
    return M64ERR_SUCCESS;
}

static m64p_error vx_SetVideoMode(int width, int height, int bpp, int mode, int flags) {
    (void) width; (void) height; (void) bpp; (void) mode; (void) flags; /* the window decides the size */
    if (V.ctx != EGL_NO_CONTEXT) return M64ERR_SUCCESS;
    const EGLint cfg_attr[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_NONE,
    };
    EGLint n = 0;
    if (!eglChooseConfig(V.dpy, cfg_attr, &V.cfg, 1, &n) || n < 1) return M64ERR_SYSTEM_FAIL;
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    V.ctx = eglCreateContext(V.dpy, V.cfg, EGL_NO_CONTEXT, ctx_attr);
    if (V.ctx == EGL_NO_CONTEXT || !bind_surface()) return M64ERR_SYSTEM_FAIL;
    return M64ERR_SUCCESS;
}

static m64p_error vx_SetVideoModeWithRate(int w, int h, int rate, int bpp, int mode, int flags) {
    (void) rate;
    return vx_SetVideoMode(w, h, bpp, mode, flags);
}

static m64p_error vx_GL_SwapBuffers(void) {
    pthread_mutex_lock(&V.lock);
    unsigned gen = V.gen;
    pthread_mutex_unlock(&V.lock);
    if (V.surf == EGL_NO_SURFACE || gen != V.surf_gen) bind_surface();
    if (!V.surf_is_window) return M64ERR_SUCCESS; /* no window: nothing to show */
    if (!eglSwapBuffers(V.dpy, V.surf)) V.surf_gen = gen - 1; /* shortcut: any failure rebinds at the next swap */
    return M64ERR_SUCCESS;
}

static m64p_function vx_GL_GetProcAddress(const char *name) {
    return (m64p_function) eglGetProcAddress(name);
}

/* Attributes are only hints for a window system; the config above is what this cell needs. */
static m64p_error vx_GL_SetAttribute(m64p_GLattr attr, int value) { (void) attr; (void) value; return M64ERR_SUCCESS; }
static m64p_error vx_GL_GetAttribute(m64p_GLattr attr, int *value) { (void) attr; if (value) *value = 0; return M64ERR_SUCCESS; }
static uint32_t vx_GL_GetDefaultFramebuffer(void) { return 0; }
static m64p_error vx_SetCaption(const char *title) { (void) title; return M64ERR_SUCCESS; }
static m64p_error vx_ToggleFullScreen(void) { return M64ERR_UNSUPPORTED; }
static m64p_error vx_ResizeWindow(int w, int h) { (void) w; (void) h; return M64ERR_SUCCESS; }
static m64p_error vx_ListFullscreenModes(m64p_2d_size *sizes, int *count) { (void) sizes; (void) count; return M64ERR_UNSUPPORTED; }
static m64p_error vx_ListFullscreenRates(m64p_2d_size size, int *count, int *rates) { (void) size; (void) count; (void) rates; return M64ERR_UNSUPPORTED; }

/* The core's VidExt_* (core_stubs.c) forward to these once they are installed. */
m64p_error hive_vidext_install(void) {
    static m64p_video_extension_functions f = {
        17, vx_Init, vx_Quit, vx_ListFullscreenModes, vx_ListFullscreenRates, vx_SetVideoMode, vx_SetVideoModeWithRate,
        vx_GL_GetProcAddress, vx_GL_SetAttribute, vx_GL_GetAttribute, vx_GL_SwapBuffers, vx_SetCaption,
        vx_ToggleFullScreen, vx_ResizeWindow, vx_GL_GetDefaultFramebuffer, NULL, NULL, NULL,
    };
    return CoreOverrideVidExt(&f);
}