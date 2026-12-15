// `tureen plugin lock|verify|list|generate` and shared plugin package
// resolution for build/dev/doctor/permissions.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common.h"
#include "json.h"
#include "manifest.h"
#include "plugin_model.h"

namespace tureen::cli {

struct ResolvedPlugin {
  PluginSpec spec;  // tureen.json plugin entry
  plugin::Manifest manifest;
  plugin::OpsFile ops;
  std::string package_dir;  // canonical absolute path
  std::string manifest_text, ops_text;
  std::string manifest_hash, ops_hash;
  uint64_t ops_size = 0;
};

struct PluginCatalog {
  std::vector<std::unique_ptr<plugin::CompiledOps>> tables;
  std::vector<const plugin::CompiledOps::Entry *> ops;
  std::vector<std::pair<std::string, std::string>> permissions;  // name, description
  std::vector<ResolvedPlugin> resolved;
  const plugin::CompiledOps::Entry *find(std::string_view op) const;
};

// Resolve and validate all declared plugin packages under `project`.
// `require_lock` checks every package against tureen.lock v2. When false,
// package manifests and ops files are still validated (used by permissions
// explain and doctor diagnostics).
bool resolve_plugins(const std::string &project, const Manifest &m, std::vector<ResolvedPlugin> &out, Error &err,
                     bool require_lock, bool allow_input_streams = false);
bool load_plugin_catalog(const std::string &project, const Manifest &m, PluginCatalog &cat, Error &err,
                         bool require_lock, bool allow_input_streams = false);
// Validate capability permission names against core and loaded plugin
// permissions (unknown plugin permissions are configuration errors).
bool validate_plugin_capabilities(const Manifest &m, const PluginCatalog &cat, std::string &error);

struct PluginBuildInfo {
  std::string name, version, min_runtime;
  int abi = 0;
  std::string binary_source;  // absolute source path
  std::string binary_rel;     // staged path relative to the executable dir
  uint64_t size = 0;
  std::string blake3;
  std::string start = "lazy";
};
bool build_plugin_registry(const std::string &project, const Manifest &m, const std::string &target,
                           const std::string &base_dir, std::vector<PluginBuildInfo> &out,
                           std::string &registry_json, Error &err);
// Resolve a dev registry (package-relative binary paths under the project).
bool build_dev_plugin_registry(const std::string &project, const Manifest &m, const std::string &target,
                               std::vector<PluginBuildInfo> &out, std::string &registry_json, Error &err);
// Stage selected plugin binaries into <stage>/<exe_dir>/sidecars/<plugin>/ and
// re-verify size and BLAKE3 of the staged copies.
bool stage_plugin_binaries(const std::vector<PluginBuildInfo> &infos, const std::string &stage,
                           const std::string &exe_dir_rel, Error &err);
// Paths passed to `tureen build --sign-command`: the main staged target and
// each staged sidecar binary, with the plugin name (empty for the main target).
std::vector<std::pair<std::string, std::string>> build_sign_targets(
    const std::string &stage, const std::string &main_rel, const std::string &exe_dir_rel,
    const std::vector<PluginBuildInfo> &infos);

int plugin_main(const std::vector<std::string> &args);

}  // namespace tureen::cli
