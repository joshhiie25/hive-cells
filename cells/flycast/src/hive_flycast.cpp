/*
 * Flycast (Dreamcast, Naomi, Atomiswave) as a Hive cell: the host side of hive-abi, written against Flycast's own core.
 *
 * What Flycast's Android app does with JNI (Android.cpp, android_input.cpp, Java audio/input glue) is done here directly:
 *  - video: the cell renders itself (HIVE_VIDEO_SURFACE). initRenderApi() builds Flycast's EGL/GLES3 context on the
 *    ANativeWindow Hive hands over, and run_frame() runs one iteration of the render loop (mainui_rend_frame) on that same
 *    thread. The SH4 itself runs on Flycast's own emulation thread (threaded rendering), started by emu.start().
 *  - audio: an AudioBackend that forwards Flycast's 44.1 kHz stereo blocks to host->audio_push.
 *  - input: a GamepadDevice fed from hive_pad_state.
 *  - states: dc_serialize/emu.loadstate to a file Hive names (no compression, no header).
 * The rest of this file are the platform hooks Android.cpp used to define (storage, http, locale...), as no-ops.
 */
#include "hive_abi.h"

#include "types.h"
#include "emulator.h"
#include "serialize.h"
#include "stdclass.h"
#include "cfg/cfg.h"
#include "cfg/option.h"
#include "audio/audiostream.h"
#include "input/gamepad_device.h"
#include "log/LogManager.h"
#include "oslib/http_client.h"
#include "oslib/i18n.h"
#include "oslib/oslib.h"
#include "oslib/storage.h"
#include "ui/gui.h"
#include "ui/imgui_driver.h"
#include "ui/mainui.h"
#include "ui/vgamepad.h"
#include "wsi/context.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <unistd.h>
#include <vector>

void common_linux_setup();

namespace {

struct State {
    const hive_host *host = nullptr;
    std::string cache_dir, shared_dir, system_dir;
    bool inited = false;
    bool loaded = false;
    bool emu_started = false;
    bool renderer = false;
    void *window = nullptr;
} S;

void say(hive_log_level level, const char *fmt, ...) {
    if (!S.host || !S.host->log) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    S.host->log(S.host->user, level, buf);
}

/* ---------- audio ---------- */

class HiveAudio : AudioBackend {
public:
    HiveAudio() : AudioBackend("hive", "Hive") {}
    bool init() override { return true; }
    u32 push(const void *frame, u32 frames, bool) override {
        /* Flycast calls this with SAMPLE_COUNT interleaved stereo s16 frames; the host buffers and may drop on overrun. */
        if (S.host && S.host->audio_push) S.host->audio_push(S.host->user, (const int16_t *) frame, frames);
        return 1;
    }
    void term() override {}
};
HiveAudio hiveAudio;

/* ---------- input ---------- */

class HivePad : public GamepadDevice {
public:
    HivePad() : GamepadDevice(0, "Hive", false) {
        _name = "Hive pad";
        _unique_id = "hive_pad";
        input_mapper = std::make_shared<IdentityInputMapping>();
        input_mapper->addTrigger(DC_AXIS_LT, false);
        input_mapper->addTrigger(DC_AXIS_RT, false);
    }

