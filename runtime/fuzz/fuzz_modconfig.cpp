// Module settings ("modules" in tureen.json) and deep-link arguments.
// Invariants: no crash; every accepted scheme is lowercase and not reserved;
// every accepted command has a program; deeplinks_from_args returns only
// arguments with a declared scheme.
#include <cstdlib>

#include "json.h"
#include "std_modules.h"

using namespace tureen;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  std::string_view in(reinterpret_cast<const char *>(data), size);
  if (mod::bounded_tray_png(in) && (size < 33 || size > (1u << 20))) std::abort();
  size_t nl = in.find('\n');
  auto parsed = json::parse(in.substr(0, nl));
  if (!parsed.ok()) return 0;
  std::string error;
  auto c = parse_module_config(parsed.value, error);
  if (!c) {
    if (error.empty()) std::abort();
    return 0;
  }
  for (const auto &s : c->deeplink_schemes) {
    if (s.empty() || s == "https" || s == "http" || s == "file" || s == "tureen") std::abort();
    for (char ch : s)
      if (ch >= 'A' && ch <= 'Z') std::abort();
  }
  for (const auto &kv : c->commands)
    if (kv.second.program.empty()) std::abort();
  if (nl != std::string_view::npos) {
    std::string arg(in.substr(nl + 1));
    char *argv[] = {const_cast<char *>("app"), arg.data(), nullptr};
    for (const auto &u : deeplinks_from_args(2, argv, *c)) {
      if (u != arg) std::abort();
      bool declared = false;
      for (const auto &s : c->deeplink_schemes) {
        bool same = u.size() > s.size() && u[s.size()] == ':';
        for (size_t i = 0; same && i < s.size(); i++) same = (u[i] | 0x20) == s[i] || u[i] == s[i];
        declared = declared || same;
      }
      if (!declared) std::abort();
    }
  }
  return 0;
}
