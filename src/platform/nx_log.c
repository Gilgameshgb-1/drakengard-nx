/* nx_log.c -- Async 1 MiB ring-buffered logger writing to SD_LOG/drakengard_log.txt.
 *
 * Adapted from demons-souls-nx: eliminates 5-13 ms synchronous SD card stalls on
 * game/render threads by decoupling formatting from SD writes via a background
 * writer thread (250 ms flush cadence, 10 s fsync cadence, immediate drain on exit/crash).
 */

#ifdef __SWITCH__

#include <arpa/inet.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_paths.h"

#define LOG_RING_SIZE (1u << 20)

static FILE*  s_log_file = NULL;
static int    s_nxlink_fd = -1;
static int    s_raw_fd = -1;
static char   s_ring[LOG_RING_SIZE];
static u64    s_in = 0;
static u64    s_out = 0;
static u32    s_lost = 0;
static Mutex  s_ring_lock;
static Mutex  s_file_lock;
static Thread s_writer;
static volatile bool s_writer_running = false;

unsigned nx_thread_number(void)
{
    return (unsigned)(uintptr_t)pthread_self();
}

static void ring_put(const char* data, u32 n)
{
    if ((u64)n > LOG_RING_SIZE - (s_in - s_out)) {
        s_lost += n;
        return;
    }
    for (u32 i = 0; i < n;) {
        const u32 at = (u32)(s_in % LOG_RING_SIZE);
        const u32 chunk = (LOG_RING_SIZE - at < n - i) ? (LOG_RING_SIZE - at) : (n - i);
        memcpy(s_ring + at, data + i, chunk);
        s_in += chunk;
        i += chunk;
    }
}

static int ring_write(void* cookie, const char* data, _READ_WRITE_BUFSIZE_TYPE n)
{
    (void)cookie;
    if (n <= 0) return 0;
    mutexLock(&s_ring_lock);
    ring_put(data, (u32)n);
    mutexUnlock(&s_ring_lock);
    svcOutputDebugString(data, (u64)n);
    return (int)n;
}

static void drain_locked(void)
{
    if (s_raw_fd < 0) return;
    for (;;) {
        mutexLock(&s_ring_lock);
        const u32 at   = (u32)(s_out % LOG_RING_SIZE);
        const u32 left = (u32)(s_in - s_out);
        const u32 k    = (LOG_RING_SIZE - at < left) ? (LOG_RING_SIZE - at) : left;
        mutexUnlock(&s_ring_lock);
        if (!k) return;
        ssize_t w = write(s_raw_fd, s_ring + at, k);
        (void)w;
        mutexLock(&s_ring_lock);
        s_out += k;
        mutexUnlock(&s_ring_lock);
    }
}

static void writer_thread(void* arg)
{
    (void)arg;
    u64 synced = 0;
    for (u32 tick = 1; s_writer_running; tick++) {
        svcSleepThread(250000000ll);
        mutexLock(&s_file_lock);
        drain_locked();
        if ((tick % 40u) == 0 && s_out != synced && s_raw_fd >= 0) {
            synced = s_out;
            fsync(s_raw_fd);
        }
        mutexUnlock(&s_file_lock);
    }
}

void nx_log_drain(void)
{
    if (s_log_file) fflush(s_log_file);
    if (s_raw_fd < 0) return;
    for (int i = 0; i < 50; i++) {
        if (mutexTryLock(&s_file_lock)) {
            if (mutexTryLock(&s_ring_lock)) {
                mutexUnlock(&s_ring_lock);
                drain_locked();
                fsync(s_raw_fd);
            }
            mutexUnlock(&s_file_lock);
            return;
        }
        svcSleepThread(10000000ll);
    }
}

void nx_log_init(const char* version)
{
    mkdir("sdmc:/switch", 0777);
    mkdir(NX_APP_DIR, 0777);
    mkdir(NX_LOG_DIR, 0777);

    remove(NX_LOG_DIR "/" NX_LOG_FILE_OLD);
    rename(NX_LOG_DIR "/" NX_LOG_FILE, NX_LOG_DIR "/" NX_LOG_FILE_OLD);

    s_raw_fd = open(NX_LOG_DIR "/" NX_LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (s_raw_fd >= 0) {
        s_writer_running = true;
        if (R_SUCCEEDED(threadCreate(&s_writer, writer_thread, NULL, NULL, 0x4000, 58, -2)) &&
            R_SUCCEEDED(threadStart(&s_writer))) {
            s_log_file = funopen(NULL, NULL, ring_write, NULL, NULL);
        } else {
            s_writer_running = false;
            s_log_file = fdopen(s_raw_fd, "w");
        }
    }
    if (s_log_file) {
        setvbuf(s_log_file, NULL, _IOLBF, 4096);
    }

    if (__nxlink_host.s_addr != 0 && R_SUCCEEDED(socketInitializeDefault())) {
        s_nxlink_fd = nxlinkStdioForDebug();
    }

    if (s_nxlink_fd < 0 && s_log_file) {
        stderr = s_log_file;
    }

    time_t now = time(NULL);
    const struct tm* t = localtime(&now);
    nx_log("DrakengardNX %s log, %04d-%02d-%02d %02d:%02d:%02d, nxlink %s\n",
           version ? version : "?",
           t ? t->tm_year + 1900 : 1970, t ? t->tm_mon + 1 : 1, t ? t->tm_mday : 1,
           t ? t->tm_hour : 0, t ? t->tm_min : 0, t ? t->tm_sec : 0,
           s_nxlink_fd >= 0 ? "on" : "off");
}

void nx_log_capture_stdout(void)
{
    fflush(stdout);
    fflush(stderr);
    if (s_nxlink_fd < 0 && s_log_file) {
        stdout = s_log_file;
        stderr = s_log_file;
    } else {
        stdout = stderr;
    }
}

void nx_log(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
    if (s_log_file) {
        fwrite(buf, 1, len, s_log_file);
        fflush(s_log_file);
    } else {
        svcOutputDebugString(buf, (u64)len);
    }
    if (s_nxlink_fd >= 0) {
        fwrite(buf, 1, len, stderr);
    }
}

void nx_log_fatal(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        const size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        svcOutputDebugString(buf, (u64)len);
        if (s_log_file) {
            fwrite(buf, 1, len, s_log_file);
            fflush(s_log_file);
        }
        if (s_nxlink_fd >= 0) {
            fwrite(buf, 1, len, stderr);
        }
    }
    nx_log_drain();
}

void nx_log_close(void)
{
    if (s_lost) {
        nx_log("log: dropped %u bytes due to ring saturation\n", s_lost);
    }
    nx_log_drain();
    if (s_writer_running) {
        s_writer_running = false;
        threadWaitForExit(&s_writer);
        threadClose(&s_writer);
    }
    mutexLock(&s_file_lock);
    drain_locked();
    if (s_raw_fd >= 0) {
        fsync(s_raw_fd);
        close(s_raw_fd);
        s_raw_fd = -1;
    }
    mutexUnlock(&s_file_lock);
    if (s_nxlink_fd >= 0) {
        close(s_nxlink_fd);
        s_nxlink_fd = -1;
        socketExit();
    }
}

#endif /* __SWITCH__ */
