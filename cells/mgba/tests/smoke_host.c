/*
 * smoke_host.c - minimal Hive host that drives a cell through hive-abi.
 * usage: smoke_host <cell library> <scratch dir> [cell id] [gba|gb|gbc|nes|snes]
 * Uses a ROM generated here (a header plus a loop that draws a pattern), so no game is needed.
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

static unsigned frames, bad_frames, last_changes, want_w = 240, want_h = 160;
static size_t audio_frames;
static int trace; /* set HIVE_TRACE=1 to print each step; helps locate a crash inside the cell */
#define STEP(name) do { if (trace) fprintf(stderr, "step: %s\n", name); } while (0)

static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t pitch) {
    (void) u;
    frames++;
    if (!d || w != want_w || h != want_h || pitch != want_w * 4) { bad_frames++; return; }
    const uint32_t *px = d;
    last_changes = 0; /* neighbouring pixels that differ: a drawn gradient has thousands */
    for (size_t i = 1; i < (size_t) w * h; i++) last_changes += px[i] != px[i - 1];
    if (trace && frames % 60 == 0) fprintf(stderr, "frame %u: px[0]=%08x px[1]=%08x px[mid]=%08x changes=%u\n", frames, px[0], px[1], px[(size_t) w * h / 2], last_changes);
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

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_host <cell> <dir>\n"); return 2; }
    const char *dir = argv[2];
    trace = getenv("HIVE_TRACE") != NULL;
    const char *sys = argc > 4 ? argv[4] : "gba";
    int is_gba = strcmp(sys, "gba") == 0;
    int is_nes = strcmp(sys, "nes") == 0;
    int is_snes = strcmp(sys, "snes") == 0;
    if (is_snes) { want_w = 512; want_h = 448; } else if (is_nes) { want_w = 256; want_h = 240; } else if (!is_gba) { want_w = 160; want_h = 144; }
    char rom_path[1024], junk_path[1024], state_path[1024], rom_name[32];
    snprintf(rom_name, sizeof rom_name, "test.%s", is_gba ? "gba" : is_nes ? "nes" : is_snes ? "sfc" : strcmp(sys, "gb") == 0 ? "gb" : "gbc");
    snprintf(rom_path, sizeof rom_path, "%s/%s", dir, rom_name);
    snprintf(junk_path, sizeof junk_path, "%s/junk.bin", dir);
    snprintf(state_path, sizeof state_path, "%s/state.bin", dir);

    static unsigned char rom[0x20000]; /* 128 KB: some cores refuse a GBA image under 72 KB */
    rom[0] = 0x2E; rom[3] = 0xEA;                       /* b 0xC0 */
    rom[0xB2] = 0x96;                                   /* GBA header fixed byte */
    /* Mode 3 fill: pixel i = colour i, so the frame is a visible gradient, then hang. ARM:
     *   mov r0,#0x04000000; mov r1,#0x400; orr r1,r1,#3; strh r1,[r0]   DISPCNT = mode 3 + BG2
     *   mov r2,#0x06000000; mov r3,#0x9600; mov r4,#0                   VRAM, 240*160 pixels
     *   loop: strh r4,[r2],#2; add r4,r4,#1; subs r3,r3,#1; bne loop; b . */
    static const uint32_t code[] = {
        0xE3A00301, 0xE3A01B01, 0xE3811003, 0xE1C010B0, 0xE3A02406, 0xE3A03C96, 0xE3A04000,
        0xE0C240B2, 0xE2844001, 0xE2533001, 0x1AFFFFFB, 0xEAFFFFFE,
    };
    for (size_t i = 0; i < sizeof code / sizeof *code; i++) {
        for (int b = 0; b < 4; b++) rom[0xC0 + i * 4 + b] = (unsigned char) (code[i] >> (8 * b));
    }
    size_t rom_size = sizeof rom;
    if (is_nes) {
        /* iNES, mapper 0, one 16 KB PRG bank, CHR RAM. Code at $8000: wait two vblanks, palette red/white,
         * tile 0 = alternating pixels (CHR RAM written through $2006/$2007), background on, hang. */
        static const unsigned char head[16] = { 'N', 'E', 'S', 0x1A, 1 };
        static const unsigned char pre[] = {
            0x78, 0xD8, 0xA2, 0xFF, 0x9A,                         /* sei; cld; ldx #$FF; txs */
            0x2C, 0x02, 0x20, 0x10, 0xFB, 0x2C, 0x02, 0x20, 0x10, 0xFB, /* two vblank waits */
            0xA9, 0x00, 0x8D, 0x00, 0x20, 0x8D, 0x01, 0x20,       /* PPUCTRL = PPUMASK = 0 */
            0xA9, 0x3F, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, /* PPUADDR = $3F00 */
            0xA9, 0x16, 0x8D, 0x07, 0x20, 0xA9, 0x30, 0x8D, 0x07, 0x20, /* colour 0 = red, 1 = white */
            0xA9, 0x00, 0x8D, 0x06, 0x20, 0x8D, 0x06, 0x20,       /* PPUADDR = $0000 */
            0xA2, 0x08, 0xA9, 0xAA, 0x8D, 0x07, 0x20, 0xCA, 0xD0, 0xF8, /* 8 bytes 0xAA: plane 0 */
            0xA2, 0x08, 0xA9, 0x00, 0x8D, 0x07, 0x20, 0xCA, 0xD0, 0xFA, /* 8 bytes 0: plane 1 */
            0xA9, 0x00, 0x8D, 0x05, 0x20, 0x8D, 0x05, 0x20,       /* scroll 0,0 */
            0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, /* PPUADDR = $2000 */
            0xA9, 0x00, 0xA2, 0x00, 0xA0, 0x04,                   /* A = 0, X = 0, Y = 4 */
            0x8D, 0x07, 0x20, 0xCA, 0xD0, 0xFA, 0x88, 0xD0, 0xF7, /* clear the 4 nametables' 1 KB: power-on VRAM is not zero */
            0xA9, 0x20, 0x8D, 0x06, 0x20, 0xA9, 0x00, 0x8D, 0x06, 0x20, /* PPUADDR = $2000 again */
            0xA9, 0x0E, 0x8D, 0x01, 0x20,                         /* PPUMASK: background on, left column shown */
        };
        memset(rom, 0, 16 + 0x4000);
        memcpy(rom, head, sizeof head);
        memcpy(rom + 16, pre, sizeof pre);
        unsigned end = 0x8000 + (unsigned) sizeof pre;
        rom[16 + sizeof pre] = 0x4C; rom[17 + sizeof pre] = (unsigned char) end; rom[18 + sizeof pre] = (unsigned char) (end >> 8); /* jmp . */
        for (int v = 0; v < 3; v++) { rom[16 + 0x3FFA + 2 * v] = 0x00; rom[16 + 0x3FFB + 2 * v] = 0x80; } /* NMI, RESET, IRQ -> $8000 */
        rom_size = 16 + 0x4000;
    } else if (is_snes) {
        /* LoROM, 32 KB, header at 0x7FC0. Code at $8000 (65816): BG1 mode 0 on, tile 0 = alternating pixels
         * (colour 1 = white), tilemap at VRAM word $400 (zero = tile 0), then every vblank colour 0 is rewritten
         * so the backdrop changes from frame to frame. */
        static const unsigned char code[] = {
            0x78, 0x18, 0xFB,                         /* sei; clc; xce (native mode, still 8 bit) */
            0xA9, 0x80, 0x8D, 0x00, 0x21,             /* INIDISP: forced blank while setting up */
            0x9C, 0x05, 0x21,                         /* BGMODE = 0 */
            0xA9, 0x04, 0x8D, 0x07, 0x21,             /* BG1SC: tilemap at word $400 */
            0x9C, 0x0B, 0x21,                         /* BG12NBA: tiles at word 0 */
            0xA9, 0x80, 0x8D, 0x15, 0x21,             /* VMAIN: step after the high byte */
            0x9C, 0x16, 0x21, 0x9C, 0x17, 0x21,       /* VRAM address 0 */
            0xA2, 0x08, 0xA9, 0xAA,                   /* ldx #8; lda #$AA */
            0x8D, 0x18, 0x21, 0x9C, 0x19, 0x21, 0xCA, 0xD0, 0xF7, /* 8 rows: plane 0 = $AA, plane 1 = 0 */
            0xA9, 0x01, 0x8D, 0x21, 0x21,             /* CGRAM address 1 */
            0xA9, 0xFF, 0x8D, 0x22, 0x21, 0xA9, 0x7F, 0x8D, 0x22, 0x21, /* colour 1 = white */
            0xA9, 0x01, 0x8D, 0x2C, 0x21,             /* TM: BG1 on */
            0xA9, 0x0F, 0x8D, 0x00, 0x21,             /* INIDISP: screen on, full brightness */
            0xAD, 0x12, 0x42, 0x29, 0x80, 0xD0, 0xF9, /* wait until vblank ends */
            0xAD, 0x12, 0x42, 0x29, 0x80, 0xF0, 0xF9, /* wait until vblank starts */
            0x9C, 0x21, 0x21,                         /* CGRAM address 0 */
            0xA5, 0x00, 0x8D, 0x22, 0x21, 0xA9, 0x1F, 0x8D, 0x22, 0x21, /* colour 0 = counter, $1F */
            0xE6, 0x00, 0x80, 0xE1,                   /* inc counter; bra to the first wait */
        };
        memset(rom, 0, 0x8000);
        rom_size = 0x8000;
        memcpy(rom, code, sizeof code);
        memcpy(rom + 0x7FC0, "HIVE SMOKE TEST        ", 21);
        rom[0x7FD5] = 0x20;                           /* LoROM */
        rom[0x7FD7] = 0x05;                           /* 32 KB */
        rom[0x7FD9] = 0x01;                           /* USA: NTSC */
        rom[0x7FFC] = 0x00; rom[0x7FFD] = 0x80;       /* emulation-mode RESET -> $8000 */
        rom[0x7FDC] = 0xFF; rom[0x7FDD] = 0xFF;       /* checksum complement + checksum: sums to 0x1FE either way */
        unsigned sum = 0;
        for (size_t i = 0; i < 0x8000; i++) sum += rom[i];
        sum &= 0xFFFF;
        rom[0x7FDE] = (unsigned char) sum; rom[0x7FDF] = (unsigned char) (sum >> 8);
        rom[0x7FDC] = (unsigned char) ~sum; rom[0x7FDD] = (unsigned char) (~sum >> 8);
    } else if (!is_gba) {
        /* Game Boy: logo at 0x104 (mGBA checks it), entry jumps to 0x150, header checksum at 0x14D.
         * Code: LCD off; BG palette 0 = white,black (CGB only, harmless on DMG); tile 0 = 0xAA,0x00 rows
         * (alternating pixels); LCD on; hang. */
        static const unsigned char logo[48] = {
            0xCE,0xED,0x66,0x66,0xCC,0x0D,0x00,0x0B,0x03,0x73,0x00,0x83,0x00,0x0C,0x00,0x0D,
            0x00,0x08,0x11,0x1F,0x88,0x89,0x00,0x0E,0xDC,0xCC,0x6E,0xE6,0xDD,0xDD,0xD9,0x99,
            0xBB,0xBB,0x67,0x63,0x6E,0x0E,0xEC,0xCC,0xDD,0xDC,0x99,0x9F,0xBB,0xB9,0x33,0x3E };
        static const unsigned char code[] = {
            0xAF, 0xE0, 0x40,                         /* xor a; ldh (LCDC),a */
            0x3E, 0x80, 0xE0, 0x68,                   /* BCPS = auto-increment from 0 */
            0x3E, 0xFF, 0xE0, 0x69, 0x3E, 0x7F, 0xE0, 0x69, /* colour 0 = 0x7FFF */
            0xAF, 0xE0, 0x69, 0xE0, 0x69,             /* colour 1 = 0 */
            0x21, 0x00, 0x80, 0x06, 0x08,             /* ld hl,0x8000; ld b,8 */
            0x3E, 0xAA, 0x22, 0xAF, 0x22, 0x05, 0x20, 0xF8, /* loop: *hl++=0xAA; *hl++=0; dec b; jr nz */
            0x3E, 0x91, 0xE0, 0x40, 0x18, 0xFE,       /* LCD on; jr . */
        };
        memset(rom, 0, 0x8000);
        rom_size = 0x8000;
        rom[0x100] = 0x00; rom[0x101] = 0xC3; rom[0x102] = 0x50; rom[0x103] = 0x01; /* nop; jp 0x150 */
        memcpy(rom + 0x104, logo, sizeof logo);
        if (strcmp(sys, "gbc") == 0) rom[0x143] = 0x80;  /* CGB-compatible */
        memcpy(rom + 0x150, code, sizeof code);
        unsigned char x = 0;
        for (int i = 0x134; i <= 0x14C; i++) x = (unsigned char) (x - rom[i] - 1);
        rom[0x14D] = x;
    }
    unsigned char junk[256];
    memset(junk, 0x55, sizeof junk);
    CHECK(write_file(rom_path, rom, rom_size) == 0);
    CHECK(write_file(junk_path, junk, sizeof junk) == 0);

    hive_cell_entry_fn entry = load_entry(argv[1]);
    CHECK(entry);
    CHECK(entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && api->struct_size >= sizeof(hive_cell_api));
    CHECK(strcmp(api->cell_id, argc > 3 ? argv[3] : "mgba") == 0);

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    hive_init_params params = { sizeof params, sys, dir, dir, dir };
    STEP("init");
    CHECK(api->init(&host, &params) == HIVE_OK);

    hive_content junk_c = { sizeof junk_c, junk_path, -1, "junk.bin" };
    CHECK(api->load(&junk_c) == HIVE_ERR_CONTENT);
    CHECK(api->run_frame() == HIVE_ERR_STATE);

    int fd = open_ro(rom_path);
    CHECK(fd >= 0);
    hive_content c = { sizeof c, NULL, fd, rom_name };
    STEP("load rom by fd");
    CHECK(api->load(&c) == HIVE_OK);
    close_fd(fd);
    STEP("av_info");

    hive_av_info av = { sizeof av };
    CHECK(api->get_av_info(&av) == HIVE_OK);
    CHECK(av.video_mode == HIVE_VIDEO_SOFTWARE && av.pixel_format == HIVE_PIXEL_RGBX8888);
    if (av.base_width != want_w || av.base_height != want_h) fprintf(stderr, "av_info is %ux%u, expected %ux%u\n", av.base_width, av.base_height, want_w, want_h);
    CHECK(av.base_width == want_w && av.base_height == want_h);
    CHECK(av.fps > 59.0 && av.fps < 60.5 && av.sample_rate == 48000.0);

    hive_pad_state pad = { sizeof pad, HIVE_BTN_A | HIVE_BTN_START, { 0 } };
    api->set_pad(0, &pad);
    STEP("run 120 frames");
    for (int i = 0; i < 120; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(frames == 120 && bad_frames == 0);
    printf("%s: %ux%u, %u pixel changes in the last frame\n", sys, want_w, want_h, last_changes);
    CHECK(last_changes > 10000); /* the ROM really drew into the frame buffer */
    double expect = 120 * av.sample_rate / av.fps;
    CHECK(audio_frames > expect * 0.9 && audio_frames < expect * 1.1);

    STEP("save/load state");
    CHECK(api->save_state(state_path) == HIVE_OK);
    for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->load_state(state_path) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    CHECK(api->reset() == HIVE_OK);
    CHECK(api->flush_saves() == HIVE_OK);

    api->unload();
    CHECK(api->run_frame() == HIVE_ERR_STATE);
    hive_content p = { sizeof p, rom_path, -1, rom_name };
    CHECK(api->load(&p) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_OK);
    api->shutdown();
    printf("ok: %s cell smoke test (%u frames, %zu audio frames)\n", sys, frames, audio_frames);
    return 0;
}
