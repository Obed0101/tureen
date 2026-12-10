// E2 bridge, C++17 port of ../rust/src/lib.rs. Implements ../SPEC.md.
// Ordinary standard-library C++ (vector, string, variant-free tagged value),
// no exceptions on the hot path. Throwaway experiment code.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr size_t kMaxInput = 1 << 20;
constexpr int kMaxDepth = 32;
constexpr uint64_t kMaxSafeInt = 9007199254740991ULL;

using Bytes = std::string;  // byte string (may hold any byte, including NUL)

struct Value {
  enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
  bool b = false;
  Bytes s;  // Num token or Str bytes
  std::vector<Value> items;
  std::vector<std::pair<Bytes, Value>> fields;
};

class Parser {
 public:
  explicit Parser(std::string_view in) : b_(in) {}

  bool parse(Value &out) {
    if (!value(0, out)) return false;
    ws();
    return i_ == b_.size();
  }

 private:
  std::string_view b_;
  size_t i_ = 0;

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

  bool value(int depth, Value &v) {
    ws();
    int c = peek();
    switch (c) {
      case '{': {
        if (depth + 1 > kMaxDepth) return false;
        i_++;
        v.kind = Value::Obj;
        ws();
        if (peek() == '}') { i_++; return true; }
        for (;;) {
          ws();
          if (peek() != '"') return false;
          Bytes k;
          if (!string(k)) return false;
          for (auto &f : v.fields)
            if (f.first == k) return false;
          ws();
          int d;
          if (!next(d) || d != ':') return false;
          Value x;
          if (!value(depth + 1, x)) return false;
          v.fields.emplace_back(std::move(k), std::move(x));
          ws();
          if (!next(d)) return false;
          if (d == '}') return true;
          if (d != ',') return false;
        }
      }
      case '[': {
        if (depth + 1 > kMaxDepth) return false;
        i_++;
        v.kind = Value::Arr;
        ws();
        if (peek() == ']') { i_++; return true; }
        for (;;) {
          Value x;
          if (!value(depth + 1, x)) return false;
          v.items.push_back(std::move(x));
          ws();
          int d;
          if (!next(d)) return false;
          if (d == ']') return true;
          if (d != ',') return false;
        }
      }
      case '"':
        v.kind = Value::Str;
        return string(v.s);
      case 't': v.kind = Value::Bool; v.b = true; return lit("true");
      case 'f': v.kind = Value::Bool; v.b = false; return lit("false");
      case 'n': v.kind = Value::Null; return lit("null");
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
    if (c == '0') i_++;
    else if (c >= '1' && c <= '9') digits();
    else return false;
    if (peek() == '.') {
      i_++;
      if (digits() == 0) return false;
    }
    if (peek() == 'e' || peek() == 'E') {
      i_++;
      if (peek() == '+' || peek() == '-') i_++;
      if (digits() == 0) return false;
    }
    v.kind = Value::Num;
    v.s.assign(b_.substr(start, i_ - start));
    return true;
  }

  bool hex4(uint32_t &v) {
    v = 0;
    for (int k = 0; k < 4; k++) {
      int c;
      if (!next(c)) return false;
      uint32_t d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else return false;
      v = v * 16 + d;
    }
    return true;
  }

  static void push_utf8(Bytes &s, uint32_t cp) {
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

  bool string(Bytes &s) {
    i_++;  // opening quote
    for (;;) {
      int c;
      if (!next(c)) return false;
      if (c == '"') return true;
      if (c == '\\') {
        int e;
        if (!next(e)) return false;
        switch (e) {
          case '"': case '\\': case '/': s.push_back(static_cast<char>(e)); break;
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
          default: return false;
        }
      } else if (c < 0x20) {
        return false;
      } else if (c < 0x80) {
        s.push_back(static_cast<char>(c));
      } else {
        int n, lo, hi;
        if (c >= 0xC2 && c <= 0xDF) { n = 1; lo = 0x80; hi = 0xBF; }
        else if (c == 0xE0) { n = 2; lo = 0xA0; hi = 0xBF; }
        else if ((c >= 0xE1 && c <= 0xEC) || c == 0xEE || c == 0xEF) { n = 2; lo = 0x80; hi = 0xBF; }
        else if (c == 0xED) { n = 2; lo = 0x80; hi = 0x9F; }
        else if (c == 0xF0) { n = 3; lo = 0x90; hi = 0xBF; }
        else if (c >= 0xF1 && c <= 0xF3) { n = 3; lo = 0x80; hi = 0xBF; }
        else if (c == 0xF4) { n = 3; lo = 0x80; hi = 0x8F; }
        else return false;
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

// ---- output ---------------------------------------------------------------

void write_str(Bytes &o, std::string_view s) {
  static const char kHex[] = "0123456789abcdef";
  o.push_back('"');
  for (unsigned char c : s) {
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

void write_value(Bytes &o, const Value &v) {
  switch (v.kind) {
    case Value::Null: o += "null"; break;
    case Value::Bool: o += v.b ? "true" : "false"; break;
    case Value::Num: o += v.s; break;
    case Value::Str: write_str(o, v.s); break;
    case Value::Arr:
      o.push_back('[');
      for (size_t i = 0; i < v.items.size(); i++) {
        if (i > 0) o.push_back(',');
        write_value(o, v.items[i]);
      }
      o.push_back(']');
      break;
    case Value::Obj:
      o.push_back('{');
      for (size_t i = 0; i < v.fields.size(); i++) {
        if (i > 0) o.push_back(',');
        write_str(o, v.fields[i].first);
        o.push_back(':');
        write_value(o, v.fields[i].second);
      }
      o.push_back('}');
      break;
  }
}

Bytes respond_ok_prefix(std::string_view id) {
  Bytes o = "{\"id\":";
  o += id;
  o += ",\"ok\":true,\"value\":";
  return o;
}

Bytes respond_err(std::optional<std::string_view> id, std::string_view code) {
  Bytes o = "{\"id\":";
  o += id ? *id : "null";
  o += ",\"ok\":false,\"error\":{\"code\":\"";
  o += code;
  o += "\"}}";
  return o;
}

// ---- dispatch -------------------------------------------------------------

using Fields = std::vector<std::pair<Bytes, Value>>;

const Value *get(const Fields &f, std::string_view key) {
  for (auto &kv : f)
    if (kv.first == key) return &kv.second;
  return nullptr;
}

bool only(const Fields &f, std::initializer_list<std::string_view> allowed) {
  for (auto &kv : f) {
    bool ok = false;
    for (auto a : allowed) ok = ok || kv.first == a;
    if (!ok) return false;
  }
  return true;
}

bool is_safe_id(std::string_view t) {
  if (t.empty() || t.size() > 16 || (t[0] == '0' && t.size() > 1)) return false;
  uint64_t v = 0;
  for (char c : t) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<uint64_t>(c - '0');
  }
  return v <= kMaxSafeInt;
}

std::optional<Bytes> normalize(std::string_view p) {
  bool absolute = !p.empty() && p[0] == '/';
  std::vector<std::string_view> stack;
  size_t start = 0;
  for (;;) {
    size_t end = p.find('/', start);
    std::string_view seg = p.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
    if (!seg.empty() && seg != ".") {
      if (seg == "..") {
        if (!stack.empty()) stack.pop_back();
        else if (!absolute) return std::nullopt;
      } else {
        stack.push_back(seg);
      }
    }
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  Bytes out;
  if (absolute) out.push_back('/');
  else if (stack.empty()) out.push_back('.');
  for (size_t i = 0; i < stack.size(); i++) {
    if (i > 0) out.push_back('/');
    out += stack[i];
  }
  return out;
}

size_t utf16_len(std::string_view s) {
  size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) n++;
    if (c >= 0xF0) n++;
  }
  return n;
}

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

Bytes handle(std::string_view input) {
  if (input.size() > kMaxInput) return respond_err(std::nullopt, "too_large");
  Value root;
  if (!Parser(input).parse(root)) return respond_err(std::nullopt, "parse_error");
  if (root.kind != Value::Obj) return respond_err(std::nullopt, "invalid_request");
  const Fields &fields = root.fields;
  const Value *idv = get(fields, "id");
  if (!idv || idv->kind != Value::Num || !is_safe_id(idv->s)) return respond_err(std::nullopt, "invalid_request");
  std::string_view id = idv->s;
  if (!only(fields, {"id", "op", "args"})) return respond_err(id, "invalid_request");
  const Value *opv = get(fields, "op");
  if (!opv || opv->kind != Value::Str) return respond_err(id, "invalid_request");
  const Value *argv = get(fields, "args");
  if (!argv || argv->kind != Value::Obj) return respond_err(id, "invalid_request");
  const std::string_view op = opv->s;
  const Fields &args = argv->fields;

  if (op == "app.version") {
    if (!args.empty()) return respond_err(id, "invalid_args");
    Bytes o = respond_ok_prefix(id);
    write_str(o, "0.1.0");
    return o + "}";
  }
  if (op == "path.join") {
    if (!only(args, {"parts"})) return respond_err(id, "invalid_args");
    const Value *parts = get(args, "parts");
    if (!parts || parts->kind != Value::Arr || parts->items.empty() || parts->items.size() > 16)
      return respond_err(id, "invalid_args");
    Bytes joined;
    for (size_t i = 0; i < parts->items.size(); i++) {
      const Value &part = parts->items[i];
      if (part.kind != Value::Str || part.s.empty() || part.s.size() > 255 || has_nul(part.s))
        return respond_err(id, "invalid_args");
      if (i > 0) joined.push_back('/');
      joined += part.s;
    }
    auto n = normalize(joined);
    if (!n) return respond_err(id, "invalid_args");
    Bytes o = respond_ok_prefix(id);
    write_str(o, *n);
    return o + "}";
  }
  if (op == "fs.readTextFile") {
    if (!only(args, {"path"})) return respond_err(id, "invalid_args");
    const Value *path = get(args, "path");
    if (!path || path->kind != Value::Str || path->s.empty() || path->s.size() > 4096 || has_nul(path->s) ||
        path->s[0] != '/')
      return respond_err(id, "invalid_args");
    auto n = normalize(path->s);
    if (!n) return respond_err(id, "invalid_args");
    if (*n != "/app/data" && n->compare(0, 10, "/app/data/") != 0) return respond_err(id, "permission_denied");
    Bytes o = respond_ok_prefix(id);
    write_str(o, *n);
    return o + "}";
  }
  if (op == "event.emit") {
    if (!only(args, {"event", "payload"})) return respond_err(id, "invalid_args");
    const Value *ev = get(args, "event");
    bool ok = ev && ev->kind == Value::Str && !ev->s.empty() && ev->s.size() <= 64;
    if (ok)
      for (char c : ev->s)
        ok = ok && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '-');
    if (!ok) return respond_err(id, "invalid_args");
    const Value *payload = get(args, "payload");
    if (!payload) return respond_err(id, "invalid_args");
    Bytes o = respond_ok_prefix(id);
    o += "{\"event\":";
    write_str(o, ev->s);
    o += ",\"payload\":";
    write_value(o, *payload);
    o += "}}";
    return o;
  }
  if (op == "clipboard.writeText") {
    if (!only(args, {"text"})) return respond_err(id, "invalid_args");
    const Value *text = get(args, "text");
    if (!text || text->kind != Value::Str || text->s.size() > 65536) return respond_err(id, "invalid_args");
    return respond_ok_prefix(id) + std::to_string(utf16_len(text->s)) + "}";
  }
  return respond_err(id, "unknown_op");
}

}  // namespace

extern "C" size_t tureen_bridge_handle(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
  std::string_view input(len ? reinterpret_cast<const char *>(in) : "", len);
  Bytes resp = handle(input);
  if (resp.size() > cap) return 0;
  std::memcpy(out, resp.data(), resp.size());
  return resp.size();
}
