/*
 * smoke_psx.c - drives the PCSX-ReARMed cell through hive-abi with a synthetic PS-X EXE (no game, no BIOS needed: the core
 * falls back to its HLE BIOS). The program programs the GPU for 320x240, fills the screen magenta and hangs.
 * usage: smoke_psx <cell library> <scratch dir>
 * Checks load/reject, 120 frames of video and audio, a state round trip, reset and reload.
 */
#include "hive_abi.h"

#include <fcntl.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static unsigned frames, bad_frames, first_px, last_w, last_h;
static size_t audio_frames;

static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t pitch) {
    (void) u;
    frames++;
    if (!d || w < 256 || w > 640 || h < 224 || h > 480 || pitch != w * 4) { bad_frames++; return; }
    first_px = ((const uint32_t *) d)[0];
    last_w = w;
    last_h = h;
}
static void on_audio(void *u, const int16_t *s, size_t n) { (void) u; (void) s; audio_frames += n; }

static int write_file(const char *path, const unsigned char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    fclose(f);
    return w == n ? 0 : -1;
}

static void le32(unsigned char *p, uint32_t v) { p[0] = (unsigned char) v; p[1] = (unsigned char) (v >> 8); p[2] = (unsigned char) (v >> 16); p[3] = (unsigned char) (v >> 24); }

