// Reference C++17 sidecar helper for Tureen Sidecar Protocol 1.
//
// Header-only; no dependencies outside the C++ standard library and the OS.
// It owns stdin/stdout framing, the hello/welcome handshake, JSON control
// messages, call/event dispatch, input body credits and output stream credit
// accounting. A plugin implements handlers and returns JSON, error or bytes
// results, optionally registering output stream producers.
//
// Wire contract: specs/core/PLUGIN_SYSTEM.md#sidecar-protocol.
#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tureen::sidecar_sdk {

constexpr size_t kHeaderSize = 16;
constexpr uint8_t kKindControl = 1;
constexpr uint8_t kKindBinary = 2;
constexpr uint8_t kFlagLast = 1;
constexpr uint32_t kMaxControlBytes = 1u << 20;
constexpr uint32_t kMaxBinaryBytes = 1u << 20;

struct Frame {
  uint8_t kind = 0;
  uint8_t flags = 0;
  uint32_t stream = 0;
  uint32_t seq = 0;
  std::string payload;
};

inline bool read_exact(void *buf, size_t n) {
  char *p = static_cast<char *>(buf);
  while (n > 0) {
#if defined(_WIN32)
    DWORD got = 0;
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), p, static_cast<DWORD>(n), &got, nullptr) || got == 0) return false;
    size_t r = got;
#else
    ssize_t r = ::read(STDIN_FILENO, p, n);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      return false;
    }
#endif
    p += r;
    n -= r;
  }
  return true;
}

inline bool write_all(std::string_view s) {
  const char *p = s.data();
  size_t n = s.size();
  while (n > 0) {
#if defined(_WIN32)
    DWORD wrote = 0;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), p, static_cast<DWORD>(n), &wrote, nullptr) || wrote == 0)
      return false;
    size_t r = wrote;
#else
    ssize_t r = ::write(STDOUT_FILENO, p, n);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      return false;
    }
#endif
    p += r;
    n -= r;
  }
  return true;
}

inline uint32_t get32(std::string_view s, size_t off) {
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) v |= static_cast<uint32_t>(static_cast<unsigned char>(s[off + i])) << (8 * i);
  return v;
}

