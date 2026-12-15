/* Hive cell for FinalBurn Neo (arcade: Neo Geo, Capcom CPS1/2/3, Cave, Konami, Toaplan...).
 * Built on FBNeo's own headless frontend (src/burner/headless), the one with a C API and no UI: this file adapts that API
 * to hive_cell_api. No libretro. The game is a ROM set: a .zip named after the driver, plus its BIOS set (neogeo.zip) in
 * the system folder or next to it. License of the code this links: see upstream/src/license.txt (no selling, no donations). */
#include "hive_abi.h"
#include "fbheadless.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

void hive_fb_paths(const char *game_dir, const char *system_dir, const char *save_dir);

static struct {
    hive_host host;
    char save_dir[2048];
    char system_dir[2048];
    int lib_up;      /* FBHeadlessInit done */
    int loaded;
    uint32_t pad[4];
} S;

static void say(hive_log_level level, const char *msg) {
    if (S.host.log) S.host.log(S.host.user, level, msg);
}

static int ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcasecmp(s + a - b, suffix);
}

static hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (!host || !p || !p->save_dir) return HIVE_ERR_INVALID_ARG;
    memset(&S, 0, sizeof S);
    S.host = *host; /* valid only during the call: keep a copy */
    snprintf(S.save_dir, sizeof S.save_dir, "%s", p->save_dir);
    snprintf(S.system_dir, sizeof S.system_dir, "%s", p->system_dir ? p->system_dir : "");
    return HIVE_OK;
}

static hive_result cell_load(const hive_content *c) {
    char path[2048] = "", link[64], dir[2048], set[128];
    const char *slash, *base;
    size_t n;
    if (!c) return HIVE_ERR_INVALID_ARG;
    if (S.loaded) return HIVE_ERR_STATE;
    /* a ROM set is found by name inside its zip folder, so the core needs the real path */
    if (c->path && c->path[0]) {
        snprintf(path, sizeof path, "%s", c->path);
    } else if (c->fd >= 0) {
        ssize_t r;
        snprintf(link, sizeof link, "/proc/self/fd/%d", c->fd);
        r = readlink(link, path, sizeof path - 1);
        path[r > 0 ? r : 0] = 0;
    }
    if (!path[0] || !ends_with(path, ".zip")) return HIVE_ERR_CONTENT;
    if (access(path, R_OK)) return HIVE_ERR_IO;
    slash = strrchr(path, '/');
    base = slash ? slash + 1 : path;
    n = strlen(base) - 4; /* the driver is named after the zip */
    if (n == 0 || n >= sizeof set) return HIVE_ERR_CONTENT;
    for (size_t i = 0; i < n; i++) set[i] = (char) tolower((unsigned char) base[i]);
    set[n] = 0;
    snprintf(dir, sizeof dir, "%.*s", slash ? (int) (slash - path) : 1, slash ? path : ".");

    if (!S.lib_up) {
        FBHeadlessInit();
        S.lib_up = 1;
    }
    hive_fb_paths(dir, S.system_dir, S.save_dir);
    if (FBHeadlessLoadDriver(set)) {
        say(HIVE_LOG_ERROR, "FBNeo could not start this set: unknown driver, or its ROMs or BIOS are missing");
        return HIVE_ERR_CONTENT;
    }
    S.loaded = 1;
    return HIVE_OK;
}

static hive_result cell_get_av_info(hive_av_info *out) {
    int ax = FBHeadlessGetAspectX(), ay = FBHeadlessGetAspectY();
    if (!out || !S.loaded) return HIVE_ERR_STATE;
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888; /* see present(): FBNeo makes 0x00RRGGBB, the cell hands over bytes R,G,B,X */
    out->base_width = (uint32_t) FBHeadlessGetVideoWidth();
    out->base_height = (uint32_t) FBHeadlessGetVideoHeight();
    out->aspect_ratio = ax > 0 && ay > 0 ? (float) ax / (float) ay : (float) out->base_width / (float) out->base_height;
    out->fps = FBHeadlessGetFrameRate() / 100.0f;
    out->sample_rate = (uint32_t) FBHeadlessGetAudioSampleRate();
    return HIVE_OK;
}

static void set_pad(uint32_t port, const hive_pad_state *p) {
    if (port < 4 && p) S.pad[port] = p->buttons;
}

