/* nx_place.c -- Thread priority & 4-core Sphaira placement for Drakengard 3 NX.
 *
 * Horizon scheduling rules:
 *   - Priority 59 is the ONLY round-robin time-sliced priority (10 ms quanta).
 *   - Priorities 28..58 are strict preemptive FIFO (run until blocked).
 *   - With a 4-core Sphaira forwarder (CoreMask 0xF), keep heavy UE3/RSX threads
 *     on cores 0..2 (@7) so core 3 stays responsive for MultiStream audio & OS services.
 *
 * Override via DRK_PLACE="Name=prio[@mask],..." in settings.txt.
 */

#ifdef __SWITCH__

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_place.h"

/* Drakengard 3 / UE3 default placement rules (zero Demon's Souls symbols) */
#define DRK_DEFAULT_PLACES "GameThread=58@7,RenderThread=58@7,RSX=58@7,MultiStream=40@15,cellAudio=40@15,dkprep=59@15"

static __thread s32 t_prio_before = 0;
static __thread s32 t_core_before = -3;
static __thread u64 t_mask_before = 0;

static const char* rule_in(const char* list, const char* name)
{
    const size_t n = strlen(name);
    while (list && *list) {
        if (!strncmp(list, name, n) && list[n] == '=')
            return list + n + 1;
        list = strchr(list, ',');
        if (!list) break;
        list++;
    }
    return NULL;
}

static const char* rule_for(const char* name)
{
    const char* r = rule_in(getenv("DRK_PLACE"), name);
    return r ? r : rule_in(DRK_DEFAULT_PLACES, name);
}

void nx_place(const char* name)
{
    if (!name || !*name) return;

    const char* r = rule_for(name);
    if (!r) {
        if (t_prio_before) {
            svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)t_prio_before);
            t_prio_before = 0;
        }
        if (t_core_before != -3) {
            svcSetThreadCoreMask(CUR_THREAD_HANDLE, t_core_before, t_mask_before);
            t_core_before = -3;
        }
        return;
    }

    char* end = NULL;
    const u32 prio = (u32)strtoul(r, &end, 10);
    u32 mask = 0;
    if (end && *end == '@')
        mask = (u32)strtoul(end + 1, NULL, 0);

    s32 now = 59;
    svcGetThreadPriority(&now, CUR_THREAD_HANDLE);

    Result a = 0, b = 0;
    if (prio >= 28 && prio <= 59 && (s32)prio != now) {
        if (!t_prio_before) t_prio_before = now;
        a = svcSetThreadPriority(CUR_THREAD_HANDLE, prio);
    }
    if (mask && t_core_before == -3) {
        s32 core = -1;
        u64 m = 0;
        if (R_SUCCEEDED(svcGetThreadCoreMask(&core, &m, CUR_THREAD_HANDLE))) {
            t_core_before = core;
            t_mask_before = m;
        }
    }
    if (mask) {
        const s32 ideal = (mask & (mask - 1)) ? -1 : __builtin_ctz(mask);
        b = svcSetThreadCoreMask(CUR_THREAD_HANDLE, ideal, mask);
    }

    static u32 s_logged = 0;
    if (__atomic_fetch_add(&s_logged, 1, __ATOMIC_RELAXED) < 40) {
        nx_log("place: %s -> prio=%u mask=%#x%s\n",
               name, (prio >= 28 && prio <= 59) ? prio : (u32)now, mask,
               (R_FAILED(a) || R_FAILED(b)) ? " (refused)" : "");
    }
}

void nx_place_spu(int image)
{
    char name[16];
    snprintf(name, sizeof(name), "spu%d", image);
    nx_place(name);
}

#endif /* __SWITCH__ */