inline void put32(std::string &o, uint32_t v) {
  for (int i = 0; i < 4; i++) o.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

inline bool read_frame(Frame &f) {
  char h[kHeaderSize];
  if (!read_exact(h, sizeof h)) return false;
  std::string_view hs(h, sizeof h);
  uint32_t length = get32(hs, 0);
  f.kind = static_cast<uint8_t>(h[4]);
  f.flags = static_cast<uint8_t>(h[5]);
  if (get32(hs, 0) != length || static_cast<uint8_t>(h[6]) || h[7]) return false;
  f.stream = get32(hs, 8);
  f.seq = get32(hs, 12);
  if (f.kind == kKindControl && (f.flags || f.stream || f.seq || length == 0 || length > kMaxControlBytes)) return false;
  if (f.kind == kKindBinary && ((f.flags & ~kFlagLast) || f.stream == 0 || length > kMaxBinaryBytes)) return false;
  if (f.kind != kKindControl && f.kind != kKindBinary) return false;
  f.payload.assign(length, '\0');
  if (length && !read_exact(f.payload.data(), length)) return false;
  return true;
}

inline bool write_frame(uint8_t kind, uint8_t flags, uint32_t stream, uint32_t seq, std::string_view payload) {
  std::string out;
  out.reserve(kHeaderSize + payload.size());
  put32(out, static_cast<uint32_t>(payload.size()));
  out.push_back(static_cast<char>(kind));
  out.push_back(static_cast<char>(flags));
  out.push_back('\0');
  out.push_back('\0');
  put32(out, stream);
  put32(out, seq);
  out.append(payload.data(), payload.size());
  return write_all(out);
}

// ---- minimal strict JSON value -----------------------------------------------------

class Json {
 public:
  enum class Kind : uint8_t { Null, Bool, Number, String, Array, Object };
  Json() = default;
  static Json null() { return Json(); }
  static Json boolean(bool b) { Json j; j.kind_ = Kind::Bool; j.b_ = b; return j; }
  static Json number(int n) { return number(static_cast<int64_t>(n)); }
  static Json number(int64_t n) { Json j; j.kind_ = Kind::Number; j.num_ = static_cast<double>(n); j.int_ = n; j.is_int_ = true; return j; }
  static Json number(double d) { Json j; j.kind_ = Kind::Number; j.num_ = d; return j; }
  static Json string(std::string s) { Json j; j.kind_ = Kind::String; j.s_ = std::move(s); return j; }
  static Json array() { Json j; j.kind_ = Kind::Array; return j; }
  static Json object() { Json j; j.kind_ = Kind::Object; return j; }

  Kind kind() const { return kind_; }
  bool is_null() const { return kind_ == Kind::Null; }
  bool is_bool() const { return kind_ == Kind::Bool; }
  bool is_number() const { return kind_ == Kind::Number; }
  bool is_string() const { return kind_ == Kind::String; }
  bool is_array() const { return kind_ == Kind::Array; }
  bool is_object() const { return kind_ == Kind::Object; }
  bool as_bool() const { return b_; }
  const std::string &text() const { return s_; }
  int64_t as_int(int64_t fallback = 0) const { return is_number() ? (is_int_ ? int_ : static_cast<int64_t>(num_)) : fallback; }
  double as_number(double fallback = 0) const { return is_number() ? num_ : fallback; }
  const std::vector<Json> &items() const { return items_; }
  const std::vector<std::pair<std::string, Json>> &fields() const { return fields_; }
  const Json *get(std::string_view key) const {
    if (kind_ != Kind::Object) return nullptr;
    for (const auto &f : fields_)
      if (f.first == key) return &f.second;
    return nullptr;
  }
  Json &push(Json v) { items_.push_back(std::move(v)); return *this; }
  Json &set(std::string key, Json v) {
    for (auto &f : fields_)
      if (f.first == key) { f.second = std::move(v); return *this; }
    fields_.emplace_back(std::move(key), std::move(v));
    return *this;
  }

  static bool parse(std::string_view input, Json &out) {
    Parser p{input, 0};
    if (!p.value(out, 0)) return false;
    p.ws();
    return p.pos == input.size();
  }
  std::string dump() const {
    std::string o;
    write(o);
    return o;
  }
  void write(std::string &o) const {
    switch (kind_) {
      case Kind::Null: o += "null"; break;
      case Kind::Bool: o += b_ ? "true" : "false"; break;
      case Kind::Number:
        if (is_int_) {
          o += std::to_string(int_);
        } else {
          char buf[64];
          std::snprintf(buf, sizeof buf, "%.17g", num_);
          o += buf;
        }
        break;
      case Kind::String: write_string(o, s_); break;
      case Kind::Array:
        o.push_back('[');
        for (size_t i = 0; i < items_.size(); i++) {
          if (i) o.push_back(',');
          items_[i].write(o);
        }
        o.push_back(']');
        break;
      case Kind::Object:
        o.push_back('{');
        for (size_t i = 0; i < fields_.size(); i++) {
          if (i) o.push_back(',');
          write_string(o, fields_[i].first);
          o.push_back(':');
          fields_[i].second.write(o);
        }
        o.push_back('}');
        break;
    }
  }

 private:
  static void write_string(std::string &o, std::string_view s) {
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
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            o += buf;
          } else {
            o.push_back(static_cast<char>(c));
          }
      }
    }
    o.push_back('"');
  }
  struct Parser {
    std::string_view s;
    size_t pos;
    void ws() {
      while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\n' || s[pos] == '\r' || s[pos] == '\t')) pos++;
    }
    bool literal(std::string_view lit) {
      if (s.substr(pos, lit.size()) != lit) return false;
      pos += lit.size();
      return true;
    }
    static void utf8(std::string &o, uint32_t cp) {
      if (cp < 0x80) o.push_back(static_cast<char>(cp));
      else if (cp < 0x800) {
        o.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      } else if (cp < 0x10000) {
        o.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      } else {
        o.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        o.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        o.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      }
    }
    bool hex4(uint32_t &v) {
      if (pos + 4 > s.size()) return false;
      v = 0;
      for (int i = 0; i < 4; i++) {
        char c = s[pos++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
        else return false;
      }
      return true;
    }
    bool str(std::string &out) {
      if (pos >= s.size() || s[pos] != '"') return false;
      pos++;
      while (pos < s.size()) {
        unsigned char c = static_cast<unsigned char>(s[pos++]);
        if (c == '"') return true;
        if (c < 0x20) return false;
        if (c == '\\') {
          if (pos >= s.size()) return false;
          char e = s[pos++];
          switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
              uint32_t cp = 0;
              if (!hex4(cp)) return false;
              if (cp >= 0xd800 && cp <= 0xdbff) {
                if (pos + 2 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u') return false;
                pos += 2;
                uint32_t low = 0;
                if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
              } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                return false;
              }
              utf8(out, cp);
              break;
            }
            default: return false;
          }
        } else {
          out.push_back(static_cast<char>(c));
        }
      }
      return false;
    }
    bool value(Json &out, int depth) {
      if (depth > 64) return false;
      ws();
      if (pos >= s.size()) return false;
      char c = s[pos];
      if (c == 'n') {
        if (!literal("null")) return false;
        out = Json();
        return true;
      }
      if (c == 't') {
        if (!literal("true")) return false;
        out = Json::boolean(true);
        return true;
      }
      if (c == 'f') {
        if (!literal("false")) return false;
        out = Json::boolean(false);
        return true;
      }
      if (c == '"') {
        std::string strval;
        if (!str(strval)) return false;
        out = Json::string(std::move(strval));
        return true;
      }
      if (c == '[') {
        pos++;
        Json arr = Json::array();
        ws();
        if (pos < s.size() && s[pos] == ']') { pos++; out = std::move(arr); return true; }
        for (;;) {
          Json item;
          if (!value(item, depth + 1)) return false;
          arr.push(std::move(item));
          ws();
          if (pos >= s.size()) return false;
          if (s[pos] == ',') { pos++; continue; }
          if (s[pos] == ']') { pos++; break; }
          return false;
        }
        out = std::move(arr);
        return true;
      }
      if (c == '{') {
        pos++;
        Json obj = Json::object();
        ws();
        if (pos < s.size() && s[pos] == '}') { pos++; out = std::move(obj); return true; }
        for (;;) {
          ws();
          std::string key;
          if (!str(key)) return false;
          ws();
          if (pos >= s.size() || s[pos] != ':') return false;
          pos++;
          Json val;
          if (!value(val, depth + 1)) return false;
          obj.set(std::move(key), std::move(val));
          ws();
          if (pos >= s.size()) return false;
          if (s[pos] == ',') { pos++; continue; }
          if (s[pos] == '}') { pos++; break; }
          return false;
        }
        out = std::move(obj);
        return true;
      }
      if (c == '-' || (c >= '0' && c <= '9')) {
        size_t start = pos;
        if (s[pos] == '-') pos++;
        if (pos >= s.size()) return false;
        if (s[pos] == '0') pos++;
        else {
          if (s[pos] < '1' || s[pos] > '9') return false;
          while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        bool integer = true;
        if (pos < s.size() && s[pos] == '.') {
          integer = false;
          pos++;
          if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return false;
          while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
          integer = false;
          pos++;
          if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) pos++;
          if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return false;
          while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') pos++;
        }
        std::string tok(s.substr(start, pos - start));
        if (integer) {
          errno = 0;
          char *end = nullptr;
          long long v = std::strtoll(tok.c_str(), &end, 10);
          if (errno == 0 && end && *end == '\0') out = Json::number(static_cast<int64_t>(v));
          else out = Json::number(std::strtod(tok.c_str(), nullptr));
        } else {
          out = Json::number(std::strtod(tok.c_str(), nullptr));
        }
        return true;
      }
      return false;
    }
  };

  Kind kind_ = Kind::Null;
  bool b_ = false;
  bool is_int_ = false;
  int64_t int_ = 0;
  double num_ = 0;
  std::string s_;
  std::vector<Json> items_;
  std::vector<std::pair<std::string, Json>> fields_;
};

