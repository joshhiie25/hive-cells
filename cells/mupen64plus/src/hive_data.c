/*
 * hive_data.c - data files the core and GLideN64 read from the "system" folder (mupen64plus.ini: the
 * cartridge database with save types and CIC; GLideN64.custom.ini: per-game video settings). They are
 * linked into the library and written out at init, so a cell is still one file.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hive_plugins.h"

#define INCBIN(sym, path) \
    __asm__(".section .rodata\n.balign 16\n.global " #sym "\n" #sym ":\n.incbin \"" path "\"\n" \
            ".global " #sym "_end\n" #sym "_end:\n.byte 0\n.text\n"); \
    extern const unsigned char sym[], sym##_end[]

INCBIN(hive_ini_core, HIVE_DATA_DIR "/mupen64plus.ini");
#ifdef HIVE_GLIDEN64
INCBIN(hive_ini_gl, HIVE_DATA_DIR "/GLideN64.custom.ini");
#endif

/* Writes dir/name unless it is already there with the same bytes. */
static int put(const char *dir, const char *name, const unsigned char *a, const unsigned char *b) {
    size_t n = (size_t) (b - a), len = strlen(dir) + strlen(name) + 2;
    char *path = malloc(len);
    if (!path) return 0;
    snprintf(path, len, "%s/%s", dir, name);
    int same = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        unsigned char *old = malloc(n + 1);
        same = old && fread(old, 1, n + 1, f) == n && memcmp(old, a, n) == 0;
        free(old);
        fclose(f);
    }
    int ok = same;
    if (!same && (f = fopen(path, "wb")) != NULL) {
        ok = fwrite(a, 1, n, f) == n;
        ok = fclose(f) == 0 && ok;
    }
    free(path);
    return ok;
}

int hive_data_install(const char *system_dir) {
    int ok = put(system_dir, "mupen64plus.ini", hive_ini_core, hive_ini_core_end);
#ifdef HIVE_GLIDEN64
    ok = put(system_dir, "GLideN64.custom.ini", hive_ini_gl, hive_ini_gl_end) && ok;
#endif
    return ok;
}
