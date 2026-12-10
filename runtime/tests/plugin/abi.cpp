#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "tureen/plugin.h"

#define SLOT(type, member, index) static_assert(offsetof(type, member) == 8 + index * sizeof(void *))
SLOT(tureen_host_api, alloc, 0);
SLOT(tureen_host_api, free, 1);
SLOT(tureen_host_api, emit_event, 2);
SLOT(tureen_host_api, complete, 3);
SLOT(tureen_host_api, fail, 4);
SLOT(tureen_host_api, is_cancelled, 5);
SLOT(tureen_host_api, resolve_path, 6);
SLOT(tureen_host_api, log, 7);
SLOT(tureen_plugin_api, name, 0);
SLOT(tureen_plugin_api, init, 1);
SLOT(tureen_plugin_api, call, 2);
SLOT(tureen_plugin_api, shutdown, 3);
static_assert(offsetof(tureen_host_api, abi_version) == 0 && offsetof(tureen_host_api, struct_size) == 4);
static_assert(offsetof(tureen_plugin_api, abi_version) == 0 && offsetof(tureen_plugin_api, struct_size) == 4);
static_assert(sizeof(tureen_status) == 4);
static bool replied;
int main(int argc, char **argv) {
  if (argc != 2) return 1;
#if defined(_WIN32)
  auto lib = LoadLibraryExA(argv[1], nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!lib) return 1;
  auto entry = reinterpret_cast<decltype(&tureen_plugin_entry_v1)>(
      reinterpret_cast<void (*)()>(GetProcAddress(lib, "tureen_plugin_entry_v1")));
#else
  void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
  if (!lib) return 1;
  auto entry = reinterpret_cast<decltype(&tureen_plugin_entry_v1)>(dlsym(lib, "tureen_plugin_entry_v1"));
#if defined(__GLIBC__)
  if (reinterpret_cast<void *>(entry) != dlvsym(lib, "tureen_plugin_entry_v1", "TUREEN_1.0")) return 2;
#endif
#endif
  if (!entry) return 2;
  auto p = entry();
  if (!p || p->abi_version != 1 || p->struct_size < offsetof(tureen_plugin_api, shutdown) + sizeof(p->shutdown) ||
      !p->name || std::strcmp(p->name, "echo") || !p->init || !p->call || !p->shutdown) return 3;
  struct { tureen_host_api api; void *extension; } extended{};
  auto &host = extended.api;
  host.struct_size = sizeof(extended);
  void *state = nullptr;
  if (p->init(&host, &host, &state) != TUREEN_UNSUPPORTED) return 4;
  host.abi_version = 1;
  host.struct_size = offsetof(tureen_host_api, log) + sizeof(host.log) - 1;
  if (p->init(&host, &replied, &state) != TUREEN_UNSUPPORTED) return 4;
  host.struct_size = sizeof(extended);
  host.complete = [](void *ctx, uint64_t id, const uint8_t *json, size_t n) {
    replied = ctx == &replied && id == 7 && n == 2 && !std::memcmp(json, "{}", n);
    return TUREEN_OK;
  };
  if (p->init(&host, &replied, &state) != TUREEN_OK ||
      p->call(state, 7, "echo", reinterpret_cast<const uint8_t *>("{}"), 2) != TUREEN_OK || !replied) return 5;
  p->shutdown(state);
#if defined(_WIN32)
  return !FreeLibrary(lib);
#else
  return dlclose(lib) != 0;
#endif
}
