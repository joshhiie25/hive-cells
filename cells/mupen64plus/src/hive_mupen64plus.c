/*
 * hive_mupen64plus.c - Hive cell for the Nintendo 64 on top of mupen64plus-core 2.6.0.
 *
 * The core is a frontend-driven emulator: M64CMD_EXECUTE blocks and runs its own loop. Hive wants
 * run_frame() to advance exactly one frame, so the core runs on a thread of its own and the frame
 * callback (called once per vertical interrupt) hands control back and forth:
 *
 *   run_frame #n : calls = n, wake the core, wait until it has produced frame n
 *   core, frame n: produced = n, then sleep until run_frame #n+1 has started
 *
 * so the core never runs ahead of the host and everything it did is visible when run_frame returns.
 * Plugins are static tables (hive_plugins.c): rsp-hle, an audio plugin that queues samples, an
 * input plugin fed from set_pad(), and the core's own dummy video plugin (milestone 3: GLideN64).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define M64P_CORE_PROTOTYPES 1
#include "api/m64p_common.h"
#include "api/m64p_config.h"
#include "api/m64p_frontend.h"
#include "api/m64p_plugin.h"
#include "api/m64p_types.h"
#include "hive_abi.h"
#include "hive_plugins.h"
#include "main/version.h"

#define CELL_ID "mupen64plus"
#ifndef HIVE_CELL_VERSION
#define HIVE_CELL_VERSION "2.6.0+hive.0"
#endif

extern m64p_error rsp_PluginStartup(m64p_dynlib_handle, void *, void (*)(void *, int, const char *));
extern m64p_error rsp_PluginShutdown(void);

static struct {
    hive_host host;
    char *save_dir;
    int started;     /* CoreStartup done */
    int loaded;      /* a ROM is open and the plugins are attached; the core thread may not be running yet */
    int rom_open;
    int plugins;     /* attached */
    pthread_t thread;
    int thread_on;
    pthread_mutex_t lock;
    pthread_cond_t cv;
    unsigned calls, produced;
    int ended, quit;
    int state_done, state_ok; /* set by the core when a state job finishes */
} S = { .lock = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static void say(hive_log_level l, const char *m) {
    if (S.host.log) S.host.log(S.host.user, l, m);
}

static void core_log(void *ctx, int level, const char *msg) {
    (void) ctx;
    if (level == M64MSG_VERBOSE) return;
    say(level == M64MSG_ERROR ? HIVE_LOG_ERROR : level == M64MSG_WARNING ? HIVE_LOG_WARN : HIVE_LOG_INFO, msg);
}

/* Core state callback (core thread): a save/load job finished. */
static void state_cb(void *ctx, m64p_core_param p, int v) {
    (void) ctx;
    if (p != M64CORE_STATE_SAVECOMPLETE && p != M64CORE_STATE_LOADCOMPLETE) return;
    pthread_mutex_lock(&S.lock);
    S.state_done = 1;
    S.state_ok = v;
    pthread_cond_broadcast(&S.cv);
    pthread_mutex_unlock(&S.lock);
}

/* Called on the core's thread at every vertical interrupt (see hive_plugins.c). */
static void frame_cb(void) {
    pthread_mutex_lock(&S.lock);
    S.produced++;
    pthread_cond_broadcast(&S.cv);
    while (S.calls < S.produced + 1 && !S.quit) pthread_cond_wait(&S.cv, &S.lock);
    pthread_mutex_unlock(&S.lock);
}

static void *core_main(void *arg) {
    (void) arg;
    m64p_error e = CoreDoCommand(M64CMD_EXECUTE, 0, NULL);
    pthread_mutex_lock(&S.lock);
    if (e != M64ERR_SUCCESS && !S.quit) say(HIVE_LOG_ERROR, "mupen64plus: execute failed");
    S.ended = 1;
    pthread_cond_broadcast(&S.cv);
    pthread_mutex_unlock(&S.lock);
    return NULL;
}

static hive_result read_all(const hive_content *c, void **buf, size_t *size) {
    int fd = c->fd, own = 0;
    if (fd < 0) {
        if (!c->path || (fd = open(c->path, O_RDONLY)) < 0) return HIVE_ERR_IO;
        own = 1;
    }
    off_t end = lseek(fd, 0, SEEK_END);
    if (end <= 0 || end > 64 * 1024 * 1024) { /* the biggest N64 cartridges are 64 MB */
        if (own) close(fd);
        return HIVE_ERR_CONTENT;
    }
    char *p = malloc((size_t) end);
    size_t got = 0;
    while (p && got < (size_t) end) {
        ssize_t n = pread(fd, p + got, (size_t) end - got, (off_t) got);
        if (n <= 0) break;
        got += (size_t) n;
    }
    if (own) close(fd);
    if (!p || got != (size_t) end) {
        free(p);
        return HIVE_ERR_IO;
    }
    *buf = p;
    *size = got;
    return HIVE_OK;
}

static hive_result c_init(const hive_host *host, const hive_init_params *p) {
    if (strcmp(p->system_id, "n64") != 0) return HIVE_ERR_UNSUPPORTED;
    S.host = *host; /* only valid during this call */
    free(S.save_dir);
    S.save_dir = strdup(p->save_dir);
    /* Android has no $HOME; the core (and GLideN64 through it) falls back to XDG folders for its data and cache,
     * and a NULL path there crashes the video plugin. Point them at the cell's own folders. */
    {
        char d[4096];
        snprintf(d, sizeof d, "%s/xdg-data", p->system_dir);
        mkdir(d, 0700); /* the core only accepts an XDG folder that already exists */
        setenv("XDG_DATA_HOME", d, 1);
        setenv("XDG_CACHE_HOME", p->cache_dir, 1);
        setenv("XDG_CONFIG_HOME", p->cache_dir, 1);
    }
    if (!hive_data_install(p->system_dir)) say(HIVE_LOG_WARN, "could not write the .ini files to the system folder");
    /* config in the cache dir (it is regenerated), data (mupen64plus.ini) in the system dir */
    if (CoreStartup(FRONTEND_API_VERSION, p->cache_dir, p->system_dir, NULL, core_log, NULL, state_cb) != M64ERR_SUCCESS) {
        say(HIVE_LOG_ERROR, "CoreStartup failed");
        return HIVE_ERR_INTERNAL;
    }
    S.started = 1;
    if (hive_vidext_install() != M64ERR_SUCCESS) say(HIVE_LOG_WARN, "video extension not installed");
    m64p_handle core;
    if (ConfigOpenSection("Core", &core) == M64ERR_SUCCESS) {
        int off = 0;
        ConfigSetParameter(core, "SaveSRAMPath", M64TYPE_STRING, S.save_dir);
        ConfigSetParameter(core, "SaveStatePath", M64TYPE_STRING, S.save_dir);
        ConfigSetParameter(core, "OnScreenDisplay", M64TYPE_BOOL, &off);
    }
    return HIVE_OK;
}

static void detach(void) {
    if (S.plugins) {
        CoreDetachPlugin(M64PLUGIN_RSP);
        CoreDetachPlugin(M64PLUGIN_GFX);
        CoreDetachPlugin(M64PLUGIN_AUDIO);
        CoreDetachPlugin(M64PLUGIN_INPUT);
        hive_gfx_shutdown();
        rsp_PluginShutdown();
        S.plugins = 0;
    }
}

static void stop_core(void) {
    if (S.thread_on) {
        pthread_mutex_lock(&S.lock);
        S.quit = 1;
        pthread_cond_broadcast(&S.cv);
        pthread_mutex_unlock(&S.lock);
        CoreDoCommand(M64CMD_STOP, 0, NULL);
        pthread_join(S.thread, NULL);
        S.thread_on = 0;
    }
    S.loaded = 0;
    if (S.rom_open) {
        CoreDoCommand(M64CMD_ROM_CLOSE, 0, NULL);
        S.rom_open = 0;
    }
    detach();
}

static hive_result c_load(const hive_content *c) {
    void *rom;
    size_t size;
    hive_result r = read_all(c, &rom, &size);
    if (r != HIVE_OK) return r;
    m64p_error e = CoreDoCommand(M64CMD_ROM_OPEN, (int) size, rom); /* the core copies it and swaps byte order itself */
    free(rom);
    if (e != M64ERR_SUCCESS) return HIVE_ERR_CONTENT;
    S.rom_open = 1;

    /* the core wants gfx, audio, input, rsp in that order */
    if (rsp_PluginStartup(HIVE_CORE_HANDLE, NULL, core_log) != M64ERR_SUCCESS ||
        hive_gfx_startup(core_log) != M64ERR_SUCCESS ||
        CoreAttachPlugin(M64PLUGIN_GFX, HIVE_GFX_HANDLE) != M64ERR_SUCCESS ||
        CoreAttachPlugin(M64PLUGIN_AUDIO, HIVE_AUDIO_HANDLE) != M64ERR_SUCCESS ||
        CoreAttachPlugin(M64PLUGIN_INPUT, HIVE_INPUT_HANDLE) != M64ERR_SUCCESS ||
        CoreAttachPlugin(M64PLUGIN_RSP, HIVE_RSP_HANDLE) != M64ERR_SUCCESS) {
        stop_core();
        return HIVE_ERR_INTERNAL;
    }
    S.plugins = 1;
    int off = 0;
    CoreDoCommand(M64CMD_CORE_STATE_SET, M64CORE_SPEED_LIMITER, &off); /* the host paces with the audio clock */
    hive_set_vi_hook(frame_cb);
    S.loaded = 1;
    return HIVE_OK; /* the core thread starts at the first run_frame(): a video plugin needs the window first */
}

static int start_core(void) {
    hive_audio_reset();
    S.calls = S.produced = 0;
    S.ended = S.quit = 0;
    if (pthread_create(&S.thread, NULL, core_main, NULL) != 0) return 0;
    S.thread_on = 1;
    return 1;
}

static hive_result c_av(hive_av_info *out) {
    memset(out, 0, sizeof *out);
    out->struct_size = sizeof *out;
    out->video_mode = HIVE_VIDEO_SURFACE;
    out->base_width = 640;
    out->base_height = 480;
    out->aspect_ratio = 4.0f / 3.0f;
    out->fps = 60.0; /* shortcut: PAL games run at 50 */
    out->sample_rate = 48000.0;
    return HIVE_OK;
}

static hive_result c_surface(const hive_surface *s) {
    hive_vidext_set_window(s->type == HIVE_SURFACE_ANDROID_NATIVE_WINDOW ? s->handle : NULL);
    return HIVE_OK;
}

#ifdef HIVE_GLIDEN64
/* The window is what the video plugin renders to, so it also decides the output size. */
static void set_output_size(int w, int h) {
    m64p_handle sec;
    if (ConfigOpenSection("Video-General", &sec) != M64ERR_SUCCESS) return;
    ConfigSetParameter(sec, "ScreenWidth", M64TYPE_INT, &w);
    ConfigSetParameter(sec, "ScreenHeight", M64TYPE_INT, &h);
}
#endif

/* Lets the core produce one more frame; returns 1 if it has ended. */
static int pump(void) {
    pthread_mutex_lock(&S.lock);
    unsigned want = ++S.calls;
    pthread_cond_broadcast(&S.cv);
    while (S.produced < want && !S.ended) pthread_cond_wait(&S.cv, &S.lock);
    int ended = S.ended;
    pthread_mutex_unlock(&S.lock);
    return ended;
}

static hive_result c_run(void) {
    if (!S.loaded) return HIVE_ERR_STATE;
#ifdef HIVE_GLIDEN64
    int w, h;
    if (!hive_vidext_window_size(&w, &h)) { /* no window (not there yet, or lost): the core waits */
        usleep(16000);
        return HIVE_OK;
    }
    if (!S.thread_on) set_output_size(w, h);
#endif
    if (!S.thread_on && !start_core()) return HIVE_ERR_INTERNAL;
    int ended = pump();

    int16_t buf[1024 * 2];
    size_t n;
    while ((n = hive_audio_take(buf, 1024)) > 0) S.host.audio_push(S.host.user, buf, n);
    return ended ? HIVE_ERR_STATE : HIVE_OK;
}

static void c_pad(uint32_t port, const hive_pad_state *p) {
    if (port == 0) hive_input_set(p->buttons, p->axes);
}

/* The core runs state jobs on a vertical interrupt (its own thread), so queue the job and let it run a few
 * frames until it reports back. The audio those frames make stays queued for the next run_frame(). */
static hive_result state_job(int save, const char *path) {
    if (!S.loaded || !S.thread_on) return HIVE_ERR_STATE; /* the core needs to be running (a window exists) */
    pthread_mutex_lock(&S.lock);
    S.state_done = S.state_ok = 0;
    pthread_mutex_unlock(&S.lock);
    m64p_error e = save ? CoreDoCommand(M64CMD_STATE_SAVE, 1, (void *) path) /* 1 = mupen64plus format */
                        : CoreDoCommand(M64CMD_STATE_LOAD, 0, (void *) path);
    if (e != M64ERR_SUCCESS) { char m[80]; snprintf(m, sizeof m, "state job rejected: %d", (int) e); say(HIVE_LOG_ERROR, m); return HIVE_ERR_STATE; }
    /* A load runs at the next interrupt; a save too, but its file is written by the core's work queue, so wait
     * for the completion callback and not only for frames. shortcut: gives up after about 3 s per attempt. */
    for (int i = 0; i < 3; i++) {
        int ended = pump();
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 3;
        pthread_mutex_lock(&S.lock);
        while (!S.state_done && pthread_cond_timedwait(&S.cv, &S.lock, &dl) == 0) {}
        int done = S.state_done, ok = S.state_ok;
        pthread_mutex_unlock(&S.lock);
        if (done) return ok ? HIVE_OK : (save ? HIVE_ERR_IO : HIVE_ERR_CONTENT);
        if (ended) break;
    }
    return HIVE_ERR_STATE;
}

static hive_result c_save(const char *path) { return state_job(1, path); }
static hive_result c_loadstate(const char *path) { return state_job(0, path); }

/* Settings go straight into the core's config sections; the core and GLideN64 read them when the core thread starts. */
static hive_result c_option(const char *key, const char *value) {
    if (!S.loaded) return HIVE_ERR_STATE;
    const char *section = NULL, *name = NULL;
    m64p_type type = M64TYPE_INT;
    if (strcmp(key, "cpu_mode") == 0) {
        section = "Core"; name = "R4300Emulator";
#ifdef HIVE_GLIDEN64
    } else {
        /* the key is the manifest option, the name is the one GLideN64 registers in its config section */
        static const struct { const char *key, *name; m64p_type type; } G[] = {
            { "render_scale", "UseNativeResolutionFactor", M64TYPE_INT },
            { "bilinear", "bilinearMode", M64TYPE_BOOL },
            { "msaa", "MultiSampling", M64TYPE_INT },
            { "fxaa", "FXAA", M64TYPE_BOOL },
            { "anisotropy", "anisotropy", M64TYPE_INT },
            { "hw_lighting", "EnableHWLighting", M64TYPE_BOOL },
            { "lod", "EnableLOD", M64TYPE_BOOL },
            { "fb_emulation", "EnableFBEmulation", M64TYPE_BOOL },
            { "halos", "enableHalosRemoval", M64TYPE_BOOL },
        };
        for (size_t i = 0; i < sizeof G / sizeof *G; i++)
            if (strcmp(key, G[i].key) == 0) { section = "Video-GLideN64"; name = G[i].name; type = G[i].type; break; }
#endif
    }
    if (!section) return HIVE_ERR_UNSUPPORTED;
    int v = atoi(value);
    m64p_handle sec;
    if (ConfigOpenSection(section, &sec) != M64ERR_SUCCESS || ConfigSetParameter(sec, name, type, &v) != M64ERR_SUCCESS) return HIVE_ERR_STATE;
    return HIVE_OK;
}

static hive_result c_reset(void) {
    return CoreDoCommand(M64CMD_RESET, 0, NULL) == M64ERR_SUCCESS ? HIVE_OK : HIVE_ERR_STATE;
}

static hive_result c_flush(void) { return HIVE_OK; } /* the core writes .eep/.sra/.fla/.mpk as the game changes them */

static void c_unload(void) { stop_core(); }

static void c_shutdown(void) {
    stop_core();
    if (S.started) {
        CoreShutdown();
        S.started = 0;
    }
    free(S.save_dir);
    S.save_dir = NULL;
}

static const hive_cell_api CELL_API = {
    sizeof(hive_cell_api), HIVE_ABI_VERSION, CELL_ID, HIVE_CELL_VERSION,
    c_init, c_load, c_av, c_surface, c_run, c_pad, c_save, c_loadstate, c_option, NULL, c_reset, c_flush, c_unload, c_shutdown,
};

HIVE_EXPORT const hive_cell_api *hive_cell_entry(uint32_t host_abi_version) {
    return host_abi_version == HIVE_ABI_VERSION ? &CELL_API : NULL;
}