// ---- protocol helpers --------------------------------------------------------------

inline uint64_t get_u64(const Json &v, std::string_view key, uint64_t fallback = 0) {
  const Json *x = v.get(key);
  if (!x || !x->is_number()) return fallback;
  int64_t n = x->as_int(-1);
  return n < 0 ? fallback : static_cast<uint64_t>(n);
}

struct StreamInfo {
  uint32_t id = 0;
  uint32_t chunk_bytes = 65536;
  uint32_t window = 4;
  uint32_t credit = 0;
  uint32_t seq = 0;         // output: next send seq; input: next expected seq
  bool input = false;
  bool sender_done = false;
  bool closed = false;
  bool close_sent = false;
  bool close_acked = false;
  std::string bytes;       // whole-result $bytes payload
  size_t offset = 0;
  std::function<bool(std::string &, bool &)> producer;
  std::function<void(std::string_view, bool)> on_chunk;
  std::function<void(const std::string &)> on_close;
  void produce(std::function<bool(std::string &, bool &)> fn) { producer = std::move(fn); }
};

class Sidecar;

struct Call {
  Sidecar *owner = nullptr;
  uint64_t id = 0;
  std::string op;
  Json args;
  std::string body;
  bool body_done = true;
  bool cancelled = false;
  bool result_sent = false;
  bool deferred = false;
  bool handler_done = false;
  bool invoked = false;
  std::map<std::string, StreamInfo> inputs;
  std::map<std::string, StreamInfo> outputs;
  std::string response;
  Json value;
  std::string error_code, error_message;
  bool has_value = false;
  bool has_error = false;
  bool has_bytes = false;

