/*
 * hive_mesen.cpp - Hive cell for Mesen 0.9.9 (NES / Famicom).
 * Implements hive-abi on Mesen's own Console API, the way its libretro adapter drives it but without libretro:
 * a rendering device, an audio device and a key manager plugged into the core. One instance per process.
 */
#include "hive_abi.h"

#include "Core/Console.h"
#include "Core/EmulationSettings.h"
#include "Core/FdsSystemActionManager.h"
#include "Core/GameDatabase.h"
#include "Core/IAudioDevice.h"
#include "Core/IKeyManager.h"
#include "Core/IMessageManager.h"
#include "Core/IRenderingDevice.h"
#include "Core/KeyManager.h"
#include "Core/MessageManager.h"
#include "Core/SaveStateManager.h"
#include "Core/SoundMixer.h"
#include "Core/VideoRenderer.h"
#include "Utilities/FolderUtilities.h"

#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#define hive_dup _dup
#define hive_close _close
#define hive_read _read
#define hive_seek _lseek
#else
#include <unistd.h>
#define hive_dup dup
#define hive_close close
#define hive_read read
#define hive_seek lseek
#endif
#include <fcntl.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

// Mesen's game database (MesenDB.txt) as a byte array; it picks the mapper and controllers of known games.
#include "MesenDB.inc"

