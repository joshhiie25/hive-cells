/*
 * hive_sameboy.c - Hive cell for SameBoy (Game Boy and Game Boy Color).
 * Implements hive-abi on SameBoy's public Core API (Core/gb.h), without libretro. One instance per
 * process, so the state lives in a single static struct. The boot ROMs are SameBoy's own open-source ones.
 */
#include "hive_abi.h"

#include "Core/gb.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
#ifndef O_BINARY
#define O_BINARY 0
#endif

#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "0.0.0-dev"
#endif

#define PATH_CAP 1024
#define AUDIO_RATE 48000
#define AUDIO_FRAMES 2048 /* per-frame audio capacity; one video frame needs ~800 */
#define ROM_MAX (16u << 20) /* the biggest real cartridge is 8 MiB */

extern const unsigned char hive_boot_dmg[], hive_boot_cgb[];
extern const size_t hive_boot_dmg_size, hive_boot_cgb_size;

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

static struct {
    int state;
    hive_host host;
    char save_dir[PATH_CAP];
    char system_id[8];
    GB_gameboy_t *gb;
    uint32_t *video;
    unsigned width, height;
    uint32_t pad;
    GB_color_correction_mode_t color;
    const GB_palette_t *palette;
    size_t naudio;
    int16_t audio[AUDIO_FRAMES * 2];
} S = { .color = GB_COLOR_CORRECTION_MODERN_BALANCED };

static void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) {
        S.host.log(S.host.user, level, msg);
    }
}

/* Bytes R,G,B,X in memory, which is what Hive's window expects. */
static uint32_t encode_rgb(GB_gameboy_t *gb, uint8_t r, uint8_t g, uint8_t b) {
    (void) gb;
    return (uint32_t) r | ((uint32_t) g << 8) | ((uint32_t) b << 16) | 0xFF000000u;
}

static void on_sample(GB_gameboy_t *gb, GB_sample_t *s) {
    (void) gb;
    if (S.naudio < AUDIO_FRAMES) {
        S.audio[S.naudio * 2] = s->left;
        S.audio[S.naudio * 2 + 1] = s->right;
        S.naudio++;
    }
}

static void on_boot_rom(GB_gameboy_t *gb, GB_boot_rom_t type) {
    if (type == GB_BOOT_ROM_DMG || type == GB_BOOT_ROM_MGB) {
        GB_load_boot_rom_from_buffer(gb, hive_boot_dmg, hive_boot_dmg_size);
    } else {
        GB_load_boot_rom_from_buffer(gb, hive_boot_cgb, hive_boot_cgb_size);
    }
}

static void on_log(GB_gameboy_t *gb, const char *msg, GB_log_attributes_t attr) {
    (void) gb;
    (void) attr;
    log_msg(HIVE_LOG_INFO, msg);
}

static hive_result cell_init(const hive_host *host, const hive_init_params *p) {
    if (S.state != ST_NEW) {
        return HIVE_ERR_STATE;
    }
    if (!host || host->struct_size < sizeof(hive_host) || !host->video_frame || !host->audio_push) {
        return HIVE_ERR_INVALID_ARG;
    }
    if (!p || p->struct_size < sizeof(hive_init_params) || !p->system_id || !p->save_dir) {
        return HIVE_ERR_INVALID_ARG;
    }
    if (strcmp(p->system_id, "gb") != 0 && strcmp(p->system_id, "gbc") != 0) {
        return HIVE_ERR_UNSUPPORTED;
    }
    if (snprintf(S.save_dir, sizeof S.save_dir, "%s", p->save_dir) >= (int) sizeof S.save_dir) {
        return HIVE_ERR_INVALID_ARG;
    }
    snprintf(S.system_id, sizeof S.system_id, "%s", p->system_id);
    S.host = *host;
    S.state = ST_READY;
    return HIVE_OK;
}

