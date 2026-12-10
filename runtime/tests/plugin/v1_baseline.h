/* Immutable v1 test fixture. Do not regenerate from the current SDK. */
#ifndef TUREEN_V1_BASELINE_H
#define TUREEN_V1_BASELINE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef enum tureen_status {
  TUREEN_OK = 0,
  TUREEN_ERROR = 1,
  TUREEN_UNSUPPORTED = 2,
  TUREEN_INVALID_ARGUMENT = 3,
} tureen_status;
#ifdef __cplusplus
extern "C" {
#endif
#if defined(_WIN32) && defined(TUREEN_PLUGIN_IMPLEMENTATION)
#define TUREEN_EXPORT __declspec(dllexport)
#elif defined(_WIN32)
#define TUREEN_EXPORT
#else
#define TUREEN_EXPORT __attribute__((visibility("default")))
#endif
#define TUREEN_PLUGIN_ABI 1
typedef char tureen_plugin_requires_32_bit_status[sizeof(tureen_status) == 4 ? 1 : -1];

typedef struct tureen_host_api {
  uint32_t abi_version;
  uint32_t struct_size;                 // forward-compatible growth
  void *(*alloc)(void *host, size_t size, size_t align);
  void  (*free)(void *host, void *ptr, size_t size, size_t align);
  tureen_status (*emit_event)(void *host, const char *name, const uint8_t *json, size_t len);
  tureen_status (*complete)(void *host, uint64_t call_id, const uint8_t *json, size_t len);
  tureen_status (*fail)(void *host, uint64_t call_id, const char *code, const char *message);
  bool (*is_cancelled)(void *host, uint64_t call_id);
  tureen_status (*resolve_path)(void *host, uint64_t call_id, const char *path, char *out, size_t out_len);
  void (*log)(void *host, int level, const char *msg, size_t len);
  // appended only; never reordered
} tureen_host_api;

typedef struct tureen_plugin_api {
  uint32_t abi_version;
  uint32_t struct_size;
  const char *name;
  tureen_status (*init)(const tureen_host_api *host, void *host_ctx, void **plugin_state);
  tureen_status (*call)(void *plugin_state, uint64_t call_id, const char *op,
                        const uint8_t *args_json, size_t args_len);
  void (*shutdown)(void *plugin_state);
} tureen_plugin_api;

TUREEN_EXPORT const tureen_plugin_api *tureen_plugin_entry_v1(void);
#ifdef __cplusplus
}
#endif
#endif
