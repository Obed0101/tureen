// Data-driven argument validation for operation specs (ADR 0008).
#include "ops.h"

#include <cstring>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace tureen::ops {

template <class T>
static safety::Span<const T> table(const T *entries, size_t count) {
  // SAFETY: opgen emits arrays with their counts. Compiled plugin schemas
  // borrow immutable rows whose owner stays live throughout validation.
  TUREEN_UNSAFE_BEGIN("operation metadata and schema rows");
  return safety::Span<const T>::from_raw(entries, count);
  TUREEN_UNSAFE_END();
}

safety::Span<const OpSpec> operations() { return table(&kOps[0], kOpCount); }
safety::Span<const PermissionSpec> permissions() { return table(&kPermissions[0], kPermissionCount); }

const OpSpec *find(std::string_view op) {
  for (const auto &entry : operations())
    if (op == entry.op) return &entry;
  return nullptr;
}

const PermissionSpec *find_permission(std::string_view name) {
  for (const auto &entry : permissions())
    if (name == entry.name) return &entry;
  return nullptr;
}

bool known_permission(std::string_view name, const std::vector<std::string> *plugin_names) {
  if (find_permission(name)) return true;
  if (name.size() > 2 && name.compare(name.size() - 2, 2, ":*") == 0) {
    std::string_view module = name.substr(0, name.size() - 2);
    for (const auto &entry : permissions())
      if (module == entry.module) return true;
    if (plugin_names)
      for (const auto &p : *plugin_names)
        if (module == p) return true;
    return false;
  }
  if (plugin_names) {
    size_t colon = name.find(':');
    if (colon != std::string_view::npos && colon > 0) {
      std::string_view module = name.substr(0, colon);
      for (const auto &p : *plugin_names)
        if (module == p) return true;
    }
  }
  return false;
}

uint32_t current_platform() {
#if defined(__ANDROID__)
  return kAndroid;
#elif defined(__APPLE__)
#if TARGET_OS_IPHONE
  return kIos;
#else
  return kMacos;
#endif
#elif defined(_WIN32)
  return kWindows;
#else
  return kLinux;
#endif
}

const char *platform_name(uint32_t p) {
  switch (p) {
    case kLinux: return "linux";
    case kWindows: return "windows";
    case kMacos: return "macos";
    case kAndroid: return "android";
    case kIos: return "ios";
    default: return "unknown";
  }
}

static bool label_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

bool check_format(std::string_view format, std::string_view s) {
  if (format == "window-label") {
    if (s.empty() || s.size() > 64) return false;
    for (char c : s)
      if (!label_char(c)) return false;
    return true;
  }
  if (format == "event-name") {
    // module:event-name or app-defined names: 1-128 bytes of [A-Za-z0-9_.:-]
    if (s.empty() || s.size() > 128) return false;
    for (char c : s)
      if (!label_char(c) && c != ':' && c != '.') return false;
    return true;
  }
  if (format == "tureen-path") {
    // Non-empty, no NUL. Canonicalization and scope checks happen natively.
    return !s.empty() && s.size() <= 4096 && s.find('\0') == std::string_view::npos;
  }
  if (format == "url") {
    size_t colon = s.find(':');
    if (colon == std::string_view::npos || colon == 0 || s.size() > 8192) return false;
    for (size_t i = 0; i < colon; i++) {
      char c = s[i];
      bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (i > 0 && ((c >= '0' && c <= '9') || c == '+' ||
                                                                               c == '-' || c == '.'));
      if (!ok) return false;
    }
    for (char c : s)
      if (static_cast<unsigned char>(c) <= 0x20) return false;
    return true;
  }
  if (format == "app-url") {
    // A path inside the app origin: starts with "/", no "..", no scheme.
    if (s.empty() || s[0] != '/' || s.size() > 2048) return false;
    if (s.find("..") != std::string_view::npos || s.find("//") == 0) return false;
    for (char c : s)
      if (static_cast<unsigned char>(c) <= 0x20 || c == '\\') return false;
    return true;
  }
  if (format == "color") {
    // "#RRGGBB" or "#RRGGBBAA", case-insensitive.
    if (s.size() != 7 && s.size() != 9) return false;
    if (s[0] != '#') return false;
    for (size_t i = 1; i < s.size(); i++) {
      char c = s[i];
      bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      if (!hex) return false;
    }
    return true;
  }
  return false;
}

