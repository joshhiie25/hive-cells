/*
 * smoke_fbneo.c - drives the FBNeo cell through hive-abi.
 * usage: smoke_fbneo <cell library> <scratch dir> [romset.zip]
 * Without a ROM set it checks what needs none (entry point, rejecting junk). A ROM set is the user's game, so it is an argument,
 * never part of the repo; its BIOS set (neogeo.zip) must be in the same folder or one the cell searches. With one it also
 * checks av_info, 300 frames of moving video and audio, a state round trip, reset and a reload.
 */
#include "hive_abi.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond) \
    do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static unsigned frames, bad_frames, distinct;
static uint32_t last_w, last_h, prev_hash;
static size_t audio_frames;

static void on_log(void *u, hive_log_level l, const char *m) { (void) u; (void) l; fprintf(stderr, "[cell] %s\n", m); }
static void on_video(void *u, const void *d, uint32_t w, uint32_t h, size_t pitch) {
    const uint32_t *px = d;
    uint32_t hash = 2166136261u;
    (void) u;
    frames++;
    if (!d || w < 160 || w > 704 || h < 160 || h > 704 || pitch != (size_t) w * 4) { bad_frames++; return; }
    last_w = w;
    last_h = h;
    for (uint32_t i = 0; i < w * h; i += 7) hash = (hash ^ px[i]) * 16777619u; /* a sample of the frame is enough to tell two apart */
    if (hash != prev_hash) distinct++;
    prev_hash = hash;
}
static void on_audio(void *u, const int16_t *s, size_t n) { (void) u; (void) s; audio_frames += n; }

static int write_file(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, n, f);
    fclose(f);
    return w == n ? 0 : -1;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: smoke_fbneo <cell> <dir> [romset.zip]\n"); return 2; }
    const char *dir = argv[2], *set = argc > 3 ? argv[3] : NULL;
    char junk_zip[1024], not_zip[1024], state[1024], save[1024];
    snprintf(junk_zip, sizeof junk_zip, "%s/nosuchgame.zip", dir); /* a zip by name only: no driver has this name */
    snprintf(not_zip, sizeof not_zip, "%s/game.bin", dir);
    snprintf(state, sizeof state, "%s/state.bin", dir);
    snprintf(save, sizeof save, "%s/save", dir);
    CHECK(write_file(junk_zip, "PK\5\6\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 22) == 0);
    CHECK(write_file(not_zip, "not a zip", 9) == 0);
    mkdir(save, 0755);

    void *lib = dlopen(argv[1], RTLD_NOW);
    CHECK(lib);
    hive_cell_entry_fn entry = (hive_cell_entry_fn) dlsym(lib, HIVE_CELL_ENTRY_SYMBOL);
    CHECK(entry);
    CHECK(entry(HIVE_ABI_VERSION + 1) == NULL);
    const hive_cell_api *api = entry(HIVE_ABI_VERSION);
    CHECK(api && api->abi_version == HIVE_ABI_VERSION && strcmp(api->cell_id, "fbneo") == 0);

    hive_host host = { sizeof host, HIVE_ABI_VERSION, NULL, on_log, on_video, on_audio };
    hive_init_params params = { sizeof params, "arcade", dir, save, dir, dir };
    CHECK(api->init(&host, &params) == HIVE_OK);
    CHECK(api->run_frame() == HIVE_ERR_STATE);
    hive_content nz = { sizeof nz, not_zip, -1, "game.bin" };
    CHECK(api->load(&nz) == HIVE_ERR_CONTENT);
    hive_content jz = { sizeof jz, junk_zip, -1, "nosuchgame.zip" };
    CHECK(api->load(&jz) == HIVE_ERR_CONTENT);
    CHECK(api->run_frame() == HIVE_ERR_STATE);

    if (!set) {
        api->shutdown();
        printf("ok: fbneo cell smoke test, no ROM set given (junk rejected; pass a .zip to also run a game)\n");
        return 0;
    }
    for (int round = 0; round < 2; round++) { /* the second round is a reload after unload */
        hive_content c = { sizeof c, set, -1, "set.zip" };
        CHECK(api->load(&c) == HIVE_OK);
        hive_av_info av = { sizeof av };
        CHECK(api->get_av_info(&av) == HIVE_OK);
        CHECK(av.video_mode == HIVE_VIDEO_SOFTWARE && av.pixel_format == HIVE_PIXEL_RGBX8888);
        CHECK(av.fps > 49.0 && av.fps < 62.0 && av.sample_rate >= 22050);
        frames = bad_frames = distinct = 0;
        audio_frames = 0;
        for (int i = 0; i < 300; i++) CHECK(api->run_frame() == HIVE_OK);
        CHECK(frames == 300 && bad_frames == 0);
        printf("fbneo: %ux%u, %.2f fps, %u distinct frames of 300\n", last_w, last_h, av.fps, distinct);
        CHECK(distinct > 5); /* a boot screen that moves: not a frozen or black picture */
        double expect = 300 * av.sample_rate / av.fps;
        CHECK(audio_frames > expect * 0.9 && audio_frames < expect * 1.1);
        if (round == 0) {
            CHECK(api->save_state(state) == HIVE_OK);
            for (int i = 0; i < 10; i++) CHECK(api->run_frame() == HIVE_OK);
            CHECK(api->load_state(state) == HIVE_OK);
            CHECK(api->run_frame() == HIVE_OK);
            CHECK(api->load_state(not_zip) != HIVE_OK);
            CHECK(api->reset() == HIVE_OK);
            for (int i = 0; i < 5; i++) CHECK(api->run_frame() == HIVE_OK);
        }
        CHECK(api->flush_saves() == HIVE_OK);
        api->unload();
        CHECK(api->run_frame() == HIVE_ERR_STATE);
    }
    api->shutdown();
    printf("ok: fbneo cell smoke test with %s\n", set);
    return 0;
}