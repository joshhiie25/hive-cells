/*
 * hive_pcsx.c - Hive cell for the Sony PlayStation (PCSX-ReARMed r26).
 *
 * Host layer that replaces upstream's frontend/libretro.c: it drives the core's own API (EmuInit, LoadPlugins,
 * psxCpu->Execute, SaveState...) and answers the callbacks the core expects from a frontend (video flip, sound feed,
 * pad state). libpcsxcore, the ari64 dynarec, gpu_neon and dfsound are upstream's, unmodified.
 *
 * Android arm64 only. One game per process: the core is all globals, so unload() tears it down and load() builds it again.
 */
#include "hive_abi.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "libpcsxcore/cdriso.h"
#include "libpcsxcore/cdrom.h"
#include "libpcsxcore/cdrom-async.h"
#include "libpcsxcore/psxcommon.h"
#include "libpcsxcore/r3000a.h"
#include "libpcsxcore/misc.h"
#include "libpcsxcore/plugins.h"
#include "libpcsxcore/psxcounters.h"
#include "libpcsxcore/psxmem_map.h"
#include "libpcsxcore/gpu.h"
#include "plugins/dfsound/out.h"
#include "plugins/dfsound/spu_config.h"
#include "frontend/cspace.h"
#include "frontend/main.h"
#include "frontend/plugin.h"
#include "frontend/plugin_lib.h"

#define VOUT_MAX_W 1024
#define VOUT_MAX_H 512
#define MAX_DISCS 8
#define AUDIO_MAX 8192 /* stereo frames buffered per run_frame */

static struct {
    hive_host host;
    char save_dir[2048];
    char card_dir[2048]; /* memory cards: the folder shared by every game, else the game's own */
    char discs[MAX_DISCS][2048]; /* the playlist (a lone image is a playlist of one) */
    int ndisc, cur_disc;
    char system_dir[2048];
    int core_up;     /* EmuInit done */
    int plugins_up;  /* LoadPlugins + OpenPlugins done */
    int vw, vh;      /* current display mode */
    int dirty;
    uint32_t pixels[VOUT_MAX_W * VOUT_MAX_H];
    int16_t audio[AUDIO_MAX * 2];
    size_t audio_frames;
    uint32_t pad;
    int16_t axes[HIVE_AXIS_COUNT];
} S;

/* ---- what libretro.c defines for the rest of the core ---- */

int in_type[8] = { PSE_PAD_TYPE_ANALOGPAD, PSE_PAD_TYPE_NONE, PSE_PAD_TYPE_NONE, PSE_PAD_TYPE_NONE,
                   PSE_PAD_TYPE_NONE, PSE_PAD_TYPE_NONE, PSE_PAD_TYPE_NONE, PSE_PAD_TYPE_NONE };
int in_analog_left[8][2] = { { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 } };
int in_analog_right[8][2] = { { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 }, { 127, 127 } };
unsigned short in_keystate[8];
int in_mouse[8][2];
int multitap1 = 0;
int multitap2 = 0;
int in_enable_vibration = 0;

void SysPrintf(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (S.host.log) S.host.log(S.host.user, HIVE_LOG_INFO, msg);
}

void SysDLog(const char *fmt, ...) { (void) fmt; }

void pl_frame_limit(void) { psxRegs.stop++; } /* the vblank: makes psxCpu->Execute() return */
void pl_timing_prepare(int is_pal) { (void) is_pal; }
void plat_trigger_vibrate(int pad, int low, int high) { (void) pad; (void) low; (void) high; }
void pl_gun_byte2(int port, unsigned char byte) { (void) port; (void) byte; }

/* ---- sound: the "libretro" output driver of dfsound is the one that hands samples to the frontend ---- */

static int snd_init(void) { return 0; }
static void snd_finish(void) {}
static int snd_busy(void) { return 0; }
static void snd_feed(void *buf, int bytes) {
    size_t frames = (size_t) bytes / 4;
    if (S.audio_frames + frames > AUDIO_MAX) frames = AUDIO_MAX - S.audio_frames;
    memcpy(S.audio + S.audio_frames * 2, buf, frames * 4);
    S.audio_frames += frames;
}
void out_register_libretro(struct out_driver *drv) {
    drv->name = "hive";
    drv->init = snd_init;
    drv->finish = snd_finish;
    drv->busy = snd_busy;
    drv->feed = snd_feed;
}

/* ---- video: the GPU plugin hands us VRAM; convert the visible window to RGBX8888 (bytes R, G, B, X) ---- */