  StreamInfo *output(const std::string &port) {
    auto it = outputs.find(port);
    return it == outputs.end() ? nullptr : &it->second;
  }
  bool produce(const std::string &port, std::function<bool(std::string &, bool &)> fn) {
    StreamInfo *s = output(port);
    if (!s) return false;
    s->producer = std::move(fn);
    return true;
  }
  void emit(const std::string &name, const Json &payload);
  // Deferred calls stay live after the handler returns; they send their one
  // result when ok/bytes/fail is called later (for example from an input
  // stream callback).
  void defer() { deferred = true; }
  bool on_input(const std::string &port, std::function<void(std::string_view, bool)> fn) {
    auto it = inputs.find(port);
    if (it == inputs.end()) return false;
    it->second.on_chunk = std::move(fn);
    return true;
  }
  bool on_input_close(const std::string &port, std::function<void(const std::string &)> fn) {
    auto it = inputs.find(port);
    if (it == inputs.end()) return false;
    it->second.on_close = std::move(fn);
    return true;
  }
  bool close_input(const std::string &port, const std::string &code = "E_CANCELLED");
  void ok(Json result);
  void ok();
  void bytes(std::string data);
  void fail(std::string code, std::string message);
};

class Sidecar {
 public:
  using Handler = std::function<void(Call &)>;

  Sidecar(std::string plugin, std::string version, std::vector<std::string> ops)
      : plugin_(std::move(plugin)), version_(std::move(version)), ops_(std::move(ops)) {
    std::sort(ops_.begin(), ops_.end());
  }

  // Marks a top-level params port as an input stream (JS -> sidecar). Other
  // stream ports, plus the reserved $body, keep their defaults.
  Sidecar &input_port(std::string op, std::string port) {
    input_ports_[std::move(op)].insert(std::move(port));
    return *this;
  }

  int run(const Handler &handler) {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (!handshake()) return 1;
    handler_ = handler;
    std::vector<Frame> deferred;
    for (;;) {
      Frame f;
      if (!next_frame(f, deferred)) return exiting_ ? 0 : 1;
      if (exiting_) return 0;
      if (!handle_frame(f, deferred)) return 1;
      pump();
    }
  }

  bool send_control(const Json &v) { return write_frame(kKindControl, 0, 0, 0, v.dump()); }
  bool send_binary(StreamInfo &s, const std::string &data, bool last) {
    return write_frame(kKindBinary, last ? kFlagLast : 0, s.id, s.seq++, data);
  }

