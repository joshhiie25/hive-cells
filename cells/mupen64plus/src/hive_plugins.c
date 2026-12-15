/*
 * hive_plugins.c - the plugin side of the N64 cell.
 *
 *  - osal_dynlib_getproc(): replaces the core's dlsym wrapper. A "library handle" is just a
 *    table of {name, function}, so the core, rsp-hle and the two plugins below all live in one .so.
 *  - audio plugin: converts the AI DMA buffer to 48 kHz stereo int16 and queues it; run_frame()
 *    hands the queue to the host.
 *  - input plugin: controller 1, fed from set_pad().
 * - video: the core's dummy video functions, plus a hook on UpdateScreen (called at every vertical
 *    interrupt) that the adapter uses as the frame clock. new_frame() is not usable for that: the core
 *    only calls it when the game submits a display list. Milestone 3 puts GLideN64 behind the same hook.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

#define M64P_CORE_PROTOTYPES 1
#include "api/m64p_common.h"
#include "api/m64p_config.h"
#include "api/m64p_frontend.h"
#include "api/m64p_plugin.h"
#include "api/m64p_types.h"
#include "hive_abi.h"
#include "hive_plugins.h"
#include "plugin/dummy_video.h"

typedef struct { const char *name; void *fn; } sym;
typedef struct { const sym *syms; } lib;

/* ---- rsp-hle (compiled with -DPluginStartup=rsp_PluginStartup etc.) ---- */
extern m64p_error rsp_PluginStartup(m64p_dynlib_handle, void *, void (*)(void *, int, const char *));
extern m64p_error rsp_PluginShutdown(void);
extern m64p_error rsp_PluginGetVersion(m64p_plugin_type *, int *, int *, const char **, int *);
extern unsigned int rsp_DoRspCycles(unsigned int);
extern void rsp_InitiateRSP(RSP_INFO, unsigned int *);
extern void rsp_RomClosed(void);

/* ---- audio ---- */
#define OUT_RATE 48000u
#define QUEUE_FRAMES 16384u /* shortcut: a queue that fills up drops the newest samples */
static struct {
    AUDIO_INFO info;
    unsigned in_rate;
    int16_t q[QUEUE_FRAMES * 2];
    size_t head, count;
    double pos;          /* fractional read position in the input, in input frames */
    int16_t prev[2];
    pthread_mutex_t lock;
} A = { .in_rate = 33600, .lock = PTHREAD_MUTEX_INITIALIZER };

static m64p_error a_startup(m64p_dynlib_handle h, void *c, void (*d)(void *, int, const char *)) { (void) h; (void) c; (void) d; return M64ERR_SUCCESS; }
static m64p_error a_shutdown(void) { return M64ERR_SUCCESS; }
static m64p_error a_version(m64p_plugin_type *t, int *v, int *api, const char **name, int *cap) {
    if (t) *t = M64PLUGIN_AUDIO;
    if (v) *v = 0x010000;
    if (api) *api = 0x020000;
    if (name) *name = "Hive audio";
    if (cap) *cap = 0;
    return M64ERR_SUCCESS;
}
static int a_init(AUDIO_INFO info) { A.info = info; return 1; }
static int a_rom_open(void) { hive_audio_reset(); return 1; }
static void a_rom_closed(void) {}
static void a_dacrate(int system_type) {
    /* VI clock of NTSC, PAL and MPAL consoles */
    static const unsigned clock[3] = { 48681812u, 49656530u, 48628316u };
    if (!A.info.AI_DACRATE_REG) return;
    unsigned dac = *A.info.AI_DACRATE_REG + 1u;
    A.in_rate = clock[system_type >= 0 && system_type < 3 ? system_type : 0] / dac;
    if (A.in_rate < 4000u) A.in_rate = 4000u;
}
static void a_push(int16_t l, int16_t r) {
    if (A.count < QUEUE_FRAMES) {
        size_t i = (A.head + A.count++) % QUEUE_FRAMES;
        A.q[i * 2] = l;
        A.q[i * 2 + 1] = r;
    }
}
static void a_len(void) {
    unsigned len = *A.info.AI_LEN_REG & 0x3FFF8u;
    const uint8_t *src = A.info.RDRAM + (*A.info.AI_DRAM_ADDR_REG & 0xFFFFF8u);
    /* RDRAM words are host-endian: the N64's L,R big-endian int16 pair shows up as R,L little-endian */
    pthread_mutex_lock(&A.lock);
    double step = (double) A.in_rate / (double) OUT_RATE; /* shortcut: linear resampling, no filter */
    size_t n = len / 4u;
    for (size_t i = 0; i < n; i++) {
        int16_t l, r;
        memcpy(&r, src + i * 4u, 2);
        memcpy(&l, src + i * 4u + 2u, 2);
        while (A.pos < 1.0) { /* A.pos: where the next output sample falls between the previous and this input frame */
            a_push((int16_t) (A.prev[0] + (l - A.prev[0]) * A.pos), (int16_t) (A.prev[1] + (r - A.prev[1]) * A.pos));
            A.pos += step;
        }
        A.pos -= 1.0;
        A.prev[0] = l;
        A.prev[1] = r;
    }    pthread_mutex_unlock(&A.lock);
}
static void a_alist(void) {}
static void a_speed(int p) { (void) p; }
static void a_vol_up(void) {}
static void a_vol_down(void) {}
static int a_vol_get(void) { return 100; }
static void a_vol_set(int l) { (void) l; }
static void a_vol_mute(void) {}
static const char *a_vol_str(void) { return "100%"; }

