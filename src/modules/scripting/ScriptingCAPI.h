#pragma once

#include "modules/ModuleAPI.h"

#include <stddef.h>
#include <stdint.h>

#define RPGE_SCRIPT_C_ABI_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

// Opaque handles must be created/destroyed by this API and used only with the
// library instance that created them. Strings crossing the ABI are UTF-8.
RPGE_EXPORT uint32_t rpge_script_runtime_abi_version(void);
RPGE_EXPORT void* rpge_script_runtime_create(void);
RPGE_EXPORT void rpge_script_runtime_destroy(void* runtime);
RPGE_EXPORT int rpge_script_runtime_load_file(void* runtime, const char* utf8Path);
RPGE_EXPORT int rpge_script_runtime_load_text(void* runtime, const char* utf8Text);
RPGE_EXPORT int rpge_script_runtime_fire_event(void* runtime, const char* utf8Name);
RPGE_EXPORT int rpge_script_runtime_update(void* runtime, double deltaTime);
RPGE_EXPORT int rpge_script_runtime_get_variable(
    void* runtime, const char* utf8Name, double* value);
RPGE_EXPORT int rpge_script_runtime_set_variable(
    void* runtime, const char* utf8Name, double value);

// Returns the UTF-8 error length (excluding NUL). When capacity is nonzero,
// writes a NUL-terminated, possibly truncated copy to buffer.
RPGE_EXPORT size_t rpge_script_runtime_last_error(
    void* runtime, char* buffer, size_t capacity);

#ifdef __cplusplus
}
#endif