 private:
  bool handshake() {
    Frame f;
    if (!read_frame(f) || f.kind != kKindControl) return false;
    Json hello;
    if (!Json::parse(f.payload, hello)) return false;
    const Json *proto = hello.get("protocol");
    if (!proto || !proto->is_number()) return false;
    Json welcome = Json::object();
    welcome.set("k", Json::string("welcome"));
    welcome.set("protocol", Json::number(proto->as_int()));
    welcome.set("plugin", Json::string(plugin_));
    welcome.set("pluginVersion", Json::string(version_));
    Json arr = Json::array();
    for (const auto &op : ops_) arr.push(Json::string(op));
    welcome.set("ops", std::move(arr));
    return send_control(welcome);
  }

  bool next_frame(Frame &f, std::vector<Frame> &deferred) {
    if (!deferred.empty()) {
      f = std::move(deferred.back());
      deferred.pop_back();
      return true;
    }
    return read_frame(f);
  }

  void send_result_control(Call &c, Json value, bool include_value) {
    Json r = Json::object();
    r.set("k", Json::string("result"));
    r.set("id", Json::number(static_cast<int64_t>(c.id)));
    r.set("ok", Json::boolean(true));
    if (include_value) r.set("value", std::move(value));
    send_control(r);
    c.result_sent = true;
  }

  void send_error_result(Call &c, const std::string &code, const std::string &message) {
    Json err = Json::object();
    err.set("code", Json::string(code));
    err.set("message", Json::string(message));
    Json r = Json::object();
    r.set("k", Json::string("result"));
    r.set("id", Json::number(static_cast<int64_t>(c.id)));
    r.set("ok", Json::boolean(false));
    r.set("error", std::move(err));
    send_control(r);
    c.result_sent = true;
  }

  void finish_call(Call &c) {
    if (c.result_sent) return;
    if (c.has_error) {
      send_error_result(c, c.error_code, c.error_message);
      for (auto &kv : c.outputs) kv.second.closed = true;
      return;
    }
    if (c.has_bytes) {
      StreamInfo *s = c.output("$bytes");
      if (!s) {
        send_error_result(c, "E_INTERNAL", "bytes result has no $bytes stream");
        for (auto &kv : c.outputs) kv.second.closed = true;
        return;
      }
      auto shared = std::make_shared<std::string>(std::move(c.response));
      StreamInfo *sp = s;
      sp->producer = [shared, sp](std::string &chunk, bool &last) {
        if (sp->offset >= shared->size()) return false;
        size_t n = std::min<size_t>(sp->chunk_bytes, shared->size() - sp->offset);
        chunk.assign(shared->data() + sp->offset, n);
        sp->offset += n;
        last = sp->offset >= shared->size();
        return true;
      };
      if (shared->empty()) {
        send_binary(*s, "", true);
        s->sender_done = true;
        send_result_control(c, Json(), false);
      }
      return;
    }
    send_result_control(c, c.has_value ? c.value : Json(), c.has_value);
  }

  void pump() {
    for (auto it = calls_.begin(); it != calls_.end();) {
      Call &c = it->second;
      if (c.cancelled) { it = calls_.erase(it); continue; }
      if (!c.result_sent && !c.has_bytes) { ++it; continue; }
      bool all_done = true;
      for (auto &kv : c.outputs) {
        StreamInfo &s = kv.second;
        bool bytes_port = kv.first == "$bytes";
        if (s.closed || s.sender_done) continue;
        while (s.credit > 0 && !s.closed && !s.sender_done) {
          std::string chunk;
          bool last = false;
          bool have = false;
          if (s.producer) {
            have = s.producer(chunk, last);
          } else if (!bytes_port) {
            last = true;
            have = true;
          }
          if (!have) {
            if (bytes_port) break;
            chunk.clear();
            last = true;
          }
          if (chunk.size() > s.chunk_bytes) chunk.resize(s.chunk_bytes);
          if (!send_binary(s, chunk, last)) {
            exiting_ = true;
            return;
          }
          s.credit--;
          if (last) s.sender_done = true;
          if (bytes_port && last) send_result_control(c, Json(), false);
        }
        if (!s.closed && !s.sender_done) all_done = false;
      }
      bool inputs_open = false;
      for (auto &kv : c.inputs)
        if (!kv.second.closed && !kv.second.sender_done) inputs_open = true;
      if (c.result_sent && all_done && !inputs_open) it = calls_.erase(it);
      else ++it;
    }
  }

