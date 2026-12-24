// Tauri compatibility shims embedded in the CLI (cli/shims/tauri/src) and
// the TypeScript SDK they import (sdk/api/src). The `// @module` and
// `// @map` header lines of each shim are the single source of the mapping
// status that `tureen migrate` reports for frontend imports.
#include "migrate.h"
#include "../../runtime/src/safety/checked.h"

#include <cstddef>
#include <string_view>
#include <array>

struct tureen_embedded_asset {
  const char *path;
  const unsigned char *data;
  size_t len;
};
extern "C" const tureen_embedded_asset tureen_tauri_shims[];
extern "C" const tureen_embedded_asset tureen_sdk_sources[];

namespace tureen::cli::migration {
namespace {
using S = std::string;

safety::Span<const tureen_embedded_asset> assets(const tureen_embedded_asset *table) {
  // SAFETY: both static tables from cmake/embed.cmake end in a null path.
  // Stop at that entry and exclude it from the returned range.
  TUREEN_UNSAFE_BEGIN("generated asset table sentinel");
  size_t count = 0;
  while (table[count].path) ++count;
  return safety::Span<const tureen_embedded_asset>::from_raw(table, count);
  TUREEN_UNSAFE_END();
}

std::string_view text(const tureen_embedded_asset &a) {
  return {reinterpret_cast<const char *>(a.data), a.len};
}

struct Table {
  std::vector<ShimRow> rows;
  std::map<S, S> files;  // module -> file name
};

const Table &table() {
  static const Table t = [] {
    Table out;
    for (const auto &a : assets(tureen_tauri_shims)) {
      std::string_view s = text(a);
      S file = S(a.path).substr(1), module;
      size_t pos = 0;
      while (pos < s.size()) {
        size_t eol = s.find('\n', pos);
        if (eol == std::string_view::npos) eol = s.size();
        std::string_view line = s.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.rfind("// @module ", 0) == 0) {
          module = S(line.substr(11));
          out.files[module] = file;
        } else if (line.rfind("// @map ", 0) == 0 && !module.empty()) {
          // // @map <name> <status> <permission|-> <note>
          std::string_view rest = line.substr(8);
          std::array<S, 3> parts;
          for (auto &p : parts) {
            size_t sp = rest.find(' ');
            p = S(rest.substr(0, sp));
            rest = sp == std::string_view::npos ? std::string_view{} : rest.substr(sp + 1);
          }
          out.rows.push_back({module, parts[0], parts[1], parts[2] == "-" ? S() : parts[2], S(rest)});
        } else if (!line.empty() && line.rfind("//", 0) != 0) {
          break;  // headers end at the first line of code
        }
      }
    }
    return out;
  }();
  return t;
}
}  // namespace

const std::vector<ShimRow> &shim_rows() { return table().rows; }

std::string shim_file(const std::string &module) {
  auto it = table().files.find(module);
  return it == table().files.end() ? S() : it->second;
}

const ShimRow *shim_row(const std::string &module, const std::string &name) {
  for (const auto &r : table().rows)
    if (r.module == module && r.name == name) return &r;
  return nullptr;
}

std::map<std::string, std::string> shim_files() {
  std::map<S, S> out;
  for (const auto &a : assets(tureen_tauri_shims)) {
    S body(text(a));
    // In the repository the shims import the SDK as a package (type-checked
    // against sdk/api/src); in a project they import the copy in sdk/.
    for (size_t p = body.find("\"@tureen/api\""); p != S::npos; p = body.find("\"@tureen/api\"", p))
      body.replace(p, 13, "\"./sdk/index.js\"");
    out[S(a.path).substr(1)] = std::move(body);
  }
  for (const auto &a : assets(tureen_sdk_sources))
    out["sdk" + S(a.path)] = S(text(a));
  return out;
}

std::string docs(const std::string &anchor) {
  return "https://github.com/Obed0101/tureen/blob/main/docs/guides/migrating.md#" + anchor;
}
}  // namespace tureen::cli::migration