/* The whole file in memory (SameBoy copies it); NULL if it cannot be read or is implausibly large. */
static uint8_t *slurp(const hive_content *c, size_t *size) {
    int fd = c->fd >= 0 ? hive_dup(c->fd) : (c->path ? open(c->path, O_RDONLY | O_BINARY) : -1);
    if (fd < 0) {
        return NULL;
    }
    long end = (long) hive_seek(fd, 0, SEEK_END);
    uint8_t *buf = NULL;
    if (end > 0 && (unsigned long) end <= ROM_MAX && hive_seek(fd, 0, SEEK_SET) == 0 && (buf = malloc((size_t) end))) {
        size_t got = 0;
        int n;
        while (got < (size_t) end && (n = (int) hive_read(fd, buf + got, (unsigned) ((size_t) end - got))) > 0) {
            got += (size_t) n;
        }
        if (got != (size_t) end) {
            free(buf);
            buf = NULL;
        }
    }
    hive_close(fd);
    *size = buf ? (size_t) end : 0;
    return buf;
}

static void apply_video_options(void) {
    GB_set_color_correction_mode(S.gb, S.color);
    if (S.palette) {
        GB_set_palette(S.gb, S.palette);
    }
}

static hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) {
        return HIVE_ERR_STATE;
    }
    if (!c || c->struct_size < sizeof(hive_content)) {
        return HIVE_ERR_INVALID_ARG;
    }
    size_t size = 0;
    uint8_t *rom = slurp(c, &size);
    if (!rom) {
        return HIVE_ERR_IO;
    }
    /* The header ends at 0x14F and its checksum at 0x14D covers 0x134-0x14C: a cheap test that this is a cartridge. */
    uint8_t sum = 0;
    if (size >= 0x150) {
        for (size_t i = 0x134; i <= 0x14C; i++) {
            sum = (uint8_t) (sum - rom[i] - 1);
        }
    }
    if (size < 0x150 || sum != rom[0x14D]) {
        free(rom);
        return HIVE_ERR_CONTENT;
    }
    bool color = strcmp(S.system_id, "gbc") == 0 || (rom[0x143] & 0x80);

    S.gb = GB_alloc();
    if (!S.gb || !GB_init(S.gb, color ? GB_MODEL_CGB_E : GB_MODEL_DMG_B)) {
        free(rom);
        free(S.gb);
        S.gb = NULL;
        return HIVE_ERR_INTERNAL;
    }
    GB_set_border_mode(S.gb, GB_BORDER_NEVER); /* otherwise a GB reports the 256x224 Super Game Boy frame */
    GB_set_log_callback(S.gb, on_log);
    GB_set_boot_rom_load_callback(S.gb, on_boot_rom);
    GB_set_rgb_encode_callback(S.gb, encode_rgb);
    GB_set_sample_rate(S.gb, AUDIO_RATE);
    GB_apu_set_sample_callback(S.gb, on_sample);
    S.width = GB_get_screen_width(S.gb);
    S.height = GB_get_screen_height(S.gb);
    S.video = calloc((size_t) S.width * S.height, sizeof *S.video);
    if (!S.video) {
        free(rom);
        GB_free(S.gb);
        GB_dealloc(S.gb);
        S.gb = NULL;
        return HIVE_ERR_INTERNAL;
    }
    GB_set_pixels_output(S.gb, S.video);
    apply_video_options();
    GB_load_rom_from_buffer(S.gb, rom, size);
    free(rom);

    char path[PATH_CAP + 32];
    snprintf(path, sizeof path, "%s/battery.sav", S.save_dir);
    GB_load_battery(S.gb, path); /* a missing file is normal on a first run */
    GB_reset(S.gb);              /* asks for the boot ROM through the callback */
    S.state = ST_LOADED;
    return HIVE_OK;
}

static hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) {
        return HIVE_ERR_INVALID_ARG;
    }
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888;
    out->base_width = S.width;
    out->base_height = S.height;
    out->aspect_ratio = 0.0f;
    out->fps = GB_get_usual_frame_rate(S.gb);
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

static hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    S.naudio = 0;
    GB_run_frame(S.gb);
    S.host.video_frame(S.host.user, S.video, S.width, S.height, (size_t) S.width * sizeof *S.video);
    if (S.naudio) {
        S.host.audio_push(S.host.user, S.audio, S.naudio);
    }
    return HIVE_OK;
}

