/*
 * hive_melonds.cpp - Hive cell for melonDS (Nintendo DS).
 * Implements hive-abi (include/hive_abi.h) on top of melonDS's core library (upstream/src), without its Qt/SDL frontend:
 * this file also provides melonDS's Platform layer (files, threads, time) for the core.
 * One console per process. No BIOS or firmware files: melonDS's FreeBIOS and generated firmware are used, so games
 * boot "direct" (as if the firmware had launched them). Both screens are composed into one frame (vertical or
 * horizontal, an option); the touch screen is driven by hive-abi's set_pointer.
 * shortcut: interpreter only (no JIT), software 3D renderer, DS mode only (no DSi), no Wi-Fi/camera/mic, no cheats.
 */
#include "hive_abi.h"

#include "Args.h"
#include "NDS.h"
#include "NDSCart.h"
#include "Platform.h"
#include "Savestate.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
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

using namespace melonDS;

constexpr unsigned SW = 256, SH = 192;
constexpr unsigned AUDIO_RATE = 48000;
constexpr unsigned AUDIO_MAX = 4096; // stereo frames per video frame; one needs ~800

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

struct State {
    int state = ST_NEW;
    hive_host host{};
    std::string system_dir, save_dir, rom_name;
    std::unique_ptr<NDS> nds;
    bool horizontal = false; // screen layout: side by side instead of stacked
    unsigned width = SW, height = SH * 2;
    std::vector<uint32_t> pixels;
    int16_t audio[AUDIO_MAX * 2];
    unsigned pad = 0;
    std::atomic<int> pointer_down{0}, pointer_x{0}, pointer_y{0};
} S;

std::string save_path() { return S.save_dir + "/battery.sav"; }

void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) S.host.log(S.host.user, level, msg);
}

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
        FILE *f = std::fopen(c->path, "rb");
        if (!f) return false;
        uint8_t buf[1 << 16];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.insert(out.end(), buf, buf + n);
        std::fclose(f);
        return true;
    }
    return false;
}

// ---- layout of the composed frame ----

void set_layout(bool horizontal) {
    S.horizontal = horizontal;
    S.width = horizontal ? SW * 2 : SW;
    S.height = horizontal ? SH : SH * 2;
    S.pixels.assign((size_t) S.width * S.height, 0xFF000000u);
}

// The software renderer already writes bytes R,G,B (r | g<<8 | b<<16), which is Hive's RGBX8888; only the X byte is forced.
inline uint32_t to_rgbx(uint32_t p) { return p | 0xFF000000u; }

void compose() {
    // the buffer just finished is Framebuffer[FrontBuffer]; [0] is the top screen while POWCNT1 bit 15 is set (the usual case)
    GPU &gpu = S.nds->GPU;
    const uint32_t *src[2] = { gpu.Framebuffer[gpu.FrontBuffer][0].get(), gpu.Framebuffer[gpu.FrontBuffer][1].get() };
    if (!src[0] || !src[1]) return;
    for (int s = 0; s < 2; s++) {
        for (unsigned y = 0; y < SH; y++) {
            uint32_t *dst = S.horizontal ? &S.pixels[(size_t) y * S.width + (size_t) s * SW]
                                         : &S.pixels[(size_t) (s * SH + y) * S.width];
            const uint32_t *line = src[s] + (size_t) y * SW;
            for (unsigned x = 0; x < SW; x++) dst[x] = to_rgbx(line[x]);
        }
    }
}

// ---- hive-abi ----

hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!host || !p || host->struct_size < sizeof(hive_host) || p->struct_size < sizeof(hive_init_params)) return HIVE_ERR_INVALID_ARG;
    S.host = *host; // host callbacks stay valid; the host struct itself only during this call
    S.system_dir = p->system_dir ? p->system_dir : "";
    S.save_dir = p->save_dir ? p->save_dir : "";
    set_layout(false);
    S.pad = 0;
    S.state = ST_READY;
    return HIVE_OK;
}

// melonDS parses any bytes as a cartridge and then crashes on garbage, so the header is checked first:
// it must fit the file and its ARM9 and ARM7 binaries must lie inside the image.
bool looks_like_nds(const std::vector<uint8_t> &rom) {
    if (rom.size() < 0x200) return false;
    auto u32at = [&](size_t o) { return (uint64_t) rom[o] | (uint64_t) rom[o + 1] << 8 | (uint64_t) rom[o + 2] << 16 | (uint64_t) rom[o + 3] << 24; };
    return u32at(0x20) + u32at(0x2C) <= rom.size() && u32at(0x30) + u32at(0x3C) <= rom.size() && u32at(0x2C) > 0 && u32at(0x3C) > 0;
}

hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    std::vector<uint8_t> rom;
    if (!read_content(c, rom) || rom.empty()) return HIVE_ERR_IO;
    if (!looks_like_nds(rom)) return HIVE_ERR_CONTENT;

    NDSArgs args;
    args.JIT = std::nullopt;
    args.OutputSampleRate = AUDIO_RATE;
    auto nds = std::make_unique<NDS>(std::move(args), nullptr);

    NDSCart::NDSCartArgs cart_args;
    if (FILE *f = std::fopen(save_path().c_str(), "rb")) { // the battery save of an earlier session
        std::fseek(f, 0, SEEK_END);
        long len = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (len > 0) {
            cart_args.SRAM = std::make_unique<u8[]>((size_t) len);
            cart_args.SRAMLength = (u32) len;
            if (std::fread(cart_args.SRAM.get(), 1, (size_t) len, f) != (size_t) len) { cart_args.SRAM.reset(); cart_args.SRAMLength = 0; }
        }
        std::fclose(f);
    }
    auto data = std::make_unique<u8[]>(rom.size());
    std::memcpy(data.get(), rom.data(), rom.size());
    auto cart = NDSCart::ParseROM(std::move(data), (u32) rom.size(), nullptr, std::move(cart_args));
    if (!cart) return HIVE_ERR_CONTENT;

    S.rom_name = c->name ? c->name : "game.nds";
    nds->SetNDSCart(std::move(cart));
    nds->Reset();
    nds->SetupDirectBoot(S.rom_name);
    nds->Start();
    S.nds = std::move(nds);
    set_layout(S.horizontal);
    S.state = ST_LOADED;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = S.width;
    out->base_height = S.height;
    out->aspect_ratio = 0.0f;
    out->fps = 33513982.0 / 560190.0; // 59.8261 Hz
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

// x, y: 0..32767 across the composed frame. Only the bottom screen is a touch screen.
void apply_pointer() {
    if (!S.pointer_down.load()) { S.nds->ReleaseScreen(); return; }
    double fx = S.pointer_x.load() / 32767.0 * S.width, fy = S.pointer_y.load() / 32767.0 * S.height;
    double sx = S.horizontal ? fx - SW : fx, sy = S.horizontal ? fy : fy - SH;
    if (sx < 0 || sy < 0 || sx >= SW || sy >= SH) { S.nds->ReleaseScreen(); return; } // on the top screen
    S.nds->TouchScreen((u16) sx, (u16) sy);
}

hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    // Hive's buttons to the DS key register (bit set = released): A B Select Start Right Left Up Down R L X Y
    static const struct { unsigned hive; unsigned ds; } MAP[] = {
        { HIVE_BTN_A, 0 }, { HIVE_BTN_B, 1 }, { HIVE_BTN_SELECT, 2 }, { HIVE_BTN_START, 3 }, { HIVE_BTN_RIGHT, 4 },
        { HIVE_BTN_LEFT, 5 }, { HIVE_BTN_UP, 6 }, { HIVE_BTN_DOWN, 7 }, { HIVE_BTN_R, 8 }, { HIVE_BTN_L, 9 },
        { HIVE_BTN_X, 10 }, { HIVE_BTN_Y, 11 },
    };
    u32 mask = 0xFFF;
    for (const auto &m : MAP) if (S.pad & m.hive) mask &= ~(1u << m.ds);
    S.nds->SetKeyMask(mask);
    apply_pointer();

    S.nds->RunFrame();

    compose();
    if (S.host.video_frame) S.host.video_frame(S.host.user, S.pixels.data(), S.width, S.height, (size_t) S.width * 4);
    int n = S.nds->SPU.GetOutputSize();
    if (n > (int) AUDIO_MAX) n = AUDIO_MAX;
    if (n > 0) {
        n = S.nds->SPU.ReadOutput(S.audio, n);
        if (n > 0 && S.host.audio_push) S.host.audio_push(S.host.user, S.audio, (size_t) n);
    }
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *p) {
    if (port == 0 && p) S.pad = p->buttons;
}

hive_result cell_set_pointer(int down, int x, int y) {
    S.pointer_x = x < 0 ? 0 : x > 32767 ? 32767 : x;
    S.pointer_y = y < 0 ? 0 : y > 32767 ? 32767 : y;
    S.pointer_down = down ? 1 : 0;
    return HIVE_OK;
}

hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    Savestate state;
    if (!S.nds->DoSavestate(&state) || state.Error) return HIVE_ERR_STATE;
    FILE *f = std::fopen(path, "wb");
    if (!f) return HIVE_ERR_IO;
    bool ok = std::fwrite(state.Buffer(), 1, state.Length(), f) == state.Length();
    ok = (std::fclose(f) == 0) && ok;
    return ok ? HIVE_OK : HIVE_ERR_IO;
}

hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    FILE *f = std::fopen(path, "rb");
    if (!f) return HIVE_ERR_IO;
    std::vector<uint8_t> buf;
    uint8_t chunk[1 << 16];
    size_t n;
    while ((n = std::fread(chunk, 1, sizeof chunk, f)) > 0) buf.insert(buf.end(), chunk, chunk + n);
    std::fclose(f);
    if (buf.empty()) return HIVE_ERR_CONTENT;
    Savestate state(buf.data(), (u32) buf.size(), false);
    if (state.Error || !S.nds->DoSavestate(&state) || state.Error) return HIVE_ERR_CONTENT;
    return HIVE_OK;
}

hive_result cell_set_option(const char *key, const char *value) {
    if (!key || !value) return HIVE_ERR_INVALID_ARG;
    if (std::strcmp(key, "screen_layout") == 0) {
        bool horizontal = std::strcmp(value, "horizontal") == 0;
        set_layout(horizontal); // Hive applies options after load() and asks for av_info again, so the size may change here
        return HIVE_OK;
    }
    return HIVE_ERR_UNSUPPORTED;
}

hive_result cell_reset(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    S.nds->Reset();
    S.nds->SetupDirectBoot(S.rom_name);
    S.nds->Start();
    return HIVE_OK;
}

hive_result cell_flush_saves(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    const u8 *sav = S.nds->GetNDSSave();
    u32 len = S.nds->GetNDSSaveLength();
    if (!sav || !len) return HIVE_OK; // this cart has no save memory
    FILE *f = std::fopen(save_path().c_str(), "wb");
    if (!f) return HIVE_ERR_IO;
    bool ok = std::fwrite(sav, 1, len, f) == len;
    ok = (std::fclose(f) == 0) && ok;
    return ok ? HIVE_OK : HIVE_ERR_IO;
}

void cell_unload(void) {
    if (S.state == ST_LOADED) {
        cell_flush_saves();
        S.nds.reset();
        S.state = ST_READY;
    }
}

void cell_shutdown(void) {
    cell_unload();
    S.state = ST_NEW;
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "melonds", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    nullptr, // set_surface: software video only
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    cell_set_option, nullptr, // set_paused
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
    cell_set_pointer,
};

} // namespace

// ---- melonDS's Platform layer: what the core asks of its host ----

namespace melonDS::Platform {

struct FileHandle { FILE *f; };
struct Thread { std::thread t; };
struct Semaphore { std::mutex m; std::condition_variable cv; int n = 0; };
struct Mutex { std::mutex m; };
struct AACDecoder {};
struct DynamicLibrary {};

void SignalStop(StopReason, void *) {}

std::string GetLocalFilePath(const std::string &filename) { return S.save_dir + "/" + filename; }

static bool exists(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0; }

FileHandle *OpenFile(const std::string &path, FileMode mode) {
    const bool w = mode & FileMode::Write, r = mode & FileMode::Read, keep = mode & FileMode::Preserve,
               nocreate = mode & FileMode::NoCreate, app = mode & FileMode::Append;
    const char *m;
    if (app) m = "ab";
    else if (!w) m = "rb";
    else if (keep) { if (exists(path)) m = "r+b"; else if (nocreate) return nullptr; else m = "w+b"; }
    else m = r ? "w+b" : "wb";
    FILE *f = std::fopen(path.c_str(), m);
    return f ? new FileHandle{ f } : nullptr;
}
FileHandle *OpenLocalFile(const std::string &path, FileMode mode) { return OpenFile(GetLocalFilePath(path), mode); }
bool FileExists(const std::string &name) { return exists(name); }
bool LocalFileExists(const std::string &name) { return exists(GetLocalFilePath(name)); }
bool CheckFileWritable(const std::string &filepath) { FILE *f = std::fopen(filepath.c_str(), "ab"); if (f) std::fclose(f); return f != nullptr; }
bool CheckLocalFileWritable(const std::string &filepath) { return CheckFileWritable(GetLocalFilePath(filepath)); }
bool CloseFile(FileHandle *file) { bool ok = file && std::fclose(file->f) == 0; delete file; return ok; }
bool IsEndOfFile(FileHandle *file) { return std::feof(file->f) != 0; }
bool FileReadLine(char *str, int count, FileHandle *file) { return std::fgets(str, count, file->f) != nullptr; }
u64 FilePosition(FileHandle *file) { return (u64) std::ftell(file->f); }
bool FileSeek(FileHandle *file, s64 offset, FileSeekOrigin origin) {
    return std::fseek(file->f, (long) offset, origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END) == 0;
}
void FileRewind(FileHandle *file) { std::rewind(file->f); }
u64 FileRead(void *data, u64 size, u64 count, FileHandle *file) { return std::fread(data, (size_t) size, (size_t) count, file->f); }
bool FileFlush(FileHandle *file) { return std::fflush(file->f) == 0; }
u64 FileWrite(const void *data, u64 size, u64 count, FileHandle *file) { return std::fwrite(data, (size_t) size, (size_t) count, file->f); }
u64 FileWriteFormatted(FileHandle *file, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = std::vfprintf(file->f, fmt, ap);
    va_end(ap);
    return n < 0 ? 0 : (u64) n;
}
u64 FileLength(FileHandle *file) {
    long cur = std::ftell(file->f);
    std::fseek(file->f, 0, SEEK_END);
    long len = std::ftell(file->f);
    std::fseek(file->f, cur, SEEK_SET);
    return (u64) len;
}

void Log(LogLevel level, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    size_t n = std::strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    log_msg(level == Error ? HIVE_LOG_ERROR : level == Warn ? HIVE_LOG_WARN : level == Info ? HIVE_LOG_INFO : HIVE_LOG_DEBUG, buf);
}

Thread *Thread_Create(std::function<void()> func) { return new Thread{ std::thread(std::move(func)) }; }
void Thread_Free(Thread *t) { if (t->t.joinable()) t->t.detach(); delete t; }
void Thread_Wait(Thread *t) { if (t->t.joinable()) t->t.join(); }

Semaphore *Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore *s) { delete s; }
void Semaphore_Reset(Semaphore *s) { std::lock_guard<std::mutex> l(s->m); s->n = 0; }
void Semaphore_Wait(Semaphore *s) { std::unique_lock<std::mutex> l(s->m); s->cv.wait(l, [s] { return s->n > 0; }); s->n--; }
bool Semaphore_TryWait(Semaphore *s, int timeout_ms) {
    std::unique_lock<std::mutex> l(s->m);
    if (!s->cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [s] { return s->n > 0; })) return false;
    s->n--;
    return true;
}
void Semaphore_Post(Semaphore *s, int count) { { std::lock_guard<std::mutex> l(s->m); s->n += count; } s->cv.notify_all(); }

