/* nx_system.c -- Switch firmware, launch mode, 4-core forwarder detection,
 * official 1600 MHz handheld RAM mode (0x92220007), and OOM headroom checks.
 */

#ifdef __SWITCH__

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_system.h"

static uint64_t query_info(InfoType type)
{
    uint64_t value = 0;
    if (R_FAILED(svcGetInfo(&value, type, CUR_PROCESS_HANDLE, 0)))
        return 0;
    return value;
}

void nx_system_read(NxSystem* out)
{
    memset(out, 0, sizeof(*out));
    const AppletType type = appletGetAppletType();

    out->firmware        = hosversionGet();
    out->atmosphere      = hosversionIsAtmosphere();
    out->application     = (type == AppletType_Application || type == AppletType_SystemApplication);
    out->core_mask       = query_info(InfoType_CoreMask);
    out->priority_mask   = query_info(InfoType_PriorityMask);
    out->four_core_forwarder = (__builtin_popcountll(out->core_mask) >= 4);
    out->memory_total    = query_info(InfoType_TotalMemorySize);
    out->memory_used     = query_info(InfoType_UsedMemorySize);
    out->alias_region    = query_info(InfoType_AliasRegionSize);
    out->system_resource = query_info(InfoType_SystemResourceSizeTotal);
    out->map_physical_memory = envIsSyscallHinted(0x2C) && (out->system_resource != 0);
    out->map_code_memory     = (envGetOwnProcessHandle() != INVALID_HANDLE &&
                                envIsSyscallHinted(0x77) && envIsSyscallHinted(0x78) &&
                                envIsSyscallHinted(0x73)) ||
                               (envGetOwnProcessHandle() == INVALID_HANDLE && envIsNso());
}

void nx_system_log(const NxSystem* s)
{
    const int ncores = __builtin_popcountll(s->core_mask);
    nx_log("system: firmware %u.%u.%u%s, %s\n",
           HOSVER_MAJOR(s->firmware), HOSVER_MINOR(s->firmware), HOSVER_MICRO(s->firmware),
           s->atmosphere ? " (Atmosphere)" : "",
           s->application ? "application (full ~3.2 GiB RAM)" : "applet (UNSUPPORTED ~440 MiB RAM)");
    nx_log("memory: %lu MiB total, %lu MiB used, %lu MiB free\n",
           (unsigned long)(s->memory_total >> 20),
           (unsigned long)(s->memory_used >> 20),
           (unsigned long)((s->memory_total > s->memory_used ? s->memory_total - s->memory_used : 0) >> 20));
    nx_log("threads: %d cores available (mask %#llx%s), priority mask %#llx\n",
           ncores, (unsigned long long)s->core_mask,
           s->four_core_forwarder ? ", 4-core Sphaira forwarder active" : ", 3-core standard",
           (unsigned long long)s->priority_mask);
    nx_log("guest memory: alias %lu GiB, sysres %lu MiB, svcMapProcessCodeMemory=%s, svcMapPhysicalMemory=%s\n",
           (unsigned long)(s->alias_region >> 30),
           (unsigned long)(s->system_resource >> 20),
           s->map_code_memory ? "yes" : "no",
           s->map_physical_memory ? "yes" : "no");
}

/* Official handheld Boost-RAM configuration 0x92220007:
 * CPU 1020 MHz, GPU 460.8 MHz, RAM 1600 MHz (instead of 1331.2 MHz).
 * DRK_GPU_MHZ in settings.txt: 460 (default), 384, 307, or 0 to leave unchanged; 537, 614, 691 or 768 for more than
 * the official handheld speed, as far as gpu_cap allows. */

/* The most the GPU gets in handheld mode: what sys-clk allows to spare the battery. 768 MHz, the docked speed, with a
 * charger that gives full power; on the battery 614 MHz on the later models (v2, Lite, OLED), 460 on the first. */
static int s_gpu_want, s_gpu_later_model = -1;
static uint64_t s_gpu_next;
static int gpu_cap(void)
{
    PsmChargerType charger = PsmChargerType_Unconnected;
    if (R_SUCCEEDED(psmInitialize())) {
        psmGetChargerType(&charger);
        psmExit();
    }
    if (charger == PsmChargerType_EnoughPower) return 768;
    return s_gpu_later_model > 0 ? 614 : 460;
}

void nx_system_clocks_poll(void)
{
    if (s_gpu_want <= 460) return;
    const uint64_t now = armGetSystemTick();
    if (now < s_gpu_next) return;
    s_gpu_next = now + armNsToTicks(3000000000ull);   /* (the charger, the dock and the system's own changes) */
    if (appletGetOperationMode() != AppletOperationMode_Handheld) return;
    const int cap = gpu_cap(), mhz = s_gpu_want < cap ? s_gpu_want : cap;
    static const u32 rate[] = { 460800000u, 537600000u, 614400000u, 691200000u, 768000000u };
    u32 hz = rate[0], was = 0;
    for (unsigned i = 0; i < sizeof rate / sizeof rate[0]; i++)
        if (rate[i] / 1000000u <= (u32)mhz) hz = rate[i];
    if (R_FAILED(clkrstInitialize())) return;
    ClkrstSession sess;
    if (R_SUCCEEDED(clkrstOpenSession(&sess, PcvModuleId_GPU, 3))) {
        clkrstGetClockRate(&sess, &was);
        if (was != hz) {
            const Result rc = clkrstSetClockRate(&sess, hz);
            u32 is = 0;
            clkrstGetClockRate(&sess, &is);
            nx_log("clocks: GPU %u -> %u MHz (asked %d, allowed now %d, rc=%#x)\n",
                   was / 1000000u, is / 1000000u, s_gpu_want, cap, rc);
        }
        clkrstCloseSession(&sess);
    }
    clkrstExit();
}