  bool handle_frame(Frame &f, std::vector<Frame> &deferred) {
    if (f.kind == kKindBinary) return handle_binary(f);
    Json msg;
    if (!Json::parse(f.payload, msg) || !msg.is_object()) return false;
    const Json *kv = msg.get("k");
    if (!kv || !kv->is_string()) return false;
    const std::string &k = kv->text();
    if (k == "call") {
      uint64_t id = get_u64(msg, "id");
      const Json *op = msg.get("op");
      if (!id || !op || !op->is_string()) return false;
      Call c;
      c.owner = this;
      c.id = id;
      c.op = op->text();
      if (const Json *args = msg.get("args")) c.args = *args;
      if (const Json *streams = msg.get("streams"); streams && streams->is_object()) {
        for (const auto &sf : streams->fields()) {
          if (!sf.second.is_object()) continue;
          StreamInfo s;
          s.id = static_cast<uint32_t>(get_u64(sf.second, "id"));
          s.chunk_bytes = static_cast<uint32_t>(get_u64(sf.second, "chunkBytes", 65536));
          s.window = static_cast<uint32_t>(get_u64(sf.second, "window", 4));
          if (s.id == 0) continue;
          bool named_input = false;
          auto iit = input_ports_.find(c.op);
          if (iit != input_ports_.end() && iit->second.count(sf.first)) named_input = true;
          if (sf.first == "$body" || named_input) {
            s.input = true;
            if (sf.first == "$body") c.body_done = false;
            c.inputs.emplace(sf.first, std::move(s));
          } else {
            s.credit = s.window;
            c.outputs.emplace(sf.first, std::move(s));
          }
        }
      }
      auto inserted = calls_.emplace(id, std::move(c));
      Call &stored = inserted.first->second;
      if (stored.body_done && handler_ && !stored.invoked) invoke(stored);
      return true;
    }
    if (k == "cancel") {
      uint64_t id = get_u64(msg, "id");
      auto it = calls_.find(id);
      if (it != calls_.end()) {
        Call &c = it->second;
        c.cancelled = true;
        if (!c.result_sent) {
          // Active call: the supervisor keeps a result tombstone until the
          // sidecar's one terminal result arrives.
          send_error_result(c, "E_CANCELLED", "cancelled");
        }
        // Streaming context (result already sent): stop and drop it without
        // a second result frame.
        calls_.erase(it);
      }
      return true;
    }
    if (k == "stream-credit") {
      uint64_t sid = get_u64(msg, "stream");
      uint64_t n = get_u64(msg, "n");
      for (auto &ckv : calls_) {
        for (auto &skv : ckv.second.outputs) {
          if (skv.second.id == static_cast<uint32_t>(sid)) {
            skv.second.credit += static_cast<uint32_t>(n);
            return true;
          }
        }
      }
      return true;
    }
    if (k == "stream-close") {
      uint64_t sid = get_u64(msg, "stream");
      const Json *code = msg.get("code");
      Json codev = code && code->is_string() ? *code : Json::string("E_CANCELLED");
      for (auto &ckv : calls_) {
        for (auto &skv : ckv.second.outputs) {
          if (skv.second.id != static_cast<uint32_t>(sid)) continue;
          skv.second.closed = true;
          Json ack = Json::object();
          ack.set("k", Json::string("stream-close"));
          ack.set("stream", Json::number(static_cast<int64_t>(sid)));
          ack.set("code", codev);
          send_control(ack);
          return true;
        }
        for (auto &ikv : ckv.second.inputs) {
          if (ikv.second.id != static_cast<uint32_t>(sid)) continue;
          if (ikv.second.close_sent) {
            ikv.second.close_acked = true;
            ikv.second.closed = true;
            return true;
          }
          if (ikv.second.closed) return true;
          ikv.second.closed = true;
          ikv.second.sender_done = true;
          Json ack = Json::object();
          ack.set("k", Json::string("stream-close"));
          ack.set("stream", Json::number(static_cast<int64_t>(sid)));
          ack.set("code", codev);
          send_control(ack);
          if (ikv.second.on_close) ikv.second.on_close(codev.text());
          return true;
        }
      }
      return true;
    }
    if (k == "shutdown") {
      exiting_ = true;
      return true;
    }
    (void)deferred;
    return false;
  }