    void apply(const hive_pad_state &st) {
        static const struct { uint32_t hive; u32 dc; } MAP[] = {
            /* Hive lays its face buttons out like Nintendo's (B bottom, A right, Y left, X top); the Dreamcast pad has A at the
             * bottom, B right, X left and Y on top, so the letters swap by position. */
            {HIVE_BTN_B, DC_BTN_A}, {HIVE_BTN_A, DC_BTN_B}, {HIVE_BTN_Y, DC_BTN_X}, {HIVE_BTN_X, DC_BTN_Y},
            {HIVE_BTN_START, DC_BTN_START},
            {HIVE_BTN_UP, DC_DPAD_UP}, {HIVE_BTN_DOWN, DC_DPAD_DOWN}, {HIVE_BTN_LEFT, DC_DPAD_LEFT}, {HIVE_BTN_RIGHT, DC_DPAD_RIGHT},
        };
        for (const auto &m : MAP) {
            bool now = (st.buttons & m.hive) != 0, was = (buttons & m.hive) != 0;
            if (now != was) gamepad_btn_input(m.dc, now);
        }
        /* The Dreamcast pad has two analog triggers: shoulders and triggers of the Hive pad both drive them. */
        bool lt = (st.buttons & (HIVE_BTN_L | HIVE_BTN_ZL)) || st.axes[HIVE_AXIS_LT] > 8000;
        bool rt = (st.buttons & (HIVE_BTN_R | HIVE_BTN_ZR)) || st.axes[HIVE_AXIS_RT] > 8000;
        if (lt != lt_down) gamepad_axis_input(DC_AXIS_LT, lt ? 32767 : -32768);
        if (rt != rt_down) gamepad_axis_input(DC_AXIS_RT, rt ? 32767 : -32768);
        if (st.axes[HIVE_AXIS_LX] != lx) {
            int v = lx = st.axes[HIVE_AXIS_LX];
            if (v >= 0) gamepad_axis_input(DC_AXIS_RIGHT, v); else gamepad_axis_input(DC_AXIS_LEFT, -v);
        }
        if (st.axes[HIVE_AXIS_LY] != ly) {
            int v = ly = st.axes[HIVE_AXIS_LY];
            if (v >= 0) gamepad_axis_input(DC_AXIS_DOWN, v); else gamepad_axis_input(DC_AXIS_UP, -v);
        }
        buttons = st.buttons;
        lt_down = lt;
        rt_down = rt;
    }

private:
    uint32_t buttons = 0;
    bool lt_down = false, rt_down = false;
    int lx = 0, ly = 0;
};
std::shared_ptr<HivePad> pad;

/* ---------- renderer ---------- */

bool renderer_up() {
    try {
        initRenderApi(S.window);
        mainui_init();
    } catch (const std::exception &e) {
        say(HIVE_LOG_ERROR, "renderer: %s", e.what());
        return false;
    }
    S.renderer = true;
    return true;
}

void renderer_down() {
    if (S.emu_started) {
        emu.stop();
        S.emu_started = false;
    }
    if (S.renderer) {
        mainui_term();
        termRenderApi();
        S.renderer = false;
    }
}

/* ---------- the cell ---------- */

hive_result cell_init(const hive_host *host, const hive_init_params *params) {
    if (!host || !params || !params->system_dir || !params->cache_dir) return HIVE_ERR_INVALID_ARG;
    S.host = host;
    S.cache_dir = std::string(params->cache_dir) + "/flycast/";
    S.system_dir = std::string(params->system_dir) + "/";
    const bool has_shared = params->struct_size >= offsetof(hive_init_params, shared_dir) + sizeof params->shared_dir && params->shared_dir;
    S.shared_dir = std::string(has_shared ? params->shared_dir : params->cache_dir) + "/";
    make_directory(S.cache_dir);

    LogManager::Init();
    common_linux_setup(); /* fault handlers the dynarec relies on */
    set_user_config_dir(S.cache_dir);       /* emu.cfg: a scratch copy, everything is set below */
    set_user_data_dir(S.shared_dir);        /* VMUs and naomi nvram: shared by every game */
    add_system_data_dir(S.system_dir);      /* dc_boot.bin / dc_flash.bin the player may have put there */
    if (flycast_init(0, nullptr) == -1) {
        say(HIVE_LOG_ERROR, "flycast_init: memory initialisation failed");
        return HIVE_ERR_INTERNAL;
    }
    config::AudioBackend.set("hive");
    config::AutoSaveState.set(false);
    config::ThreadedRendering.set(true);
    config::VSync.set(false); /* Hive paces run_frame() */
    S.inited = true;
    return HIVE_OK;
}

hive_result cell_load(const hive_content *content) {
    if (!S.inited) return HIVE_ERR_STATE;
    if (!content || !content->path || !*content->path) {
        say(HIVE_LOG_ERROR, "Dreamcast discs need a file path (a .cue/.gdi names its tracks), not just a descriptor");
        return HIVE_ERR_CONTENT;
    }
    try {
        emu.loadGame(content->path);
    } catch (const std::exception &e) {
        say(HIVE_LOG_ERROR, "load: %s", e.what());
        std::string w = e.what();
        for (auto &c : w) c = (char) tolower((unsigned char) c);
        return w.find("bios") != std::string::npos ? HIVE_ERR_MISSING_FILE : HIVE_ERR_CONTENT;
    }
    /* loadGame() reloads the per-game config, which puts the audio backend back to "auto" (Oboe): pin ours again. */
    config::AudioBackend.set("hive");
    vgamepad::hide(); /* Hive draws its own touch controls; Flycast fades its own out */
    gui_setState(GuiState::Closed); /* the game is on: no menu in front of it */
    if (!pad) {
        pad = std::make_shared<HivePad>();
        GamepadDevice::Register(pad);
    }
    GamepadDevice::load_system_mappings();
    S.loaded = true;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out) return HIVE_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SURFACE;
    out->base_width = 640;
    out->base_height = 480;
    out->aspect_ratio = 4.0f / 3.0f;
    out->fps = 60.0; /* shortcut: PAL discs run at 50 Hz and are paced as 60, until the region is read from the disc */
    out->sample_rate = 44100.0;
    return HIVE_OK;
}