static int vout_open(void) { return 0; }
static void vout_close(void) {}
static void vout_set_mode(int w, int h, int raw_w, int raw_h, int bpp) {
    (void) raw_w; (void) raw_h; (void) bpp;
    if (w < 1 || h < 1 || w > VOUT_MAX_W || h > VOUT_MAX_H) return;
    S.vw = w;
    S.vh = h;
}

static void vout_flip(const void *vram_, int vram_ofs, int bgr24, int x, int y, int w, int h, int dims_changed) {
    const unsigned char *vram = vram_;
    int sstride = 2048, row, col;
    S.dirty = 1;
    if (vram == NULL || dims_changed) memset(S.pixels, 0, sizeof S.pixels);
    if (vram == NULL) return;
    if (h >= S.vh * 3 / 2) { sstride = 4096; h /= 2; } /* interlaced: every other line */
    if (w > S.vw - x) w = S.vw - x;
    if (h > S.vh - y) h = S.vh - y;
    if (x < 0 || y < 0 || w < 1 || h < 1) return;
    for (row = 0; row < h; row++, vram_ofs = (vram_ofs + sstride) & 0xfffff) {
        uint32_t *dst = S.pixels + (size_t) (y + row) * S.vw + x;
        const unsigned char *src = vram + vram_ofs;
        for (col = 0; col < w; col++) {
            unsigned r, g, b;
            if (bgr24) { /* 24 bpp (FMV): R, G, B bytes; the line may run past the end of the VRAM row, which the core guards */
                r = src[col * 3]; g = src[col * 3 + 1]; b = src[col * 3 + 2];
            } else { /* 15 bpp: 0bbbbbgggggrrrrr */
                unsigned p = src[col * 2] | (src[col * 2 + 1] << 8);
                r = (p & 31) << 3; g = ((p >> 5) & 31) << 3; b = ((p >> 10) & 31) << 3;
                r |= r >> 5; g |= g >> 5; b |= b >> 5;
            }
            dst[col] = 0xff000000u | (b << 16) | (g << 8) | r;
        }
    }
}

static void *vmap(unsigned int size) { return psxMap(0, size, 0, MAP_TAG_VRAM); }
static void vunmap(void *ptr, unsigned int size) { psxUnmap(ptr, size, MAP_TAG_VRAM); }

struct rearmed_cbs pl_rearmed_cbs = {
    .pl_vout_open = vout_open,
    .pl_vout_set_mode = vout_set_mode,
    .pl_vout_flip = vout_flip,
    .pl_vout_close = vout_close,
    .cspace_blit = bgr555_to_rgb565, /* only a fallback some plugins call; our pixels come from vout_flip */
    .mmap = vmap,
    .munmap = vunmap,
    .gpu_state_change = gpu_state_change,
    .gpu_hcnt = &hSyncCount,
    .gpu_frame_count = &frame_counter,
};

/* ---- BIOS: a real one in system_dir if there is a plausible one, else the core's HLE ---- */

static void find_bios(void) {
    DIR *d = opendir(S.system_dir);
    struct dirent *e;
    if (!d) return;
    while ((e = readdir(d))) {
        char path[4200];
        unsigned char *data;
        FILE *f;
        int region;
        size_t n = strlen(e->d_name);
        if (n < 5 || strcasecmp(e->d_name + n - 4, ".bin") || n >= sizeof Config.Bios[0]) continue;
        snprintf(path, sizeof path, "%s/%s", S.system_dir, e->d_name);
        if (!(f = fopen(path, "rb"))) continue;
        data = malloc(512 * 1024 + 1);
        /* the same plausibility test upstream's frontend uses: a 512 KiB image that starts like a PS1 BIOS */
        if (data && fread(data, 1, 512 * 1024 + 1, f) == 512 * 1024 &&
            (!memcmp(data + 1, "\x00\x08\x3c\x3f", 4) || !strncmp((char *) data + 0x12c, "PS compatible", 13))) {
            region = !memcmp(data + 0x7ff51, " E", 2) ? PSX_REGION_EU : !memcmp(data + 0x7ff51, " J", 2) ? PSX_REGION_JP : PSX_REGION_US;
            if (!Config.Bios[region][0] || !strcmp(Config.Bios[region], "HLE")) {
                snprintf(Config.Bios[region], sizeof Config.Bios[region], "%s", e->d_name);
                SysPrintf("BIOS %s for region %d\n", e->d_name, region);
            }
        }
        free(data);
        fclose(f);
    }
    closedir(d);
}

