#pragma once
#include "session.h"
namespace tureen::cli {
inline std::optional<std::vector<unsigned char>> decode_screenshot(const std::string &in) {
  std::vector<unsigned char> out;
  uint32_t acc = 0;
  int bits = 0;
  for (char c : in) {
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else if (c == '=') break;
    else return std::nullopt;
    acc = (acc << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<unsigned char>((acc >> bits) & 0xff));
    }
  }
  return out;
}

inline std::optional<SessionInfo> parse_session_info(std::string_view text) {
  auto pr = json::parse(text, json::Limits{1u << 16});
  if (!pr.ok() || !pr.value.is_object()) return std::nullopt;
  const json::Value &v = pr.value;
  auto str = [&](const char *k) {
    const json::Value *x = v.get(k);
    return x && x->is_string() ? x->text() : std::string();
  };
  auto num = [&](const char *k) {
    const json::Value *x = v.get(k);
    return x && x->is_number() ? x->as_int().value_or(0) : 0;
  };
  SessionInfo s;
  s.id = str("session");
  s.project = str("project");
  s.socket = str("socket");
  s.url = str("url");
  s.mode = str("mode");
  s.pid = num("pid");
  s.started_ms = num("startedMs");
  if (s.id.empty() || s.socket.empty() || s.pid <= 0) return std::nullopt;
  return s;
}

inline std::optional<json::Value> parse_session_reply(std::string_view buf, Error &err) {
  size_t nl = buf.find('\n');
  json::Limits lim;
  lim.max_bytes = 64u << 20;
  auto pr = nl == std::string::npos ? json::ParseResult{json::ParseError::Syntax, {}} : json::parse(buf.substr(0, nl), lim);
  if (!pr.ok() || !pr.value.is_object()) {
    err = {"E_SESSION_UNAVAILABLE", "session sent no valid reply", "", kUnavailable};
    return std::nullopt;
  }
  const json::Value *ok = pr.value.get("ok");
  if (ok && ok->is_bool() && ok->as_bool()) {
    const json::Value *v = pr.value.get("value");
    return v ? *v : json::Value();
  }
  const json::Value *e = pr.value.get("error");
  const json::Value *c = e ? e->get("code") : nullptr;
  const json::Value *m = e ? e->get("message") : nullptr;
  err.code = c && c->is_string() ? c->text() : "E_INTERNAL";
  err.message = m && m->is_string() ? m->text() : "request failed";
  err.fix.clear();
  err.exit = err.code == "E_PERMISSION_DENIED" ? kPermission : err.code == "E_RUNTIME_GONE" ? kUnavailable : kFailure;
  return std::nullopt;
}
}  // namespace tureen::cli
