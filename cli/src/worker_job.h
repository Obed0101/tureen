// Version 1 build request. Wire names are not filesystem paths.
#pragma once
#include <set>
#include <stdexcept>
#include "json.h"
#include "pack.h"
#include "store.h"

namespace tureen::cli::worker {
constexpr size_t MiB = 1u << 20, max_file = 32 * MiB, max_input = 64 * MiB, max_output = 256 * MiB;
inline void require(bool ok, const char *why) { if (!ok) throw std::runtime_error(why); }
inline std::string field(const json::Value &v, const char *key) {
  auto p = v.get(key);
  require(p && p->is_string(), "missing text field");
  return p->text();
}
inline bool hash(const std::string &s) {
  return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
struct Job {
  std::string target, profile;
  bool sign;
  std::vector<store::FileRef> files;
};
inline Job parse_job(const std::string &raw) {
  auto p = json::parse(raw);
  auto &v = p.value;
  require(p.ok() && field(v, "protocol") == "tureen-worker/1", "unsupported job protocol");
  Job j{field(v, "target"), field(v, "profile"), false, {}};
  require(store::valid_target(j.target) || j.target == "ios-arm64", "unknown build target");
  require(j.profile.size() <= 32 && j.profile.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") ==
          std::string::npos, "invalid profile");
  auto sign = v.get("sign"), files = v.get("files");
  require(sign && sign->is_bool() && files && files->is_array() && !files->items().empty() &&
          files->items().size() <= 4096, "invalid job");
  j.sign = sign->as_bool();
  std::set<std::string> seen;
  uint64_t total = 0;
  for (const auto &f : files->items()) {
    auto n = f.get("size");
    auto bytes = n ? n->as_int() : std::nullopt;
    require(bytes && *bytes >= 0 && *bytes <= static_cast<int64_t>(max_file), "file too large");
    store::FileRef r{field(f, "path"), field(f, "hash"), static_cast<uint64_t>(*bytes)};
    total += r.size;
    bool asset = r.path.compare(0, 2, "a/") == 0 && pack::valid_entry_path(r.path.substr(2));
    require(total <= max_input && hash(r.blake3) && seen.insert(r.path).second &&
            ((j.files.empty() && r.path == "manifest" && r.size <= MiB) ||
             (!j.files.empty() && (asset || (r.path == "lock" && r.size <= MiB)))), "invalid file descriptor");
    j.files.push_back(std::move(r));
  }
  return j;
}
}
