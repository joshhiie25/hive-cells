/*
 * ScummVM as a Hive cell: a ScummVM "backend" (the OSystem it asks for video, sound, input, time and files) that talks hive-abi.
 *
 * ScummVM is a program, not a library: scummvm_main() runs the game loop and only returns when the game ends. So the engine runs
 * on its own thread and the cell is the bridge:
 *  - video: the engine draws into a software screen (8 bit with palette, or 16/32 bit). updateScreen() takes a snapshot; run_frame()
 *    (the host thread) scales the latest snapshot, the mouse cursor and the GUI overlay into one fixed 640x480 RGBX frame.
 *  - audio: run_frame() asks ScummVM's mixer for exactly one frame's worth of samples (44.1 kHz stereo), so audio is paced by the host.
 *  - input: the host's pad and touch state become ScummVM events (cursor, clicks, Esc, main menu) in a queue the engine polls.
 *  - files: the game folder, saves and extra data folders are handed to scummvm_main() as command line options.
 * A game is a ".scummvm" text file inside the game's folder holding the ScummVM game id (e.g. "queen"); the folder is the game path.
 */
#define FORBIDDEN_SYMBOL_ALLOW_ALL

#include "hive_abi.h"

#include "common/scummsys.h"
#include "common/system.h"
#include "common/events.h"
#include "common/mutex.h"
#include "common/path.h"
#include "common/keyboard.h"
#include "backends/graphics/graphics.h"
#include "backends/modular-backend.h"
#include "backends/saves/default/default-saves.h"
#include "backends/timer/default/default-timer.h"
#include "backends/events/default/default-events.h"
#include "backends/mixer/mixer.h"
#include "backends/fs/posix/posix-fs-factory.h"
#include "audio/mixer_intern.h"
#include "base/main.h"
#include "graphics/pixelformat.h"
#include "graphics/surface.h"

#include <android/log.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0"
#endif

