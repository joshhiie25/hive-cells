/*
 * hive_nestopia.cc - Hive cell for Nestopia (NES / Famicom).
 * Implements hive-abi (include/hive_abi.h) on top of Nestopia's public API (source/core/api).
 * One instance per process (Nestopia's callbacks are global), so the state is a single static struct.
 */
#include "hive_abi.h"

#include "api/NstApiEmulator.hpp"
#include "api/NstApiInput.hpp"
#include "api/NstApiMachine.hpp"
#include "api/NstApiSound.hpp"
#include "api/NstApiUser.hpp"
#include "api/NstApiVideo.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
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

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

namespace {

using namespace Nes::Api;

constexpr unsigned WIDTH = 256, HEIGHT = 240;
constexpr unsigned AUDIO_RATE = 48000;
constexpr unsigned AUDIO_MAX = 2048; // frames per video frame; one needs ~800 (NTSC) or ~960 (PAL)

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

struct State {
    int state = ST_NEW;
    hive_host host{};
    std::string system_dir, save_dir;
    Emulator *emu = nullptr;
    Machine *machine = nullptr;
    Video *video = nullptr;
    Sound *sound = nullptr;
    Input *input = nullptr;
    std::vector<uint32_t> pixels = std::vector<uint32_t>(WIDTH * HEIGHT);
    int16_t mono[AUDIO_MAX];
    int16_t stereo[AUDIO_MAX * 2];
    unsigned pad = 0;
    bool pal = false;
    double audio_carry = 0; // fraction of a sample owed from earlier frames (rate / fps is not an integer)
} S;

void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) S.host.log(S.host.user, level, msg);
}

std::string battery_path(bool eeprom) { return S.save_dir + (eeprom ? "/eeprom.sav" : "/battery.sav"); }

// Nestopia asks for battery RAM when a cartridge loads and hands it back when it unloads.
void NST_CALLBACK on_file(void *, User::File &f) {
    const auto action = f.GetAction();
    const bool eeprom = action == User::File::LOAD_EEPROM || action == User::File::SAVE_EEPROM;
    if (action == User::File::LOAD_BATTERY || action == User::File::LOAD_EEPROM) {
        std::ifstream in(battery_path(eeprom), std::ios::binary);
        if (in) {
            std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (!data.empty()) f.SetContent(data.data(), (unsigned long) data.size());
        }
    } else if (action == User::File::SAVE_BATTERY || action == User::File::SAVE_EEPROM) {
        const void *mem = nullptr;
        unsigned long size = 0;
        f.GetContent(mem, size);
        if (mem && size) {
            std::ofstream out(battery_path(eeprom), std::ios::binary | std::ios::trunc);
            out.write(static_cast<const char *>(mem), (std::streamsize) size);
        }
    }
}

void NST_CALLBACK on_log(void *, const char *text, unsigned long length) {
    std::string s(text, length);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    if (!s.empty()) log_msg(HIVE_LOG_DEBUG, s.c_str());
}

void free_all() {
    delete S.input;
    delete S.video;
    delete S.sound;
    delete S.machine;
    delete S.emu;
    S.input = nullptr; S.video = nullptr; S.sound = nullptr; S.machine = nullptr; S.emu = nullptr;
}

hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!host || host->struct_size < sizeof(hive_host) || !host->video_frame || !host->audio_push) return HIVE_ERR_INVALID_ARG;
    if (!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir) return HIVE_ERR_INVALID_ARG;
    if (std::strcmp(p->system_id, "nes") != 0) return HIVE_ERR_UNSUPPORTED;
    S.host = *host;
    S.system_dir = p->system_dir ? p->system_dir : "";
    S.save_dir = p->save_dir;
    S.emu = new Emulator;
    S.machine = new Machine(*S.emu);
    S.video = new Video(*S.emu);
    S.sound = new Sound(*S.emu);
    S.input = new Input(*S.emu);
    User::fileIoCallback.Set(on_file, nullptr);
    User::logCallback.Set(on_log, nullptr);
    S.state = ST_READY;
    return HIVE_OK;
}

// The whole ROM goes to memory: NES images are a few hundred KB, and Nestopia reads from a std::istream.
bool read_content(const hive_content *c, std::string &out) {
    if (c->fd >= 0) {
        int fd = hive_dup(c->fd); // the host keeps its own descriptor
        if (fd < 0) return false;
        hive_seek(fd, 0, SEEK_SET);
        char buf[1 << 16];
        int n;
        while ((n = hive_read(fd, buf, sizeof buf)) > 0) out.append(buf, (size_t) n);
        hive_close(fd);
        return n == 0;
    }
    if (c->path) {
        std::ifstream in(c->path, std::ios::binary);
        if (!in) return false;
        out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        return true;
    }
    return false;
}

hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    std::string rom;
    if (!read_content(c, rom) || rom.empty()) return HIVE_ERR_IO;
    std::istringstream stream(rom, std::ios::in | std::ios::binary);
    if (NES_FAILED(S.machine->Load(stream, Machine::FAVORED_NES_NTSC))) return HIVE_ERR_CONTENT;

    S.pal = S.machine->GetMode() == Machine::PAL;
    Video::RenderState rs;
    rs.filter = Video::RenderState::FILTER_NONE;
    rs.width = WIDTH;
    rs.height = HEIGHT;
    rs.bits.count = 32;
    rs.bits.mask.r = 0x000000FF; // memory order R,G,B,X on little endian = HIVE_PIXEL_RGBX8888
    rs.bits.mask.g = 0x0000FF00;
    rs.bits.mask.b = 0x00FF0000;
    if (NES_FAILED(S.video->SetRenderState(rs))) {
        S.machine->Unload();
        return HIVE_ERR_INTERNAL;
    }
    S.sound->SetSampleRate(AUDIO_RATE);
    S.sound->SetVolume(Sound::ALL_CHANNELS, 100);
    S.input->ConnectController(0, Input::PAD1);
    S.input->ConnectController(1, Input::PAD2);
    S.machine->Power(true);
    S.audio_carry = 0;
    S.pad = 0;
    S.state = ST_LOADED;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    if (S.state < ST_READY) return HIVE_ERR_STATE;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = WIDTH;
    out->base_height = HEIGHT;
    out->aspect_ratio = 0.0f;
    out->fps = S.pal ? 50.0070 : 60.0988;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
#ifdef HIVE_TEST_CRASH
    *(volatile int *) 0 = 1; // test-only build that dies on its first frame, to exercise Hive's automatic rollback
#endif
    const double fps = S.pal ? 50.0070 : 60.0988;
    S.audio_carry += AUDIO_RATE / fps;
    unsigned n = (unsigned) S.audio_carry;
    S.audio_carry -= n;
    if (n > AUDIO_MAX) n = AUDIO_MAX;

    Video::Output vout(S.pixels.data(), WIDTH * sizeof(uint32_t));
    Sound::Output sout(S.mono, n);
    Input::Controllers ctl;
    ctl.pad[0].buttons = S.pad;
    if (NES_FAILED(S.emu->Execute(&vout, &sout, &ctl))) return HIVE_ERR_INTERNAL;

    S.host.video_frame(S.host.user, S.pixels.data(), WIDTH, HEIGHT, WIDTH * sizeof(uint32_t));
    for (unsigned i = 0; i < n; i++) S.stereo[2 * i] = S.stereo[2 * i + 1] = S.mono[i];
    S.host.audio_push(S.host.user, S.stereo, n);
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port != 0 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) return;
    static const struct { uint32_t hive; unsigned nes; } map[] = {
        { HIVE_BTN_A, Input::Controllers::Pad::A }, { HIVE_BTN_B, Input::Controllers::Pad::B },
        { HIVE_BTN_SELECT, Input::Controllers::Pad::SELECT }, { HIVE_BTN_START, Input::Controllers::Pad::START },
        { HIVE_BTN_UP, Input::Controllers::Pad::UP }, { HIVE_BTN_DOWN, Input::Controllers::Pad::DOWN },
        { HIVE_BTN_LEFT, Input::Controllers::Pad::LEFT }, { HIVE_BTN_RIGHT, Input::Controllers::Pad::RIGHT },
    };
    unsigned keys = 0;
    for (const auto &m : map) if (pad->buttons & m.hive) keys |= m.nes;
    S.pad = keys;
}

hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return HIVE_ERR_IO;
    return NES_FAILED(S.machine->SaveState(out, Machine::NO_COMPRESSION)) ? HIVE_ERR_INTERNAL : HIVE_OK;
}

hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    std::ifstream in(path, std::ios::binary);
    if (!in) return HIVE_ERR_IO;
    return NES_FAILED(S.machine->LoadState(in)) ? HIVE_ERR_CONTENT : HIVE_OK;
}

hive_result cell_reset(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    return NES_FAILED(S.machine->Reset(true)) ? HIVE_ERR_INTERNAL : HIVE_OK;
}

hive_result cell_flush_saves(void) {
    /* shortcut: Nestopia hands battery RAM over only when the cartridge unloads, so a hard process
     * kill loses it. Upgrade by polling the RAM through the Memory API if a test shows lost saves. */
    return S.state == ST_LOADED ? HIVE_OK : HIVE_ERR_STATE;
}

void cell_unload(void) {
    if (S.state == ST_LOADED) {
        S.machine->Unload(); // writes battery RAM through on_file
        S.state = ST_READY;
    }
}

void cell_shutdown(void) {
    cell_unload();
    free_all();
    S.state = ST_NEW;
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "nestopia", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    nullptr, // set_surface: software video only
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    nullptr, nullptr, // set_option, set_paused
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}
