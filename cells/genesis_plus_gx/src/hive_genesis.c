/*
 * hive_genesis.c - Hive cell for Genesis Plus GX (Sega Mega Drive / Genesis).
 * Implements hive-abi (include/hive_abi.h) on top of the core under upstream/core, without the libretro frontend:
 * this file plays the part of the host layer (the "osd" the core expects: config, load_archive, input, audio, saves).
 * One console per process (the core keeps its state in globals).
 * Offers Mega Drive / Genesis, Master System and Game Gear; the file extension picks the hardware (the core does the same).
 * shortcut: Sega CD and SG-1000 hardware is in the core but not offered (no BIOS handling, no region/option plumbing yet);
 * plain pads only, no light gun, mouse, paddle or cheats.
 * License: the core is non-commercial (see upstream/LICENSE.txt); this cell is not for sale or commercial use.
 */
#include "hive_abi.h"

#include "shared.h"
#include "state.h"
#include "md_ntsc.h"
#include "sms_ntsc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#include <io.h>
#define hive_dup _dup
#define hive_close _close
#define hive_read _read
#define hive_seek _lseek
#else
#include <strings.h>
#include <unistd.h>
#define hive_dup dup
#define hive_close close
#define hive_read read
#define hive_seek lseek
#endif

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

#define AUDIO_RATE 48000
#define AUDIO_MAX 4096 /* stereo frames per video frame; one needs ~800 */

/* ---- what the core expects its host to define (declared in libretro/osd.h) ---- */
t_config config;
char GG_ROM[256], AR_ROM[256], SK_ROM[256], SK_UPMEM[256], GG_BIOS[256], MD_BIOS[256];
char CD_BIOS_EU[256], CD_BIOS_US[256], CD_BIOS_JP[256], MS_BIOS_US[256], MS_BIOS_EU[256], MS_BIOS_JP[256];

/* The NTSC filters are off (config.ntsc = 0) but the renderer links against these. */
md_ntsc_t *md_ntsc;
sms_ntsc_t *sms_ntsc;

void osd_input_update(void) {}
void ROMCheatUpdate(void) {}

/* The ROM image lives in memory (the host gives a descriptor); load_rom() asks for it through load_archive(). */
static unsigned char *rom_data;
static int rom_size;

int load_archive(char *filename, unsigned char *buffer, int maxsize, char *extension) {
    if (extension) { /* the last 3 characters of the name, dot included for 2-letter ones (".gg"): the core compares at offsets 0 and 1 */
        size_t n = strlen(filename);
        memset(extension, 0, 4);
        if (n >= 3) memcpy(extension, filename + n - 3, 3);
    }
    if (maxsize >= 0x800000 && rom_data) { /* the game itself; smaller reads are BIOS files, which this cell does not have */
        int n = rom_size > maxsize ? maxsize : rom_size;
        memcpy(buffer, rom_data, (size_t) n);
        return n;
    }
    return 0;
}

/* ---- cell state ---- */
enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

static struct {
    int state;
    hive_host host;
    char save_dir[1024];
    unsigned pad;
    int16_t audio[AUDIO_MAX * 2];
    uint32_t pixels[720 * 576]; /* RGBX8888 copy of the core's RGB565 frame */
    uint16_t bitmap16[720 * 576];
} S;

static void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) S.host.log(S.host.user, level, msg);
}

static void battery_path(char *out, size_t n) { snprintf(out, n, "%s/battery.sav", S.save_dir); }

/* Same defaults as the libretro port's config_default(). */
static void config_defaults(void) {
    memset(&config, 0, sizeof config);
    config.psg_preamp = 150;
    config.fm_preamp = 100;
    config.cdda_volume = 100;
    config.pcm_volume = 100;
    config.hq_fm = 1;
    config.hq_psg = 1;
    config.filter = 1;
    config.lp_range = 0x9999;
    config.low_freq = 880;
    config.high_freq = 5000;
    config.lg = config.mg = config.hg = 100;
    config.ym2612 = YM2612_DISCRETE;
    config.ym2413 = 2;
    config.addr_error = 1;
    config.add_on = HW_ADDON_AUTO;
    config.enhanced_vscroll_limit = 8;
    input.system[0] = SYSTEM_GAMEPAD;
    input.system[1] = SYSTEM_GAMEPAD;
    for (int i = 0; i < MAX_INPUTS; i++) config.input[i].padtype = DEVICE_PAD2B | DEVICE_PAD3B | DEVICE_PAD6B;
}

