/* nx_vfs.h -- Drakengard 3 Switch SD card VFS setup & M2 game-files check stub. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NxDod3GameFiles {
    bool has_param_sfo;
    bool has_eboot_elf;
    bool has_ps3toc;
} NxDod3GameFiles;

void nx_vfs_init(void);
void nx_dod3_probe_game_files(NxDod3GameFiles* out);

#ifdef __cplusplus
}
#endif
