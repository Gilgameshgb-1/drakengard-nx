/*
 * dod3_hook_wrappers.cpp -- bring-up wrappers for the three PPU functions the
 * lifter hooks out (--hook 0x000C1E50 / 0x00EE7728 / 0x00272E58):
 *   func_000C1E50  UObject::CollectGarbage
 *   func_00EE7728  FArchiveRealtimeGC reachability pass
 *   func_00272E58  float-heavy collision test
 * (a fourth, func_005EF4F8, the physics tick, has its wrapper in src/game_boot.cpp)
 *
 * dod3-recomp provides native optimized implementations for these in
 * refs/dod3-recomp/src/{patches/gc.cpp, patches/gc_native.cpp,
 * patches/collision_native.cpp, cpu/hot.cpp}. That port is M5 work; until
 * then the hooked symbols simply run the lifted bodies (func_*_lifted), so
 * the game keeps its exact translated behavior.
 */
#include "cpu/ppu.h"
#include <stdlib.h>

void func_000C1E50(ppu_context* ctx);
void func_000C1E50_lifted(ppu_context* ctx);
void func_00EE7728(ppu_context* ctx);
void func_00EE7728_lifted(ppu_context* ctx);
void func_00272E58(ppu_context* ctx);
void func_00272E58_lifted(ppu_context* ctx);
void dod3_collision_native(ppu_context* ctx);
extern "C" void dod3_gc_reach_native(ppu_context* ctx);

void func_000C1E50(ppu_context* ctx) { func_000C1E50_lifted(ctx); }
void func_00EE7728(ppu_context* ctx)
{
    static int s_gc_native = -1;
    if (__builtin_expect(s_gc_native < 0, 0)) {
        const char* e = getenv("DOD3_GC_NATIVE");
        s_gc_native = !(e && e[0] == '0');
    }
    if (s_gc_native) dod3_gc_reach_native(ctx);
    else func_00EE7728_lifted(ctx);
}
void func_00272E58(ppu_context* ctx)
{
    static int s_native = -1;
    if (__builtin_expect(s_native < 0, 0)) {
        const char* e = getenv("DOD3_COLLISION_NATIVE");
        s_native = !(e && e[0] == '0');
    }
    if (s_native) dod3_collision_native(ctx);
    else func_00272E58_lifted(ctx);
}