size_t hive_audio_take(int16_t *out, size_t max_frames) {
    pthread_mutex_lock(&A.lock);
    size_t n = A.count < max_frames ? A.count : max_frames;
    for (size_t i = 0; i < n; i++) {
        size_t s = (A.head + i) % QUEUE_FRAMES;
        out[i * 2] = A.q[s * 2];
        out[i * 2 + 1] = A.q[s * 2 + 1];
    }
    A.head = (A.head + n) % QUEUE_FRAMES;
    A.count -= n;
    pthread_mutex_unlock(&A.lock);
    return n;
}
void hive_audio_reset(void) {
    pthread_mutex_lock(&A.lock);
    A.head = A.count = 0;
    A.pos = 0;
    A.prev[0] = A.prev[1] = 0;
    pthread_mutex_unlock(&A.lock);
}

/* ---- input ---- */
static atomic_uint pad_buttons;
static atomic_int pad_axes[6];

void hive_input_set(uint32_t b, const int16_t axes[6]) {
    atomic_store(&pad_buttons, b);
    for (int i = 0; i < 6; i++) atomic_store(&pad_axes[i], axes ? axes[i] : 0);
}

static m64p_error i_startup(m64p_dynlib_handle h, void *c, void (*d)(void *, int, const char *)) { (void) h; (void) c; (void) d; return M64ERR_SUCCESS; }
static m64p_error i_shutdown(void) { return M64ERR_SUCCESS; }
static m64p_error i_version(m64p_plugin_type *t, int *v, int *api, const char **name, int *cap) {
    if (t) *t = M64PLUGIN_INPUT;
    if (v) *v = 0x010000;
    if (api) *api = 0x020100;
    if (name) *name = "Hive input";
    if (cap) *cap = 0;
    return M64ERR_SUCCESS;
}
static void i_init(CONTROL_INFO ci) {
    for (int i = 0; i < 4; i++) {
        ci.Controls[i].Present = i == 0;
        ci.Controls[i].RawData = 0;
        ci.Controls[i].Plugin = PLUGIN_MEMPAK;
        ci.Controls[i].Type = CONT_TYPE_STANDARD;
    }
}
static void i_command(int c, unsigned char *cmd) { (void) c; (void) cmd; }
static void i_read(int c, unsigned char *cmd) { (void) c; (void) cmd; }
static int i_rom_open(void) { return 1; }
static void i_rom_closed(void) {}
static void i_keydown(int m, int k) { (void) m; (void) k; }
static void i_render(void) {}
static int dead(int v) { return v > 8000 || v < -8000 ? v : 0; }
static void i_keys(int control, BUTTONS *k) {
    k->Value = 0;
    if (control != 0) return;
    unsigned b = atomic_load(&pad_buttons);
    /* shortcut: provisional layout. A/B as on the pad, Z on ZL/ZR, C buttons on X/Y/SELECT/L3, d-pad as is. */
    k->A_BUTTON = !!(b & HIVE_BTN_A);
    k->B_BUTTON = !!(b & HIVE_BTN_B);
    k->START_BUTTON = !!(b & HIVE_BTN_START);
    k->Z_TRIG = !!(b & (HIVE_BTN_ZL | HIVE_BTN_ZR));
    k->L_TRIG = !!(b & HIVE_BTN_L);
    k->R_TRIG = !!(b & HIVE_BTN_R);
    k->U_DPAD = !!(b & HIVE_BTN_UP);
    k->D_DPAD = !!(b & HIVE_BTN_DOWN);
    k->L_DPAD = !!(b & HIVE_BTN_LEFT);
    k->R_DPAD = !!(b & HIVE_BTN_RIGHT);
    k->U_CBUTTON = !!(b & HIVE_BTN_X);
    k->L_CBUTTON = !!(b & HIVE_BTN_Y);
    k->D_CBUTTON = !!(b & HIVE_BTN_SELECT);
    k->R_CBUTTON = !!(b & HIVE_BTN_L3);
    int x = dead(atomic_load(&pad_axes[HIVE_AXIS_LX])), y = dead(atomic_load(&pad_axes[HIVE_AXIS_LY]));
    k->X_AXIS = (signed char) (x * 80 / 32768);
    k->Y_AXIS = (signed char) (-y * 80 / 32768); /* Android's Y grows downwards */
}

