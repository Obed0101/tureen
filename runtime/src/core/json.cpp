#include "json.h"

#include <unordered_set>

namespace tureen::json {

constexpr int64_t kMaxSafeInt = 9007199254740991LL;

Value Value::boolean(bool b) {
  Value v;
  v.kind_ = Kind::Bool;
  v.b_ = b;
  return v;
}
Value Value::number(int64_t n) {
  Value v;
  v.kind_ = Kind::Number;
  v.s_ = std::to_string(n);
  return v;
}
Value Value::number_token(std::string token) {
  Value v;
  v.kind_ = Kind::Number;
  v.s_ = std::move(token);
  return v;
}
Value Value::string(std::string s) {
  Value v;
  v.kind_ = Kind::String;
  v.s_ = std::move(s);
  return v;
}
Value Value::array() {
  Value v;
  v.kind_ = Kind::Array;
  return v;
}
Value Value::object() {
  Value v;
  v.kind_ = Kind::Object;
  return v;
}

std::optional<int64_t> Value::as_int() const {
  if (kind_ != Kind::Number || s_.empty() || s_.size() > 17) return std::nullopt;
  size_t i = 0;
  bool neg = s_[0] == '-';
  if (neg) i = 1;
  if (i == s_.size()) return std::nullopt;
  int64_t n = 0;
  for (; i < s_.size(); i++) {
    char c = s_[i];
    if (c < '0' || c > '9') return std::nullopt;
    n = n * 10 + (c - '0');
    if (n > kMaxSafeInt) return std::nullopt;
  }
  return neg ? -n : n;
}

const Value *Value::get(std::string_view key) const {
  for (const auto &f : fields_)
    if (f.first == key) return &f.second;
  return nullptr;
}

Value &Value::push(Value v) {
  items_.push_back(std::move(v));
  return items_.back();
}

Value &Value::put(std::string key, Value v) {
  for (auto &f : fields_)
    if (f.first == key) {
      f.second = std::move(v);
      return *this;
    }
  fields_.emplace_back(std::move(key), std::move(v));
  return *this;
}

Value &Value::set(std::string key, Value v) {
  fields_.emplace_back(std::move(key), std::move(v));
  return fields_.back().second;
}

// ---- parser -----------------------------------------------------------------

class Parser {
 public:
  Parser(std::string_view in, const Limits &l) : b_(in), lim_(l) {}

  ParseError run(Value &out) {
    if (!value(0, out)) return err_ == ParseError::None ? ParseError::Syntax : err_;
    ws();
    return i_ == b_.size() ? ParseError::None : ParseError::Syntax;
  }

 private:
  std::string_view b_;
  const Limits &lim_;
  size_t i_ = 0;
  ParseError err_ = ParseError::None;

  void ws() {
    while (i_ < b_.size() && (b_[i_] == ' ' || b_[i_] == '\t' || b_[i_] == '\n' || b_[i_] == '\r')) i_++;
  }
  int peek() const { return i_ < b_.size() ? static_cast<unsigned char>(b_[i_]) : -1; }
  bool next(int &c) {
    c = peek();
    if (c < 0) return false;
    i_++;
    return true;
  }
  bool fail(ParseError e) {
    err_ = e;
    return false;
  }

  bool object(int depth, Value &v) {
    i_++;
    v.kind_ = Value::Kind::Object;
    ws();
    if (peek() == '}') {
      i_++;
      return true;
    }
    // Linear duplicate check for small objects, a hash set for large ones,
    // so a 1 MiB message cannot cost quadratic time.
    std::unordered_set<std::string> seen;  // copies: vector growth moves keys
    for (;;) {
      ws();
      if (peek() != '"') return false;
      std::string k;
      if (!string(k)) return false;
      if (v.fields_.size() < 16) {
        for (const auto &f : v.fields_)
          if (f.first == k) return fail(ParseError::DuplicateKey);
      } else {
        if (seen.empty())
          for (const auto &f : v.fields_) seen.insert(f.first);
        if (seen.count(k)) return fail(ParseError::DuplicateKey);
      }
      ws();
      int d;
      if (!next(d) || d != ':') return false;
      Value x;
      if (!value(depth, x)) return false;
      v.fields_.emplace_back(std::move(k), std::move(x));
      if (!seen.empty()) seen.insert(v.fields_.back().first);
      ws();
      if (!next(d)) return false;
      if (d == '}') return true;
      if (d != ',') return false;
    }
  }

