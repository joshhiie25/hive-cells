/*
 * hive_ppsspp.cpp - Hive cell for PPSSPP 2.0 (Sony PSP).
 * Implements hive-abi on PPSSPP's own core API, the way its libretro frontend drives it but without libretro. The cell draws by
 * itself (HIVE_VIDEO_SURFACE): PPSSPP's GLES backend renders on this thread's EGL context into the window Hive hands over.
 *
 * Threads. The PSP (CPU, GE command generation) runs on its own "emu" thread; it queues GL work that run_frame() executes here
 * with ThreadFrame(), so everything that touches EGL/GL happens on Hive's emulation thread, the one that calls run_frame().
 * Audio comes from the emu thread into a mutex-guarded buffer that run_frame() drains.
 */
#include "hive_abi.h"

#include <EGL/egl.h>
#include <android/native_window.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <libretro.h>   /* only for the type of libretro_get_proc_address, which the GL loader of this build still refers to */

#include "ppsspp_config.h"
#include "Common/CPUDetect.h"
#include "Common/Data/Text/I18n.h"
#include "Common/File/FileUtil.h"
#include "Common/File/VFS/DirectoryReader.h"
#include "Common/File/VFS/VFS.h"
#include "Common/GPU/OpenGL/GLCommon.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/GraphicsContext.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/Input/InputState.h"
#include "Common/Log.h"
#include "Common/Log/LogManager.h"
#include "Common/Serialize/Serializer.h"
#include "Common/StringUtils.h"
#include "Common/System/Display.h"
#include "Common/System/NativeApp.h"
#include "Common/System/System.h"
#include "Common/Thread/ThreadManager.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/TimeUtil.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/Core.h"
#include "Core/CoreTiming.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HW/Display.h"
#include "Core/MemMap.h"
#include "Core/SaveState.h"
#include "Core/System.h"
#include "GPU/GPUCommon.h"
#include "GPU/GPUState.h"

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

/* The embedded runtime assets (see tools/gen_assets.py) */
__asm__(".section .rodata\n.balign 8\n.global hive_assets_begin\nhive_assets_begin:\n.incbin \"" HIVE_ASSETS_BIN "\"\n"
        ".global hive_assets_end\nhive_assets_end:\n.byte 0\n.text\n");
extern "C" const unsigned char hive_assets_begin[], hive_assets_end[];

/* The core still asks the libretro frontend whether a VR headset is in use; there is none. */
namespace Libretro {
bool VRActive() { return false; }
bool VRCanvasActive() { return false; }
float VRCanvasAspect() { return 1.0f; }
void GetVRCanvasMatrix(int, float *) {}
}

/* The GL loader of this build still looks this up; EGL is the whole story here. */
extern "C" {
retro_hw_get_proc_address_t libretro_get_proc_address;
}
extern GLuint g_defaultFBO;

class HiveGL;

namespace {

constexpr unsigned AUDIO_RATE = 44100;
constexpr unsigned PSP_W = 480, PSP_H = 272;

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };
enum class EmuState { Stopped, Running, PauseRequested, Paused, QuitRequested };

struct Window {
    ANativeWindow *win = nullptr; /* our own reference */
    int w = 0, h = 0;
};

struct Egl {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLContext ctx = EGL_NO_CONTEXT;
    EGLConfig cfg = nullptr;
    EGLSurface surf = EGL_NO_SURFACE; /* window surface, or a 1x1 pbuffer while there is no window */
    bool surf_is_window = false;
};

struct Audio {
    std::mutex m;
    std::vector<int16_t> pcm; /* interleaved stereo */
};