Mutex *Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex *m) { delete m; }
void Mutex_Lock(Mutex *m) { m->m.lock(); }
void Mutex_Unlock(Mutex *m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex *m) { return m->m.try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }
u64 GetMSCount() { return (u64) std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
u64 GetUSCount() { return (u64) std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// The cart hands over only the changed range of its save memory.
void WriteNDSSave(const u8 *savedata, u32 savelen, u32 writeoffset, u32 writelen, void *) {
    if (!savedata || writeoffset + writelen > savelen) return;
    const std::string path = save_path();
    FILE *f = std::fopen(path.c_str(), exists(path) ? "r+b" : "w+b");
    if (!f) return;
    std::fseek(f, (long) writeoffset, SEEK_SET);
    std::fwrite(savedata + writeoffset, 1, writelen, f);
    std::fclose(f);
}
void WriteGBASave(const u8 *, u32, u32, u32, void *) {}
void WriteFirmware(const Firmware &, u32, u32, void *) {}
void WriteDateTime(int, int, int, int, int, int, void *) {}

// no local multiplayer, network, camera, microphone, AAC (DSi), add-ons or dynamic libraries
void MP_Begin(void *) {}
void MP_End(void *) {}
int MP_SendPacket(u8 *, int, u64, void *) { return 0; }
int MP_RecvPacket(u8 *, u64 *, void *) { return 0; }
int MP_SendCmd(u8 *, int, u64, void *) { return 0; }
int MP_SendReply(u8 *, int, u64, u16, void *) { return 0; }
int MP_SendAck(u8 *, int, u64, void *) { return 0; }
int MP_RecvHostPacket(u8 *, u64 *, void *) { return 0; }
u16 MP_RecvReplies(u8 *, u64, u16, void *) { return 0; }
int Net_SendPacket(u8 *, int, void *) { return 0; }
int Net_RecvPacket(u8 *, void *) { return 0; }
void Camera_Start(int, void *) {}
void Camera_Stop(int, void *) {}
void Camera_CaptureFrame(int, u32 *, int, int, bool, void *) {}
void Mic_Start(void *) {}
void Mic_Stop(void *) {}
int Mic_ReadInput(s16 *data, int maxlength, void *) { std::memset(data, 0, (size_t) maxlength * sizeof(s16)); return maxlength; }
AACDecoder *AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder *) {}
bool AAC_Configure(AACDecoder *, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder *, const void *, int, void *, int) { return false; }
bool Addon_KeyDown(KeyType, void *) { return false; }
void Addon_RumbleStart(u32, void *) {}
void Addon_RumbleStop(void *) {}
float Addon_MotionQuery(MotionQueryType, void *) { return 0.0f; }
DynamicLibrary *DynamicLibrary_Load(const char *) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary *) {}
void *DynamicLibrary_LoadFunction(DynamicLibrary *, const char *) { return nullptr; }

} // namespace melonDS::Platform

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}