/* ---- video ---- */
static void (*vi_hook)(void);
void hive_set_vi_hook(void (*hook)(void)) { vi_hook = hook; }

#ifdef HIVE_GLIDEN64
/* GLideN64, compiled in with its plugin exports renamed gl_* (see CMakeLists.txt). */
extern int gl_InitiateGFX(GFX_INFO);
extern void gl_MoveScreen(int, int), gl_ProcessDList(void), gl_ProcessRDPList(void), gl_RomClosed(void);
extern void gl_ShowCFB(void), gl_UpdateScreen(void), gl_ViStatusChanged(void), gl_ViWidthChanged(void);
extern void gl_ChangeWindow(void), gl_FBWrite(unsigned, unsigned), gl_FBRead(unsigned), gl_FBGetFrameBufferInfo(void *);
extern int gl_RomOpen(void);
extern m64p_error gl_PluginGetVersion(m64p_plugin_type *, int *, int *, const char **, int *);
extern m64p_error gl_PluginStartup(m64p_dynlib_handle, void *, void (*)(void *, int, const char *));
extern m64p_error gl_PluginShutdown(void);
extern void gl_ReadScreen2(void *, int *, int *, int), gl_SetRenderingCallback(void (*)(int)), gl_ResizeVideoOutput(int, int);
#define GFX(n) gl_##n
#define GFX_UPDATE gl_UpdateScreen
#else
#define GFX(n) dummyvideo_##n
#define GFX_UPDATE dummyvideo_UpdateScreen
#endif

static void g_update_screen(void) {
    GFX_UPDATE();
    if (vi_hook) vi_hook();
}

/* The frontend (us) is the one that starts a plugin up; the core never calls PluginStartup. */
m64p_error hive_gfx_startup(void (*log)(void *, int, const char *));
void hive_gfx_shutdown(void);

/* ---- tables ---- */
extern m64p_error VidExt_Init(void), VidExt_Quit(void);
extern m64p_error VidExt_SetVideoMode(int, int, int, m64p_video_mode, m64p_video_flags);
extern m64p_error VidExt_SetVideoModeWithRate(int, int, int, int, m64p_video_mode, m64p_video_flags);
extern m64p_error VidExt_ListFullscreenModes(m64p_2d_size *, int *);
extern m64p_error VidExt_ListFullscreenRates(m64p_2d_size, int *, int *);
extern m64p_error VidExt_SetCaption(const char *), VidExt_ToggleFullScreen(void), VidExt_ResizeWindow(int, int);
extern m64p_function VidExt_GL_GetProcAddress(const char *);
extern m64p_error VidExt_GL_SetAttribute(m64p_GLattr, int), VidExt_GL_GetAttribute(m64p_GLattr, int *), VidExt_GL_SwapBuffers(void);
extern uint32_t VidExt_GL_GetDefaultFramebuffer(void);