struct {
    int state = ST_NEW;
    hive_host host{};
    std::string save_dir, system_dir, base_dir, game_path;
    Window window;
    Egl egl;
    Audio audio;
    std::atomic<EmuState> emu{EmuState::Stopped};
    std::thread emu_thread;
    HiveGL *gfx = nullptr;
    bool pending_boot = false;
    bool booted = false;
    bool gl_ready = false;
    int internal_res = 2;
    uint32_t pad_buttons = 0;
    int16_t axes[4] = {};
    std::string boot_error;
    std::vector<uint8_t> pending_state; /* a state loaded before the first frame: applied once booted */
} S;

void say(hive_log_level lvl, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void say(hive_log_level lvl, const char *fmt, ...) {
    if (!S.host.log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    S.host.log(S.host.user, lvl, buf);
}

/* ---------- embedded assets -> <system_dir>/PPSSPP ---------- */

bool mkdirs(const std::string &path) {
    for (size_t i = 1; i <= path.size(); i++) {
        if (i == path.size() || path[i] == '/') {
            std::string d = path.substr(0, i);
            if (mkdir(d.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
    }
    return true;
}

/* Writes the assets next to the system dir once per cell version. Returns false if the files could not be written. */
bool unpack_assets(const std::string &dir) {
    const std::string marker = dir + "/.hive-assets";
    char want[128];
    snprintf(want, sizeof want, "%s %zu", HIVE_CELL_VERSION, (size_t) (hive_assets_end - hive_assets_begin));
    if (FILE *f = fopen(marker.c_str(), "rb")) {
        char have[128] = {};
        size_t n = fread(have, 1, sizeof have - 1, f);
        fclose(f);
        have[n] = 0;
        if (strcmp(have, want) == 0) return true;
    }
    const unsigned char *p = hive_assets_begin;
    uint32_t raw_size;
    memcpy(&raw_size, p, 4);
    std::vector<uint8_t> raw(raw_size);
    uLongf len = raw_size;
    if (uncompress(raw.data(), &len, p + 4, (uLong) (hive_assets_end - hive_assets_begin - 4)) != Z_OK || len != raw_size) return false;
    if (!mkdirs(dir)) return false;
    size_t off = 0;
    while (off + 2 <= raw.size()) {
        uint16_t nl;
        memcpy(&nl, &raw[off], 2);
        off += 2;
        if (off + nl + 4 > raw.size()) return false;
        std::string name((const char *) &raw[off], nl);
        off += nl;
        uint32_t sz;
        memcpy(&sz, &raw[off], 4);
        off += 4;
        if (off + sz > raw.size()) return false;
        std::string full = dir + "/" + name;
        mkdirs(full.substr(0, full.rfind('/')));
        FILE *f = fopen(full.c_str(), "wb");
        if (!f) return false;
        bool ok = fwrite(&raw[off], 1, sz, f) == sz;
        ok = fclose(f) == 0 && ok;
        if (!ok) return false;
        off += sz;
    }
    if (FILE *f = fopen(marker.c_str(), "wb")) {
        fputs(want, f);
        fclose(f);
    }
    return true;
}

/* ---------- EGL ---------- */

/* Make the context current on the window if there is one, else on a 1x1 pbuffer, so GL stays valid while Android has no window. */
bool bind_surface() {
    Egl &e = S.egl;
    EGLSurface s = EGL_NO_SURFACE;
    bool is_win = false;
    if (S.window.win) {
        s = eglCreateWindowSurface(e.dpy, e.cfg, S.window.win, nullptr);
        is_win = s != EGL_NO_SURFACE;
    }
    if (!is_win) {
        const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        s = eglCreatePbufferSurface(e.dpy, e.cfg, pb);
    }
    if (s == EGL_NO_SURFACE || !eglMakeCurrent(e.dpy, s, s, e.ctx)) {
        if (s != EGL_NO_SURFACE) eglDestroySurface(e.dpy, s);
        return false;
    }
    EGLSurface old = e.surf;
    e.surf = s;
    e.surf_is_window = is_win;
    if (old != EGL_NO_SURFACE) eglDestroySurface(e.dpy, old);
    eglSwapInterval(e.dpy, 0); /* Hive paces the frames with the audio clock */
    return true;
}

bool egl_create() {
    Egl &e = S.egl;
    e.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (e.dpy == EGL_NO_DISPLAY || !eglInitialize(e.dpy, nullptr, nullptr)) return false;
    const EGLint cfg_attr[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_STENCIL_SIZE, 8, EGL_NONE,
    };
    EGLint n = 0;
    if (!eglChooseConfig(e.dpy, cfg_attr, &e.cfg, 1, &n) || n < 1) return false;
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    e.ctx = eglCreateContext(e.dpy, e.cfg, EGL_NO_CONTEXT, ctx_attr);
    return e.ctx != EGL_NO_CONTEXT && bind_surface();
}

void egl_destroy() {
    Egl &e = S.egl;
    if (e.dpy == EGL_NO_DISPLAY) return;
    eglMakeCurrent(e.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (e.surf != EGL_NO_SURFACE) eglDestroySurface(e.dpy, e.surf);
    if (e.ctx != EGL_NO_CONTEXT) eglDestroyContext(e.dpy, e.ctx);
    e = Egl();
}

/* ---------- PPSSPP graphics context on that EGL context ---------- */

} // namespace

class HiveGL : public GraphicsContext {
public:
    bool NeedsSeparateEmuThread() const override { return true; }
    void Resize() override {}
    void ShutdownAPI() override { DestroyDrawContext(); }

    void CreateDrawContext() {
        CheckGLExtensions();
        draw_ = Draw::T3DCreateGLContext(false);
        rm_ = (GLRenderManager *) draw_->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);
        rm_->SetInflightFrames(g_Config.iInflightFrames);
        SetGPUBackend(GPUBackend::OPENGL);
        draw_->CreatePresets();
    }
    void DestroyDrawContext() {
        delete draw_;
        draw_ = nullptr;
        rm_ = nullptr;
    }
    void GotBackbuffer() { draw_->HandleEvent(Draw::Event::GOT_BACKBUFFER, PSP_CoreParameter().pixelWidth, PSP_CoreParameter().pixelHeight); }

    void ThreadStart() override { rm_->ThreadStart(draw_); }
    bool ThreadFrame() override {
        g_defaultFBO = 0; /* the window surface */
        return rm_->ThreadFrame();
    }
    bool ThreadFramePending() { return rm_->HasQueuedThreadWork(); }
    void ThreadEnd() override { rm_->ThreadEnd(); }
    void NotifyEmuThreadExit() override { rm_->NotifyEmuThreadExit(); }
    Draw::DrawContext *GetDrawContext() override { return draw_; }

private:
    Draw::DrawContext *draw_ = nullptr;
    GLRenderManager *rm_ = nullptr;
};

namespace {

/* ---------- the emu thread ---------- */

void emu_frame() {
    HiveGL *ctx = S.gfx;
    Draw::DrawContext *draw = ctx->GetDrawContext();
    if (draw) draw->BeginFrame(Draw::DebugFlags::NONE);
    const DisplayLayoutConfig &layout = g_Config.GetDisplayLayoutConfig(g_display.GetDeviceOrientation());
    if (gpu) gpu->BeginHostFrame(layout);
    PSP_RunLoopWhileState();
    switch (coreState) {
    case CORE_NEXTFRAME:
    case CORE_POWERDOWN:
        coreState = CORE_RUNNING_CPU; /* end of the frame, ready for the next one */
        break;
    default:
        break;
    }
    if (gpu) {
        gpu->EndHostFrame();
        if (draw) gpu->PrepareCopyDisplayToOutput(layout);
    }
    if (draw) draw->BindFramebufferAsRenderTarget(draw->GetPrimarySwapchain(), {Draw::RPAction::CLEAR, Draw::RPAction::CLEAR, Draw::RPAction::CLEAR}, "BackBuffer");
    if (gpu && draw) gpu->CopyDisplayToOutput(layout);
    if (draw) {
        draw->EndFrame();
        draw->Present(Draw::PresentMode::FIFO);
    }
}

void emu_thread_main() {
    SetCurrentThreadName("EmuThread");
    for (;;) {
        EmuState st = S.emu;
        switch (st) {
        case EmuState::Running:
            emu_frame();
            break;
        case EmuState::PauseRequested:
            S.emu.compare_exchange_strong(st, EmuState::Paused);
            break;
        case EmuState::Paused:
            sleep_ms(1, "hive-paused");
            break;
        case EmuState::QuitRequested:
            S.gfx->NotifyEmuThreadExit();
            S.emu = EmuState::Stopped;
            return;
        default:
            return;
        }
    }
}

void emu_start() {
    EmuState st = S.emu;
    if (st == EmuState::Running) return;
    bool was_paused = st == EmuState::Paused;
    S.emu = EmuState::Running;
    if (!was_paused) {
        S.gfx->ThreadStart();
        S.emu_thread = std::thread(emu_thread_main);
    }
}

void emu_stop() {
    if (!S.emu_thread.joinable()) return;
    if (S.emu != EmuState::Stopped) S.emu = EmuState::QuitRequested;
    while (S.gfx->ThreadFrame()) {} /* eat what the emu thread already queued */
    S.emu_thread.join();
    S.gfx->ThreadEnd();
    S.emu = EmuState::Stopped;
}

void emu_pause() {
    if (S.emu != EmuState::Running) return;
    S.emu = EmuState::PauseRequested;
    /* drain queued frames until the emu thread parks at a frame boundary; ThreadFrame() blocks on an empty queue */
    while (S.emu != EmuState::Paused) {
        if (S.gfx->ThreadFramePending()) S.gfx->ThreadFrame();
        else sleep_ms(1, "hive-pause-poll");
    }
}

/* ---------- boot ---------- */

bool looks_like_psp(const char *path, int fd) {
    uint8_t head[8] = {};
    uint8_t iso[8] = {};
    bool ok_head = pread(fd, head, sizeof head, 0) == (ssize_t) sizeof head;
    pread(fd, iso, 5, 0x8001);
    if (!ok_head) return false;
    if (!memcmp(iso, "CD001", 5)) return true;                                          /* ISO 9660 */
    if (!memcmp(head, "CISO", 4) || !memcmp(head, "ZISO", 4)) return true;               /* CSO / ZSO */
    if (!memcmp(head, "\0PBP", 4) || !memcmp(head, "\x7f" "ELF", 4)) return true;        /* EBOOT.PBP, ELF */
    (void) path;
    return false;
}

bool ensure_gl() {
    if (S.gl_ready) return true;
    if (!S.window.win) return false; /* no window yet: nothing to draw on */
    if (S.egl.dpy == EGL_NO_DISPLAY && !egl_create()) {
        say(HIVE_LOG_ERROR, "EGL: could not create a GLES3 context");
        return false;
    }
    g_display.Recalculate(S.window.w, S.window.h, 1.0f, 1.0f, 1.0f);
    S.gfx = new HiveGL();
    S.gfx->CreateDrawContext();
    S.gl_ready = true;
    return true;
}

bool start_boot() {
    CoreParameter p = {};
    p.enableSound = true;
    p.fileToStart = Path(S.game_path);
    p.startBreak = false;
    p.headLess = true;
    p.graphicsContext = S.gfx;
    p.gpuCore = GPUCORE_GLES;
    p.cpuCore = (CPUCore) g_Config.iCpuCore;
    p.bUseVertexDecoderJit = true;
    p.pixelWidth = S.window.w;
    p.pixelHeight = S.window.h;
    p.renderWidth = PSP_W * S.internal_res;
    p.renderHeight = PSP_H * S.internal_res;
    Core_SetGraphicsContext(S.gfx);
    SetGPUBackend((GPUBackend) g_Config.iGPUBackend);
    S.gfx->GotBackbuffer();
    if (!PSP_InitStart(p)) {
        S.boot_error = p.errorString;
        return false;
    }
    S.pending_boot = true;
    return true;
}

/* ---------- input ---------- */

void apply_input() {
    static const struct {
        uint32_t hive;
        u32 psp;
    } map[] = {
        {HIVE_BTN_UP, CTRL_UP},     {HIVE_BTN_DOWN, CTRL_DOWN},   {HIVE_BTN_LEFT, CTRL_LEFT},   {HIVE_BTN_RIGHT, CTRL_RIGHT},
        {HIVE_BTN_X, CTRL_TRIANGLE}, {HIVE_BTN_A, CTRL_CIRCLE},    {HIVE_BTN_B, CTRL_CROSS},     {HIVE_BTN_Y, CTRL_SQUARE},
        {HIVE_BTN_L, CTRL_LTRIGGER}, {HIVE_BTN_R, CTRL_RTRIGGER},  {HIVE_BTN_START, CTRL_START}, {HIVE_BTN_SELECT, CTRL_SELECT},
    };
    u32 set = 0, controlled = 0;
    for (auto &m : map) {
        controlled |= m.psp;
        if (S.pad_buttons & m.hive) set |= m.psp;
    }
    __CtrlUpdateButtons(set, controlled & ~set);
    auto f = [](int16_t v) { return v / 32767.0f; };
    __CtrlSetAnalogXY(CTRL_STICK_LEFT, f(S.axes[0]), -f(S.axes[1]));
    __CtrlSetAnalogXY(CTRL_STICK_RIGHT, f(S.axes[2]), -f(S.axes[3]));
}

/* ---------- hive-abi ---------- */

hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!host || host->struct_size < sizeof(hive_host) || !host->audio_push) return HIVE_ERR_INVALID_ARG;
    if (!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir || !p->system_dir) return HIVE_ERR_INVALID_ARG;
    if (strcmp(p->system_id, "psp") != 0) return HIVE_ERR_UNSUPPORTED;
    S.host = *host;
    S.save_dir = p->save_dir;
    S.system_dir = p->system_dir;
    S.base_dir = S.system_dir + "/PPSSPP";
    if (!unpack_assets(S.base_dir)) {
        say(HIVE_LOG_ERROR, "could not write the PPSSPP assets to %s", S.base_dir.c_str());
        return HIVE_ERR_IO;
    }

    TimeInit();
    SetCurrentThreadName("Main");
    g_Config.Init();
    g_Config.Load("", "");
    g_logManager.Init(&g_Config.bEnableLogging);
    g_logManager.SetAllLogLevels(LogLevel::LINFO);
    g_Config.currentDirectory = Path(S.base_dir);
    g_Config.defaultCurrentDirectory = Path(S.base_dir);
    g_Config.memStickDirectory = Path(S.save_dir);
    g_Config.internalDataDirectory = Path(S.base_dir);
    g_Config.nandRootDirectory = Path(S.base_dir + "/nand"); /* flash0:/font lives here */
    g_Config.bEnableNetworkChat = false;
    g_Config.bDiscordRichPresence = false;
    g_Config.iGPUBackend = (int) GPUBackend::OPENGL;
    g_Config.iCpuCore = (int) CPUCore::JIT;
    g_Config.iInternalResolution = 0;
    g_Config.iLanguage = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    g_Config.iInflightFrames = 2;
    g_VFS.Register("", new DirectoryReader(Path(S.base_dir)));
    g_threadManager.Init(cpu_info.num_cores, cpu_info.logical_cpu_count);
    S.state = ST_READY;
    return HIVE_OK;
}

hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    if (!c->path) return HIVE_ERR_UNSUPPORTED; /* PPSSPP opens the disc image itself, by path */
    int fd = open(c->path, O_RDONLY);
    if (fd < 0) return HIVE_ERR_IO;
    bool ok = looks_like_psp(c->path, fd);
    close(fd);
    if (!ok) return HIVE_ERR_CONTENT;
    S.game_path = c->path;
    S.booted = false;
    S.pending_boot = false;
    S.state = ST_LOADED;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    out->video_mode = HIVE_VIDEO_SURFACE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = PSP_W;
    out->base_height = PSP_H;
    out->aspect_ratio = (float) PSP_W / PSP_H;
    out->fps = 60.0 / 1.001;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

hive_result cell_set_surface(const hive_surface *s) {
    if (!s || s->struct_size < sizeof(hive_surface)) return HIVE_ERR_INVALID_ARG;
    if (S.window.win) {
        ANativeWindow_release(S.window.win);
        S.window.win = nullptr;
    }
    if (s->type == HIVE_SURFACE_ANDROID_NATIVE_WINDOW && s->handle) {
        S.window.win = (ANativeWindow *) s->handle;
        ANativeWindow_acquire(S.window.win);
        S.window.w = (int) s->width;
        S.window.h = (int) s->height;
    }
    if (S.egl.ctx != EGL_NO_CONTEXT) {
        bind_surface(); /* window, resized window, or a pbuffer after NONE: never touch the old window again */
        if (S.window.win && S.gl_ready) {
            g_display.Recalculate(S.window.w, S.window.h, 1.0f, 1.0f, 1.0f);
            PSP_CoreParameter().pixelWidth = S.window.w;
            PSP_CoreParameter().pixelHeight = S.window.h;
            if (gpu) gpu->NotifyDisplayResized();
        }
    }
    return HIVE_OK;
}

void drain_audio() {
    std::lock_guard<std::mutex> lock(S.audio.m);
    if (!S.audio.pcm.empty()) {
        S.host.audio_push(S.host.user, S.audio.pcm.data(), S.audio.pcm.size() / 2);
        S.audio.pcm.clear();
    }
}

void present() {
    if (S.egl.surf_is_window) eglSwapBuffers(S.egl.dpy, S.egl.surf);
}

hive_result cell_run_frame() {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!ensure_gl()) {
        usleep(16000); /* no window yet */
        return HIVE_OK;
    }
    if (!S.booted && !S.pending_boot) {
        if (!start_boot()) {
            say(HIVE_LOG_ERROR, "PPSSPP could not start: %s", S.boot_error.c_str());
            return HIVE_ERR_CONTENT;
        }
    }
    if (S.pending_boot) {
        std::string err;
        BootState st = PSP_InitUpdate(&err);
        if (st == BootState::Failed) {
            S.pending_boot = false;
            say(HIVE_LOG_ERROR, "PPSSPP could not boot the game: %s", err.c_str());
            return HIVE_ERR_CONTENT;
        }
        if (st == BootState::Booting) {
            present();
            usleep(4000);
            return HIVE_OK;
        }
        coreState = CORE_RUNNING_CPU;
        S.pending_boot = false;
        S.booted = true;
        say(HIVE_LOG_INFO, "booted");
    }
    apply_input();
    if (S.emu != EmuState::Running) emu_start();
    if (!S.gfx->ThreadFrame()) return HIVE_OK;
    present();
    drain_audio();
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port != 0 || !pad || pad->struct_size < sizeof(hive_pad_state)) return;
    S.pad_buttons = pad->buttons;
    for (int i = 0; i < 4; i++) S.axes[i] = pad->axes[i];
}

hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED || !S.booted) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    emu_pause();
    SaveState::SaveStart state;
    size_t cap = (CChunkFileReader::MeasurePtr(state) + 0x800000) & ~(size_t) 0x7FFFFF;
    std::vector<u8> buf(cap);
    u8 *ptr = buf.data();
    size_t used = cap;
    auto err = CChunkFileReader::MeasureAndSavePtr(state, &ptr, &used);
    hive_result r = HIVE_ERR_IO;
    if (err == CChunkFileReader::ERROR_NONE) {
        FILE *f = fopen(path, "wb");
        if (f) {
            bool ok = fwrite(buf.data(), 1, used, f) == used;
            ok = fclose(f) == 0 && ok;
            if (ok) r = HIVE_OK;
        }
    }
    emu_start();
    return r;
}

hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED || !S.booted) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    FILE *f = fopen(path, "rb");
    if (!f) return HIVE_ERR_IO;
    std::vector<u8> data;
    u8 chunk[1 << 16];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) data.insert(data.end(), chunk, chunk + n);
    fclose(f);
    emu_pause();
    SaveState::SaveStart state;
    std::string errs;
    bool ok = CChunkFileReader::LoadPtr(data.data(), data.size(), state, &errs) == CChunkFileReader::ERROR_NONE;
    emu_start();
    return ok ? HIVE_OK : HIVE_ERR_CONTENT;
}

hive_result cell_reset() {
    if (S.state != ST_LOADED || !S.booted) return HIVE_ERR_STATE;
    emu_stop();
    PSP_Shutdown(true);
    S.booted = false;
    S.pending_boot = false;
    return HIVE_OK; /* the next run_frame boots again */
}

hive_result cell_set_paused(int paused) {
    if (S.state != ST_LOADED || !S.booted) return HIVE_OK;
    if (paused) emu_pause();
    return HIVE_OK;
}

hive_result cell_flush_saves() { return HIVE_OK; } /* PPSSPP writes its memory stick as the game does */

void cell_unload() {
    if (S.state != ST_LOADED) return;
    if (S.gfx) {
        emu_stop();
        if (S.pending_boot || S.booted) {
            if (S.pending_boot) {
                std::string e;
                while (PSP_InitUpdate(&e) == BootState::Booting) {}
            }
            PSP_Shutdown(true);
        }
        PSP_CoreParameter().graphicsContext = nullptr;
    }
    S.booted = S.pending_boot = false;
    S.state = ST_READY;
}

