/* drk_dk_diag.c -- diagnostics around deko3D's Release-mode error paths.
 *
 *  - wraps dk::detail::RaiseError(DkResult) so the log records the ELF offset
 *    of the calling DK_ERROR site;
 *  - logs each dkMemBlockCreate(size, flags) and any failing libnx nv call
 *    underneath it (nvMapCreate / nvAddressSpaceMap / nvAddressSpaceMapFixed)
 *    so a deko3D abort inside MemBlock::initialize names the failing step.
 */
#ifdef __SWITCH__

#include <stdint.h>
#include <switch.h>
#include <deko3d.h>

extern void nx_log(const char* fmt, ...);
extern void nx_log_drain(void);
extern char _start[];

/* ---- deko3D RaiseError (C++ mangled) ---------------------------------- */
void drk_dk_raise_real(int result) __asm__("__real__ZN2dk6detail10RaiseErrorE8DkResult");
void drk_dk_raise_wrap(int result) __asm__("__wrap__ZN2dk6detail10RaiseErrorE8DkResult");

__attribute__((noreturn)) void drk_dk_raise_wrap(int result)
{
    const uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    nx_log("[dk] deko3D RaiseError(result=%d) called from +0x%llx\n",
           result, (unsigned long long)(ra - (uintptr_t)_start));
    nx_log_drain();
    drk_dk_raise_real(result);
    __builtin_unreachable();
}

/* ---- dkMemBlockCreate ------------------------------------------------- */
DkMemBlock __real_dkMemBlockCreate(const DkMemBlockMaker* maker);
DkMemBlock __wrap_dkMemBlockCreate(const DkMemBlockMaker* maker)
{
    nx_log("[dk] dkMemBlockCreate size=%u flags=0x%x storage=%p\n",
           maker ? maker->size : 0u, maker ? maker->flags : 0u,
           maker ? maker->storage : (void*)0);
    nx_log_drain();
    return __real_dkMemBlockCreate(maker);
}

/* ---- libnx nv calls used by MemBlock::initialize ---------------------- */
Result __real_nvMapCreate(NvMap* m, void* addr, u32 size, u32 align, NvKind kind, bool cached);
Result __wrap_nvMapCreate(NvMap* m, void* addr, u32 size, u32 align, NvKind kind, bool cached)
{
    const Result rc = __real_nvMapCreate(m, addr, size, align, kind, cached);
    if (R_FAILED(rc))
        nx_log("[dk] nvMapCreate FAIL rc=0x%x addr=%p size=%u align=%u kind=%d cached=%d\n",
               (unsigned)rc, addr, (unsigned)size, (unsigned)align, (int)kind, (int)cached);
    return rc;
}

Result __real_nvAddressSpaceMap(NvAddressSpace* a, u32 handle, bool cached, NvKind kind, iova_t* out);
Result __wrap_nvAddressSpaceMap(NvAddressSpace* a, u32 handle, bool cached, NvKind kind, iova_t* out)
{
    const Result rc = __real_nvAddressSpaceMap(a, handle, cached, kind, out);
    if (R_FAILED(rc))
        nx_log("[dk] nvAddressSpaceMap FAIL rc=0x%x handle=%u kind=%d cached=%d\n",
               (unsigned)rc, (unsigned)handle, (int)kind, (int)cached);
    return rc;
}

Result __real_nvAddressSpaceMapFixed(NvAddressSpace* a, u32 handle, bool cached, NvKind kind, iova_t iova);
Result __wrap_nvAddressSpaceMapFixed(NvAddressSpace* a, u32 handle, bool cached, NvKind kind, iova_t iova)
{
    const Result rc = __real_nvAddressSpaceMapFixed(a, handle, cached, kind, iova);
    if (R_FAILED(rc))
        nx_log("[dk] nvAddressSpaceMapFixed FAIL rc=0x%x handle=%u kind=%d cached=%d iova=0x%llx\n",
               (unsigned)rc, (unsigned)handle, (int)kind, (int)cached, (unsigned long long)iova);
    return rc;
}

#endif /* __SWITCH__ */