/* The engine data files ScummVM looks for next to the game (queen.tbl, sky.cpt, kyra.dat...), linked into the library. */
#define EMBED(sym, file) \
    __asm__(".section .rodata\n.global " #sym "\n" #sym ":\n.incbin \"" ENGINE_DATA_DIR "/" file "\"\n.global " #sym "_end\n" #sym "_end:\n.text\n")
EMBED(ed_queen, "queen.tbl");
EMBED(ed_sky, "sky.cpt");
EMBED(ed_kyra, "kyra.dat");
EMBED(ed_lure, "lure.dat");
EMBED(ed_drascula, "drascula.dat");
extern "C" const unsigned char ed_queen[], ed_queen_end[], ed_sky[], ed_sky_end[], ed_kyra[], ed_kyra_end[], ed_lure[], ed_lure_end[],
    ed_drascula[], ed_drascula_end[];

namespace {

const uint32 OUT_W = 640, OUT_H = 480;
const uint32 RATE = 44100, FPS = 60, AUDIO_FRAMES = RATE / FPS;

/* ---------- state shared between the engine thread and the host thread ---------- */

struct Shared {
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    hive_host host{}; /* a copy: the host may pass a temporary */
    bool have_host = false;
    std::string cache_dir, save_dir, system_dir, shared_dir, game_dir, game_id, cfg;
    bool inited = false, loaded = false, started = false;
    pthread_t thread{};
    bool thread_alive = false;
    volatile bool quit = false, done = false;
    int exit_code = 0;
    std::vector<std::string> logs; /* host callbacks are only legal from run_frame, so the engine thread queues its log lines */

    /* screen snapshot taken by updateScreen() */
    std::vector<uint8> pix;
    uint32 w = 0, h = 0;
    Graphics::PixelFormat fmt;
    uint8 pal[768] = {0};
    std::vector<uint8> ovl; /* RGB565 OUT_W x OUT_H */
    bool ovl_visible = false;

    /* mouse cursor, drawn by us */
    std::vector<uint8> cur;
    uint32 cur_w = 0, cur_h = 0;
    int hot_x = 0, hot_y = 0;
    uint32 key = 0;
    Graphics::PixelFormat cur_fmt;
    bool cur_visible = true, cur_pal_set = false;
    uint8 cur_pal[768] = {0};

    /* input: filled by the host thread, drained by the engine thread */
    std::deque<Common::Event> events;
    int mx = 0, my = 0;
    uint32 pad = 0;
    int down = 0;

    /* where the last frame put the game inside the 640x480 output (to map touches back) */
    int dx = 0, dy = 0, dw = OUT_W, dh = OUT_H;

    Audio::MixerImpl *mixer = nullptr;
    std::vector<uint32> frame = std::vector<uint32>(OUT_W * OUT_H);
} S;

struct Lock {
    Lock() { pthread_mutex_lock(&S.m); }
    ~Lock() { pthread_mutex_unlock(&S.m); }
};

void say(hive_log_level level, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    __android_log_write(level == HIVE_LOG_ERROR ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "scummvm", buf);
    Lock l;
    if (S.logs.size() < 200) S.logs.push_back(std::string(level == HIVE_LOG_ERROR ? "E " : "I ") + buf);
}

void flush_logs() {
    std::vector<std::string> out;
    {
        Lock l;
        out.swap(S.logs);
    }
    if (!S.have_host || !S.host.log) return;
    for (auto &s : out) S.host.log(S.host.user, s[0] == 'E' ? HIVE_LOG_ERROR : HIVE_LOG_INFO, s.c_str() + 2);
}

void push_event(const Common::Event &e) {
    Lock l;
    if (S.events.size() < 256) S.events.push_back(e);
}

/* ---------- ScummVM side ---------- */

class HiveMutex : public Common::MutexInternal {
    pthread_mutex_t _m;
public:
    HiveMutex() {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
        pthread_mutex_init(&_m, &a);
        pthread_mutexattr_destroy(&a);
    }
    ~HiveMutex() override { pthread_mutex_destroy(&_m); }
    bool lock() override { return pthread_mutex_lock(&_m) == 0; }
    bool unlock() override { return pthread_mutex_unlock(&_m) == 0; }
};

class HiveMixerManager : public MixerManager {
public:
    void init() override {
        _mixer = new Audio::MixerImpl(RATE, true, 2048);
        _mixer->setReady(true);
        S.mixer = _mixer;
    }
    void suspendAudio() override { _audioSuspended = true; }
    int resumeAudio() override { _audioSuspended = false; return 0; }
    bool isNullDevice() const override { return false; }
};

class HiveGraphics : public GraphicsManager {
public:
    bool hasFeature(OSystem::Feature f) const override { return f == OSystem::kFeatureCursorPalette; }
    void setFeatureState(OSystem::Feature, bool) override {}
    bool getFeatureState(OSystem::Feature f) const override { return f == OSystem::kFeatureCursorPalette; }

#ifdef USE_RGB_COLOR
    Graphics::PixelFormat getScreenFormat() const override { return _format; }
    Common::List<Graphics::PixelFormat> getSupportedFormats() const override {
        Common::List<Graphics::PixelFormat> list;
        list.push_back(Graphics::PixelFormat(2, 5, 6, 5, 0, 11, 5, 0, 0));
        list.push_back(Graphics::PixelFormat(4, 8, 8, 8, 8, 24, 16, 8, 0));
        list.push_back(Graphics::PixelFormat(4, 8, 8, 8, 8, 0, 8, 16, 24));
        list.push_back(Graphics::PixelFormat(2, 5, 5, 5, 0, 10, 5, 0, 0));
        list.push_back(Graphics::PixelFormat(2, 5, 5, 5, 1, 10, 5, 0, 15));
        list.push_back(Graphics::PixelFormat::createFormatCLUT8());
        return list;
    }
#endif

    void initSize(uint width, uint height, const Graphics::PixelFormat *format = NULL) override {
        _format = format ? *format : Graphics::PixelFormat::createFormatCLUT8();
        _screen.free();
        _screen.create(width, height, _format);
        memset(_screen.getPixels(), 0, (size_t) _screen.pitch * height);
        ++_changeId;
    }
    int getScreenChangeID() const override { return _changeId; }
    void beginGFXTransaction() override {}
    OSystem::TransactionError endGFXTransaction() override { return OSystem::kTransactionSuccess; }
    int16 getHeight() const override { return _screen.h; }
    int16 getWidth() const override { return _screen.w; }

    void setPalette(const byte *colors, uint start, uint num) override {
        if (start + num > 256) return;
        memcpy(_pal + start * 3, colors, num * 3);
    }
    void grabPalette(byte *colors, uint start, uint num) const override {
        if (start + num > 256) return;
        memcpy(colors, _pal + start * 3, num * 3);
    }

    void copyRectToScreen(const void *buf, int pitch, int x, int y, int w, int h) override {
        if (!_screen.getPixels() || w <= 0 || h <= 0) return;
        if (x < 0) { buf = (const byte *) buf - x * _format.bytesPerPixel; w += x; x = 0; }
        if (y < 0) { buf = (const byte *) buf - y * pitch; h += y; y = 0; }
        w = MIN<int>(w, _screen.w - x);
        h = MIN<int>(h, _screen.h - y);
        if (w <= 0 || h <= 0) return;
        for (int r = 0; r < h; r++)
            memcpy((byte *) _screen.getBasePtr(x, y + r), (const byte *) buf + (size_t) r * pitch, (size_t) w * _format.bytesPerPixel);
    }
    Graphics::Surface *lockScreen() override { return &_screen; }
    void unlockScreen() override {}
    void fillScreen(uint32 col) override { _screen.fillRect(Common::Rect(_screen.w, _screen.h), col); }
    void fillScreen(const Common::Rect &r, uint32 col) override { _screen.fillRect(r, col); }

    void updateScreen() override {
        Lock l;
        if (!_screen.getPixels()) return;
        size_t bytes = (size_t) _screen.pitch * _screen.h;
        S.pix.resize(bytes);
        memcpy(S.pix.data(), _screen.getPixels(), bytes);
        S.w = _screen.w;
        S.h = _screen.h;
        S.fmt = _format;
        memcpy(S.pal, _pal, 768);
        if (_overlayVisible) S.ovl = _ovl;
        S.ovl_visible = _overlayVisible;
    }
    void setShakePos(int, int) override {}
    void setFocusRectangle(const Common::Rect &) override {}
    void clearFocusRectangle() override {}

    void showOverlay(bool) override {
        if (_ovl.empty()) _ovl.assign(OUT_W * OUT_H * 2, 0);
        _overlayVisible = true;
    }
    void hideOverlay() override { _overlayVisible = false; Lock l; S.ovl_visible = false; }
    bool isOverlayVisible() const override { return _overlayVisible; }
    Graphics::PixelFormat getOverlayFormat() const override { return Graphics::PixelFormat(2, 5, 6, 5, 0, 11, 5, 0, 0); }
    void clearOverlay() override { _ovl.assign(OUT_W * OUT_H * 2, 0); }
    void grabOverlay(Graphics::Surface &surface) const override {
        if (_ovl.empty()) return;
        for (int r = 0; r < surface.h && r < (int) OUT_H; r++)
            memcpy(surface.getBasePtr(0, r), &_ovl[(size_t) r * OUT_W * 2], MIN<int>(surface.w, OUT_W) * 2);
    }
    void copyRectToOverlay(const void *buf, int pitch, int x, int y, int w, int h) override {
        if (_ovl.empty()) _ovl.assign(OUT_W * OUT_H * 2, 0);
        if (x < 0) { buf = (const byte *) buf - x * 2; w += x; x = 0; }
        if (y < 0) { buf = (const byte *) buf - y * pitch; h += y; y = 0; }
        w = MIN<int>(w, OUT_W - x);
        h = MIN<int>(h, OUT_H - y);
        for (int r = 0; r < h; r++)
            memcpy(&_ovl[((size_t) (y + r) * OUT_W + x) * 2], (const byte *) buf + (size_t) r * pitch, (size_t) w * 2);
    }
    int16 getOverlayHeight() const override { return OUT_H; }
    int16 getOverlayWidth() const override { return OUT_W; }

    bool showMouse(bool visible) override {
        Lock l;
        bool was = S.cur_visible;
        S.cur_visible = visible;
        return was;
    }
    void warpMouse(int x, int y) override {
        Lock l;
        S.mx = x;
        S.my = y;
    }
    void setMouseCursor(const void *buf, uint w, uint h, int hotspotX, int hotspotY, uint32 keycolor, const Graphics::PixelFormat *format,
                        const byte *, frac_t, frac_t) override {
        Lock l;
        Graphics::PixelFormat f = format ? *format : Graphics::PixelFormat::createFormatCLUT8();
        S.cur.assign((const byte *) buf, (const byte *) buf + (size_t) w * h * f.bytesPerPixel);
        S.cur_w = w;
        S.cur_h = h;
        S.hot_x = hotspotX;
        S.hot_y = hotspotY;
        S.key = keycolor;
        S.cur_fmt = f;
    }
    void setCursorPalette(const byte *colors, uint start, uint num) override {
        Lock l;
        if (start + num > 256) return;
        memcpy(S.cur_pal + start * 3, colors, num * 3);
        S.cur_pal_set = true;
    }

private:
    Graphics::Surface _screen;
    Graphics::PixelFormat _format = Graphics::PixelFormat::createFormatCLUT8();
    byte _pal[768] = {0};
    std::vector<uint8> _ovl;
    bool _overlayVisible = false;
    int _changeId = 0;
};

class OSystem_Hive : public ModularMixerBackend, public ModularGraphicsBackend, Common::EventSource {
public:
    OSystem_Hive() { _fsFactory = new POSIXFilesystemFactory(); }

    void initBackend() override {
        clock_gettime(CLOCK_MONOTONIC, &_start);
        _timerManager = new DefaultTimerManager();
        _eventManager = new DefaultEventManager(this);
        _savefileManager = new DefaultSaveFileManager();
        _graphicsManager = new HiveGraphics();
        _mixerManager = new HiveMixerManager();
        _mixerManager->init();
        BaseBackend::initBackend();
    }

    bool pollEvent(Common::Event &event) override {
        ((DefaultTimerManager *) getTimerManager())->checkTimers();
        Lock l;
        if (S.quit) {
            event.type = Common::EVENT_QUIT;
            return true;
        }
        if (S.events.empty()) return false;
        event = S.events.front();
        S.events.pop_front();
        return true;
    }

    Common::MutexInternal *createMutex() override { return new HiveMutex(); }
    uint32 getMillis(bool = false) override {
        timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        return (uint32) ((t.tv_sec - _start.tv_sec) * 1000 + (t.tv_nsec - _start.tv_nsec) / 1000000);
    }
    void delayMillis(uint msecs) override { usleep(msecs * 1000); }
    void getTimeAndDate(TimeDate &td, bool = false) const override {
        time_t now = time(0);
        struct tm t = *localtime(&now);
        td.tm_sec = t.tm_sec; td.tm_min = t.tm_min; td.tm_hour = t.tm_hour; td.tm_mday = t.tm_mday;
        td.tm_mon = t.tm_mon; td.tm_year = t.tm_year; td.tm_wday = t.tm_wday;
    }
    void quit() override { Lock l; S.quit = true; } /* the engine's loop ends by itself: never exit() the process */
    void logMessage(LogMessageType::Type type, const char *message) override {
        say(type == LogMessageType::kError || type == LogMessageType::kWarning ? HIVE_LOG_ERROR : HIVE_LOG_INFO, "%s", message);
    }
    Common::Path getDefaultConfigFileName() override { return Common::Path(Common::String(S.cfg.c_str()), '/'); }
    void addSysArchivesToSearchSet(Common::SearchSet &s, int priority) override {
        Common::String dir((S.cache_dir + "/scummvm-data").c_str());
        s.addDirectory(dir, Common::Path(dir, '/'), priority);
    }

private:
    timespec _start;
};

void *engine_main(void *) {
    g_system = new OSystem_Hive();
    std::vector<std::string> args = {
        "scummvm", "-c", S.cfg, "--path=" + S.game_dir, "--savepath=" + S.save_dir,
        "--extrapath=" + S.cache_dir + "/scummvm-data", "--no-fullscreen",
    };
    if (!S.game_id.empty()) args.push_back(S.game_id); else args.push_back("--auto-detect");
    std::vector<char *> argv;
    for (auto &a : args) argv.push_back(&a[0]);
    int rc = scummvm_main((int) argv.size(), argv.data());
    g_system->destroy();
    g_system = nullptr;
    Lock l;
    S.exit_code = rc;
    S.done = true;
    return nullptr;
}

void write_data_file(const std::string &dir, const char *name, const unsigned char *b, const unsigned char *e) {
    std::string path = dir + "/" + name;
    struct stat st;
    if (stat(path.c_str(), &st) == 0 && (size_t) st.st_size == (size_t) (e - b)) return; /* already there */
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return;
    fwrite(b, 1, e - b, f);
    fclose(f);
}

std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

/* ---------- output frame ---------- */

uint32 rgbx(uint8 r, uint8 g, uint8 b) { return r | (b << 16) | (g << 8) | 0xFF000000u; }

uint32 pixel_rgbx(const uint8 *p, const Graphics::PixelFormat &f, const uint8 *pal) {
    if (f.bytesPerPixel == 1) return rgbx(pal[*p * 3], pal[*p * 3 + 1], pal[*p * 3 + 2]);
    uint32 c = f.bytesPerPixel == 2 ? *(const uint16 *) p : *(const uint32 *) p;
    uint8 r, g, b;
    f.colorToRGB(c, r, g, b);
    return rgbx(r, g, b);
}

/* Called with S.m held. */
void render() {
    std::fill(S.frame.begin(), S.frame.end(), 0xFF000000u);
    if (S.ovl_visible && !S.ovl.empty()) {
        for (uint32 i = 0; i < OUT_W * OUT_H; i++) {
            uint16 c = ((const uint16 *) S.ovl.data())[i];
            S.frame[i] = rgbx(((c >> 11) & 31) * 255 / 31, ((c >> 5) & 63) * 255 / 63, (c & 31) * 255 / 31);
        }
        S.dx = 0; S.dy = 0; S.dw = OUT_W; S.dh = OUT_H;
    } else if (S.w && S.h && !S.pix.empty()) {
        /* 320x200 and 640x400 games were drawn for 4:3 pixels: stretch to the whole frame, like ScummVM's aspect correction */
        bool fill43 = S.h == 200 || S.h == 400;
        int dw = OUT_W, dh = OUT_H;
        if (!fill43) {
            if ((uint64) S.w * OUT_H > (uint64) S.h * OUT_W) dh = (int) ((uint64) S.h * OUT_W / S.w);
            else dw = (int) ((uint64) S.w * OUT_H / S.h);
        }
        int dx = (OUT_W - dw) / 2, dy = (OUT_H - dh) / 2;
        S.dx = dx; S.dy = dy; S.dw = dw; S.dh = dh;
        std::vector<uint32> lut(256);
        if (S.fmt.bytesPerPixel == 1)
            for (int i = 0; i < 256; i++) lut[i] = rgbx(S.pal[i * 3], S.pal[i * 3 + 1], S.pal[i * 3 + 2]);
        size_t pitch = (size_t) S.w * S.fmt.bytesPerPixel;
        std::vector<int> xmap(dw);
        for (int x = 0; x < dw; x++) xmap[x] = (int) ((uint64) x * S.w / dw);
        for (int y = 0; y < dh; y++) {
            const uint8 *row = S.pix.data() + (size_t) ((uint64) y * S.h / dh) * pitch;
            uint32 *out = &S.frame[(size_t) (dy + y) * OUT_W + dx];
            if (S.fmt.bytesPerPixel == 1) {
                for (int x = 0; x < dw; x++) out[x] = lut[row[xmap[x]]];
            } else {
                for (int x = 0; x < dw; x++) out[x] = pixel_rgbx(row + (size_t) xmap[x] * S.fmt.bytesPerPixel, S.fmt, S.pal);
            }
        }
    }
    if (S.cur_visible && S.cur_w && S.cur_h && !S.cur.empty()) {
        /* the cursor lives in screen (or overlay) coordinates: scale it with the picture */
        int srcw = S.ovl_visible ? OUT_W : (S.w ? S.w : OUT_W), srch = S.ovl_visible ? OUT_H : (S.h ? S.h : OUT_H);
        const uint8 *pal = S.cur_pal_set ? S.cur_pal : S.pal;
        for (uint32 cy = 0; cy < S.cur_h; cy++)
            for (uint32 cx = 0; cx < S.cur_w; cx++) {
                const uint8 *p = &S.cur[((size_t) cy * S.cur_w + cx) * S.cur_fmt.bytesPerPixel];
                uint32 raw = S.cur_fmt.bytesPerPixel == 1 ? *p : S.cur_fmt.bytesPerPixel == 2 ? *(const uint16 *) p : *(const uint32 *) p;
                if (raw == S.key) continue;
                uint32 col = pixel_rgbx(p, S.cur_fmt, pal);
                int x0 = S.dx + (S.mx + (int) cx - S.hot_x) * S.dw / srcw, x1 = S.dx + (S.mx + (int) cx - S.hot_x + 1) * S.dw / srcw;
                int y0 = S.dy + (S.my + (int) cy - S.hot_y) * S.dh / srch, y1 = S.dy + (S.my + (int) cy - S.hot_y + 1) * S.dh / srch;
                for (int y = std::max(y0, 0); y < std::min<int>(std::max(y1, y0 + 1), OUT_H); y++)
                    for (int x = std::max(x0, 0); x < std::min<int>(std::max(x1, x0 + 1), OUT_W); x++) S.frame[(size_t) y * OUT_W + x] = col;
            }
    }
}

void key_event(Common::KeyCode kc, uint16 ascii, bool down) {
    Common::Event e;
    e.type = down ? Common::EVENT_KEYDOWN : Common::EVENT_KEYUP;
    e.kbd = Common::KeyState(kc, ascii, 0);
    push_event(e);
}

void mouse_event(Common::EventType t) {
    Common::Event e;
    e.type = t;
    Lock l;
    e.mouse = Common::Point(S.mx, S.my);
    if (S.events.size() < 256) S.events.push_back(e);
}

/* A point on the 0..32767 frame becomes a point on the current screen (or overlay). Called with S.m NOT held. */
void move_mouse_to_frame(int px, int py) {
    Lock l;
    int fx = px * (int) OUT_W / 32768, fy = py * (int) OUT_H / 32768;
    int srcw = S.ovl_visible ? OUT_W : (S.w ? S.w : OUT_W), srch = S.ovl_visible ? OUT_H : (S.h ? S.h : OUT_H);
    int x = (fx - S.dx) * srcw / std::max(S.dw, 1), y = (fy - S.dy) * srch / std::max(S.dh, 1);
    S.mx = std::max(0, std::min(x, srcw - 1));
    S.my = std::max(0, std::min(y, srch - 1));
    Common::Event e;
    e.type = Common::EVENT_MOUSEMOVE;
    e.mouse = Common::Point(S.mx, S.my);
    if (S.events.size() < 256) S.events.push_back(e);
}

/* ---------- the cell ---------- */

hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (!host || !p || !p->save_dir || !p->cache_dir) return HIVE_ERR_INVALID_ARG;
    S.host = *host;
    S.have_host = true;
    S.cache_dir = p->cache_dir;
    S.save_dir = p->save_dir;
    S.system_dir = p->system_dir ? p->system_dir : "";
    mkdir((S.cache_dir + "/scummvm-data").c_str(), 0755);
    S.cfg = S.cache_dir + "/scummvm.ini";
    std::string dd = S.cache_dir + "/scummvm-data";
    write_data_file(dd, "queen.tbl", ed_queen, ed_queen_end);
    write_data_file(dd, "sky.cpt", ed_sky, ed_sky_end);
    write_data_file(dd, "kyra.dat", ed_kyra, ed_kyra_end);
    write_data_file(dd, "lure.dat", ed_lure, ed_lure_end);
    write_data_file(dd, "drascula.dat", ed_drascula, ed_drascula_end);
    S.inited = true;
    return HIVE_OK;
}

hive_result cell_load(const hive_content *c) {
    if (!S.inited) return HIVE_ERR_STATE;
    if (!c || !c->path || !*c->path) {
        say(HIVE_LOG_ERROR, "ScummVM games need the path of their .scummvm file");
        return HIVE_ERR_CONTENT;
    }
    std::string path = c->path;
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return HIVE_ERR_CONTENT;
    S.game_dir = path.substr(0, slash);
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return HIVE_ERR_IO;
    char buf[256] = {0};
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    std::string text(buf, n);
    std::string id = trim(text.substr(0, text.find('\n')));
    for (char ch : id)
        if (!isalnum((unsigned char) ch) && ch != '-' && ch != '_' && ch != ':') { /* not a game id: let ScummVM look at the folder */
            id.clear();
            break;
        }
    S.game_id = id;
    S.quit = S.done = false;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 16u << 20);
    if (pthread_create(&S.thread, &a, engine_main, nullptr) != 0) return HIVE_ERR_INTERNAL;
    pthread_attr_destroy(&a);
    S.thread_alive = true;
    /* A game that cannot start (not found, missing files) ends fast: wait a little to report it from load() */
    for (int i = 0; i < 100; i++) {
        usleep(30000);
        bool done, have;
        {
            Lock l;
            done = S.done;
            have = S.w != 0;
        }
        if (done) {
            flush_logs();
            say(HIVE_LOG_ERROR, "ScummVM could not start %s (code %d)", S.game_id.empty() ? "the game" : S.game_id.c_str(), S.exit_code);
            flush_logs();
            pthread_join(S.thread, nullptr);
            S.thread_alive = false;
            return HIVE_ERR_CONTENT;
        }
        if (have) break;
    }
    S.loaded = true;
    return HIVE_OK;
}

