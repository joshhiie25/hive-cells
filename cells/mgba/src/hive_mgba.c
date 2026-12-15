/*
 * hive_mgba.c - Hive cell for mGBA (GB, GBC, GBA).
 * Implements hive-abi (include/hive_abi.h) on top of mGBA's public mCore API.
 * One instance per process, so the state lives in a single static struct.
 */
#include "hive_abi.h"

#include <mgba-util/vfs.h>
#include <mgba/core/blip_buf.h>
#include <mgba/core/config.h>
#include <mgba/core/core.h>
#include <mgba/core/serialize.h>
#include <mgba/gb/core.h>
#include <mgba/gba/core.h>

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define hive_dup _dup
#define hive_close _close
#else
#include <unistd.h>
#define hive_dup dup
#define hive_close close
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
#define STATE_FLAGS (SAVESTATE_SAVEDATA | SAVESTATE_RTC)

enum { ST_NEW = 0, ST_READY = 1, ST_LOADED = 2 };

static struct {
    int state;
    hive_host host;
    char system_dir[PATH_CAP];
    char save_dir[PATH_CAP];
    struct mCore *core;
    color_t *video;
    unsigned width, height;
    int is_gba;
    int16_t audio[AUDIO_FRAMES * 2];
} S;

static int copy_str(char *dst, size_t cap, const char *src) {
    int n = snprintf(dst, cap, "%s", src ? src : "");
    return (n < 0 || (size_t) n >= cap) ? -1 : 0;
}

static void log_msg(hive_log_level level, const char *msg) {
    if (S.host.log) {
        S.host.log(S.host.user, level, msg);
    }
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
    if (strcmp(p->system_id, "gba") == 0) {
        S.is_gba = 1;
        S.core = GBACoreCreate();
    } else if (strcmp(p->system_id, "gb") == 0 || strcmp(p->system_id, "gbc") == 0) {
        S.is_gba = 0;
        S.core = GBCoreCreate();
    } else {
        return HIVE_ERR_UNSUPPORTED;
    }
    if (!S.core) {
        return HIVE_ERR_INTERNAL;
    }
    if (copy_str(S.system_dir, sizeof S.system_dir, p->system_dir) ||
        copy_str(S.save_dir, sizeof S.save_dir, p->save_dir)) {
        free(S.core);
        memset(&S, 0, sizeof S);
        return HIVE_ERR_INVALID_ARG;
    }
    if (!S.core->init(S.core)) {
        free(S.core);
        memset(&S, 0, sizeof S);
        return HIVE_ERR_INTERNAL;
    }
    mCoreInitConfig(S.core, "hive"); /* tables only; reset() reads core->config and crashes without it */
    if (!S.is_gba) {
        /* Without this a GB core reports the 256x224 Super Game Boy frame, with the 160x144 image inside a border */
        mCoreConfigSetDefaultIntValue(&S.core->config, "sgb.borders", 0);
        S.core->loadConfig(S.core, &S.core->config);
    }
    S.host = *host;
    S.core->desiredVideoDimensions(S.core, &S.width, &S.height);
    S.video = calloc((size_t) S.width * S.height, sizeof(color_t));
    if (!S.video) {
        mCoreConfigDeinit(&S.core->config);
        S.core->deinit(S.core);
        memset(&S, 0, sizeof S);
        return HIVE_ERR_INTERNAL;
    }
    S.core->setVideoBuffer(S.core, S.video, S.width);
    S.core->setAudioBufferSize(S.core, AUDIO_FRAMES);
    S.state = ST_READY;
    return HIVE_OK;
}

