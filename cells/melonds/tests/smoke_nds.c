/*
 * smoke_nds.c - drives the melonDS cell through hive-abi with a synthetic DS ROM (no game needed).
 * usage: smoke_nds <cell library> <scratch dir>
 * The ROM's ARM9 code turns on the top screen in direct-VRAM mode and fills VRAM bank A with a gradient;
 * the ARM7 code hangs. Checks both layouts, the pointer, a state round trip, reset and reload.
 */
#include "hive_abi.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define open_ro(p) _open((p), _O_RDONLY | _O_BINARY)
#define close_fd _close
#else
#include <dlfcn.h>
#include <unistd.h>
#define open_ro(p) open((p), O_RDONLY)
#define close_fd close
#endif

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static unsigned frames, bad_frames, last_changes, want_w, want_h;
static size_t audio_frames;

static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t pitch) {
    (void) u;
    frames++;
    if (!d || w != want_w || h != want_h || pitch != want_w * 4) { bad_frames++; return; }
    const uint32_t *px = d;
    last_changes = 0;
    for (size_t i = 1; i < (size_t) w * h; i++) last_changes += px[i] != px[i - 1];
}
static void on_audio(void *u, const int16_t *s, size_t n) { (void) u; (void) s; audio_frames += n; }

static int write_file(const char *path, const unsigned char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    fclose(f);
    return w == n ? 0 : -1;
}

static hive_cell_entry_fn load_entry(const char *lib) {
#ifdef _WIN32
    HMODULE m = LoadLibraryA(lib);
    return m ? (hive_cell_entry_fn) GetProcAddress(m, HIVE_CELL_ENTRY_SYMBOL) : NULL;
#else
    void *m = dlopen(lib, RTLD_NOW);
    return m ? (hive_cell_entry_fn) dlsym(m, HIVE_CELL_ENTRY_SYMBOL) : NULL;
#endif
}

static void put32(unsigned char *p, uint32_t v) { for (int b = 0; b < 4; b++) p[b] = (unsigned char) (v >> (8 * b)); }