static const sym core_syms[] = {
    { "CoreGetAPIVersions", CoreGetAPIVersions }, { "CoreDoCommand", CoreDoCommand },
    { "PluginGetVersion", PluginGetVersion },
    { "ConfigOpenSection", ConfigOpenSection }, { "ConfigDeleteSection", ConfigDeleteSection },
    { "ConfigSetParameter", ConfigSetParameter }, { "ConfigGetParameter", ConfigGetParameter },
    { "ConfigSetDefaultInt", ConfigSetDefaultInt }, { "ConfigSetDefaultFloat", ConfigSetDefaultFloat },
    { "ConfigSetDefaultBool", ConfigSetDefaultBool }, { "ConfigSetDefaultString", ConfigSetDefaultString },
    { "ConfigGetParamInt", ConfigGetParamInt }, { "ConfigGetParamFloat", ConfigGetParamFloat },
    { "ConfigGetParamBool", ConfigGetParamBool }, { "ConfigGetParamString", ConfigGetParamString },
    { "ConfigSaveFile", ConfigSaveFile }, { "ConfigSaveSection", ConfigSaveSection },
    { "ConfigGetSharedDataFilepath", ConfigGetSharedDataFilepath }, { "ConfigGetUserConfigPath", ConfigGetUserConfigPath },
    { "ConfigGetUserDataPath", ConfigGetUserDataPath }, { "ConfigGetUserCachePath", ConfigGetUserCachePath },
    { "ConfigExternalOpen", ConfigExternalOpen }, { "ConfigExternalClose", ConfigExternalClose },
    { "ConfigExternalGetParameter", ConfigExternalGetParameter },
    { "VidExt_Init", VidExt_Init }, { "VidExt_Quit", VidExt_Quit },
    { "VidExt_ListFullscreenModes", VidExt_ListFullscreenModes }, { "VidExt_ListFullscreenRates", VidExt_ListFullscreenRates },
    { "VidExt_SetVideoMode", VidExt_SetVideoMode }, { "VidExt_SetVideoModeWithRate", VidExt_SetVideoModeWithRate },
    { "VidExt_SetCaption", VidExt_SetCaption }, { "VidExt_ToggleFullScreen", VidExt_ToggleFullScreen },
    { "VidExt_ResizeWindow", VidExt_ResizeWindow }, { "VidExt_GL_GetProcAddress", VidExt_GL_GetProcAddress },
    { "VidExt_GL_SetAttribute", VidExt_GL_SetAttribute }, { "VidExt_GL_GetAttribute", VidExt_GL_GetAttribute },
    { "VidExt_GL_SwapBuffers", VidExt_GL_SwapBuffers },
    { "VidExt_GL_GetDefaultFramebuffer", VidExt_GL_GetDefaultFramebuffer },
    { NULL, NULL },
};
static const sym rsp_syms[] = {
    { "PluginStartup", rsp_PluginStartup }, { "PluginShutdown", rsp_PluginShutdown },
    { "PluginGetVersion", rsp_PluginGetVersion }, { "DoRspCycles", rsp_DoRspCycles },
    { "InitiateRSP", rsp_InitiateRSP }, { "RomClosed", rsp_RomClosed },
    { NULL, NULL },
};
static const sym audio_syms[] = {
    { "PluginStartup", a_startup }, { "PluginShutdown", a_shutdown }, { "PluginGetVersion", a_version },
    { "AiDacrateChanged", a_dacrate }, { "AiLenChanged", a_len }, { "InitiateAudio", a_init },
    { "ProcessAList", a_alist }, { "RomOpen", a_rom_open }, { "RomClosed", a_rom_closed },
    { "SetSpeedFactor", a_speed }, { "VolumeUp", a_vol_up }, { "VolumeDown", a_vol_down },
    { "VolumeGetLevel", a_vol_get }, { "VolumeSetLevel", a_vol_set }, { "VolumeMute", a_vol_mute },
    { "VolumeGetString", a_vol_str },
    { NULL, NULL },
};
static const sym input_syms[] = {
    { "PluginStartup", i_startup }, { "PluginShutdown", i_shutdown }, { "PluginGetVersion", i_version },
    { "ControllerCommand", i_command }, { "GetKeys", i_keys }, { "InitiateControllers", i_init },
    { "ReadController", i_read }, { "RomOpen", i_rom_open }, { "RomClosed", i_rom_closed },
    { "SDL_KeyDown", i_keydown }, { "SDL_KeyUp", i_keydown }, { "RenderCallback", i_render },
    { NULL, NULL },
};
static const sym gfx_syms[] = {
    { "PluginGetVersion", GFX(PluginGetVersion) }, { "ChangeWindow", GFX(ChangeWindow) },
    { "InitiateGFX", GFX(InitiateGFX) }, { "MoveScreen", GFX(MoveScreen) },
    { "ProcessDList", GFX(ProcessDList) }, { "ProcessRDPList", GFX(ProcessRDPList) },
    { "RomClosed", GFX(RomClosed) }, { "RomOpen", GFX(RomOpen) },
    { "ShowCFB", GFX(ShowCFB) }, { "UpdateScreen", g_update_screen },
    { "ViStatusChanged", GFX(ViStatusChanged) }, { "ViWidthChanged", GFX(ViWidthChanged) },
    { "ReadScreen2", GFX(ReadScreen2) }, { "SetRenderingCallback", GFX(SetRenderingCallback) },
    { "ResizeVideoOutput", GFX(ResizeVideoOutput) }, { "FBRead", GFX(FBRead) },
    { "FBWrite", GFX(FBWrite) }, { "FBGetFrameBufferInfo", GFX(FBGetFrameBufferInfo) },
    { NULL, NULL },
};
static const lib gfx_lib = { gfx_syms };
#ifdef HIVE_GLIDEN64
m64p_error hive_gfx_startup(void (*log)(void *, int, const char *)) { return gl_PluginStartup(HIVE_CORE_HANDLE, NULL, log); }
void hive_gfx_shutdown(void) { gl_PluginShutdown(); }
#else
m64p_error hive_gfx_startup(void (*log)(void *, int, const char *)) { (void) log; return M64ERR_SUCCESS; }
void hive_gfx_shutdown(void) {}
#endif
const m64p_dynlib_handle HIVE_GFX_HANDLE = (m64p_dynlib_handle) &gfx_lib;
static const lib core_lib = { core_syms }, rsp_lib = { rsp_syms }, audio_lib = { audio_syms }, input_lib = { input_syms };
const m64p_dynlib_handle HIVE_CORE_HANDLE = (m64p_dynlib_handle) &core_lib;
const m64p_dynlib_handle HIVE_RSP_HANDLE = (m64p_dynlib_handle) &rsp_lib;
const m64p_dynlib_handle HIVE_AUDIO_HANDLE = (m64p_dynlib_handle) &audio_lib;
const m64p_dynlib_handle HIVE_INPUT_HANDLE = (m64p_dynlib_handle) &input_lib;

/* Same name and signature as core/src/osal/dynamiclib.h and rsp-hle/src/osal_dynamiclib.h. */
void *osal_dynlib_getproc(m64p_dynlib_handle handle, const char *name) {
    for (const sym *s = ((const lib *) handle)->syms; s->name; s++) {
        if (strcmp(s->name, name) == 0) return s->fn;
    }
    return NULL;
}
/* Nothing is ever loaded from disk: plugins are the tables above. */
m64p_error osal_dynlib_open(m64p_dynlib_handle *handle, const char *path) {
    (void) handle;
    (void) path;
    return M64ERR_UNSUPPORTED;
}
m64p_error osal_dynlib_close(m64p_dynlib_handle handle) {
    (void) handle;
    return M64ERR_SUCCESS;
}