/* ---- lifecycle ---- */

static hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (!host || !p || !p->save_dir) return HIVE_ERR_INVALID_ARG;
    memset(&S, 0, sizeof S);
    S.host = *host; /* valid only during the call: keep a copy */
    snprintf(S.save_dir, sizeof S.save_dir, "%s", p->save_dir);
    int has_shared = p->struct_size >= offsetof(hive_init_params, shared_dir) + sizeof p->shared_dir && p->shared_dir && p->shared_dir[0];
    snprintf(S.card_dir, sizeof S.card_dir, "%s", has_shared ? p->shared_dir : p->save_dir);
    snprintf(S.system_dir, sizeof S.system_dir, "%s", p->system_dir ? p->system_dir : "");
    S.vw = 256;
    S.vh = 240;
    return HIVE_OK;
}

static int ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcasecmp(s + a - b, suffix);
}

/* A .m3u lists one disc image per line (relative to the playlist's folder, or absolute); # starts a comment.
 * Entries that do not exist are skipped. Returns how many discs it found. */
static int read_playlist(const char *m3u) {
    char dir[2048], line[2048];
    FILE *f = fopen(m3u, "r");
    const char *slash = strrchr(m3u, '/');
    size_t dlen = slash ? (size_t) (slash - m3u) : 0;
    snprintf(dir, sizeof dir, "%.*s", (int) dlen, m3u);
    S.ndisc = 0;
    if (!f) return 0;
    while (S.ndisc < MAX_DISCS && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
        char *s = line;
        if (!strncmp(s, "\xEF\xBB\xBF", 3)) s += 3; /* UTF-8 byte order mark */
        if (!*s || *s == '#') continue;
        snprintf(S.discs[S.ndisc], sizeof S.discs[0], "%s%s%s", *s == '/' ? "" : dir, *s == '/' ? "" : "/", s);
        if (!access(S.discs[S.ndisc], R_OK)) S.ndisc++;
        else SysPrintf("playlist entry not found: %s\n", S.discs[S.ndisc]);
    }
    fclose(f);
    return S.ndisc;
}

static hive_result cell_load(const hive_content *c) {
    char path[2048] = "", link[64];
    const char *name = c && c->name ? c->name : "";
    int is_exe, i;
    ssize_t n;
    if (!c) return HIVE_ERR_INVALID_ARG;
    if (S.core_up) return HIVE_ERR_STATE;
    /* a disc sheet names its tracks by relative path, so the core needs the file's own path */
    if (c->path && c->path[0]) {
        snprintf(path, sizeof path, "%s", c->path);
    } else if (c->fd >= 0) {
        snprintf(link, sizeof link, "/proc/self/fd/%d", c->fd);
        n = readlink(link, path, sizeof path - 1);
        if (n > 0) path[n] = 0; else path[0] = 0;
    }
    if (!path[0]) return HIVE_ERR_CONTENT;
    if (ends_with(name, ".m3u") || ends_with(path, ".m3u")) {
        if (read_playlist(path) < 1) return HIVE_ERR_CONTENT;
        snprintf(path, sizeof path, "%s", S.discs[0]);
        name = path;
    } else {
        snprintf(S.discs[0], sizeof S.discs[0], "%s", path);
        S.ndisc = 1;
    }
    S.cur_disc = 0;
    is_exe = ends_with(name, ".exe") || ends_with(path, ".exe");
    if (!is_exe && !(ends_with(name, ".cue") || ends_with(name, ".bin") || ends_with(name, ".img") ||
                     ends_with(name, ".iso") || ends_with(name, ".pbp") || ends_with(name, ".chd"))) {
        SysPrintf("not a disc image this build reads: %s\n", name);
        return HIVE_ERR_CONTENT;
    }
    if (access(path, R_OK)) return HIVE_ERR_IO;

    emu_core_preinit(); /* Config defaults, "HLE" BIOS, builtin plugins */
    snprintf(Config.Mcd1, sizeof Config.Mcd1, "%s/card1.mcd", S.card_dir);
    snprintf(Config.Mcd2, sizeof Config.Mcd2, "none");
    snprintf(Config.BiosDir, sizeof Config.BiosDir, "%s", S.system_dir);
    for (i = 0; i < PSX_REGION_COUNT; i++) Config.Bios[i][0] = 0;
    find_bios();
    if (emu_core_init() != 0) return HIVE_ERR_INTERNAL;
    S.core_up = 1;

    set_cd_image(is_exe ? NULL : path);
    if (LoadPlugins() == -1) goto fail;
    S.plugins_up = 1;
    if (OpenPlugins() == -1) goto fail;
    if (!is_exe && CheckCdrom() == -1) {
        SysPrintf("unsupported or invalid CD image: %s\n", path);
        goto fail;
    }
    if (is_exe) {
        Config.PsxRegion = PSX_REGION_US;
        Config.PsxType = PSX_TYPE_NTSC;
    }
    plugin_call_rearmed_cbs();
    SysReset();
    if (is_exe ? Load(path) != 0 : LoadCdrom() != 0) {
        SysPrintf("could not boot %s\n", path);
        goto fail;
    }
    emu_on_new_cd(0);
    return HIVE_OK;
fail:
    if (S.plugins_up) ClosePlugins();
    SysClose();
    S.plugins_up = S.core_up = 0;
    return HIVE_ERR_CONTENT;
}