hive_result cell_get_av_info(hive_av_info *out) {
    if (!out) return HIVE_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = OUT_W;
    out->base_height = OUT_H;
    out->aspect_ratio = 4.0f / 3.0f;
    out->fps = FPS;
    out->sample_rate = RATE;
    return HIVE_OK;
}

hive_result cell_set_surface(const hive_surface *) { return HIVE_OK; }

hive_result cell_run_frame(void) {
    if (!S.loaded) return HIVE_ERR_STATE;
    bool done;
    {
        Lock l;
        done = S.done;
    }
    flush_logs();
    if (done) return HIVE_ERR_CONTENT; /* the game ended (or the engine gave up) */

    {
        Lock l;
        render();
        S.host.video_frame(S.host.user, S.frame.data(), OUT_W, OUT_H, OUT_W * 4);
    }
    if (S.mixer) {
        static int16_t pcm[AUDIO_FRAMES * 2];
        S.mixer->mixCallback((byte *) pcm, AUDIO_FRAMES * 4);
        S.host.audio_push(S.host.user, pcm, AUDIO_FRAMES);
    }
    return HIVE_OK;
}

void cell_set_pad(uint32_t port, const hive_pad_state *st) {
    if (port != 0 || !st) return;
    uint32 prev = S.pad, now = st->buttons;
    S.pad = now;
    /* d-pad and left stick move the cursor; speed in screen pixels per frame */
    int vx = 0, vy = 0;
    if (now & HIVE_BTN_LEFT) vx -= 4;
    if (now & HIVE_BTN_RIGHT) vx += 4;
    if (now & HIVE_BTN_UP) vy -= 4;
    if (now & HIVE_BTN_DOWN) vy += 4;
    if (abs(st->axes[HIVE_AXIS_LX]) > 6000) vx += st->axes[HIVE_AXIS_LX] / 4096;
    if (abs(st->axes[HIVE_AXIS_LY]) > 6000) vy += st->axes[HIVE_AXIS_LY] / 4096;
    if (vx || vy) {
        Lock l;
        int srcw = S.ovl_visible ? OUT_W : (S.w ? S.w : OUT_W), srch = S.ovl_visible ? OUT_H : (S.h ? S.h : OUT_H);
        S.mx = std::max(0, std::min(S.mx + vx * srcw / 320, srcw - 1));
        S.my = std::max(0, std::min(S.my + vy * srch / 200, srch - 1));
        Common::Event e;
        e.type = Common::EVENT_MOUSEMOVE;
        e.mouse = Common::Point(S.mx, S.my);
        if (S.events.size() < 256) S.events.push_back(e);
    }
    auto edge = [&](uint32 bit, bool &down) { down = (now & bit) != 0; return ((now ^ prev) & bit) != 0; };
    bool d;
    if (edge(HIVE_BTN_A, d)) mouse_event(d ? Common::EVENT_LBUTTONDOWN : Common::EVENT_LBUTTONUP);
    if (edge(HIVE_BTN_B, d)) mouse_event(d ? Common::EVENT_RBUTTONDOWN : Common::EVENT_RBUTTONUP);
    if (edge(HIVE_BTN_X, d)) key_event(Common::KEYCODE_ESCAPE, Common::ASCII_ESCAPE, d);
    if (edge(HIVE_BTN_Y, d)) key_event(Common::KEYCODE_PERIOD, '.', d); /* skips a line of dialogue in many games */
    if (edge(HIVE_BTN_START, d) && d) {
        Common::Event e;
        e.type = Common::EVENT_MAINMENU;
        push_event(e);
    }
}