  void invoke(Call &c) {
    if (!handler_ || c.invoked) return;
    c.invoked = true;
    handler_(c);
    c.handler_done = true;
    // A deferred handler may still set an immediate result (or fail) before
    // returning; send that one terminal result instead of waiting forever.
    if (!c.deferred || c.has_value || c.has_error || c.has_bytes) finish_call(c);
  }

  bool handle_binary(const Frame &f) {
    for (auto &ckv : calls_) {
      Call &c = ckv.second;
      for (auto &ikv : c.inputs) {
        StreamInfo &s = ikv.second;
        if (s.id != f.stream) continue;
        if (s.closed) return true;  // frames in flight before close are discarded
        if (f.seq != s.seq) return false;
        s.seq++;
        bool last = (f.flags & kFlagLast) != 0;
        if (last) s.sender_done = true;
        if (s.on_chunk) {
          s.on_chunk(std::string_view(f.payload), last);
        } else {
          c.body.append(f.payload);
          if (last) c.body_done = true;
        }
        if (!last && !s.closed) {
          Json cr = Json::object();
          cr.set("k", Json::string("stream-credit"));
          cr.set("stream", Json::number(static_cast<int64_t>(f.stream)));
          cr.set("n", Json::number(1));
          send_control(cr);
        }
        if (!s.on_chunk && c.body_done && !c.invoked) invoke(c);
        return true;
      }
    }
    return true;
  }

 private:
  friend struct Call;
  std::string plugin_, version_;
  std::vector<std::string> ops_;
  std::map<std::string, std::set<std::string>> input_ports_;
  std::map<uint64_t, Call> calls_;
  bool exiting_ = false;
  Handler handler_;
};

inline bool Call::close_input(const std::string &port, const std::string &code) {
  auto it = inputs.find(port);
  if (it == inputs.end() || it->second.closed || !owner) return false;
  StreamInfo &s = it->second;
  s.closed = true;
  s.sender_done = true;
  s.close_sent = true;
  Json sc = Json::object();
  sc.set("k", Json::string("stream-close"));
  sc.set("stream", Json::number(static_cast<int64_t>(s.id)));
  sc.set("code", Json::string(code));
  owner->send_control(sc);
  return true;
}

inline void Call::ok(Json result) {
  value = std::move(result);
  has_value = true;
  has_error = false;
  if (owner && deferred && handler_done && !result_sent) owner->finish_call(*this);
}
inline void Call::ok() {
  value = Json();
  has_value = true;
  has_error = false;
  if (owner && deferred && handler_done && !result_sent) owner->finish_call(*this);
}
inline void Call::bytes(std::string data) {
  response = std::move(data);
  has_bytes = true;
  has_error = false;
  if (owner && deferred && handler_done && !result_sent) owner->finish_call(*this);
}
inline void Call::fail(std::string code, std::string message) {
  error_code = std::move(code);
  error_message = std::move(message);
  has_error = true;
  if (owner && deferred && handler_done && !result_sent) owner->finish_call(*this);
}

inline void Call::emit(const std::string &name, const Json &payload) {
  if (!owner) return;
  Json e = Json::object();
  e.set("k", Json::string("event"));
  e.set("call", Json::number(static_cast<int64_t>(id)));
  e.set("name", Json::string(name));
  e.set("payload", payload);
  owner->send_control(e);
}

}  // namespace tureen::sidecar_sdk
