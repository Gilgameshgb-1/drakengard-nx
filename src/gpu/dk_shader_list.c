/* dk_shader_list.c -- Drakengard 3 UE3 shader precompilation list (clean of Demon's Souls .shaderbnd).
 *
 * UE3 stores Drakengard 3's shaders in GlobalShaderCache-PS3.bin / LZF-patched
 * runtime rings and caches compiled DKSH blobs in sdmc:/switch/drakengard-nx/shader_cache/dk/shaders.pak.
 * When a pre-extracted UE3 recipe manifest is present under shader_cache/recipes/, this
 * iterates it during the first-boot warmup screen; otherwise shaders compile on demand and
 * persist into shaders.pak on first run.
 */
#include "dk_shader_list.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long long fnv1a_str(const char* s)
{
    unsigned long long h = 14695981039346656037ull;
    for (; s && *s; ++s) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ull;
    }
    return h;
}

unsigned long long dk_shader_list_hash(void)
{
    return fnv1a_str("drakengard3-ue3-dksh-v1");
}

int dk_shader_list_run(const char* usrdir, const char* eboot,
                       int (*poll)(unsigned done, unsigned total),
                       void (*take)(int fragment, unsigned long long id, const char* text, size_t n))
{
    (void)eboot;
    if (!usrdir || !take) return -1;

    char dir_path[512];
    snprintf(dir_path, sizeof(dir_path), "%s/shader_recipes", usrdir);
    DIR* d = opendir(dir_path);
    if (!d) {
        /* No offline UE3 recipe dump present: runtime shader cache (shaders.pak) warms on demand. */
        if (poll) poll(0, 0);
        return 0;
    }

    unsigned total = 0;
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
        const size_t len = strlen(ent->d_name);
        if (len > 5 && strcmp(ent->d_name + len - 5, ".hlsl") == 0 &&
            (strncmp(ent->d_name, "vp_", 3) == 0 || strncmp(ent->d_name, "fp_", 3) == 0)) {
            total++;
        }
    }
    rewinddir(d);

    unsigned done = 0;
    int emitted = 0;
    while ((ent = readdir(d)) != NULL) {
        const size_t len = strlen(ent->d_name);
        if (len <= 5 || strcmp(ent->d_name + len - 5, ".hlsl") != 0) continue;
        const int is_fp = (strncmp(ent->d_name, "fp_", 3) == 0);
        const int is_vp = (strncmp(ent->d_name, "vp_", 3) == 0);
        if (!is_fp && !is_vp) continue;

        if (poll && poll(done, total)) break;

        char fpath[768];
        snprintf(fpath, sizeof(fpath), "%s/%s", dir_path, ent->d_name);
        FILE* fp = fopen(fpath, "rb");
        if (fp) {
            fseek(fp, 0, SEEK_END);
            const long sz = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            if (sz > 0 && sz < (512 * 1024)) {
                char* buf = (char*)malloc((size_t)sz + 1);
                if (buf) {
                    const size_t rd = fread(buf, 1, (size_t)sz, fp);
                    buf[rd] = '\0';
                    const unsigned long long id = strtoull(ent->d_name + 3, NULL, 16);
                    take(is_fp, id, buf, rd);
                    free(buf);
                    emitted++;
                }
            }
            fclose(fp);
        }
        done++;
    }
    closedir(d);
    if (poll) poll(done, total);
    return emitted;
}