/* The official speed again, when the title ends. */
void nx_system_clocks_end(void)
{
    if (s_gpu_want <= 460) return;
    s_gpu_want = 460;
    ClkrstSession sess;
    if (appletGetOperationMode() != AppletOperationMode_Handheld || R_FAILED(clkrstInitialize())) return;
    if (R_SUCCEEDED(clkrstOpenSession(&sess, PcvModuleId_GPU, 3))) {
        clkrstSetClockRate(&sess, 460800000u);
        clkrstCloseSession(&sess);
    }
    clkrstExit();
}

void nx_system_clocks(void)
{
    static const struct { int mhz; u32 config; } known[] = {
        { 307, 0x00020003u },
        { 384, 0x00020004u },
        { 460, 0x92220007u },
    };
    const char* e = getenv("DRK_GPU_MHZ");
    int want = (e && *e) ? atoi(e) : 460;
    SetSysProductModel model = SetSysProductModel_Invalid;
    if (R_SUCCEEDED(setsysInitialize())) {
        setsysGetProductModel(&model);
        setsysExit();
    }
    s_gpu_later_model = model == SetSysProductModel_Iowa || model == SetSysProductModel_Hoag || model == SetSysProductModel_Aula;
    nx_log("system: model %d (%s)\n", (int)model, s_gpu_later_model ? "a later one: v2, Lite or OLED" : "the first");
    if (want > 460) {
        s_gpu_want = want;
        want = 460;   /* (the profile, for its RAM speed; the GPU's own follows in nx_system_clocks_poll) */
    }
    if (!want) {
        nx_log("clocks: DRK_GPU_MHZ=0 (leaving system clocks unchanged)\n");
        return;
    }
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (known[i].mhz != want) continue;
        Result rc = apmInitialize();
        if (R_FAILED(rc)) {
            nx_log("clocks: apmInitialize failed (%#x)\n", rc);
            return;
        }
        rc = apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, known[i].config);
        u32 now = 0;
        apmGetPerformanceConfiguration(ApmPerformanceMode_Normal, &now);
        apmExit();
        nx_log("clocks: handheld profile %#x (%d MHz GPU, %s RAM): rc=%#x, active=%#x\n",
               known[i].config, want,
               known[i].config == 0x92220007u ? "1600 MHz" : "1331 MHz",
               rc, now);
        break;
    }
    /* Optional CPU boost via clkrst (safe handheld default 1581 MHz; set
     * DRK_CPU_MHZ=0 for stock 1020 MHz, or 1224 / 1581 / 1785). */
    const char* ce = getenv("DRK_CPU_MHZ");
    int cpu_mhz = (ce && *ce) ? atoi(ce) : 1581;
    if (cpu_mhz > 1785) cpu_mhz = 1785;
    if (cpu_mhz >= 1020) {
        Result crc = clkrstInitialize();
        if (R_SUCCEEDED(crc)) {
            ClkrstSession sess;
            crc = clkrstOpenSession(&sess, PcvModuleId_CpuBus, 3);
            if (R_SUCCEEDED(crc)) {
                crc = clkrstSetClockRate(&sess, (u32)cpu_mhz * 1000000u);
                u32 actual = 0;
                clkrstGetClockRate(&sess, &actual);
                clkrstCloseSession(&sess);
                nx_log("clocks: clkrst CPU target=%d MHz -> actual=%u MHz (rc=%#x)\n",
                       cpu_mhz, actual / 1000000u, crc);
            } else {
                nx_log("clocks: clkrstOpenSession(CpuBus) failed (%#x)\n", crc);
            }
            clkrstExit();
        }
    }
}

bool nx_system_room(uint64_t size)
{
    static unsigned refused = 0;
    void* volatile p = memalign(0x1000, size + (16u << 20));
    if (p) {
        free(p);
        return true;
    }
    if (__atomic_fetch_add(&refused, 1, __ATOMIC_RELAXED) < 8) {
        nx_log("memory: insufficient heap headroom for %llu MiB block (+16 MiB reserve)\n",
               (unsigned long long)(size >> 20));
    }
    return false;
}

int nx_pad_b(int start)
{
    static PadState pad;
    if (start) {
        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&pad);
    }
    padUpdate(&pad);
    return !start && (padGetButtonsDown(&pad) & HidNpadButton_B) != 0;
}

static Mutex    s_poll_mu;
static CondVar  s_poll_cv;
static int      s_poll_waiting;
static uint32_t s_poll_wakes;

void nx_poll_wait(uint64_t us, uint32_t* seen)
{
    mutexLock(&s_poll_mu);
    __atomic_add_fetch(&s_poll_waiting, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_poll_wakes, __ATOMIC_SEQ_CST) == *seen)
        condvarWaitTimeout(&s_poll_cv, &s_poll_mu, us * 1000u);   /* (it holds the lock again, in time or not) */
    *seen = __atomic_load_n(&s_poll_wakes, __ATOMIC_SEQ_CST);
    __atomic_sub_fetch(&s_poll_waiting, 1, __ATOMIC_SEQ_CST);
    mutexUnlock(&s_poll_mu);
}

void nx_poll_wake(void)
{
    __atomic_add_fetch(&s_poll_wakes, 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&s_poll_waiting, __ATOMIC_SEQ_CST)) return;
    mutexLock(&s_poll_mu);
    condvarWakeAll(&s_poll_cv);
    mutexUnlock(&s_poll_mu);
}

#endif /* __SWITCH__ */
