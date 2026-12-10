// E4 module ABI for the C++ core and modules. Same layout as ../API.md and
// ../zig/api.zig. Throwaway experiment code.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <glib.h>

extern "C" {
struct tureen_reply;
typedef void (*tureen_handler)(const uint8_t *arg, size_t len, tureen_reply *r);
struct tureen_api {
  uint32_t abi;  // 1
  void (*register_op)(const char *name, tureen_handler h);
  void (*reply)(tureen_reply *r, int ok, const uint8_t *data, size_t len);
  void *(*main_window)();  // GtkWindow*
  void *(*main_box)();     // vertical GtkBox*
};
struct tureen_module {
  uint32_t abi;  // 1
  const char *name;
  void (*init)(const tureen_api *api);
};
}

// Static modules put a pointer to their entry in the `tureen_mods` section;
// the core walks it. Pointers, not the structs: the compiler may align a
// 24-byte struct to 16 or 32 bytes and leave gaps between entries, while
// pointers are packed 8 bytes apart. `retain` (SHF_GNU_RETAIN) keeps the
// entry when the linker collects unused sections, like the Zig modules.
// The struct keeps default visibility so dlsym finds it in loadable modules.
#define TUREEN_MODULE(n)                                                                  \
  extern "C" __attribute__((visibility("default"))) const tureen_module tureen_module_##n = \
      {1, #n, &init};                                                                     \
  extern "C" __attribute__((section("tureen_mods"), used, retain))                       \
  const tureen_module *const tureen_module_ptr_##n = &tureen_module_##n;

namespace tureen {

inline std::string_view view(const uint8_t *p, size_t n) {
  return {reinterpret_cast<const char *>(p), n};
}

inline void reply(const tureen_api *a, tureen_reply *r, bool ok, std::string_view s) {
  a->reply(r, ok ? 1 : 0, reinterpret_cast<const uint8_t *>(s.data()), s.size());
}

// Owned NUL-terminated copy for C APIs that need one; freed by the destructor.
class CStr {
 public:
  explicit CStr(std::string_view s) : p_(g_strndup(s.data(), s.size())) {}
  ~CStr() { g_free(p_); }
  CStr(const CStr &) = delete;
  CStr &operator=(const CStr &) = delete;
  const char *get() const { return p_; }

 private:
  char *p_;
};

// Splits "a\nb" at the first newline; false if there is none.
inline bool split2(std::string_view s, std::string_view &a, std::string_view &b) {
  size_t i = s.find('\n');
  if (i == std::string_view::npos) return false;
  a = s.substr(0, i);
  b = s.substr(i + 1);
  return true;
}

// Replies with a GError message and frees it.
inline void reply_error(const tureen_api *a, tureen_reply *r, GError *e) {
  reply(a, r, false, e ? e->message : "error");
  if (e) g_error_free(e);
}

}  // namespace tureen