/* arcade layout: the four face buttons are buttons 1-4, L/R are 5 and 6, select inserts a coin */
static void apply_pad(void) {
    static const struct { uint32_t hive; int fb; } MAP[] = {
        { HIVE_BTN_UP, FBHeadlessButtonUp }, { HIVE_BTN_DOWN, FBHeadlessButtonDown },
        { HIVE_BTN_LEFT, FBHeadlessButtonLeft }, { HIVE_BTN_RIGHT, FBHeadlessButtonRight },
        { HIVE_BTN_B, FBHeadlessButton1 }, { HIVE_BTN_A, FBHeadlessButton2 },
        { HIVE_BTN_Y, FBHeadlessButton3 }, { HIVE_BTN_X, FBHeadlessButton4 },
        { HIVE_BTN_L, FBHeadlessButton5 }, { HIVE_BTN_R, FBHeadlessButton6 },
        { HIVE_BTN_START, FBHeadlessButtonStart }, { HIVE_BTN_SELECT, FBHeadlessButtonCoin },
        { HIVE_BTN_HOME, FBHeadlessButtonService },
    };
    for (int player = 0; player < 4; player++)
        for (size_t i = 0; i < sizeof MAP / sizeof MAP[0]; i++)
            FBHeadlessSetInput(player, MAP[i].fb, (S.pad[player] & MAP[i].hive) != 0);
}

/* FBNeo writes 0x00RRGGBB words (bytes B,G,R,X in memory); the host wants R,G,B,X: swap red and blue into a scratch buffer. */
static uint32_t *swapped;
static size_t swapped_cap;

static const uint32_t *present(uint32_t w, uint32_t h, size_t pitch) {
    const uint8_t *src = (const uint8_t *) FBHeadlessGetVideoBuffer();
    if (!src) return NULL;
    if ((size_t) w * h > swapped_cap) {
        uint32_t *grown = realloc(swapped, (size_t) w * h * 4);
        if (!grown) return NULL;
        swapped = grown;
        swapped_cap = (size_t) w * h;
    }
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *row = (const uint32_t *) (src + y * pitch);
        for (uint32_t x = 0; x < w; x++) {
            uint32_t p = row[x];
            swapped[y * w + x] = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
        }
    }
    return swapped;
}

static hive_result cell_run_frame(void) {
    int frames;
    if (!S.loaded) return HIVE_ERR_STATE;
    apply_pad();
    FBHeadlessRunFrame(1);
    {
        uint32_t w = (uint32_t) FBHeadlessGetVideoWidth(), h = (uint32_t) FBHeadlessGetVideoHeight();
        const uint32_t *px = present(w, h, (size_t) FBHeadlessGetVideoPitch());
        if (px) S.host.video_frame(S.host.user, px, w, h, (size_t) w * 4);
    }
    frames = FBHeadlessGetAudioFrames();
    if (frames > 0 && FBHeadlessGetAudioBuffer()) S.host.audio_push(S.host.user, FBHeadlessGetAudioBuffer(), (size_t) frames);
    return HIVE_OK;
}

static hive_result cell_save_state(const char *path) {
    if (!S.loaded || !path) return HIVE_ERR_STATE;
    return FBHeadlessSaveState(path) == 0 ? HIVE_OK : HIVE_ERR_IO;
}

static hive_result cell_load_state(const char *path) {
    if (!S.loaded || !path) return HIVE_ERR_STATE;
    {   /* FBNeo reports success for a file that is not a state at all (wrong magic returns 0), so the magic is checked here */
        char magic[4] = { 0 };
        FILE *f = fopen(path, "rb");
        if (!f) return HIVE_ERR_IO;
        size_t n = fread(magic, 1, 4, f);
        fclose(f);
        if (n != 4 || memcmp(magic, "FB1 ", 4)) return HIVE_ERR_CONTENT;
    }
    return FBHeadlessLoadState(path) == 0 ? HIVE_OK : HIVE_ERR_CONTENT;
}

static hive_result cell_reset(void) {
    if (!S.loaded) return HIVE_ERR_STATE;
    FBHeadlessReset();
    return HIVE_OK;
}

/* shortcut: FBNeo writes the battery RAM and EEPROM when the game is closed (unload), not on request, so a killed process loses them */
static hive_result cell_flush_saves(void) { return HIVE_OK; }

static void cell_unload(void) {
    if (!S.lib_up) return;
    FBHeadlessExit();
    S.lib_up = S.loaded = 0;
}

static void cell_shutdown(void) { cell_unload(); }

static const hive_cell_api API = {
    .struct_size = sizeof(hive_cell_api),
    .abi_version = HIVE_ABI_VERSION,
    .cell_id = "fbneo",
    .cell_version = HIVE_CELL_VERSION,
    .init = cell_init,
    .load = cell_load,
    .get_av_info = cell_get_av_info,
    .run_frame = cell_run_frame,
    .set_pad = set_pad,
    .save_state = cell_save_state,
    .load_state = cell_load_state,
    .reset = cell_reset,
    .flush_saves = cell_flush_saves,
    .unload = cell_unload,
    .shutdown = cell_shutdown,
};

__attribute__((visibility("default"))) const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : NULL;
}