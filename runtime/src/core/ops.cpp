// Data-driven argument validation for operation specs (ADR 0008).
#include "ops.h"

#include <cstring>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace tureen::ops {

const OpSpec *find(std::string_view op) {
  for (size_t i = 0; i < kOpCount; i++)
    if (op == kOps[i].op) return &kOps[i];
  return nullptr;
}

const PermissionSpec *find_permission(std::string_view name) {
  for (size_t i = 0; i < kPermissionCount; i++)
    if (name == kPermissions[i].name) return &kPermissions[i];
  return nullptr;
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
    case Type::Object: return "object";
    case Type::Array: return "array";
  }
  return "?";
}

std::optional<std::string> validate(const Schema &s, const json::Value &v, const std::string &where) {
  auto expected = [&](const char *what) { return where + ": expected " + what; };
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
        for (size_t i = 0; i < s.enum_count; i++)
          if (t == s.enum_values[i]) return std::nullopt;
        std::string m = where + ": must be one of";
        for (size_t i = 0; i < s.enum_count; i++) m += std::string(i ? ", " : " ") + s.enum_values[i];
        return m;
      }
      if (s.format && !check_format(s.format, t)) return where + ": not a valid " + s.format;
      return std::nullopt;
    }
    case Type::Bytes:
      return where + ": bytes travel on the byte channel, not in JSON";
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
      for (const auto &kv : v.fields()) {
        const Field *f = nullptr;
        for (size_t i = 0; i < s.field_count; i++)
          if (kv.first == s.fields[i].name) f = &s.fields[i];
        if (!f) return where + "." + kv.first + ": unknown property";
        if (auto e = validate(*f->schema, kv.second, where + "." + kv.first)) return e;
      }
      for (size_t i = 0; i < s.field_count; i++)
        if (s.fields[i].required && !v.get(s.fields[i].name))
          return where + "." + s.fields[i].name + ": required";
      return std::nullopt;
    }
  }
  return expected("valid value");
}

}  // namespace tureen::ops
