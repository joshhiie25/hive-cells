// FBNeo keeps its search paths in C++ globals sized by its own headers; this sets them from plain C strings.
#include "burner.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

// shortcut: BIOS sets (neogeo.zip) are looked up in the game folder, in Hive's system folder and in the usual sibling folders of the
// game folder (<parent>/mame, fbneo, arcade, neogeo): people keep neogeo.zip next to their other sets. Upgrade: a BIOS import in Hive.
extern "C" void hive_fb_paths(const char *game_dir, const char *system_dir, const char *save_dir) {
    int n = 0;
    char parent[MAX_PATH];
    const char *slash = strrchr(game_dir, '/');
    snprintf(parent, sizeof parent, "%.*s", slash ? (int) (slash - game_dir) : 0, game_dir);
    // BzipOpen builds "<path><set>.zip" with no separator: every path ends with a slash.
    snprintf(szAppRomPaths[n++], MAX_PATH, "%s/", game_dir);
    snprintf(szAppRomPaths[n++], MAX_PATH, "%s/", system_dir);
    static const char *const SIBLINGS[] = { "mame", "fbneo", "arcade", "neogeo" };
    for (const char *sib : SIBLINGS) {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s/%s", parent, sib);
        if (n < DIRS_MAX && parent[0] && strcmp(p, game_dir) && !access(p, R_OK)) snprintf(szAppRomPaths[n++], MAX_PATH, "%s/", p);
    }
    for (; n < DIRS_MAX; n++) szAppRomPaths[n][0] = 0;
    snprintf(szAppEEPROMPath, MAX_PATH, "%s/", save_dir);     // EEPROM and battery RAM of the game
    snprintf(szAppHiscorePath, MAX_PATH, "%s/hiscores/", system_dir);
    snprintf(szAppSamplesPath, MAX_PATH, "%s/samples/", system_dir);
}