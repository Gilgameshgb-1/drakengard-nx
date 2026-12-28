/* dk_shader_list.h -- Drakengard 3 UE3 precompiled shader recipe list interface. */
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int dk_shader_list_run(const char* usrdir, const char* eboot,
                       int (*poll)(unsigned done, unsigned total),
                       void (*take)(int fragment, unsigned long long id, const char* text, size_t n));
unsigned long long dk_shader_list_hash(void);

#ifdef __cplusplus
}
#endif