namespace {

constexpr unsigned AUDIO_RATE = 48000;
constexpr size_t ROM_MAX = 16u << 20;
constexpr int PORTS = 4;

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

// Button ids of the key codes Mesen asks for: (port << 8) | (id + 1).
enum { K_A, K_B, K_SELECT, K_START, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_L, K_R };

struct Renderer : IRenderingDevice {
    std::vector<uint32_t> out;
    uint32_t w = 0, h = 0;
    void UpdateFrame(void *fb, uint32_t width, uint32_t height) override {
        // Mesen gives 0xAARRGGBB; Hive's window wants the bytes R,G,B,X (0x..BBGGRR).
        const uint32_t *s = static_cast<const uint32_t *>(fb);
        out.resize((size_t) width * height);
        for (size_t i = 0, n = out.size(); i < n; i++) {
            uint32_t p = s[i];
            out[i] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
        }
        w = width;
        h = height;
    }
    void Render() override {}
    void Reset() override {}
    void SetFullscreenMode(bool, void *, uint32_t, uint32_t) override {}
};

struct Sound : IAudioDevice {
    std::vector<int16_t> buf; // interleaved stereo, one frame's worth
    void PlayBuffer(int16_t *b, uint32_t frames, uint32_t, bool stereo) override {
        for (uint32_t i = 0; i < frames; i++) {
            buf.push_back(b[stereo ? i * 2 : i]);
            buf.push_back(b[stereo ? i * 2 + 1 : i]);
        }
    }
    void Stop() override {}
    void Pause() override {}
    void ProcessEndOfFrame() override {}
    void UpdateSoundSettings() override {}
    std::string GetAvailableDevices() override { return ""; }
    void SetAudioDevice(std::string) override {}
    AudioStatistics GetStatistics() override { return AudioStatistics(); }
};

struct Keys : IKeyManager {
    std::shared_ptr<Console> console;
    uint32_t pad[PORTS] = {};
    bool wasDown[2] = {};
    explicit Keys(std::shared_ptr<Console> c) : console(std::move(c)) { KeyManager::RegisterKeyManager(this); }
    ~Keys() override { KeyManager::RegisterKeyManager(nullptr); }
    bool down(int port, int id) const { return port < PORTS && (pad[port] & (1u << id)); }
    void RefreshState() override {
        // FDS: L inserts the next disk, R flips it (edge triggered).
        auto fds = console->GetSystemActionManager<FdsSystemActionManager>();
        bool now[2] = { down(0, K_L), down(0, K_R) };
        if (fds) {
            if (now[0] && !wasDown[0]) fds->InsertNextDisk();
            if (now[1] && !wasDown[1]) fds->SwitchDiskSide();
        }
        wasDown[0] = now[0];
        wasDown[1] = now[1];
    }
    void UpdateDevices() override {}
    bool IsMouseButtonPressed(MouseButton) override { return false; }
    bool IsKeyPressed(uint32_t code) override { return code > 0 && down((int) (code >> 8), (int) ((code - 1) & 0xFF)); }
    std::vector<uint32_t> GetPressedKeys() override { return {}; }
    std::string GetKeyName(uint32_t) override { return ""; }
    uint32_t GetKeyCode(std::string) override { return 0; }
    void SetKeyState(uint16_t, bool) override {}
    void ResetKeyState() override {}
    void SetDisabled(bool) override {}
};

struct Messages : IMessageManager {
    void (*log)(const char *) = nullptr;
    Messages() { MessageManager::RegisterMessageManager(this); }
    ~Messages() { MessageManager::RegisterMessageManager(nullptr); }
    void DisplayMessage(std::string title, std::string message) override {
        if (log) log((title.empty() ? message : "[" + title + "] " + message).c_str());
    }
};

struct {
    int state = ST_NEW;
    hive_host host{};
    std::string save_dir;
    std::shared_ptr<Console> console;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<Sound> sound;
    std::unique_ptr<Keys> keys;
    std::unique_ptr<Messages> messages;
} S;

void log_msg(const char *msg) {
    if (S.host.log) S.host.log(S.host.user, HIVE_LOG_INFO, msg);
}

KeyMappingSet bindings(int port) {
    auto code = [port](int id) { return (uint32_t) ((port << 8) | (id + 1)); };
    KeyMappingSet m;
    m.Mapping1.A = code(K_A);
    m.Mapping1.B = code(K_B);
    m.Mapping1.Start = code(K_START);
    m.Mapping1.Select = code(K_SELECT);
    m.Mapping1.Up = code(K_UP);
    m.Mapping1.Down = code(K_DOWN);
    m.Mapping1.Left = code(K_LEFT);
    m.Mapping1.Right = code(K_RIGHT);
    return m;
}

// The whole ROM in memory (Mesen reads it through a VirtualFile); empty if unreadable or implausibly large.
std::vector<uint8_t> slurp(const hive_content *c) {
    std::vector<uint8_t> data;
    int fd = c->fd >= 0 ? hive_dup(c->fd) : (c->path ? open(c->path, O_RDONLY | O_BINARY) : -1);
    if (fd < 0) return data;
    long end = (long) hive_seek(fd, 0, SEEK_END);
    if (end > 0 && (unsigned long) end <= ROM_MAX && hive_seek(fd, 0, SEEK_SET) == 0) {
        data.resize((size_t) end);
        size_t got = 0;
        int n;
        while (got < data.size() && (n = (int) hive_read(fd, data.data() + got, (unsigned) (data.size() - got))) > 0) {
            got += (size_t) n;
        }
        if (got != data.size()) data.clear();
    }
    hive_close(fd);
    return data;
}

hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!host || host->struct_size < sizeof(hive_host) || !host->video_frame || !host->audio_push) return HIVE_ERR_INVALID_ARG;
    if (!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir) return HIVE_ERR_INVALID_ARG;
    if (strcmp(p->system_id, "nes") != 0) return HIVE_ERR_UNSUPPORTED;
    S.host = *host;
    S.save_dir = p->save_dir;
    // Mesen keeps its files (disksys.rom for FDS, saves) under these two folders.
    FolderUtilities::SetHomeFolder(p->system_dir ? p->system_dir : p->save_dir);
    FolderUtilities::SetFolderOverrides(p->save_dir, "", "");

    S.console.reset(new Console());
    S.console->Init();
    S.renderer.reset(new Renderer());
    S.console->GetVideoRenderer()->RegisterRenderingDevice(S.renderer.get());
    S.sound.reset(new Sound());
    S.console->GetSoundMixer()->RegisterAudioDevice(S.sound.get());
    S.keys.reset(new Keys(S.console));
    S.messages.reset(new Messages());
    S.messages->log = log_msg;

    std::stringstream db;
    db.write((const char *) MesenDatabase, sizeof(MesenDatabase));
    GameDatabase::LoadGameDb(db);

    EmulationSettings *s = S.console->GetSettings();
    s->SetFlags(EmulationFlags::FdsAutoLoadDisk);
    s->SetFlags(EmulationFlags::AutoConfigureInput);
    s->SetFlags(EmulationFlags::FdsAutoInsertDisk);
    s->SetSampleRate(AUDIO_RATE);
    s->SetAutoSaveOptions(0, false);
    s->SetRewindBufferSize(0);
    s->SetMasterVolume(10.0);
    S.state = ST_READY;
    return HIVE_OK;
}

hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    std::vector<uint8_t> rom = slurp(c);
    if (rom.empty()) return HIVE_ERR_IO;

    EmulationSettings *s = S.console->GetSettings();
    s->SetControllerType(0, ControllerType::StandardController);
    s->SetControllerType(1, ControllerType::StandardController);
    s->SetControllerType(2, ControllerType::None);
    s->SetControllerType(3, ControllerType::None);
    VirtualFile file(rom.data(), rom.size(), c->name ? c->name : "game.nes");
    if (!S.console->Initialize(file)) return HIVE_ERR_CONTENT;
    // The game database may have changed the controller types; bind the keys after it.
    for (int port = 0; port < PORTS; port++) s->SetControllerKeys(port, bindings(port));
    S.state = ST_LOADED;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = 256;
    out->base_height = 240;
    out->aspect_ratio = 0.0f;
    out->fps = S.console->GetModel() == NesModel::NTSC ? 60.0988 : 50.007;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

