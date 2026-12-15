/*
 * smoke_n64.c - drives the N64 cell through hive-abi with a ROM made here: a z64 header, the
 * boot code the core's HLE boot ROM copies to 0x80000400, and a `j .` loop. The loop never touches
 * the video or audio hardware, but the core still raises a vertical interrupt per frame, which is
 * what run_frame() counts. Checks the lifecycle and the frame handshake; no picture, no sound yet.
 * usage: smoke_n64 <cell library> <scratch dir>
 */
#include "hive_abi.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static size_t audio_frames;
static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t p) { (void) u; (void) d; (void) w; (void) h; (void) p; }
static void on_audio(void *u, const int16_t *s, size_t n) { (void) u; (void) s; audio_frames += n; }

static int write_file(const char *path, const unsigned char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    fclose(f);
    return w == n ? 0 : -1;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double) t.tv_sec + (double) t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_n64 <cell> <dir>\n"); return 2; }
    const char *dir = argv[2];
    alarm(60); /* a hung handshake must fail the test, not wait for ever */

    static unsigned char rom[0x100000]; /* 1 MB: the boot HLE copies that much to RDRAM */
    rom[0] = 0x80; rom[1] = 0x37; rom[2] = 0x12; rom[3] = 0x40;          /* z64 (big endian) magic */
    rom[4] = 0x00; rom[5] = 0x0F;                                         /* clock rate */
    rom[8] = 0x80; rom[9] = 0x00; rom[10] = 0x04; rom[11] = 0x00;         /* entry point 0x80000400 */
    memset(rom + 0x20, ' ', 20);
    memcpy(rom + 0x20, "HIVE SMOKE TEST", 15);
    rom[0x3B] = 'N'; rom[0x3C] = 'H'; rom[0x3D] = 'T'; rom[0x3E] = 'E';   /* cartridge, id, USA */
    /* The core runs the ROM's own IPL3 (bytes 0x40..0xFFF) from DMEM at 0xA4000040. A real one initialises the
     * hardware and jumps to the entry point; this stand-in programs the video interface (V_INTR = 2, V_SYNC = 525:
     * the core only arms the vertical interrupt when V_INTR < V_SYNC) and then idles. Big endian words:
     *   lui t0,0xA440; ori t2,zero,2; sw t2,0xC(t0); ori t1,zero,0x20D; sw t1,0x18(t0); loop: nop; j loop; nop
     * The loop has two instructions: the core counts cycles by how far the program counter moves. */
    static const unsigned char ipl3[] = {
        0x3C, 0x08, 0xA4, 0x40,  0x34, 0x0A, 0x00, 0x02,  0xAD, 0x0A, 0x00, 0x0C,  0x34, 0x09, 0x02, 0x0D,
        0xAD, 0x09, 0x00, 0x18,  0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0,
        0x09, 0x00, 0x00, 0x15,  0, 0, 0, 0 };
    /* shortcut: the loop is 7 instructions (5 nops, j, nop) so the vertical interrupt lands on a different one
     * each frame; with a short loop it always hit the delay slot, where the core skips the save-state job. */
    memcpy(rom + 0x40, ipl3, sizeof ipl3);
    char rom_path[1024], junk_path[1024];
    snprintf(rom_path, sizeof rom_path, "%s/test.z64", dir);
    snprintf(junk_path, sizeof junk_path, "%s/junk.bin", dir);
    unsigned char junk[256];
    memset(junk, 0x55, sizeof junk);
    CHECK(write_file(rom_path, rom, sizeof rom) == 0);
    CHECK(write_file(junk_path, junk, sizeof junk) == 0);

    void *lib = dlopen(argv[1], RTLD_NOW);
    CHECK(lib);
    hive_cell_entry_fn entry = (hive_cell_entry_fn) dlsym(lib, HIVE_CELL_ENTRY_SYMBOL);
    CHECK(entry && entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && strcmp(api->cell_id, "mupen64plus") == 0);

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    hive_init_params bad = { sizeof bad, "gba", dir, dir, dir };
    CHECK(api->init(&host, &bad) == HIVE_ERR_UNSUPPORTED);
    hive_init_params params = { sizeof params, "n64", dir, dir, dir };
    CHECK(api->init(&host, &params) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_ERR_STATE); /* nothing loaded */

    hive_content junk_c = { sizeof junk_c, junk_path, -1, "junk.bin" };
    CHECK(api->load(&junk_c) == HIVE_ERR_CONTENT);

    int fd = open(rom_path, O_RDONLY);
    CHECK(fd >= 0);
    hive_content c = { sizeof c, NULL, fd, "test.z64" };
    CHECK(api->load(&c) == HIVE_OK);
    close(fd);

    hive_av_info av = { sizeof av };
    CHECK(api->get_av_info(&av) == HIVE_OK);
    CHECK(av.video_mode == HIVE_VIDEO_SURFACE && av.sample_rate == 48000.0 && av.fps > 49.0);

    hive_pad_state pad = { sizeof pad, HIVE_BTN_A | HIVE_BTN_START, { 0 } };
    api->set_pad(0, &pad);
    double t0 = now();
    for (int i = 0; i < 120; i++) CHECK(api->run_frame() == HIVE_OK);
    printf("120 frames in %.2f s (the core is not rate limited here), %zu audio frames\n", now() - t0, audio_frames);

    char state_path[4200];
    snprintf(state_path, sizeof state_path, "%s.state", rom_path);
    hive_result sr = api->save_state(state_path);
    if (sr != HIVE_OK) fprintf(stderr, "save_state -> %d\n", (int) sr);
    CHECK(sr == HIVE_OK);
    struct stat st;
    CHECK(stat(state_path, &st) == 0 && st.st_size > 1000);
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->load_state(state_path) == HIVE_OK);
    CHECK(api->load_state("/nonexistent/none.state") != HIVE_OK);
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);

    CHECK(api->reset() == HIVE_OK);
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->flush_saves() == HIVE_OK);

    api->unload();
    CHECK(api->run_frame() == HIVE_ERR_STATE);
    hive_content p = { sizeof p, rom_path, -1, "test.z64" };
    CHECK(api->load(&p) == HIVE_OK); /* a second game in the same process */
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
    api->unload();
    api->shutdown();
    printf("ok: n64 cell smoke test\n");
    return 0;
}