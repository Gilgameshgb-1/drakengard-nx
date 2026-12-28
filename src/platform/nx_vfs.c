/* nx_vfs.c -- Maps PS3 drives (/dev_bdvd, /app_home, /dev_hdd0, /dev_hdd1) onto
 * sdmc:/switch/drakengard-nx/ and exposes a clean Drakengard 3 M2 file-presence probe.
 */

#ifdef __SWITCH__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nx_log.h"
#include "nx_paths.h"
#include "nx_vfs.h"

static bool file_exists(const char* path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

void nx_vfs_init(void)
{
    mkdir("sdmc:/switch", 0777);
    mkdir(NX_APP_DIR, 0777);
    mkdir(NX_GAME_DIR, 0777);
    mkdir(NX_INSTALL_DIR, 0777);
    mkdir(NX_SHADER_CACHE_DIR, 0777);

    chdir(NX_APP_DIR);

    static const char* const dirs[] = {
        "gamedata",
        "gamedata/dev_hdd0",
        "gamedata/dev_hdd0/game",
        "gamedata/dev_hdd0/game/BLES00000DATA",
        "gamedata/dev_hdd0/game/BLES00000DATA/USRDIR",
        "gamedata/dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3",
        "gamedata/dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/SQEX03GAME",
        "gamedata/dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/SQEX03GAME/COOKEDSOUND",
        "gamedata/dev_hdd0/game/BLES00000DATA/USRDIR/FIOS-UNREALENGINE3/SQEX03GAME/COOKEDPS3",
        "gamedata/dev_hdd0/home",
        "gamedata/dev_hdd0/home/00000001",
        "gamedata/dev_hdd0/home/00000001/savedata",
        "gamedata/dev_hdd1",
        "gamedata/trophies",
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        mkdir(dirs[i], 0777);
    }

    setenv("PS3_VFS_ROOT", NX_GAME_DIR, 1);
    /* No PS3_HDD0_ROOT: /dev_hdd0 must resolve through PS3_VFS_ROOT so the
     * title's game-data tree goes through the mods VFS hook. The hook serves
     * COOKEDSOUND/COOKEDPS3 from the disc tree and the rest of BLES00000DATA
     * from NX_HDD0_DIR (see dod3_vfs_data_root in game_boot.cpp). */
    unsetenv("PS3_HDD0_ROOT");
    setenv("PS3_GAMEDATA_ROOT", NX_APP_DIR "/gamedata", 1);
    setenv("PS3_HDD1_ROOT", NX_HDD1_DIR, 1);
    setenv("PS3_SHADER_CACHE", NX_SHADER_CACHE_DIR, 0);

    nx_log("vfs: root=%s gamedata=%s hdd0(layered)=%s hdd1=%s\n", NX_GAME_DIR,
           NX_APP_DIR "/gamedata", NX_HDD0_DIR, NX_HDD1_DIR);
}

/* Clean Drakengard 3 M2 placeholder check (replaces Demon's Souls disc list) */
void nx_dod3_probe_game_files(NxDod3GameFiles* out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->has_param_sfo = file_exists(NX_GAME_DIR "/PS3_GAME/PARAM.SFO") ||
                         file_exists(NX_GAME_DIR "/disc/PS3_GAME/PARAM.SFO");
    out->has_eboot_elf = file_exists(NX_GAME_DIR "/EBOOT.elf") ||
                         file_exists(NX_GAME_DIR "/elf/EBOOT_101.ELF") ||
                         file_exists(NX_GAME_DIR "/PS3_GAME/USRDIR/EBOOT.elf");
    out->has_ps3toc    = file_exists(NX_GAME_DIR "/PS3_GAME/USRDIR/SQEX03GAME/PS3TOC.TXT") ||
                         file_exists(NX_GAME_DIR "/disc/PS3_GAME/USRDIR/SQEX03GAME/PS3TOC.TXT");
    nx_log("vfs: dod3 assets check -> PARAM.SFO=%s EBOOT.elf=%s PS3TOC.TXT=%s\n",
           out->has_param_sfo ? "found" : "missing",
           out->has_eboot_elf ? "found" : "missing",
           out->has_ps3toc    ? "found" : "missing");
}

#endif /* __SWITCH__ */
