/* nx_crash.c -- Lock-free integer-only crash report writer for SD_LOG/drakengard_crash.txt.
 *
 * Writes directly through libnx's sdmc FsFileSystem (bypassing stdio locks & malloc)
 * and walks AArch64 frame pointers validated via svcQueryMemory().
 */

#ifdef __SWITCH__

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include "nx_crash.h"
#include "nx_guest.h"
#include "nx_log.h"
#include "nx_paths.h"

#define CRASH_PATH (&(NX_LOG_DIR "/" NX_CRASH_FILE)[sizeof("sdmc:") - 1])
#define MAX_FRAMES 32

extern void _start(void);
extern char __end__[];

static char        s_buf[16 * 1024];
static size_t      s_len = 0;
static const char* s_version = "0.1.0";
static size_t    (*s_guest_ctx)(char* out, size_t size) = NULL;
static uint32_t    s_taken = 0;

void nx_crash_init(const char* version, size_t (*guest_context)(char* out, size_t size))
{
    if (version) s_version = version;
    s_guest_ctx = guest_context;
}

static void put(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void put(const char* fmt, ...)
{
    if (s_len >= sizeof(s_buf) - 1) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s_buf + s_len, sizeof(s_buf) - s_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const size_t avail = sizeof(s_buf) - s_len - 1;
        s_len += ((size_t)n < avail) ? (size_t)n : avail;
    }
}

bool nx_crash_readable(uint64_t address, size_t size)
{
    MemoryInfo mi;
    u32 page = 0;
    if (R_FAILED(svcQueryMemory(&mi, &page, address))) return false;
    return mi.type != MemType_Unmapped && (mi.perm & Perm_R) && (address + size <= mi.addr + mi.size);
}

static void put_where(uint64_t a)
{
    const uint64_t base = (uint64_t)(uintptr_t)&_start;
    const uint64_t end  = (uint64_t)(uintptr_t)__end__;
    const uint64_t win  = nx_guest_window();
    if (a >= base && a < end)
        put(" (nro+0x%llx)", (unsigned long long)(a - base));
    else if (win && a >= win && a - win < NX_GUEST_SIZE)
        put(" (guest 0x%08llx)", (unsigned long long)(a - win));
}

static void put_reg(const char* name, uint64_t val)
{
    put("  %-4s = 0x%016llx", name, (unsigned long long)val);
    put_where(val);
    put("\n");
}

static void put_backtrace(uint64_t pc, uint64_t lr, uint64_t fp)
{
    put("\nbacktrace (AArch64 frame pointers):\n");
    put("  #0  0x%016llx", (unsigned long long)pc);
    put_where(pc);
    put("\n");
    int idx = 1;
    if (lr) {
        put("  #1  0x%016llx", (unsigned long long)lr);
        put_where(lr);
        put(" (LR)\n");
        idx = 2;
    }
    for (; idx < MAX_FRAMES && fp; idx++) {
        if ((fp & 7u) || !nx_crash_readable(fp, 16)) {
            put("  (unreadable FP 0x%llx)\n", (unsigned long long)fp);
            return;
        }
        const uint64_t next = ((const uint64_t*)(uintptr_t)fp)[0];
        const uint64_t ret  = ((const uint64_t*)(uintptr_t)fp)[1];
        if (!ret) return;
        put("  #%-2d 0x%016llx", idx, (unsigned long long)ret);
        put_where(ret);
        put("\n");
        if (next <= fp) return;
        fp = next;
    }
}

static void put_tail(void)
{
    u64 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    put("\nthread: %llu\n", (unsigned long long)tid);
    if (s_guest_ctx) {
        char guest[1024];
        const size_t n = s_guest_ctx(guest, sizeof(guest));
        if (n) put("%s\n", guest);
    }
    put("NRO range: 0x%llx .. 0x%llx\n",
        (unsigned long long)(uintptr_t)&_start,
        (unsigned long long)(uintptr_t)__end__);
}

static void flush_report(void)
{
    svcOutputDebugString(s_buf, (u64)s_len);
    FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc");
    if (!fs) return;
    fsFsDeleteFile(fs, CRASH_PATH);
    if (R_FAILED(fsFsCreateFile(fs, CRASH_PATH, (s64)s_len, 0))) return;
    FsFile file;
    if (R_FAILED(fsFsOpenFile(fs, CRASH_PATH, FsOpenMode_Write, &file))) return;
    fsFileWrite(&file, 0, s_buf, s_len, FsWriteOption_Flush);
    fsFileClose(&file);
}

static bool claim_first(void)
{
    return __atomic_fetch_add(&s_taken, 1, __ATOMIC_ACQ_REL) == 0;
}

void nx_crash_exception(uint32_t type, const uint8_t* exception, uint64_t fp)
{
    if (!claim_first() || !exception) return;
    const ThreadExceptionFrameA64* f = (const ThreadExceptionFrameA64*)exception;

    s_len = 0;
    put("DrakengardNX %s CRASH REPORT (EXCEPTION)\n\n", s_version);
    put("type : 0x%x\n", (unsigned)type);
    put("ESR  : 0x%08x (EC=0x%02x FSC=0x%02x)\n", (unsigned)f->esr, (unsigned)(f->esr >> 26), (unsigned)(f->esr & 0x3Fu));
    put("FAR  : 0x%016llx", (unsigned long long)f->far);
    put_where(f->far);
    put("\n\nregisters:\n");
    put_reg("PC", f->elr_el1);
    put_reg("LR", f->lr);
    put_reg("SP", f->sp);
    put_reg("FP", fp);
    char rname[8];
    for (int i = 0; i < 9; i++) {
        snprintf(rname, sizeof(rname), "X%d", i);
        put_reg(rname, f->cpu_gprs[i]);
    }
    put_backtrace(f->elr_el1, f->lr, fp);
    put_tail();
    flush_report();
    nx_log_drain();
}

void nx_crash_report_here(const char* why)
{
    if (!claim_first()) return;
    const uint64_t* own = (const uint64_t*)__builtin_frame_address(0);
    s_len = 0;
    put("DrakengardNX %s FATAL REPORT\n\n", s_version);
    put("reason: %s\n", why ? why : "unknown");
    if (own) put_backtrace(own[1], 0, own[0]);
    put_tail();
    flush_report();
    nx_log_drain();
}

void __real_abort(void) __attribute__((noreturn));
void __wrap_abort(void)
{
    nx_crash_report_here("abort()");
    __real_abort();
}

void __real___assert_func(const char* file, int line, const char* func, const char* expr) __attribute__((noreturn));
void __wrap___assert_func(const char* file, int line, const char* func, const char* expr)
{
    char msg[256];
    snprintf(msg, sizeof(msg), "assert(%s) failed at %s:%d (%s)",
             expr ? expr : "?", file ? file : "?", line, func ? func : "?");
    nx_crash_report_here(msg);
    __real___assert_func(file, line, func, expr);
}

#endif /* __SWITCH__ */