static hive_result cell_load(const hive_content *c) {
    if (S.state != ST_READY) {
        return HIVE_ERR_STATE;
    }
    if (!c || c->struct_size < sizeof(hive_content)) {
        return HIVE_ERR_INVALID_ARG;
    }
    struct VFile *vf = NULL;
    if (c->fd >= 0) {
        int fd = hive_dup(c->fd); /* the host keeps its own descriptor */
        if (fd >= 0) {
            vf = VFileFromFD(fd);
            if (!vf) {
                hive_close(fd);
            }
        }
    } else if (c->path) {
        vf = VFileOpen(c->path, O_RDONLY | O_BINARY);
    }
    if (!vf) {
        return HIVE_ERR_IO;
    }
    /* shortcut: if loadROM/loadSave/loadBIOS fail after taking the file, it may leak;
     * mGBA does not document who closes it on failure. Revisit with a leak check. */
    if (!S.core->isROM(vf) || !S.core->loadROM(S.core, vf)) {
        vf->close(vf);
        return HIVE_ERR_CONTENT;
    }

    char path[PATH_CAP + 32];
    snprintf(path, sizeof path, "%s/battery.sav", S.save_dir);
    struct VFile *sv = VFileOpen(path, O_CREAT | O_RDWR | O_BINARY);
    if (!sv || !S.core->loadSave(S.core, sv)) {
        S.core->unloadROM(S.core);
        return HIVE_ERR_IO;
    }
    if (S.is_gba) {
        snprintf(path, sizeof path, "%s/gba_bios.bin", S.system_dir);
        struct VFile *bf = VFileOpen(path, O_RDONLY | O_BINARY);
        if (bf) {
            S.core->loadBIOS(S.core, bf, 0);
        } else {
            log_msg(HIVE_LOG_INFO, "gba_bios.bin not found, using mGBA's built-in BIOS");
        }
    }
    S.core->reset(S.core);
    blip_set_rates(S.core->getAudioChannel(S.core, 0), S.core->frequency(S.core), AUDIO_RATE);
    blip_set_rates(S.core->getAudioChannel(S.core, 1), S.core->frequency(S.core), AUDIO_RATE);
    S.state = ST_LOADED;
    return HIVE_OK;
}

static hive_result cell_get_av_info(hive_av_info *out) {
    if (!out || out->struct_size < sizeof(hive_av_info)) {
        return HIVE_ERR_INVALID_ARG;
    }
    if (S.state < ST_READY) {
        return HIVE_ERR_STATE;
    }
    int32_t cycles = S.core->frameCycles(S.core);
    out->video_mode = HIVE_VIDEO_SOFTWARE;
    out->pixel_format = HIVE_PIXEL_RGBX8888; /* mGBA color_t is 0xAABBGGRR */
    out->base_width = S.width;
    out->base_height = S.height;
    out->aspect_ratio = 0.0f;
    out->fps = cycles > 0 ? (double) S.core->frequency(S.core) / cycles : 60.0;
    out->sample_rate = AUDIO_RATE;
    return HIVE_OK;
}

static hive_result cell_run_frame(void) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
#ifdef HIVE_TEST_CRASH
    /* test-only build that dies on its first frame, to exercise Hive's automatic rollback */
    *(volatile int *) 0 = 1;
#endif
    S.core->runFrame(S.core);
    S.host.video_frame(S.host.user, S.video, S.width, S.height, (size_t) S.width * sizeof(color_t));

    struct blip_t *left = S.core->getAudioChannel(S.core, 0);
    struct blip_t *right = S.core->getAudioChannel(S.core, 1);
    int avail = blip_samples_avail(left);
    if (avail > AUDIO_FRAMES) {
        avail = AUDIO_FRAMES;
    }
    if (avail > 0) {
        blip_read_samples(left, S.audio, avail, 1);
        blip_read_samples(right, S.audio + 1, avail, 1);
        S.host.audio_push(S.host.user, S.audio, (size_t) avail);
    }
    return HIVE_OK;
}