/* One pass: init with a layout, load the ROM, run, exercise the API. */
static int pass(const hive_cell_api *api, const char *dir, const char *rom_path, const char *junk_path, const char *state_path, int horizontal) {
    want_w = horizontal ? 512 : 256;
    want_h = horizontal ? 192 : 384;
    frames = bad_frames = 0;
    audio_frames = 0;

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    hive_init_params params = { sizeof params, "nds", dir, dir, dir };
    CHECK(api->init(&host, &params) == HIVE_OK);
    CHECK(api->set_option("screen_layout", horizontal ? "horizontal" : "vertical") == HIVE_OK);
    CHECK(api->set_option("no_such_option", "x") == HIVE_ERR_UNSUPPORTED);

    hive_content junk = { sizeof junk, junk_path, -1, "junk.nds" };
    CHECK(api->load(&junk) == HIVE_ERR_CONTENT);
    CHECK(api->run_frame() == HIVE_ERR_STATE);

    int fd = open_ro(rom_path);
    CHECK(fd >= 0);
    hive_content c = { sizeof c, NULL, fd, "test.nds" };
    CHECK(api->load(&c) == HIVE_OK);
    close_fd(fd);

    hive_av_info av = { sizeof av };
    CHECK(api->get_av_info(&av) == HIVE_OK);
    CHECK(av.video_mode == HIVE_VIDEO_SOFTWARE && av.pixel_format == HIVE_PIXEL_RGBX8888);
    CHECK(av.base_width == want_w && av.base_height == want_h);
    CHECK(av.fps > 59.0 && av.fps < 60.5 && av.sample_rate == 48000.0);

    CHECK(api->struct_size >= sizeof(hive_cell_api) && api->set_pointer);
    hive_pad_state pad = { sizeof pad, HIVE_BTN_A | HIVE_BTN_START, { 0 } };
    api->set_pad(0, &pad);
    for (int i = 0; i < 120; i++) {
        /* a finger on the bottom screen on some frames, on the top screen on others: neither may crash */
        CHECK(api->set_pointer(i % 3 != 0, horizontal ? 24000 : 16000, horizontal ? 16000 : 24000) == HIVE_OK);
        CHECK(api->run_frame() == HIVE_OK);
    }
    CHECK(frames == 120 && bad_frames == 0);
    printf("nds %s: %ux%u, %u pixel changes in the last frame\n", horizontal ? "horizontal" : "vertical", want_w, want_h, last_changes);
    CHECK(last_changes > 10000);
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
    hive_content p = { sizeof p, rom_path, -1, "test.nds" };
    CHECK(api->load(&p) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    api->shutdown();
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_nds <cell> <dir>\n"); return 2; }
    const char *dir = argv[2];
    char rom_path[1024], junk_path[1024], state_path[1024];
    snprintf(rom_path, sizeof rom_path, "%s/test.nds", dir);
    snprintf(junk_path, sizeof junk_path, "%s/junk.bin", dir);
    snprintf(state_path, sizeof state_path, "%s/state.bin", dir);

    /* Header at 0, ARM9 code at 0x200 (loaded at 0x02000000), ARM7 code at 0x400 (loaded at 0x02380000). */
    static unsigned char rom[0x20000];
    memcpy(rom, "HIVETEST", 8);
    memcpy(rom + 0x0C, "HVTA", 4);
    memcpy(rom + 0x10, "01", 2);
    put32(rom + 0x20, 0x200); put32(rom + 0x24, 0x02000000); put32(rom + 0x28, 0x02000000); put32(rom + 0x2C, 0x60); /* the code is 76 bytes */
    put32(rom + 0x30, 0x400); put32(rom + 0x34, 0x02380000); put32(rom + 0x38, 0x02380000); put32(rom + 0x3C, 0x10);
    put32(rom + 0x80, sizeof rom); put32(rom + 0x84, 0x200);
    /* ARM9: POWCNT1 = 0x8003 (both screens, engine A on top); DISPCNT_A = direct VRAM (mode 2); VRAMCNT_A = on, LCDC;
     * fill bank A (0x06800000) with 0xC000 halfwords counting up; hang. */
    static const uint32_t arm9[] = {
        0xE3A00301,                   /* mov r0,#0x04000000 */
        0xE3A01902, 0xE3811003,       /* mov r1,#0x8000 ; orr r1,r1,#3 */
        0xE2802C03, 0xE1C210B4,       /* add r2,r0,#0x300 ; strh r1,[r2,#4]   POWCNT1 */
        0xE3A01802, 0xE5801000,       /* mov r1,#0x20000 ; str r1,[r0]        DISPCNT_A */
        0xE3A01080, 0xE2802E24, 0xE5C21000, /* mov r1,#0x80 ; add r2,r0,#0x240 ; strb r1,[r2]  VRAMCNT_A */
        0xE3A02668, 0xE3A03CC0, 0xE3A04000, /* r2 = VRAM A ; r3 = 0xC000 ; r4 = 0 */
        0xE0C240B2, 0xE2844001, 0xE2533001, 0x1AFFFFFB, 0xEAFFFFFE, /* loop: strh r4,[r2],#2 ; r4++ ; subs ; bne ; b . */
    };
    for (size_t i = 0; i < sizeof arm9 / sizeof *arm9; i++) put32(rom + 0x200 + i * 4, arm9[i]);
    put32(rom + 0x400, 0xEAFFFFFE); /* ARM7: b . */
    unsigned char junk[256];
    memset(junk, 0x55, sizeof junk);
    CHECK(write_file(rom_path, rom, sizeof rom) == 0);
    CHECK(write_file(junk_path, junk, sizeof junk) == 0);

    hive_cell_entry_fn entry = load_entry(argv[1]);
    CHECK(entry);
    CHECK(entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && strcmp(api->cell_id, "melonds") == 0);

    if (pass(api, dir, rom_path, junk_path, state_path, 0)) return 1;
    if (pass(api, dir, rom_path, junk_path, state_path, 1)) return 1;
    printf("ok: melonds cell smoke test\n");
    return 0;
}