static void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port != 0 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) {
        return;
    }
    static const struct { uint32_t hive; unsigned key; } map[] = {
        { HIVE_BTN_RIGHT, GB_KEY_RIGHT_MASK }, { HIVE_BTN_LEFT, GB_KEY_LEFT_MASK },
        { HIVE_BTN_UP, GB_KEY_UP_MASK }, { HIVE_BTN_DOWN, GB_KEY_DOWN_MASK },
        { HIVE_BTN_A, GB_KEY_A_MASK }, { HIVE_BTN_B, GB_KEY_B_MASK },
        { HIVE_BTN_SELECT, GB_KEY_SELECT_MASK }, { HIVE_BTN_START, GB_KEY_START_MASK },
    };
    unsigned mask = 0;
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) {
        if (pad->buttons & map[i].hive) {
            mask |= map[i].key;
        }
    }
    GB_set_key_mask(S.gb, (GB_key_mask_t) mask);
}

static hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    if (!path) {
        return HIVE_ERR_INVALID_ARG;
    }
    return GB_save_state(S.gb, path) == 0 ? HIVE_OK : HIVE_ERR_IO;
}

static hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    if (!path) {
        return HIVE_ERR_INVALID_ARG;
    }
    int rc = GB_load_state(S.gb, path);
    return rc == 0 ? HIVE_OK : rc == ENOENT ? HIVE_ERR_IO : HIVE_ERR_CONTENT;
}

static hive_result cell_reset(void) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    GB_reset(S.gb);
    return HIVE_OK;
}

static hive_result save_battery(bool force) {
    if (!force && !GB_get_battery_dirty(S.gb)) {
        return HIVE_OK;
    }
    char path[PATH_CAP + 32];
    snprintf(path, sizeof path, "%s/battery.sav", S.save_dir);
    if (GB_save_battery(S.gb, path) != 0) {
        return HIVE_ERR_IO;
    }
    GB_clear_battery_dirty(S.gb);
    return HIVE_OK;
}

static hive_result cell_flush_saves(void) {
    return S.state == ST_LOADED ? save_battery(false) : HIVE_ERR_STATE;
}

static void cell_unload(void) {
    if (S.state == ST_LOADED) {
        save_battery(true);
        GB_free(S.gb);
        GB_dealloc(S.gb);
        free(S.video);
        S.gb = NULL;
        S.video = NULL;
        S.state = ST_READY;
    }
}

static void cell_shutdown(void) {
    cell_unload();
    memset(&S, 0, sizeof S);
    S.color = GB_COLOR_CORRECTION_MODERN_BALANCED;
}

static hive_result c_option(const char *key, const char *value) {
    if (!key || !value) {
        return HIVE_ERR_INVALID_ARG;
    }
    if (strcmp(key, "color_correction") == 0) {
        static const struct { const char *name; GB_color_correction_mode_t mode; } modes[] = {
            { "off", GB_COLOR_CORRECTION_DISABLED }, { "balanced", GB_COLOR_CORRECTION_MODERN_BALANCED },
            { "boost", GB_COLOR_CORRECTION_MODERN_BOOST_CONTRAST }, { "accurate", GB_COLOR_CORRECTION_MODERN_ACCURATE },
        };
        for (size_t i = 0; i < sizeof modes / sizeof *modes; i++) {
            if (strcmp(value, modes[i].name) == 0) {
                S.color = modes[i].mode;
                if (S.gb) GB_set_color_correction_mode(S.gb, S.color);
                return HIVE_OK;
            }
        }
        return HIVE_ERR_INVALID_ARG;
    }
    if (strcmp(key, "dmg_palette") == 0) { /* only a Game Boy (not Color) uses it */
        static const struct { const char *name; const GB_palette_t *pal; } pals[] = {
            { "grey", &GB_PALETTE_GREY }, { "dmg", &GB_PALETTE_DMG }, { "mgb", &GB_PALETTE_MGB }, { "light", &GB_PALETTE_GBL },
        };
        for (size_t i = 0; i < sizeof pals / sizeof *pals; i++) {
            if (strcmp(value, pals[i].name) == 0) {
                S.palette = pals[i].pal;
                if (S.gb) GB_set_palette(S.gb, S.palette);
                return HIVE_OK;
            }
        }
        return HIVE_ERR_INVALID_ARG;
    }
    return HIVE_ERR_UNSUPPORTED;
}

static const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "sameboy", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    NULL, /* set_surface: software video only */
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    c_option, NULL, /* set_option, set_paused */
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : NULL;
}