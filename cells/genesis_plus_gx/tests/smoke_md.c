/*
 * smoke_md.c - drives the Genesis Plus GX cell through hive-abi with a synthetic ROM (no game needed).
 * usage: smoke_md <cell library> <scratch dir> [genesis|mastersystem|gamegear]
 * The ROM's CPU code (68000 or Z80) turns the VDP display on, makes the backdrop colour a non-black palette
 * entry, and hangs. Checks load/reject, 120 frames of video and audio, a state round trip, reset and reload.
 */
#include "hive_abi.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static unsigned frames, bad_frames, first_px, last_w, last_h;
static int sys; /* 0 genesis, 1 mastersystem, 2 gamegear */
static int size_ok(uint32_t w, uint32_t h) {
    if (sys == 0) return (w == 256 || w == 320) && (h == 224 || h == 240);
    if (sys == 1) return w == 256 && h == 192;
    return w == 160 && h == 144;
}
static size_t audio_frames;

static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t pitch) {
    (void) u;
    frames++;
    if (frames > 2 && (!d || !size_ok(w, h) || pitch != w * 4)) { bad_frames++; return; } /* the first frames come before the 68000 programs the VDP */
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

static void be32(unsigned char *p, uint32_t v) { p[0] = (unsigned char) (v >> 24); p[1] = (unsigned char) (v >> 16); p[2] = (unsigned char) (v >> 8); p[3] = (unsigned char) v; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_md <cell> <dir> [genesis|mastersystem|gamegear]\n"); return 2; }
    const char *system = argc > 3 ? argv[3] : "genesis";
    sys = !strcmp(system, "mastersystem") ? 1 : !strcmp(system, "gamegear") ? 2 : 0;
    const char *ext = sys == 1 ? "sms" : sys == 2 ? "gg" : "md";
    const char *dir = argv[2];
    char rom_path[1024], junk_path[1024], state_path[1024];
    snprintf(rom_path, sizeof rom_path, "%s/test.%s", dir, ext);
    snprintf(junk_path, sizeof junk_path, "%s/junk.bin", dir);
    snprintf(state_path, sizeof state_path, "%s/state.bin", dir);

    /* Vectors: SP = 0xFF0000, PC = 0x200 (every other vector points at the same hang loop). Header at 0x100. */
    static unsigned char rom[0x20000];
    size_t rom_len = sizeof rom;
    if (sys == 0) {
    be32(rom, 0x00FF0000);
    for (int i = 1; i < 64; i++) be32(rom + 4 * i, 0x200);
    memcpy(rom + 0x100, "SEGA MEGA DRIVE ", 16);
    memcpy(rom + 0x110, "(C)HIVE 2026.DEC", 16);
    memcpy(rom + 0x120, "HIVE SMOKE TEST", 15);
    memcpy(rom + 0x150, "HIVE SMOKE TEST", 15);
    memcpy(rom + 0x180, "GM 00000000-00", 14);
    be32(rom + 0x1A0, 0); be32(rom + 0x1A4, sizeof rom - 1); be32(rom + 0x1A8, 0x00FF0000); be32(rom + 0x1AC, 0x00FFFFFF);
    memcpy(rom + 0x1F0, "JUE", 3);
    /* 68000 at 0x200:
     *   move.w #$8144,$C00004     VDP reg 1 = display on, mode 5
     *   move.w #$8701,$C00004     VDP reg 7 = backdrop is palette 0 entry 1
     *   move.l #$C0020000,$C00004 CRAM write, address 2 (entry 1)
     *   move.w #$0E0E,$C00000     entry 1 = magenta
     *   bra.s *                                                                               */
    static const unsigned char code[] = {
        0x33, 0xFC, 0x81, 0x44, 0x00, 0xC0, 0x00, 0x04,
        0x33, 0xFC, 0x87, 0x01, 0x00, 0xC0, 0x00, 0x04,
        0x23, 0xFC, 0xC0, 0x02, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x04,
        0x33, 0xFC, 0x0E, 0x0E, 0x00, 0xC0, 0x00, 0x00,
        0x60, 0xFE,
    };
    memcpy(rom + 0x200, code, sizeof code);
    } else {
        /* Z80 at 0: di; VDP mode 4 (reg0 = 4), display on (reg1 = 0x40), border = sprite palette entry 0 (reg7 = 0),
         * then CRAM entry 0 = red (the background colour of the empty screen; Master System: one byte, Game Gear: two); jr $. */
        static const unsigned char z80_head[] = {
            0xF3,
            0x3E, 0x04, 0xD3, 0xBF, 0x3E, 0x80, 0xD3, 0xBF,
            0x3E, 0x40, 0xD3, 0xBF, 0x3E, 0x81, 0xD3, 0xBF,
            0x3E, 0x00, 0xD3, 0xBF, 0x3E, 0x87, 0xD3, 0xBF,
        };
        static const unsigned char z80_sms[] = { 0x3E, 0x00, 0xD3, 0xBF, 0x3E, 0xC0, 0xD3, 0xBF, 0x3E, 0x3F, 0xD3, 0xBE, 0x18, 0xFE };
        static const unsigned char z80_gg[] = { 0x3E, 0x00, 0xD3, 0xBF, 0x3E, 0xC0, 0xD3, 0xBF, 0x3E, 0x0F, 0xD3, 0xBE, 0x3E, 0x00, 0xD3, 0xBE, 0x18, 0xFE };
        memcpy(rom, z80_head, sizeof z80_head);
        if (sys == 1) memcpy(rom + sizeof z80_head, z80_sms, sizeof z80_sms);
        else memcpy(rom + sizeof z80_head, z80_gg, sizeof z80_gg);
        rom_len = sys == 1 ? 0x10000 : 0x8000; /* a 32 KiB Master System image did not boot in the core here; 64 KiB takes the Sega mapper */
    }
    unsigned char junk[256];
    memset(junk, 0x55, sizeof junk);
    CHECK(write_file(rom_path, rom, rom_len) == 0);
    CHECK(write_file(junk_path, junk, sizeof junk) == 0);

    void *lib = dlopen(argv[1], RTLD_NOW);
    CHECK(lib);
    hive_cell_entry_fn entry = (hive_cell_entry_fn) dlsym(lib, HIVE_CELL_ENTRY_SYMBOL);
    CHECK(entry);
    CHECK(entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && strcmp(api->cell_id, "genesis_plus_gx") == 0);

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    hive_init_params params = { sizeof params, system, dir, dir, dir };
    CHECK(api->init(&host, &params) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_ERR_STATE);

    int fd = open(rom_path, O_RDONLY);
    CHECK(fd >= 0);
    char rom_name[64], junk_name[64];
    snprintf(rom_name, sizeof rom_name, "test.%s", ext);
    snprintf(junk_name, sizeof junk_name, "junk.%s", ext);
    hive_content c = { sizeof c, NULL, fd, rom_name };
    CHECK(api->load(&c) == HIVE_OK);
    close(fd);

    hive_av_info av = { sizeof av };
    CHECK(api->get_av_info(&av) == HIVE_OK);
    CHECK(av.video_mode == HIVE_VIDEO_SOFTWARE && av.pixel_format == HIVE_PIXEL_RGBX8888);
    CHECK(av.fps > 49.0 && av.fps < 60.5 && av.sample_rate == 48000.0);

    hive_pad_state pad = { sizeof pad, HIVE_BTN_A | HIVE_BTN_START, { 0 } };
    api->set_pad(0, &pad);
    for (int i = 0; i < 120; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(frames == 120 && bad_frames == 0);
    printf("%s: %ux%u, first pixel %08x\n", system, last_w, last_h, first_px);
    CHECK(first_px != 0xFF000000u && first_px != 0); /* the backdrop is not black */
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

    api->unload();
    CHECK(api->run_frame() == HIVE_ERR_STATE);
    hive_content j = { sizeof j, junk_path, -1, junk_name };
    CHECK(api->load(&j) == HIVE_ERR_CONTENT);
    hive_content p = { sizeof p, rom_path, -1, rom_name };
    CHECK(api->load(&p) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    api->shutdown();
    printf("ok: genesis_plus_gx cell smoke test (%u frames, %zu audio frames)\n", frames, audio_frames);
    return 0;
}
