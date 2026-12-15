/*
 * hive_bsnes.cc - Hive cell for bsnes v115 (SNES / Super Famicom).
 * Implements hive-abi (include/hive_abi.h) on top of bsnes' Emulator::Interface / Emulator::Platform.
 * The platform glue follows bsnes' own libretro target (target-libretro/program.cpp), without libretro.
 * One instance per process (bsnes keeps its machine in globals), so the state is a single static struct.
 */
#include "hive_abi.h"

#include <emulator/emulator.hpp>
#include <sfc/interface/interface.hpp>
#include <heuristics/heuristics.hpp>
#include <heuristics/heuristics.cpp>
#include <heuristics/super-famicom.cpp>
using namespace nall;

#include "resources.hpp" // iplrom (64 bytes) and Boards (the board database)

#include <cstdio>
#include <cstring>
#include <fstream>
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

constexpr unsigned OUT_W = 512, OUT_H = 448; // bsnes frames are 256 or 512 wide and 240 or 480 tall; every one is resampled to this
constexpr unsigned AUDIO_RATE = 48000;       // Emulator::Audio's default frequency
constexpr unsigned AUDIO_MAX = 4096;         // frames per video frame; one needs ~800 (NTSC) or ~960 (PAL)

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

struct State {
    int state = ST_NEW;
    hive_host host{};
    std::string save_dir;
    Emulator::Interface *emu = nullptr;
    // the cartridge, split the way bsnes' Program::loadSuperFamicom does
    vector<uint8_t> program, data, expansion;
    string manifest, region = "NTSC";
    std::vector<uint32_t> pixels = std::vector<uint32_t>(OUT_W * OUT_H);
    int16_t audio[AUDIO_MAX * 2];
    unsigned audio_n = 0;
    uint32_t pad[2] = {0, 0};
} S;

void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) S.host.log(S.host.user, level, msg);
}

uint8_t expand5(unsigned c) { return (uint8_t) (c << 3 | c >> 2); }

struct Host : Emulator::Platform {
    auto open(uint id, string name, vfs::file::mode mode, bool required) -> shared_pointer<vfs::file> override {
        if (name == "ipl.rom" && mode == vfs::file::mode::read) return vfs::memory::file::open(iplrom, sizeof(iplrom));
        if (name == "boards.bml" && mode == vfs::file::mode::read) return vfs::memory::file::open(Boards, sizeof(Boards));
        if (id != SuperFamicom::ID::SuperFamicom) return {};
        if (mode == vfs::file::mode::read) {
            if (name == "manifest.bml") return vfs::memory::file::open(S.manifest.data<uint8_t>(), S.manifest.size());
            if (name == "program.rom") return vfs::memory::file::open(S.program.data(), S.program.size());
            if (name == "data.rom") return vfs::memory::file::open(S.data.data(), S.data.size());
            if (name == "expansion.rom") return vfs::memory::file::open(S.expansion.data(), S.expansion.size());
        }
        if (name == "save.ram") return vfs::fs::file::open(string{S.save_dir.c_str(), "/battery.sav"}, mode);
        return {}; // shortcut: no MSU-1 audio, no RTC file, no firmware dumps; bsnes' own libretro target serves none either
    }

    auto load(uint id, string name, string type, vector<string> options) -> Emulator::Platform::Load override {
        if (id == SuperFamicom::ID::SuperFamicom) return {id, S.region};
        return {id, options(0)};
    }

    auto videoFrame(const uint16 *data, uint pitch, uint width, uint height, uint scale) -> void override {
        if (scale != 1 || !width || !height) return; // HD Mode 7 stays off (Hacks/PPU/Mode7/Scale = 1)
        const uint m = height / 240 ? height / 240 : 1;
        const uint top = 8 * m, visible = height - 16 * m; // drop the 8 overscan lines at each end: 224 (or 448) remain
        uint32_t lut[32];
        for (unsigned c = 0; c < 32; c++) lut[c] = expand5(c);
        for (uint y = 0; y < OUT_H; y++) {
            auto row = (const uint16 *) ((const uint8_t *) data + (size_t) (top + y * visible / OUT_H) * pitch);
            uint32_t *out = &S.pixels[(size_t) y * OUT_W];
            for (uint x = 0; x < OUT_W; x++) {
                const uint16 v = row[x * width / OUT_W]; // bsnes writes 0RGB1555
                out[x] = lut[v >> 10 & 31] | lut[v >> 5 & 31] << 8 | lut[v & 31] << 16 | 0xFF000000u; // bytes R,G,B,X
            }
        }
        S.host.video_frame(S.host.user, S.pixels.data(), OUT_W, OUT_H, OUT_W * sizeof(uint32_t));
    }

    auto audioFrame(const double *samples, uint channels) -> void override {
        if (S.audio_n >= AUDIO_MAX) return;
        for (uint c = 0; c < 2; c++) {
            double v = samples[c < channels ? c : 0] * 0x8000;
            v = v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v;
            S.audio[S.audio_n * 2 + c] = (int16_t) floor(v + 0.5);
        }
        S.audio_n++;
    }

    auto inputPoll(uint port, uint device, uint input) -> int16 override {
        if (device != SuperFamicom::ID::Device::Gamepad || input >= 12) return 0;
        if (port != SuperFamicom::ID::Port::Controller1 && port != SuperFamicom::ID::Port::Controller2) return 0;
        static const uint32_t map[12] = { // bsnes' input order: up down left right b a y x l r select start
            HIVE_BTN_UP, HIVE_BTN_DOWN, HIVE_BTN_LEFT, HIVE_BTN_RIGHT, HIVE_BTN_B, HIVE_BTN_A,
            HIVE_BTN_Y, HIVE_BTN_X, HIVE_BTN_L, HIVE_BTN_R, HIVE_BTN_SELECT, HIVE_BTN_START,
        };
        return S.pad[port == SuperFamicom::ID::Port::Controller2] & map[input] ? 1 : 0;
    }
} host;

