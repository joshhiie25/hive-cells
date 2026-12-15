/*
 * Replacements for the core files that only make sense with SDL windows, SDL events or libpng:
 * main/eventloop.c, main/screenshot.c, api/vidext.c. Keys and screenshots are not supported;
 * the video extension just forwards to whatever the cell installs with CoreOverrideVidExt().
 */
#include <stddef.h>

#include "api/m64p_types.h"
#include "api/m64p_vidext.h"
#include "api/vidext.h"
#include "main/eventloop.h"
#include "main/screenshot.h"

/* ---- eventloop.h ---- */
int event_set_core_defaults(void) { return 1; } /* true = ok (main_set_core_defaults() returns it as is) */
void event_initialize(void) {}
void event_sdl_keydown(int keysym, int keymod) { (void) keysym; (void) keymod; }
void event_sdl_keyup(int keysym, int keymod) { (void) keysym; (void) keymod; }
int event_gameshark_active(void) { return 0; }
void event_set_gameshark(int active) { (void) active; }

/* ---- screenshot.h ---- */
void ScreenshotRomOpen(void) {}
void TakeScreenshot(int iFrameNumber) { (void) iFrameNumber; }

/* ---- vidext.h ---- */
static m64p_video_extension_functions ext;
static int have_ext;
static int video_running;

m64p_error OverrideVideoFunctions(m64p_video_extension_functions *f) {
    if (f == NULL) {
        have_ext = 0;
        return M64ERR_SUCCESS;
    }
    if (f->Functions < 11) return M64ERR_INPUT_INVALID;
    ext = *f;
    have_ext = 1;
    return M64ERR_SUCCESS;
}
int VidExt_InFullscreenMode(void) { return 0; }
int VidExt_VideoRunning(void) { return video_running; }

#define NEED(field) (have_ext && ext.field)

m64p_error VidExt_Init(void) { return NEED(VidExtFuncInit) ? ext.VidExtFuncInit() : M64ERR_UNSUPPORTED; }
m64p_error VidExt_InitWithRenderMode(m64p_render_mode m) {
    return NEED(VidExtFuncInitWithRenderMode) ? ext.VidExtFuncInitWithRenderMode(m) : VidExt_Init();
}
m64p_error VidExt_Quit(void) {
    video_running = 0;
    return NEED(VidExtFuncQuit) ? ext.VidExtFuncQuit() : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_ListFullscreenModes(m64p_2d_size *s, int *n) {
    return NEED(VidExtFuncListModes) ? ext.VidExtFuncListModes(s, n) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_ListFullscreenRates(m64p_2d_size s, int *n, int *r) {
    return NEED(VidExtFuncListRates) ? ext.VidExtFuncListRates(s, n, r) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_SetVideoMode(int w, int h, int bpp, m64p_video_mode mode, m64p_video_flags flags) {
    if (!NEED(VidExtFuncSetMode)) return M64ERR_UNSUPPORTED;
    m64p_error e = ext.VidExtFuncSetMode(w, h, bpp, mode, flags);
    video_running = (e == M64ERR_SUCCESS);
    return e;
}
m64p_error VidExt_SetVideoModeWithRate(int w, int h, int rate, int bpp, m64p_video_mode mode, m64p_video_flags flags) {
    if (!NEED(VidExtFuncSetModeWithRate)) return VidExt_SetVideoMode(w, h, bpp, mode, flags);
    m64p_error e = ext.VidExtFuncSetModeWithRate(w, h, rate, bpp, mode, flags);
    video_running = (e == M64ERR_SUCCESS);
    return e;
}
m64p_error VidExt_ResizeWindow(int w, int h) {
    return NEED(VidExtFuncResizeWindow) ? ext.VidExtFuncResizeWindow(w, h) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_SetCaption(const char *c) {
    return NEED(VidExtFuncSetCaption) ? ext.VidExtFuncSetCaption(c) : M64ERR_SUCCESS;
}
m64p_error VidExt_ToggleFullScreen(void) { return M64ERR_UNSUPPORTED; }
m64p_function VidExt_GL_GetProcAddress(const char *n) { return NEED(VidExtFuncGLGetProc) ? ext.VidExtFuncGLGetProc(n) : NULL; }
m64p_error VidExt_GL_SetAttribute(m64p_GLattr a, int v) {
    return NEED(VidExtFuncGLSetAttr) ? ext.VidExtFuncGLSetAttr(a, v) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_GL_GetAttribute(m64p_GLattr a, int *v) {
    return NEED(VidExtFuncGLGetAttr) ? ext.VidExtFuncGLGetAttr(a, v) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_GL_SwapBuffers(void) {
    return NEED(VidExtFuncGLSwapBuf) ? ext.VidExtFuncGLSwapBuf() : M64ERR_UNSUPPORTED;
}
uint32_t VidExt_GL_GetDefaultFramebuffer(void) {
    return NEED(VidExtFuncGLGetDefaultFramebuffer) ? ext.VidExtFuncGLGetDefaultFramebuffer() : 0;
}
m64p_error VidExt_VK_GetSurface(void **s, void *i) {
    return NEED(VidExtFuncVKGetSurface) ? ext.VidExtFuncVKGetSurface(s, i) : M64ERR_UNSUPPORTED;
}
m64p_error VidExt_VK_GetInstanceExtensions(const char **e[], uint32_t *n) {
    return NEED(VidExtFuncVKGetInstanceExtensions) ? ext.VidExtFuncVKGetInstanceExtensions(e, n) : M64ERR_UNSUPPORTED;
}