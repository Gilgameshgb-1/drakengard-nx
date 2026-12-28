/* nx_paths.h -- Drakengard 3 NX SD card directory layout. */
#pragma once

#define NX_APP_DIR          "sdmc:/switch/drakengard-nx"
#define NX_GAME_DIR         NX_APP_DIR "/game"
#define NX_HDD0_DIR         NX_APP_DIR "/gamedata/dev_hdd0"
#define NX_HDD1_DIR         NX_APP_DIR "/gamedata/dev_hdd1"
#define NX_INSTALL_DIR      NX_APP_DIR "/install"
#define NX_LOG_DIR          NX_APP_DIR "/SD_LOG"
#define NX_SHADER_CACHE_DIR NX_APP_DIR "/shader_cache"
#define NX_SETTINGS_FILE    NX_APP_DIR "/settings.txt"

#define NX_LOG_FILE         "drakengard_log.txt"
#define NX_LOG_FILE_OLD     "drakengard_log_previous.txt"
#define NX_CRASH_FILE       "drakengard_crash.txt"