  bool array(int depth, Value &v) {
    i_++;
    v.kind_ = Value::Kind::Array;
    ws();
    if (peek() == ']') {
      i_++;
      return true;
    }
    for (;;) {
      Value x;
      if (!value(depth, x)) return false;
      v.items_.push_back(std::move(x));
      ws();
      int d;
      if (!next(d)) return false;
      if (d == ']') return true;
      if (d != ',') return false;
    }
  }

  // `depth` is the number of containers already open around this value.
  bool value(int depth, Value &v) {
    ws();
    int c = peek();
    switch (c) {
      case '{':
        if (depth + 1 > lim_.max_depth) return fail(ParseError::TooDeep);
        return object(depth + 1, v);
      case '[':
        if (depth + 1 > lim_.max_depth) return fail(ParseError::TooDeep);
        return array(depth + 1, v);
      case '"':
        v.kind_ = Value::Kind::String;
        return string(v.s_);
      case 't':
        v.kind_ = Value::Kind::Bool;
        v.b_ = true;
        return lit("true");
      case 'f':
        v.kind_ = Value::Kind::Bool;
        return lit("false");
      case 'n':
        return lit("null");
      default:
        if (c == '-' || (c >= '0' && c <= '9')) return number(v);
        return false;
    }
  }

  bool lit(std::string_view w) {
    if (b_.substr(i_, w.size()) != w) return false;
    i_ += w.size();
    return true;
  }

  size_t digits() {
    size_t s = i_;
    while (peek() >= '0' && peek() <= '9') i_++;
    return i_ - s;
  }

  bool number(Value &v) {
    size_t start = i_;
    if (peek() == '-') i_++;
    int c = peek();
    if (c == '0')
      i_++;
    else if (c >= '1' && c <= '9')
      digits();
    else
      return false;
    if (peek() == '.') {
      i_++;
      if (digits() == 0) return false;
    }
    if (peek() == 'e' || peek() == 'E') {
      i_++;
      if (peek() == '+' || peek() == '-') i_++;
      if (digits() == 0) return false;
    }
    v.kind_ = Value::Kind::Number;
    v.s_.assign(b_.substr(start, i_ - start));
    return true;
  }

  bool hex4(uint32_t &v) {
    v = 0;
    for (int k = 0; k < 4; k++) {
      int c;
      if (!next(c)) return false;
      uint32_t d;
      if (c >= '0' && c <= '9')
        d = static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        d = static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        d = static_cast<uint32_t>(c - 'A' + 10);
      else
        return false;
      v = v * 16 + d;
    }
    return true;
  }

