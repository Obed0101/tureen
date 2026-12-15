// Bounded JSON parser and compact writer (RFC 8259, strict UTF-8).
// Derived from the Phase 1 E2 bridge parser, which was fuzzed in four
// languages with no crashes (experiments/phase1/e2/RESULTS.md).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tureen::json {

struct Limits {
  size_t max_bytes = 1u << 20;  // IPC.md: message channel, 1 MiB
  int max_depth = 64;           // IPC.md: JSON depth 64
};

class Value {
 public:
  enum class Kind : uint8_t { Null, Bool, Number, String, Array, Object };

  Value() = default;
  static Value null() { return Value(); }
  static Value boolean(bool b);
  static Value number(int64_t n);
  static Value number_token(std::string token);  // already valid JSON number text
  static Value string(std::string s);
  static Value array();
  static Value object();

  Kind kind() const { return kind_; }
  bool is_null() const { return kind_ == Kind::Null; }
  bool is_bool() const { return kind_ == Kind::Bool; }
  bool is_number() const { return kind_ == Kind::Number; }
  bool is_string() const { return kind_ == Kind::String; }
  bool is_array() const { return kind_ == Kind::Array; }
  bool is_object() const { return kind_ == Kind::Object; }

  bool as_bool() const { return b_; }
  // String bytes, or the number token for numbers.
  const std::string &text() const { return s_; }
  // Integer in [-(2^53-1), 2^53-1] written without fraction or exponent.
  std::optional<int64_t> as_int() const;

  const std::vector<Value> &items() const { return items_; }
  const std::vector<std::pair<std::string, Value>> &fields() const { return fields_; }
  const Value *get(std::string_view key) const;

  Value &push(Value v);
  Value &set(std::string key, Value v);  // appends; caller avoids duplicates
  Value &put(std::string key, Value v);  // replaces an existing key or appends

 private:
  Kind kind_ = Kind::Null;
  bool b_ = false;
  std::string s_;
  std::vector<Value> items_;
  std::vector<std::pair<std::string, Value>> fields_;
  friend class Parser;
};

enum class ParseError : uint8_t { None, TooLarge, Syntax, TooDeep, DuplicateKey };

struct ParseResult {
  ParseError error = ParseError::None;
  Value value;
  bool ok() const { return error == ParseError::None; }
};

ParseResult parse(std::string_view input, const Limits &limits = {});

void write(std::string &out, const Value &v);
std::string write(const Value &v);
void write_string(std::string &out, std::string_view s);

// True if `s` is valid UTF-8 with no surrogates or overlongs.
bool valid_utf8(std::string_view s);

}  // namespace tureen::json