hive_result cell_set_surface(const hive_surface *s) {
    if (!s) return HIVE_ERR_INVALID_ARG;
    void *win = s->type == HIVE_SURFACE_ANDROID_NATIVE_WINDOW ? s->handle : nullptr;
    if (S.renderer && win != S.window) renderer_down(); /* new window or lost: the EGL surface is tied to it */
    S.window = win;
    if (!win) return HIVE_OK;
    settings.display.width = s->width;
    settings.display.height = s->height;
    if (S.renderer) {
        if (GraphicsContext::Instance()) GraphicsContext::Instance()->resize();
        return HIVE_OK;
    }
    return renderer_up() ? HIVE_OK : HIVE_ERR_INTERNAL;
}

hive_result cell_run_frame(void) {
    if (!S.loaded) return HIVE_ERR_STATE;
    if (!S.renderer) { /* no window yet (or lost): nothing to draw on */
        usleep(4000);
        return HIVE_OK;
    }
    if (!S.emu_started) {
        emu.start();
        S.emu_started = true;
    }
    bool drew = mainui_rend_frame();
    if (drew && imguiDriver) {
        try {
            imguiDriver->present();
        } catch (const std::exception &e) {
            say(HIVE_LOG_ERROR, "present: %s", e.what());
        }
    }
    if (gui_is_content_browser()) { /* Flycast gave up on the game and went back to its own game list */
        say(HIVE_LOG_ERROR, "the game stopped");
        return HIVE_ERR_CONTENT;
    }
    if (!drew) usleep(2000);
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *state) {
    if (port == 0 && state && pad) pad->apply(*state);
}

hive_result cell_save_state(const char *path) {
    if (!S.loaded || !dc_savestateAllowed()) return HIVE_ERR_STATE;
    bool was = S.emu_started;
    if (was) emu.stop();
    hive_result rc = HIVE_OK;
    try {
        Serializer sizer;
        dc_serialize(sizer);
        std::vector<u8> buf(sizer.size());
        Serializer ser(buf.data(), buf.size());
        dc_serialize(ser);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(buf.data(), 1, buf.size(), f) != buf.size()) rc = HIVE_ERR_IO;
        if (f) fclose(f);
    } catch (const std::exception &e) {
        say(HIVE_LOG_ERROR, "save_state: %s", e.what());
        rc = HIVE_ERR_INTERNAL;
    }
    if (was) emu.start();
    return rc;
}