  static void push_utf8(std::string &s, uint32_t cp) {
    if (cp < 0x80) {
      s.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }

  bool string(std::string &s) {
    i_++;  // opening quote
    for (;;) {
      int c;
      if (!next(c)) return false;
      if (c == '"') return true;
      if (c == '\\') {
        int e;
        if (!next(e)) return false;
        switch (e) {
          case '"':
          case '\\':
          case '/':
            s.push_back(static_cast<char>(e));
            break;
          case 'b': s.push_back('\b'); break;
          case 'f': s.push_back('\f'); break;
          case 'n': s.push_back('\n'); break;
          case 'r': s.push_back('\r'); break;
          case 't': s.push_back('\t'); break;
          case 'u': {
            uint32_t cp;
            if (!hex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              int x, y;
              if (!next(x) || x != '\\' || !next(y) || y != 'u') return false;
              uint32_t lo;
              if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return false;
            }
            push_utf8(s, cp);
            break;
          }
          default:
            return false;
        }
      } else if (c < 0x20) {
        return false;
      } else if (c < 0x80) {
        s.push_back(static_cast<char>(c));
      } else {
        int n, lo, hi;
        if (c >= 0xC2 && c <= 0xDF) {
          n = 1; lo = 0x80; hi = 0xBF;
        } else if (c == 0xE0) {
          n = 2; lo = 0xA0; hi = 0xBF;
        } else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) {
          n = 2; lo = 0x80; hi = 0xBF;
        } else if (c == 0xED) {
          n = 2; lo = 0x80; hi = 0x9F;
        } else if (c == 0xF0) {
          n = 3; lo = 0x90; hi = 0xBF;
        } else if (c >= 0xF1 && c <= 0xF3) {
          n = 3; lo = 0x80; hi = 0xBF;
        } else if (c == 0xF4) {
          n = 3; lo = 0x80; hi = 0x8F;
        } else {
          return false;
        }
        s.push_back(static_cast<char>(c));
        for (int k = 0; k < n; k++) {
          int d;
          if (!next(d)) return false;
          int a = k == 0 ? lo : 0x80, z = k == 0 ? hi : 0xBF;
          if (d < a || d > z) return false;
          s.push_back(static_cast<char>(d));
        }
      }
    }
  }
};

ParseResult parse(std::string_view input, const Limits &limits) {
  ParseResult r;
  if (input.size() > limits.max_bytes) {
    r.error = ParseError::TooLarge;
    return r;
  }
  Parser p(input, limits);
  r.error = p.run(r.value);
  if (!r.ok()) r.value = Value();
  return r;
}

bool valid_utf8(std::string_view s) {
  std::string quoted;
  quoted.reserve(s.size() + 2);
  // Reuse the parser's UTF-8 rules on the raw bytes; control characters and
  // quotes are escaped first so only the UTF-8 check can fail.
  quoted.push_back('"');
  for (unsigned char c : s) {
    if (c == '"' || c == '\\' || c < 0x20)
      quoted += "\\u0020";
    else
      quoted.push_back(static_cast<char>(c));
  }
  quoted.push_back('"');
  Limits l;
  l.max_bytes = quoted.size();
  return parse(quoted, l).ok();
}

// ---- writer -----------------------------------------------------------------

void write_string(std::string &o, std::string_view s) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  o.push_back('"');
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    // U+2028 and U+2029 are escaped so the output is also a valid JS
    // literal for webview_post on every engine.
    if (c == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80 &&
        (static_cast<unsigned char>(s[i + 2]) == 0xA8 || static_cast<unsigned char>(s[i + 2]) == 0xA9)) {
      o += static_cast<unsigned char>(s[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
      i += 2;
      continue;
    }
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\b': o += "\\b"; break;
      case '\f': o += "\\f"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          o += "\\u00";
          o.push_back(kHex[c >> 4]);
          o.push_back(kHex[c & 15]);
        } else {
          o.push_back(static_cast<char>(c));
        }
    }
  }
  o.push_back('"');
}

void write(std::string &o, const Value &v) {
  switch (v.kind()) {
    case Value::Kind::Null: o += "null"; break;
    case Value::Kind::Bool: o += v.as_bool() ? "true" : "false"; break;
    case Value::Kind::Number: o += v.text(); break;
    case Value::Kind::String: write_string(o, v.text()); break;
    case Value::Kind::Array:
      o.push_back('[');
      for (size_t i = 0; i < v.items().size(); i++) {
        if (i > 0) o.push_back(',');
        write(o, v.items()[i]);
      }
      o.push_back(']');
      break;
    case Value::Kind::Object:
      o.push_back('{');
      for (size_t i = 0; i < v.fields().size(); i++) {
        if (i > 0) o.push_back(',');
        write_string(o, v.fields()[i].first);
        o.push_back(':');
        write(o, v.fields()[i].second);
      }
      o.push_back('}');
      break;
  }
}

std::string write(const Value &v) {
  std::string o;
  write(o, v);
  return o;
}

}  // namespace tureen::json