/* Put a disc image in the drive: close the lid on it, the way libretro's frontend does (the emulated lid
 * stays open for two seconds of wall clock, so the game notices the change). */
static int insert_disc(const char *path) {
    CdromId[0] = 0;
    CdromLabel[0] = 0;
    cdrIsoMultidiskSelect = 0;
    set_cd_image(path);
    if (ReloadCdromPlugin() < 0 || cdra_open() < 0) return -1;
    SetCdOpenCaseTime(time(NULL) + 2);
    LidInterrupt();
    return 0;
}

static hive_result cell_next_disc(int *index, int *count) {
    int next;
    if (!S.core_up || !index || !count) return HIVE_ERR_STATE;
    if (S.ndisc < 2) return HIVE_ERR_UNSUPPORTED;
    next = (S.cur_disc + 1) % S.ndisc;
    SetCdOpenCaseTime(-1); /* open the lid */
    LidInterrupt();
    if (insert_disc(S.discs[next]) < 0) {
        SysPrintf("could not open disc %d: %s\n", next + 1, S.discs[next]);
        insert_disc(S.discs[S.cur_disc]); /* put the old one back */
        return HIVE_ERR_CONTENT;
    }
    S.cur_disc = next;
    *index = next;
    *count = S.ndisc;
    SysPrintf("disc %d of %d: %s\n", next + 1, S.ndisc, S.discs[next]);
    return HIVE_OK;
}

static hive_result cell_get_av_info(hive_av_info *out) {
    if (!out) return HIVE_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = 320; /* the mode changes while playing; every frame carries its own size */
    out->base_height = 240;
    out->aspect_ratio = 4.0f / 3.0f;
    out->fps = psxGetFps();
    out->sample_rate = 44100;
    return HIVE_OK;
}

static void apply_pad(void) {
    unsigned short k = 0;
    uint32_t b = S.pad;
    int i;
    /* the Nintendo-style pad: A east, B south, X north, Y west */
    if (b & HIVE_BTN_B) k |= 1 << DKEY_CROSS;
    if (b & HIVE_BTN_A) k |= 1 << DKEY_CIRCLE;
    if (b & HIVE_BTN_Y) k |= 1 << DKEY_SQUARE;
    if (b & HIVE_BTN_X) k |= 1 << DKEY_TRIANGLE;
    if (b & HIVE_BTN_L) k |= 1 << DKEY_L1;
    if (b & HIVE_BTN_R) k |= 1 << DKEY_R1;
    if (b & HIVE_BTN_ZL) k |= 1 << DKEY_L2;
    if (b & HIVE_BTN_ZR) k |= 1 << DKEY_R2;
    if (b & HIVE_BTN_L3) k |= 1 << DKEY_L3;
    if (b & HIVE_BTN_R3) k |= 1 << DKEY_R3;
    if (b & HIVE_BTN_START) k |= 1 << DKEY_START;
    if (b & HIVE_BTN_SELECT) k |= 1 << DKEY_SELECT;
    if (b & HIVE_BTN_UP) k |= 1 << DKEY_UP;
    if (b & HIVE_BTN_DOWN) k |= 1 << DKEY_DOWN;
    if (b & HIVE_BTN_LEFT) k |= 1 << DKEY_LEFT;
    if (b & HIVE_BTN_RIGHT) k |= 1 << DKEY_RIGHT;
    in_keystate[0] = k;
    for (i = 0; i < 4; i++) {
        int v = ((int) S.axes[i] + 32768) >> 8; /* -32768..32767 to 0..255, 128 = centre */
        int *dst = i < 2 ? &in_analog_left[0][i] : &in_analog_right[0][i - 2];
        *dst = v < 0 ? 0 : v > 255 ? 255 : v;
    }
}