hive_result cell_load_state(const char *path) {
    if (!S.loaded || !dc_savestateAllowed()) return HIVE_ERR_STATE;
    FILE *f = fopen(path, "rb");
    if (!f) return HIVE_ERR_IO;
    std::vector<u8> buf;
    u8 chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) buf.insert(buf.end(), chunk, chunk + n);
    fclose(f);
    if (buf.empty()) return HIVE_ERR_CONTENT;
    bool was = S.emu_started;
    if (was) emu.stop();
    hive_result rc = HIVE_OK;
    try {
        Deserializer deser(buf.data(), buf.size());
        emu.loadstate(deser);
    } catch (const std::exception &e) { /* a file that is not a Flycast state (or from another version) */
        say(HIVE_LOG_ERROR, "load_state: %s", e.what());
        rc = HIVE_ERR_CONTENT;
    }
    if (was) emu.start();
    return rc;
}

hive_result cell_set_option(const char *key, const char *value) {
    if (!key || !value) return HIVE_ERR_INVALID_ARG;
    if (!strcmp(key, "resolution")) {
        int n = atoi(value);
        if (n != 480 && n != 720 && n != 960 && n != 1440) return HIVE_ERR_INVALID_ARG;
        config::RenderResolution.set(n);
        return HIVE_OK;
    }
    return HIVE_ERR_UNSUPPORTED;
}

hive_result cell_set_paused(int paused) {
    if (!S.loaded || !S.renderer) return HIVE_OK;
    if (paused && S.emu_started) {
        emu.stop();
        S.emu_started = false;
    } /* resuming: the next run_frame() starts it again */
    return HIVE_OK;
}

hive_result cell_reset(void) {
    if (!S.loaded) return HIVE_ERR_STATE;
    emu.requestReset();
    return HIVE_OK;
}

hive_result cell_flush_saves(void) { return HIVE_OK; /* VMUs are written as the game writes them */ }

void cell_unload(void) {
    renderer_down();
    if (S.loaded) {
        emu.unloadGame();
        S.loaded = false;
    }
}

void cell_shutdown(void) {
    cell_unload();
    if (S.inited) {
        flycast_term();
        S.inited = false;
    }
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "flycast", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info, cell_set_surface,
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    cell_set_option, cell_set_paused,
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}

/* ---------- what Flycast's Android shell (Android.cpp, i18n.cpp, android_storage.h...) used to provide ---------- */

void os_DoEvents() {}
[[noreturn]] void os_DebugBreak() { abort(); }
void SaveAndroidSettings() {}
void dc_exit() { emu.stop(); }
void enableNetworkBroadcast(bool) {}
namespace vgamepad { void setEditMode(bool) {} }

namespace http { /* no network from a cell */
void init() {}
int get(const std::string &, std::vector<u8> &, const Headers *, Headers *) { return -1; }
int post(const std::string &, const char *, const char *, std::vector<u8> &) { return -1; }
}

namespace i18n {
std::string getSystemLocale() { return "en_US"; }
std::string formatShortDateTime(time_t t) {
    char buf[64];
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tmv);
    return buf;
}
std::locale locale::customLocale;
locale::locale() : std::locale(customLocale) {}
}

namespace hostfs {
CustomStorage &customStorage() { /* content:// providers: not used, Hive hands over plain paths */
    class NullStorage : public CustomStorage {
    public:
        bool isKnownPath(const std::string &) override { return false; }
        std::vector<FileInfo> listContent(const std::string &) override { return {}; }
        File *openFile(const std::string &, const std::string &) override { throw StorageException("not available"); }
        std::string getParentPath(const std::string &) override { throw StorageException("not available"); }
        std::string getSubPath(const std::string &, const std::string &) override { throw StorageException("not available"); }
        FileInfo getFileInfo(const std::string &) override { throw StorageException("not available"); }
        bool exists(const std::string &) override { return false; }
        bool addStorage(bool, bool, const std::string &, void (*)(bool, std::string), const std::string &) override { return false; }
    };
    static NullStorage storage;
    return storage;
}
void importHomeDirectory() {}
void exportHomeDirectory() {}
void saveScreenshot(const std::string &, const std::vector<u8> &) {}
}
