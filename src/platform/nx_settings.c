/* nx_settings.c -- Reads KEY=VALUE lines from sdmc:/switch/drakengard-nx/settings.txt. */

#ifdef __SWITCH__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nx_log.h"
#include "nx_paths.h"
#include "nx_settings.h"

static const char kDefaultSettings[] =
    "# drakengard-nx settings.txt\n"
    "# Official handheld GPU/RAM profile: 460 (1600 MHz RAM, 0x92220007), 384, 307, or 0\n"
    "DRK_GPU_MHZ=460\n"
    "# 2 MiB huge-page alignment for 4 GiB guest memory (1=on, 0=4 KiB)\n"
    "DRK_BIGPAGES=1\n"
    "# Horizon kernel address arbitration for LV2 event queues (1=on, 0=condvar)\n"
    "EVQ_ADDR_WAIT=1\n"
    "# Horizon usleep short-circuit to avoid spin/yield stalls (1=on)\n"
    "USLEEP_NX=1\n"
    "# Per-thread rpmalloc allocator (1=on, 0=newlib malloc)\n"
    "DRK_THREAD_ALLOC=1\n";

int nx_settings_load(void)
{
    struct stat st;
    if (stat(NX_SETTINGS_FILE, &st) != 0) {
        FILE* wf = fopen(NX_SETTINGS_FILE, "w");
        if (wf) {
            fwrite(kDefaultSettings, 1, sizeof(kDefaultSettings) - 1, wf);
            fclose(wf);
        }
    }

    FILE* f = fopen(NX_SETTINGS_FILE, "r");
    if (!f) {
        nx_log("settings: %s not readable (using defaults)\n", NX_SETTINGS_FILE);
        return 0;
    }

    char line[512];
    int count = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = '\0';
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#') continue;
        char* eq = strchr(p, '=');
        if (!eq || eq == p) continue;
        *eq = '\0';
        setenv(p, eq + 1, 1);
        count++;
    }
    fclose(f);
    nx_log("settings: loaded %d entries from %s\n", count, NX_SETTINGS_FILE);
    return count;
}

#endif /* __SWITCH__ */