static hive_result cell_run_frame(void) {
    if (!S.core_up) return HIVE_ERR_STATE;
    S.audio_frames = 0;
    apply_pad();
    psxRegs.stop = 0;
    psxCpu->Execute(&psxRegs);
    S.host.video_frame(S.host.user, S.pixels, (uint32_t) S.vw, (uint32_t) S.vh, (size_t) S.vw * 4);
    if (S.audio_frames) S.host.audio_push(S.host.user, S.audio, S.audio_frames);
    return HIVE_OK;
}

static void cell_set_pad(uint32_t port, const hive_pad_state *st) {
    if (port != 0 || !st) return; /* one pad: port 1 and multitap are not wired */
    S.pad = st->buttons;
    memcpy(S.axes, st->axes, sizeof S.axes);
}

static hive_result cell_save_state(const char *path) {
    if (!S.core_up || !path) return HIVE_ERR_STATE;
    return SaveState(path) == 0 ? HIVE_OK : HIVE_ERR_IO;
}

static hive_result cell_load_state(const char *path) {
    if (!S.core_up || !path) return HIVE_ERR_STATE;
    if (access(path, R_OK)) return HIVE_ERR_IO;
    return LoadState(path) == 0 ? HIVE_OK : HIVE_ERR_CONTENT;
}

static hive_result cell_reset(void) {
    if (!S.core_up) return HIVE_ERR_STATE;
    SysReset();
    if (Config.HLE) LoadCdrom();
    return HIVE_OK;
}

/* memory cards are files the core rewrites on every game write: nothing to flush */
static hive_result cell_flush_saves(void) { return HIVE_OK; }

static void cell_unload(void) {
    if (!S.core_up) return;
    if (S.plugins_up) ClosePlugins();
    SysClose();
    S.plugins_up = S.core_up = 0;
}

static void cell_shutdown(void) { cell_unload(); }

/* Settings arrive after load(), before the first frame. Only the ones the core re-reads while running are offered: the CPU
 * core and the region are fixed when the core starts, so they are not options. */
static hive_result cell_set_option(const char *key, const char *value) {
    int v;
    if (!key || !value) return HIVE_ERR_INVALID_ARG;
    if (!S.core_up) return HIVE_ERR_STATE;
    v = atoi(value);
    if (!strcmp(key, "hires")) pl_rearmed_cbs.gpu_neon.enhancement_enable = v != 0;
    else if (!strcmp(key, "hires_no_main")) pl_rearmed_cbs.gpu_neon.enhancement_no_main = v != 0;
    else if (!strcmp(key, "tex_adjust")) pl_rearmed_cbs.gpu_neon.enhancement_tex_adj = v != 0;
    else if (!strcmp(key, "interlace")) {
        if (v < 0 || v > 2) return HIVE_ERR_INVALID_ARG;
        pl_rearmed_cbs.gpu_neon.allow_interlace = v; /* 0 off, 1 on, 2 automatic */
    } else if (!strcmp(key, "interpolation")) {
        if (v < 0 || v > 3) return HIVE_ERR_INVALID_ARG;
        spu_config.iUseInterpolation = v;
        return HIVE_OK;
    } else if (!strcmp(key, "reverb")) {
        spu_config.iUseReverb = v != 0;
        return HIVE_OK;
    } else return HIVE_ERR_UNSUPPORTED;
    plugin_call_rearmed_cbs(); /* hands the new gpu settings to the video plugin */
    return HIVE_OK;
}

static const hive_cell_api API = {
    .struct_size = sizeof(hive_cell_api),
    .abi_version = HIVE_ABI_VERSION,
    .cell_id = "pcsx_rearmed",
    .cell_version = HIVE_CELL_VERSION,
    .init = cell_init,
    .load = cell_load,
    .get_av_info = cell_get_av_info,
    .set_option = cell_set_option,
    .run_frame = cell_run_frame,
    .set_pad = cell_set_pad,
    .save_state = cell_save_state,
    .load_state = cell_load_state,
    .reset = cell_reset,
    .flush_saves = cell_flush_saves,
    .unload = cell_unload,
    .shutdown = cell_shutdown,
    .next_disc = cell_next_disc,
};

__attribute__((visibility("default"))) const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : NULL;
}