bool read_content(const hive_content *c, std::vector<uint8_t> &out) {
    if (c->fd >= 0) {
        int fd = hive_dup(c->fd); // the host keeps its own descriptor
        if (fd < 0) return false;
        hive_seek(fd, 0, SEEK_SET);
        uint8_t buf[1 << 16];
        int n;
        while ((n = hive_read(fd, buf, sizeof buf)) > 0) out.insert(out.end(), buf, buf + n);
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

// Mirrors Program::loadSuperFamicom: strip a copier header, ask the heuristics for a manifest, split the image.
bool parse_rom(const std::vector<uint8_t> &bytes, const char *name) {
    vector<uint8_t> rom;
    rom.resize(bytes.size());
    memory::copy(rom.data(), bytes.data(), bytes.size());
    if (rom.size() < 0x8000) return false;
    if ((rom.size() & 0x7fff) == 512) {
        memory::move(&rom[0], &rom[512], rom.size() - 512);
        rom.resize(rom.size() - 512);
    }
    auto h = Heuristics::SuperFamicom(rom, name);
    S.region = h.videoRegion();
    S.manifest = h.manifest();
    S.program.reset(); S.data.reset(); S.expansion.reset();
    uint offset = 0;
    if (auto size = h.programRomSize()) { S.program.resize(size); memory::copy(&S.program[0], &rom[offset], size); offset += size; }
    if (auto size = h.dataRomSize()) { S.data.resize(size); memory::copy(&S.data[0], &rom[offset], size); offset += size; }
    if (auto size = h.expansionRomSize()) { S.expansion.resize(size); memory::copy(&S.expansion[0], &rom[offset], size); offset += size; }
    return true;
}

hive_result cell_init(const hive_host *h, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!h || h->struct_size < sizeof(hive_host) || !h->video_frame || !h->audio_push) return HIVE_ERR_INVALID_ARG;
    if (!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir) return HIVE_ERR_INVALID_ARG;
    if (std::strcmp(p->system_id, "snes") != 0) return HIVE_ERR_UNSUPPORTED;
    S.host = *h;
    S.save_dir = p->save_dir;
    Emulator::platform = &host;
    S.emu = new SuperFamicom::Interface;
    S.emu->configure("Hacks/Coprocessor/PreferHLE", "true"); // as bsnes' libretro default: DSP-n games need no firmware dump
    S.state = ST_READY;
    return HIVE_OK;
}

hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    std::vector<uint8_t> bytes;
    if (!read_content(c, bytes) || bytes.empty()) return HIVE_ERR_IO;
    if (!parse_rom(bytes, c->name ? c->name : "game.sfc")) return HIVE_ERR_CONTENT;
    // shortcut: bsnes' libretro target also applies per-game hacks by title (about 15 games); not ported, add if a game misbehaves
    S.emu->unload();
    if (!S.emu->load()) return HIVE_ERR_CONTENT;
    S.emu->power();
    S.emu->connect(SuperFamicom::ID::Port::Controller1, SuperFamicom::ID::Device::Gamepad);
    S.emu->connect(SuperFamicom::ID::Port::Controller2, SuperFamicom::ID::Device::Gamepad);
    S.pad[0] = S.pad[1] = 0;
    S.state = ST_LOADED;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    if (S.state < ST_READY) return HIVE_ERR_STATE;
    const bool pal = S.region == "PAL";
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = OUT_W;
    out->base_height = OUT_H;
    out->aspect_ratio = pal ? 1.584216f : 1.306122f; // 8:7 pixels, as bsnes' libretro target reports
    out->fps = pal ? 21281370.0 / 425568.0 : 21477272.0 / 357366.0;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
#ifdef HIVE_TEST_CRASH
    *(volatile int *) 0 = 1; // test-only build that dies on its first frame, to exercise Hive's automatic rollback
#endif
    S.audio_n = 0;
    S.emu->run(); // calls videoFrame once, and audioFrame for every sample
    S.host.audio_push(S.host.user, S.audio, S.audio_n);
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port > 1 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) return;
    S.pad[port] = pad->buttons;
}

hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    auto s = S.emu->serialize();
    if (!s.size()) return HIVE_ERR_INTERNAL;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return HIVE_ERR_IO;
    out.write((const char *) s.data(), (std::streamsize) s.size());
    return out ? HIVE_OK : HIVE_ERR_IO;
}

hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!path) return HIVE_ERR_INVALID_ARG;
    std::ifstream in(path, std::ios::binary);
    if (!in) return HIVE_ERR_IO;
    std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.empty()) return HIVE_ERR_CONTENT;
    serializer s((const uint8_t *) data.data(), data.size());
    return S.emu->unserialize(s) ? HIVE_OK : HIVE_ERR_CONTENT;
}

hive_result cell_reset(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.emu->reset();
    return HIVE_OK;
}

hive_result cell_flush_saves(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.emu->save(); // writes battery RAM through Host::open("save.ram")
    return HIVE_OK;
}

void cell_unload(void) {
    if (S.state == ST_LOADED) {
        S.emu->unload(); // saves, then drops the cartridge
        S.state = ST_READY;
    }
}

void cell_shutdown(void) {
    cell_unload();
    delete S.emu;
    S.emu = nullptr;
    S.state = ST_NEW;
}

const hive_cell_api CELL_API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "bsnes", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    nullptr, // set_surface: software video only
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    nullptr, nullptr, // set_option, set_paused
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

} // namespace

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &CELL_API : nullptr;
}
