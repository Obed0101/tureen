// Plugin package model: tureen-plugin.json, the shared operation definition
// format (with plugin stream/scope extensions), and dynamic compiled table
// conversion to tureen::ops specs (specs/core/PLUGIN_SYSTEM.md).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"
#include "ops.h"

namespace tureen::plugin {

struct Manifest {
  std::string name, version, kind, min_runtime, ops_path, license, sbom;
  int abi = 0;
  std::vector<std::string> permissions;
  std::map<std::string, std::string> targets;  // target -> package-relative path
};

struct Schema {
  std::string type = "any";
  std::string format, description;
  bool nullable = false;
  std::vector<std::string> enums;
  bool has_minimum = false, has_maximum = false;
  int64_t minimum = 0, maximum = 0;
  uint32_t max_length = 0, max_items = 0, max_properties = 0;
  std::shared_ptr<Schema> items;
  std::shared_ptr<Schema> additional;
  struct Property {
    std::string name;
    std::shared_ptr<Schema> schema;
    bool required = false;
  };
  std::vector<Property> properties;
};

struct Scope {
  bool present = false;
  std::string name, kind, param;
  bool required = false;
  uint8_t grant_flags = ops::kGrantNone;
};

struct Op {
  std::string op, name, summary, permission, since, stability;
  std::shared_ptr<Schema> params, result;
  Scope scope;
  std::vector<std::string> platforms;
  uint32_t platform_mask = 0;
  bool blocking = false, body = false;
  uint32_t stream_chunk_bytes = 65536, stream_window = 4;
  uint32_t timeout_ms = 0;
  bool has_timeout = false;
  bool returns_bytes = false;
  std::vector<std::string> input_streams, output_streams;
};

struct Event {
  std::string event, summary;
  std::shared_ptr<Schema> payload;
  bool lossless = false;
};

struct OpsFile {
  std::string module, summary, tier;
  std::vector<std::pair<std::string, std::string>> permissions;
  std::vector<Op> ops;
  std::vector<Event> events;
};

std::optional<Manifest> parse_manifest(std::string_view text, std::string &error);
std::optional<OpsFile> parse_ops(std::string_view text, const std::string &expected_module, std::string &error);
bool validate_package(const Manifest &m, const OpsFile &f, std::string &error);
// M1 gate for the CLI/build: input stream ports are rejected clearly until
// the bridge's JS-to-native streaming path exists.
bool validate_m1_features(const OpsFile &f, std::string &error, bool allow_input_streams = false);

// Compiled operation table with stable storage for ops::OpSpec pointers.
class CompiledOps {
 public:
  CompiledOps();
  ~CompiledOps();
  CompiledOps(CompiledOps &&) noexcept;
  CompiledOps &operator=(CompiledOps &&) noexcept;
  CompiledOps(const CompiledOps &) = delete;
  CompiledOps &operator=(const CompiledOps &) = delete;

  bool build(const std::string &plugin_name, const OpsFile &file, std::string &error);

  struct Entry {
    std::string name;
    Op model;
    ops::OpSpec spec{};
    std::string module, summary, permission, since, stability;
    std::string scope_name, scope_kind, scope_param;
    const ops::Schema *params_json_schema = nullptr;  // stream params omitted
    const ops::Schema *result_json_schema = nullptr;  // stream fields omitted
    bool validate_params(const json::Value &args, std::string &error) const;
    bool validate_result_json(const json::Value &value, std::string &error) const;
  };

  const Entry *find(std::string_view op) const;
  const std::map<std::string, std::unique_ptr<Entry>> &entries() const { return entries_; }
  bool has_input_streams() const { return input_streams_; }
  bool has_event(std::string_view name) const;
  bool event_lossless(std::string_view name) const;
  bool validate_event(std::string_view name, const json::Value &payload, std::string &error) const;
  std::vector<std::string> events() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::map<std::string, std::unique_ptr<Entry>> entries_;
  bool input_streams_ = false;
};

// JSON Schema representation of a parsed plugin schema (for schema ops).
json::Value schema_to_json(const Schema &s);

bool valid_version(std::string_view v);
bool valid_target_name(std::string_view t);
bool valid_package_path(std::string_view p);
int compare_versions(std::string_view a, std::string_view b);

}  // namespace tureen::plugin