/* tiny MIPS emitter: $t0 = 0x1f800000 (I/O base), $t1 = value */
static unsigned char *pc;
static void emit(uint32_t w) { le32(pc, w); pc += 4; }
static void store(uint32_t off, uint32_t val) {
    emit(0x3C090000 | (val >> 16));           /* lui $t1, hi */
    emit(0x35290000 | (val & 0xffff));        /* ori $t1, $t1, lo */
    emit(0xAD090000 | off);                   /* sw $t1, off($t0) */
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_psx <cell> <dir>\n"); return 2; }
    const char *dir = argv[2];
    char exe_path[1024], junk_path[1024], state_path[1024];
    snprintf(exe_path, sizeof exe_path, "%s/test.exe", dir);
    snprintf(junk_path, sizeof junk_path, "%s/junk.exe", dir);
    snprintf(state_path, sizeof state_path, "%s/state.bin", dir);

    /* PS-X EXE: 0x800 header + one 2 KiB text sector loaded at 0x80010000 */
    static unsigned char exe[0x800 + 0x800];
    memcpy(exe, "PS-X EXE", 8);
    le32(exe + 0x10, 0x80010000); /* initial pc */
    le32(exe + 0x18, 0x80010000); /* text address */
    le32(exe + 0x1C, 0x800);      /* text size */
    le32(exe + 0x30, 0x801FFF00); /* initial sp */
    pc = exe + 0x800;
    emit(0x3C081F80);            /* lui $t0, 0x1f80 */
    store(0x1814, 0x00000000);   /* GP1: reset */
    store(0x1814, 0x03000000);   /* display on */
    store(0x1814, 0x05000000);   /* display start 0,0 */
    store(0x1814, 0x06C60260);   /* horizontal range, 320 wide */
    store(0x1814, 0x07042018);   /* vertical range, 240 lines */
    store(0x1814, 0x08000001);   /* 320x240, NTSC, 15 bit */
    store(0x1810, 0x02FF00FF);   /* GP0: fill rectangle, colour 00BBGGRR = magenta */
    store(0x1810, 0x00000000);   /* at 0,0 */
    store(0x1810, (240u << 16) | 320u);
    emit(0x08000000 | (((0x80010000u + (uint32_t) (pc - (exe + 0x800))) >> 2) & 0x03ffffff)); /* j . */
    emit(0);                     /* nop */
    unsigned char junk[256];
    memset(junk, 0x55, sizeof junk);
    CHECK(write_file(exe_path, exe, sizeof exe) == 0);
    CHECK(write_file(junk_path, junk, sizeof junk) == 0);

    void *lib = dlopen(argv[1], RTLD_NOW);
    CHECK(lib);
    hive_cell_entry_fn entry = (hive_cell_entry_fn) dlsym(lib, HIVE_CELL_ENTRY_SYMBOL);
    CHECK(entry);
    CHECK(entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && strcmp(api->cell_id, "pcsx_rearmed") == 0);

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    char shared[1024], card[1024], chd_path[1024];
    snprintf(shared, sizeof shared, "%s/shared", dir);
    snprintf(card, sizeof card, "%s/card1.mcd", shared);
    snprintf(chd_path, sizeof chd_path, "%s/junk.chd", dir);
    CHECK(mkdir(shared, 0755) == 0 || errno == EEXIST);
    CHECK(write_file(chd_path, junk, sizeof junk) == 0);
    hive_init_params params = { sizeof params, "psx", dir, dir, dir, shared };
    CHECK(api->init(&host, &params) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_ERR_STATE);

    /* by descriptor only: the cell finds the path through /proc/self/fd */
    int fd = open(exe_path, O_RDONLY);
    CHECK(fd >= 0);
    hive_content c = { sizeof c, NULL, fd, "test.exe" };
    CHECK(api->load(&c) == HIVE_OK);
    close(fd);

    hive_av_info av = { sizeof av };
    CHECK(api->get_av_info(&av) == HIVE_OK);
    CHECK(av.video_mode == HIVE_VIDEO_SOFTWARE && av.pixel_format == HIVE_PIXEL_RGBX8888);
    CHECK(av.fps > 49.0 && av.fps < 60.5 && av.sample_rate == 44100.0);

    hive_pad_state pad = { sizeof pad, HIVE_BTN_A | HIVE_BTN_START, { 0 } };
    api->set_pad(0, &pad);
    for (int i = 0; i < 120; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(frames == 120 && bad_frames == 0);
    printf("psx: %ux%u, first pixel %08x\n", last_w, last_h, first_px);
    CHECK(first_px == 0xFFFF00FFu); /* the fill came out magenta */
    double expect = 120 * av.sample_rate / av.fps;
    CHECK(audio_frames > expect * 0.9 && audio_frames < expect * 1.1);

    CHECK(api->save_state(state_path) == HIVE_OK);
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->load_state(state_path) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->load_state(junk_path) == HIVE_ERR_CONTENT);
    CHECK(api->reset() == HIVE_OK);
    for (int i = 0; i < 5; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->flush_saves() == HIVE_OK);

    CHECK(access(card, F_OK) == 0); /* the card lives in the shared folder */
    api->unload();
    CHECK(api->run_frame() == HIVE_ERR_STATE);
    hive_content jc = { sizeof jc, chd_path, -1, "junk.chd" }; /* libchdr must reject it, not crash */
    CHECK(api->load(&jc) == HIVE_ERR_CONTENT);
    hive_content j = { sizeof j, junk_path, -1, "junk.exe" };
    CHECK(api->load(&j) == HIVE_ERR_CONTENT);
    /* playlists: one with nothing usable is rejected; comments, blanks and missing entries are skipped */
    char bad_m3u[1024], ok_m3u[1024];
    snprintf(bad_m3u, sizeof bad_m3u, "%s/bad.m3u", dir);
    snprintf(ok_m3u, sizeof ok_m3u, "%s/ok.m3u", dir);
    const char *bad = "# nothing here\r\n\r\nmissing.cue\r\n", *good = "\xEF\xBB\xBF# one disc\n\nmissing.cue\ntest.exe\n";
    CHECK(write_file(bad_m3u, bad, strlen(bad)) == 0);
    CHECK(write_file(ok_m3u, good, strlen(good)) == 0);
    hive_content bm = { sizeof bm, bad_m3u, -1, "bad.m3u" };
    CHECK(api->load(&bm) == HIVE_ERR_CONTENT);
    hive_content om = { sizeof om, ok_m3u, -1, "ok.m3u" };
    CHECK(api->load(&om) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    int idx = -1, cnt = -1;
    CHECK(api->struct_size >= offsetof(hive_cell_api, next_disc) + sizeof api->next_disc && api->next_disc);
    CHECK(api->next_disc(&idx, &cnt) == HIVE_ERR_UNSUPPORTED); /* a playlist of one disc */
    api->unload();
    hive_content p = { sizeof p, exe_path, -1, "test.exe" };
    CHECK(api->load(&p) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    api->shutdown();
    printf("ok: pcsx_rearmed cell smoke test (%u frames, %zu audio frames)\n", frames, audio_frames);
    return 0;
}