hive_result cell_set_pointer(int down, int x, int y) {
    bool was = S.down != 0;

    if (down) move_mouse_to_frame(x, y); /* on release Hive sends 0,0: keep the last position so the click lands where it began */
    if (down && !was) mouse_event(Common::EVENT_LBUTTONDOWN);
    if (!down && was) mouse_event(Common::EVENT_LBUTTONUP);
    S.down = down;
    return HIVE_OK;
}

hive_result cell_save_state(const char *) { return HIVE_ERR_UNSUPPORTED; } /* games save through their own menu (Start) */
hive_result cell_load_state(const char *) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_set_option(const char *, const char *) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_set_paused(int) { return HIVE_OK; }
hive_result cell_reset(void) { return HIVE_ERR_UNSUPPORTED; }
hive_result cell_flush_saves(void) { return HIVE_OK; } /* ScummVM writes a save the moment the game asks */

void cell_unload(void) {
    if (!S.thread_alive) {
        S.loaded = false;
        return;
    }
    { Lock l; S.quit = true; }
    for (int i = 0; i < 200; i++) { /* up to 6 s for the engine to leave its loop */
        { Lock l; if (S.done) break; }
        usleep(30000);
    }
    bool done;
    { Lock l; done = S.done; }
    if (done) pthread_join(S.thread, nullptr); else pthread_detach(S.thread); /* shortcut: a stuck engine is abandoned, the process is about to end */
    S.thread_alive = false;
    S.loaded = false;
}

void cell_shutdown(void) {
    cell_unload();
    S.inited = false;
}

const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "scummvm", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info, cell_set_surface,
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    cell_set_option, cell_set_paused,
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
    cell_set_pointer,
};

} // namespace

extern "C" HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : nullptr;
}