hive_result cell_run_frame() {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.sound->buf.clear();
    S.console->RunSingleFrame();
    if (S.renderer->w) {
        S.host.video_frame(S.host.user, S.renderer->out.data(), S.renderer->w, S.renderer->h, (size_t) S.renderer->w * 4);
    }
    if (!S.sound->buf.empty()) S.host.audio_push(S.host.user, S.sound->buf.data(), S.sound->buf.size() / 2);
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port >= 2 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) return;
    static const struct { uint32_t hive; int id; } map[] = {
        { HIVE_BTN_A, K_A }, { HIVE_BTN_B, K_B }, { HIVE_BTN_SELECT, K_SELECT }, { HIVE_BTN_START, K_START },
        { HIVE_BTN_UP, K_UP }, { HIVE_BTN_DOWN, K_DOWN }, { HIVE_BTN_LEFT, K_LEFT }, { HIVE_BTN_RIGHT, K_RIGHT },
        { HIVE_BTN_L, K_L }, { HIVE_BTN_R, K_R },
    };
    uint32_t bits = 0;
    for (auto &m : map) {
        if (pad->buttons & m.hive) bits |= 1u << m.id;
    }
    S.keys->pad[port] = bits;
}

hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    std::stringstream ss;
    S.console->GetSaveStateManager()->SaveState(ss);
    std::string data = ss.str();
    FILE *f = fopen(path, "wb");
    if (!f) return HIVE_ERR_IO;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fclose(f) == 0 && ok;
    return ok ? HIVE_OK : HIVE_ERR_IO;
}

hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    FILE *f = fopen(path, "rb");
    if (!f) return HIVE_ERR_IO;
    std::string data;
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) data.append(chunk, n);
    fclose(f);
    std::stringstream ss;
    ss.write(data.data(), (std::streamsize) data.size());
    bool ok = S.console->GetSaveStateManager()->LoadState(ss, false);
    if (ok) S.console->GetSettings()->SetSampleRate(AUDIO_RATE);
    return ok ? HIVE_OK : HIVE_ERR_CONTENT;
}

hive_result cell_reset() {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.console->Reset(true);
    return HIVE_OK;
}

hive_result cell_flush_saves() {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.console->SaveBatteries();
    return HIVE_OK;
}

void cell_unload() {
    if (S.state == ST_LOADED) {
        S.console->SaveBatteries();
        S.state = ST_READY;
    }
}

void cell_shutdown() {
    cell_unload();
    if (S.console) {
        S.messages.reset();
        S.keys.reset();
        S.console->GetSoundMixer()->RegisterAudioDevice(nullptr);
        S.console->GetVideoRenderer()->UnregisterRenderingDevice(S.renderer.get());
        S.console->Release(true);
    }
    S.sound.reset();
    S.renderer.reset();
    S.console.reset();
    S.state = ST_NEW;
}

hive_result c_option(const char *key, const char *value) {
    if (!key || !value) return HIVE_ERR_INVALID_ARG;
    if (S.state == ST_NEW) return HIVE_ERR_STATE;
    EmulationSettings *s = S.console->GetSettings();
    std::string v = value;
    if (strcmp(key, "region") == 0) {
        if (v == "auto") s->SetNesModel(NesModel::Auto);
        else if (v == "ntsc") s->SetNesModel(NesModel::NTSC);
        else if (v == "pal") s->SetNesModel(NesModel::PAL);
        else if (v == "dendy") s->SetNesModel(NesModel::Dendy);
        else return HIVE_ERR_INVALID_ARG;
        return HIVE_OK;
    }
    if (strcmp(key, "sprite_limit") == 0) { // "on" = the real 8 sprites per line (flicker); "off" removes it
        if (v != "on" && v != "off") return HIVE_ERR_INVALID_ARG;
        if (v == "off") s->SetFlags(EmulationFlags::RemoveSpriteLimit | EmulationFlags::AdaptiveSpriteLimit);
        else s->ClearFlags(EmulationFlags::RemoveSpriteLimit | EmulationFlags::AdaptiveSpriteLimit);
        return HIVE_OK;
    }
    return HIVE_ERR_UNSUPPORTED;
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "mesen", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    nullptr, /* set_surface: software video only */
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    c_option, nullptr, /* set_option, set_paused */
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}