static int read_content(const hive_content *c, unsigned char **out, int *size) {
    unsigned char *buf = NULL;
    size_t len = 0, cap = 0;
    if (c->fd >= 0) {
        int fd = hive_dup(c->fd); /* the host keeps its own descriptor */
        if (fd < 0) return 0;
        hive_seek(fd, 0, SEEK_SET);
        for (;;) {
            if (len + 65536 > cap) { cap = cap ? cap * 2 : 1 << 20; unsigned char *nb = realloc(buf, cap); if (!nb) { free(buf); hive_close(fd); return 0; } buf = nb; }
            int n = hive_read(fd, buf + len, 65536);
            if (n < 0) { free(buf); hive_close(fd); return 0; }
            if (n == 0) break;
            len += (size_t) n;
        }
        hive_close(fd);
    } else if (c->path) {
        FILE *f = fopen(c->path, "rb");
        if (!f) return 0;
        for (;;) {
            if (len + 65536 > cap) { cap = cap ? cap * 2 : 1 << 20; unsigned char *nb = realloc(buf, cap); if (!nb) { free(buf); fclose(f); return 0; } buf = nb; }
            size_t n = fread(buf + len, 1, 65536, f);
            if (n == 0) break;
            len += n;
        }
        fclose(f);
    } else {
        return 0;
    }
    if (len == 0 || len > 0x2000000) { free(buf); return 0; }
    *out = buf;
    *size = (int) len;
    return 1;
}

static hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) return HIVE_ERR_STATE;
    if (!host || !p || host->struct_size < sizeof(hive_host) || p->struct_size < sizeof(hive_init_params)) return HIVE_ERR_INVALID_ARG;
    S.host = *host;
    snprintf(S.save_dir, sizeof S.save_dir, "%s", p->save_dir ? p->save_dir : "");
    S.pad = 0;
    S.state = ST_READY;
    return HIVE_OK;
}

static hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) return HIVE_ERR_STATE;
    if (!c || c->struct_size < sizeof(hive_content)) return HIVE_ERR_INVALID_ARG;
    unsigned char *data = NULL;
    int size = 0;
    if (!read_content(c, &data, &size)) return HIVE_ERR_IO;
    free(rom_data);
    rom_data = data;
    rom_size = size;

    char name[256];
    snprintf(name, sizeof name, "%s", c->name && strrchr(c->name, '.') ? c->name : "game.md");
    const char *ext = strrchr(name, '.') + 1;
    int eight_bit = !strcasecmp(ext, "sms") || !strcasecmp(ext, "gg");

    /* The core takes any bytes as a cartridge, so check the file first. Mega Drive: the 68000 start address (vector 1,
     * big-endian) must point inside the ROM (interleaved .smd dumps, with a 512-byte header, are not checked: the core
     * de-interleaves them). 8-bit: at least 8 KiB, the smallest real cartridge. */
    int plausible = eight_bit ? size >= 0x2000 : ((size & 0x3FFF) == 0x200 ||
        (size >= 8 && ((unsigned) data[4] << 24 | data[5] << 16 | data[6] << 8 | data[7]) < (unsigned) size));
    if (!plausible) { free(rom_data); rom_data = NULL; return HIVE_ERR_CONTENT; }

    config_defaults();
    memset(&bitmap, 0, sizeof bitmap);
    bitmap.width = 720;
    bitmap.height = 576;
    bitmap.pitch = 720 * 2;
    bitmap.data = (uint8_t *) S.bitmap16;

    if (load_rom(name) <= 0) {
        free(rom_data);
        rom_data = NULL;
        return HIVE_ERR_CONTENT;
    }
    if (system_hw != SYSTEM_MD && system_hw != SYSTEM_SMS2 && system_hw != SYSTEM_GG) { /* SG-1000, Sega CD and PICO are not offered */
        free(rom_data);
        rom_data = NULL;
        return HIVE_ERR_CONTENT;
    }
    audio_init(AUDIO_RATE, 0);
    system_init();
    system_reset();

    /* The battery save of an earlier session goes in after the reset, which clears save RAM. */
    char path[1100];
    battery_path(path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (f) {
        if (sram.on) {
            size_t n = fread(sram.sram, 1, 0x10000, f);
            (void) n;
        }
        fclose(f);
    }
    S.state = ST_LOADED;
    return HIVE_OK;
}

static hive_result cell_get_av_info(hive_av_info *out) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!out || out->struct_size < sizeof(hive_av_info)) return HIVE_ERR_INVALID_ARG;
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    if (system_hw == SYSTEM_GG) { out->base_width = 160; out->base_height = 144; out->aspect_ratio = 10.0f / 9.0f; }
    else if (system_hw == SYSTEM_MD) { out->base_width = 320; out->base_height = 224; out->aspect_ratio = 4.0f / 3.0f; } /* 256 or 320 wide, 224 or 240 tall, always shown as 4:3 */
    else { out->base_width = 256; out->base_height = 192; out->aspect_ratio = 4.0f / 3.0f; }
    out->fps = vdp_pal ? 50.0 : 60.0;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

static hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    /* Hive pad -> the six Genesis buttons. Provisional mapping: bottom/right face buttons are B and C, the left one A. */
    static const struct { unsigned hive; unsigned md; } MAP[] = {
        { HIVE_BTN_UP, INPUT_UP }, { HIVE_BTN_DOWN, INPUT_DOWN }, { HIVE_BTN_LEFT, INPUT_LEFT }, { HIVE_BTN_RIGHT, INPUT_RIGHT },
        { HIVE_BTN_Y, INPUT_A }, { HIVE_BTN_B, INPUT_B }, { HIVE_BTN_A, INPUT_C },
        { HIVE_BTN_L, INPUT_X }, { HIVE_BTN_X, INPUT_Y }, { HIVE_BTN_R, INPUT_Z },
        { HIVE_BTN_START, INPUT_START }, { HIVE_BTN_SELECT, INPUT_MODE },
    };
    unsigned pad = 0;
    for (size_t i = 0; i < sizeof MAP / sizeof *MAP; i++) if (S.pad & MAP[i].hive) pad |= MAP[i].md;
    input.pad[0] = (uint16) pad;

    if (system_hw == SYSTEM_MD) system_frame_gen(0); else system_frame_sms(0);

    int w = bitmap.viewport.w + 2 * bitmap.viewport.x, h = bitmap.viewport.h + 2 * bitmap.viewport.y;
    if (w <= 0 || h <= 0 || w > 720 || h > 576) return HIVE_OK; /* not a sane frame (first frames after a mode change) */
    for (int y = 0; y < h; y++) {
        const uint16_t *src = S.bitmap16 + (size_t) y * 720;
        uint32_t *dst = S.pixels + (size_t) y * w;
        for (int x = 0; x < w; x++) { /* RGB565 -> bytes R,G,B,X */
            unsigned p = src[x], r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
            dst[x] = 0xFF000000u | (((b << 3) | (b >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((r << 3) | (r >> 2));
        }
    }
    if (S.host.video_frame) S.host.video_frame(S.host.user, S.pixels, (uint32_t) w, (uint32_t) h, (size_t) w * 4);
    int n = audio_update(S.audio);
    if (n > AUDIO_MAX) n = AUDIO_MAX;
    if (n > 0 && S.host.audio_push) S.host.audio_push(S.host.user, S.audio, (size_t) n);
    return HIVE_OK;
}

static void cell_set_pad(uint32_t port, const hive_pad_state *p) {
    if (port == 0 && p) S.pad = p->buttons;
}

static hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    unsigned char *buf = calloc(1, STATE_SIZE); /* the core fills part of it; the file is always STATE_SIZE, as in the libretro port */
    if (!buf) return HIVE_ERR_IO;
    int n = state_save(buf);
    FILE *f = fopen(path, "wb");
    int ok = f && n > 0 && fwrite(buf, 1, STATE_SIZE, f) == STATE_SIZE;
    if (f && fclose(f) != 0) ok = 0;
    free(buf);
    return ok ? HIVE_OK : HIVE_ERR_IO;
}

static hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    FILE *f = fopen(path, "rb");
    if (!f) return HIVE_ERR_IO;
    unsigned char *buf = calloc(1, STATE_SIZE);
    size_t n = buf ? fread(buf, 1, STATE_SIZE, f) : 0;
    fclose(f);
    hive_result r = HIVE_ERR_CONTENT;
    if (buf && n >= 64 && state_load(buf)) r = HIVE_OK; /* state_load checks the signature and version itself */
    free(buf);
    return r;
}

static hive_result cell_reset(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    system_reset();
    return HIVE_OK;
}

/* Save RAM: raw, up to the last byte that is not the erased value 0xFF (the libretro port's rule). */
static hive_result cell_flush_saves(void) {
    if (S.state != ST_LOADED) return HIVE_ERR_STATE;
    if (!sram.on) return HIVE_OK;
    int len = 0;
    for (int i = 0xffff; i >= 0; i--) if (sram.sram[i] != 0xff) { len = i + 1; break; }
    if (len == 0) return HIVE_OK;
    char path[1100];
    battery_path(path, sizeof path);
    FILE *f = fopen(path, "wb");
    if (!f) return HIVE_ERR_IO;
    int ok = fwrite(sram.sram, 1, (size_t) len, f) == (size_t) len;
    if (fclose(f) != 0) ok = 0;
    return ok ? HIVE_OK : HIVE_ERR_IO;
}

static void cell_unload(void) {
    if (S.state == ST_LOADED) {
        cell_flush_saves();
        audio_shutdown();
        free(rom_data);
        rom_data = NULL;
        S.state = ST_READY;
    }
}

static void cell_shutdown(void) {
    cell_unload();
    S.state = ST_NEW;
}

static const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "genesis_plus_gx", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    NULL, /* set_surface: software video only */
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    NULL, NULL, /* set_option, set_paused */
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
    NULL, /* set_pointer */
};

HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : NULL;
}