static void cell_set_pad(uint32_t port, const hive_pad_state *pad) {
    if (port != 0 || !pad || pad->struct_size < sizeof(hive_pad_state) || S.state != ST_LOADED) {
        return;
    }
    /* mGBA key bits: A B SELECT START RIGHT LEFT UP DOWN R L (same low 8 on GB). */
    static const struct { uint32_t hive; unsigned bit; } map[] = {
        { HIVE_BTN_A, 0 }, { HIVE_BTN_B, 1 }, { HIVE_BTN_SELECT, 2 }, { HIVE_BTN_START, 3 },
        { HIVE_BTN_RIGHT, 4 }, { HIVE_BTN_LEFT, 5 }, { HIVE_BTN_UP, 6 }, { HIVE_BTN_DOWN, 7 },
        { HIVE_BTN_R, 8 }, { HIVE_BTN_L, 9 },
    };
    uint32_t keys = 0;
    for (size_t i = 0; i < sizeof map / sizeof *map; i++) {
        if ((pad->buttons & map[i].hive) && (S.is_gba || map[i].bit < 8)) {
            keys |= 1u << map[i].bit;
        }
    }
    S.core->setKeys(S.core, keys);
}

static hive_result cell_save_state(const char *path) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    if (!path) {
        return HIVE_ERR_INVALID_ARG;
    }
    struct VFile *vf = VFileOpen(path, O_CREAT | O_TRUNC | O_RDWR | O_BINARY);
    if (!vf) {
        return HIVE_ERR_IO;
    }
    bool ok = mCoreSaveStateNamed(S.core, vf, STATE_FLAGS);
    vf->close(vf);
    return ok ? HIVE_OK : HIVE_ERR_INTERNAL;
}

static hive_result cell_load_state(const char *path) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    if (!path) {
        return HIVE_ERR_INVALID_ARG;
    }
    struct VFile *vf = VFileOpen(path, O_RDONLY | O_BINARY);
    if (!vf) {
        return HIVE_ERR_IO;
    }
    bool ok = mCoreLoadStateNamed(S.core, vf, STATE_FLAGS);
    vf->close(vf);
    return ok ? HIVE_OK : HIVE_ERR_CONTENT;
}

static hive_result cell_reset(void) {
    if (S.state != ST_LOADED) {
        return HIVE_ERR_STATE;
    }
    S.core->reset(S.core);
    return HIVE_OK;
}

static hive_result cell_flush_saves(void) {
    /* shortcut: mGBA keeps battery.sav memory-mapped and syncs it itself; there is no
     * public flush call. Upgrade if a test shows lost saves after a hard process kill. */
    return S.state == ST_LOADED ? HIVE_OK : HIVE_ERR_STATE;
}

static void cell_unload(void) {
    if (S.state == ST_LOADED) {
        S.core->unloadROM(S.core);
        S.state = ST_READY;
    }
}

static void cell_shutdown(void) {
    cell_unload();
    if (S.core) {
        mCoreConfigDeinit(&S.core->config);
        S.core->deinit(S.core); /* frees the core itself */
    }
    free(S.video);
    memset(&S, 0, sizeof S);
}

static hive_result c_option(const char *key, const char *value) {
    if (!S.core) return HIVE_ERR_STATE;
    if (strcmp(key, "idle_optimization") == 0) { /* GBA: how the core treats a game's idle loops */
        mCoreConfigSetValue(&S.core->config, "idleOptimization", value);
        S.core->reloadConfigOption(S.core, "idleOptimization", &S.core->config);
        return HIVE_OK;
    }
    return HIVE_ERR_UNSUPPORTED;
}

static const hive_cell_api API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, "mgba", HIVE_CELL_VERSION,
    cell_init, cell_load, cell_get_av_info,
    NULL, /* set_surface: software video only */
    cell_run_frame, cell_set_pad, cell_save_state, cell_load_state,
    c_option, NULL, /* set_option, set_paused */
    cell_reset, cell_flush_saves, cell_unload, cell_shutdown,
};

HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &API : NULL;
}
