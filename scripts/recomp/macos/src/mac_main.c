/* mac_main.c -- start the game: map its images, bind its imports, run it. */
#include "isaac_host.h"
#include "mac_core.h"

#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mac_build.h"       /* generated: the timestamps of the two lifted files */

void isaac_mac_app_init(void);

/* The game's own data stays in the user's installation. */
static void game_dir(char out[PATH_MAX]) {
    const char *e = getenv("ISAAC_GAME_DIR"), *home = getenv("HOME");
    if (e && *e) snprintf(out, PATH_MAX, "%s", e);
    else snprintf(out, PATH_MAX, "%s/Library/Application Support/Steam/steamapps/common/"
                                 "The Binding of Isaac Rebirth", home ? home : "");
    setenv("ISAAC_GAME_DIR", out, 1);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    char dir[PATH_MAX], exe[PATH_MAX], lua[PATH_MAX];
    setvbuf(stderr, NULL, _IOLBF, 0);
    game_dir(dir);
    const char *e = getenv("ISAAC_EXE");
    snprintf(exe, sizeof exe, "%s", e && *e ? e : "");
    if (!*exe) snprintf(exe, sizeof exe, "%s/isaac-ng.exe", dir);
    e = getenv("ISAAC_LUA_DLL");
    snprintf(lua, sizeof lua, "%s", e && *e ? e : "");
    if (!*lua) snprintf(lua, sizeof lua, "%s/Lua5.3.3r.dll", dir);

    isaac_fault_handler_install();
    if (!isaac_mem_init()) return 1;
    if (!isaac_image_map(exe, ISAAC_IMAGE_BASE, ISAAC_IMAGE_SIZE, ISAAC_EXE_TIMESTAMP) ||
        !isaac_image_map_at(lua, ISAAC_LUA_BASE, ISAAC_LUA_SIZE, ISAAC_LUA_TIMESTAMP)) {
        fprintf(stderr, "This build runs game version " ISAAC_GAME_VERSION " only. Update the game in Steam, "
                        "or rebuild for the installed version.\n");
        return 1;
    }
    isaac_images_ready();
    isaac_lua_bind();
    isaac_mac_app_init();
    if (!isaac_boot_init(NULL)) return 1;
    const int rc = isaac_boot_call_main(0, NULL);
    isaac_stub_report();
    return rc;
}