void cell_shutdown() {
    cell_unload();
    if (S.gfx) {
        S.gfx->ShutdownAPI();
        delete S.gfx;
        S.gfx = nullptr;
    }
    S.gl_ready = false;
    egl_destroy();
    if (S.window.win) {
        ANativeWindow_release(S.window.win);
        S.window.win = nullptr;
    }
    g_VFS.Clear();
    g_threadManager.Teardown();
    g_logManager.Shutdown();
    S.state = ST_NEW;
}

hive_result c_option(const char *key, const char *value) {
    if (!key || !value) return HIVE_ERR_INVALID_ARG;
    if (S.state == ST_NEW) return HIVE_ERR_STATE;
    std::string v = value;
    if (strcmp(key, "resolution") == 0) {
        int n = atoi(value);
        if (n < 1 || n > 5) return HIVE_ERR_INVALID_ARG;
        S.internal_res = n;
        return HIVE_OK;
    }
    if (strcmp(key, "cpu_core") == 0) {
        if (v == "jit") g_Config.iCpuCore = (int) CPUCore::JIT;
        else if (v == "ir") g_Config.iCpuCore = (int) CPUCore::IR_INTERPRETER;
        else if (v == "interpreter") g_Config.iCpuCore = (int) CPUCore::INTERPRETER;
        else return HIVE_ERR_INVALID_ARG;
        return HIVE_OK;
    }
    int n = atoi(value);
    if (strcmp(key, "language") == 0) {
        if (n < 0 || n > 11) return HIVE_ERR_INVALID_ARG;
        g_Config.iLanguage = n; /* PSP_SYSTEMPARAM_LANGUAGE_*; games read it when they start, so it only counts before the boot */
        return HIVE_OK;
    }
    if (strcmp(key, "tex_filtering") == 0) {
        if (n < 1 || n > 4) return HIVE_ERR_INVALID_ARG;
        g_Config.iTexFiltering = n; /* TEX_FILTER_AUTO .. AUTO_MAX_QUALITY */
        return HIVE_OK;
    }
    if (strcmp(key, "anisotropy") == 0) {
        if (n < 0 || n > 4) return HIVE_ERR_INVALID_ARG;
        g_Config.iAnisotropyLevel = n; /* 0 = off, then 2x, 4x, 8x, 16x */
        return HIVE_OK;
    }
    if (strcmp(key, "frameskip") == 0) {
        if (n < 0 || n > 3) return HIVE_ERR_INVALID_ARG;
        g_Config.iFrameSkip = n;
        return HIVE_OK;
    }
    return HIVE_ERR_UNSUPPORTED;
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "ppsspp", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info, cell_set_surface,
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    c_option, cell_set_paused,
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

/* ---------- what PPSSPP's core expects its host to provide (see libretro.cpp / UI/NativeApp.cpp upstream) ---------- */

int64_t System_GetPropertyInt(SystemProperty prop) {
    switch (prop) {
    case SYSPROP_DEVICE_TYPE: return DEVICE_TYPE_MOBILE;
    case SYSPROP_AUDIO_SAMPLE_RATE: return AUDIO_RATE;
    default: return -1;
    }
}
float System_GetPropertyFloat(SystemProperty prop) {
    switch (prop) {
    case SYSPROP_DISPLAY_REFRESH_RATE: return 60.0f / 1.001f;
    case SYSPROP_DISPLAY_SAFE_INSET_LEFT:
    case SYSPROP_DISPLAY_SAFE_INSET_RIGHT:
    case SYSPROP_DISPLAY_SAFE_INSET_TOP:
    case SYSPROP_DISPLAY_SAFE_INSET_BOTTOM: return 0.0f;
    default: return -1;
    }
}
bool System_GetPropertyBool(SystemProperty prop) { return prop == SYSPROP_CAN_JIT; }
std::string System_GetProperty(SystemProperty) { return ""; }
std::vector<std::string> System_GetPropertyStringVec(SystemProperty) { return {}; }
void System_Notify(SystemNotification) {}
bool System_MakeRequest(SystemRequestType, int, const std::string &, const std::string &, int64_t, int64_t) { return false; }
void System_PostUIMessage(UIMessage, std::string_view) {}
void System_RunOnMainThread(std::function<void()>) {}
void NativeFrame(GraphicsContext *) {}
void NativeResized() {}
void System_Toast(std::string_view) {}
void System_LaunchUrl(LaunchUrlType, std::string_view) {}
void System_AskForPermission(SystemPermission) {}
PermissionStatus System_GetPermissionStatus(SystemPermission) { return PERMISSION_STATUS_GRANTED; }
void System_AudioGetDebugStats(char *buf, size_t n) { if (buf && n) buf[0] = 0; }
void System_AudioClear() {}
bool System_AudioRecordingIsAvailable() { return false; }
std::vector<std::string> System_GetCameraDeviceList() { return {}; }
bool NativeSaveSecret(std::string_view, std::string_view) { return false; }
std::string NativeLoadSecret(std::string_view) { return ""; }

void System_AudioPushSamples(const int32_t *audio, int numSamples, float) {
    if (!audio || numSamples <= 0) return;
    std::lock_guard<std::mutex> lock(S.audio.m);
    size_t at = S.audio.pcm.size();
    S.audio.pcm.resize(at + (size_t) numSamples * 2);
    for (int i = 0; i < numSamples * 2; i++) {
        int32_t v = audio[i];
        S.audio.pcm[at + i] = (int16_t) (v < -32767 ? -32767 : v > 32767 ? 32767 : v);
    }
}

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}