static const char *type_name(Type t) {
  switch (t) {
    case Type::Any: return "any";
    case Type::Null: return "null";
    case Type::Boolean: return "boolean";
    case Type::Integer: return "integer";
    case Type::Number: return "number";
    case Type::String: return "string";
    case Type::Bytes: return "bytes";
    case Type::Stream: return "stream";
    case Type::Object: return "object";
    case Type::Array: return "array";
  }
  return "?";
}

std::optional<std::string> validate(const Schema &s, const json::Value &v, const std::string &where) {
  auto expected = [&](const char *what) { return where + ": expected " + what; };
  if (v.is_null() && s.nullable) return std::nullopt;
  switch (s.type) {
    case Type::Any:
      return std::nullopt;
    case Type::Null:
      if (!v.is_null()) return expected("null");
      return std::nullopt;
    case Type::Boolean:
      if (!v.is_bool()) return expected("boolean");
      return std::nullopt;
    case Type::Integer: {
      auto n = v.is_number() ? v.as_int() : std::nullopt;
      if (!n) return expected("integer");
      if (s.has_minimum && *n < s.minimum) return where + ": must be >= " + std::to_string(s.minimum);
      if (s.has_maximum && *n > s.maximum) return where + ": must be <= " + std::to_string(s.maximum);
      return std::nullopt;
    }
    case Type::Number:
      if (!v.is_number()) return expected("number");
      return std::nullopt;
    case Type::String: {
      if (!v.is_string()) return expected("string");
      const std::string &t = v.text();
      if (s.max_length && t.size() > s.max_length)
        return where + ": longer than " + std::to_string(s.max_length) + " bytes";
      if (s.enum_count) {
        const auto values = table(s.enum_values, s.enum_count);
        for (const char *value : values)
          if (t == value) return std::nullopt;
        std::string m = where + ": must be one of";
        const char *separator = " ";
        for (const char *value : values) {
          m.append(separator).append(value);
          separator = ", ";
        }
        return m;
      }
      if (s.format && !check_format(s.format, t)) return where + ": not a valid " + s.format;
      return std::nullopt;
    }
    case Type::Bytes:
      return where + ": bytes travel on the byte channel, not in JSON";
    case Type::Stream:
      return where + ": streams are opened on their own channel, not in JSON";
    case Type::Array: {
      if (!v.is_array()) return expected("array");
      if (s.max_items && v.items().size() > s.max_items)
        return where + ": more than " + std::to_string(s.max_items) + " items";
      if (s.items)
        for (size_t i = 0; i < v.items().size(); i++)
          if (auto e = validate(*s.items, v.items()[i], where + "[" + std::to_string(i) + "]")) return e;
      return std::nullopt;
    }
    case Type::Object: {
      if (!v.is_object()) return expected(type_name(Type::Object));
      if (s.max_properties && v.fields().size() > s.max_properties)
        return where + ": more than " + std::to_string(s.max_properties) + " properties";
      const auto fields = table(s.fields, s.field_count);
      for (const auto &kv : v.fields()) {
        const Field *f = nullptr;
        for (const auto &field : fields)
          if (kv.first == field.name) f = &field;
        if (!f) {
          if (!s.additional) return where + "." + kv.first + ": unknown property";
          if (auto e = validate(*s.additional, kv.second, where + "." + kv.first)) return e;
          continue;
        }
        if (auto e = validate(*f->schema, kv.second, where + "." + kv.first)) return e;
      }
      for (const auto &field : fields)
        if (field.required && !v.get(field.name))
          return where + "." + field.name + ": required";
      return std::nullopt;
    }
  }
  return expected("valid value");
}

}  // namespace tureen::ops
