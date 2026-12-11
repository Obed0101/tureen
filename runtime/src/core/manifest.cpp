// tureen.json parsing for the runtime and the CLI.
#include "manifest.h"

#include <cctype>

namespace tureen {

std::optional<std::string> strip_jsonc(std::string_view t) {
  std::string out;
  out.reserve(t.size());
  bool in_string = false;
  for (size_t i = 0; i < t.size(); i++) {
    char c = t[i];
    if (in_string) {
      out.push_back(c);
      if (c == '\\' && i + 1 < t.size()) {
        out.push_back(t[++i]);
      } else if (c == '"') {
        in_string = false;
      }
      continue;
    }
    if (c == '"') {
      in_string = true;
      out.push_back(c);
    } else if (c == '/' && i + 1 < t.size() && t[i + 1] == '/') {
      while (i < t.size() && t[i] != '\n') i++;
      out.push_back('\n');
    } else if (c == '/' && i + 1 < t.size() && t[i + 1] == '*') {
      size_t end = t.find("*/", i + 2);
      if (end == std::string_view::npos) return std::nullopt;
      out.push_back(' ');  // keep tokens apart
      i = end + 1;
    } else {
      out.push_back(c);
    }
  }
  return out;
}

bool valid_app_id(std::string_view id) {
  if (id.empty() || id.size() > 128) return false;
  int segments = 0;
  bool start = true;
  for (char c : id) {
    if (c == '.') {
      if (start) return false;
      start = true;
      continue;
    }
    bool letter = std::isalpha(static_cast<unsigned char>(c)) != 0;
    bool ok = letter || std::isdigit(static_cast<unsigned char>(c)) || c == '-';
    if (!ok || (start && !letter)) return false;
    if (start) segments++;
    start = false;
  }
  return !start && segments >= 2;
}

bool valid_project_path(std::string_view p) {
  if (p == ".") return true;
  if (p.empty() || p.size() > 512 || p[0] == '/' || p[0] == '\\') return false;
  if (p.size() > 1 && p[1] == ':') return false;
  size_t start = 0;
  while (start <= p.size()) {
    size_t end = p.find_first_of("/\\", start);
    if (end == std::string_view::npos) end = p.size();
    std::string_view seg = p.substr(start, end - start);
    if (seg.empty() || seg == "." || seg == "..") return false;
    for (char c : seg)
      if (static_cast<unsigned char>(c) < 0x20) return false;
    start = end + 1;
  }
  return true;
}

bool valid_dev_url(std::string_view u) {
  for (std::string_view h : {std::string_view("http://127.0.0.1:"), std::string_view("http://localhost:"),
                             std::string_view("http://[::1]:")}) {
    if (u.substr(0, h.size()) != h) continue;
    std::string_view rest = u.substr(h.size());
    size_t digits = 0;
    while (digits < rest.size() && rest[digits] >= '0' && rest[digits] <= '9') digits++;
    if (digits == 0 || digits > 5) return false;
    rest = rest.substr(digits);
    if (rest.empty()) return true;
    if (rest[0] != '/') return false;
    for (char c : rest)
      if (static_cast<unsigned char>(c) <= 0x20 || c == '\\' || c == '#') return false;
    return true;
  }
  return false;
}

namespace {

bool get_string(const json::Value &v, const std::string &where, std::string &out, std::string &error, size_t max = 1024) {
  if (!v.is_string() || v.text().empty() || v.text().size() > max) {
    error = where + ": expected a non-empty string";
    return false;
  }
  out = v.text();
  return true;
}

bool get_int(const json::Value &v, const std::string &where, int lo, int hi, int &out, std::string &error) {
  auto n = v.is_number() ? v.as_int() : std::nullopt;
  if (!n || *n < lo || *n > hi) {
    error = where + ": expected an integer from " + std::to_string(lo) + " to " + std::to_string(hi);
    return false;
  }
  out = static_cast<int>(*n);
  return true;
}

}  // namespace

std::optional<Manifest> parse_manifest(std::string_view text, std::string &error) {
  auto stripped = strip_jsonc(text);
  if (!stripped) {
    error = "tureen.json: unterminated comment";
    return std::nullopt;
  }
  json::Limits lim;
  lim.max_bytes = 4u << 20;
  auto pr = json::parse(*stripped, lim);
  if (!pr.ok()) {
    error = pr.error == json::ParseError::DuplicateKey ? "tureen.json: duplicate key" : "tureen.json: not valid JSON";
    return std::nullopt;
  }
  if (!pr.value.is_object()) {
    error = "tureen.json: expected an object";
    return std::nullopt;
  }
  Manifest m;
  for (const auto &kv : pr.value.fields()) {
    const std::string &k = kv.first;
    const json::Value &v = kv.second;
    if (k == "$schema") {
      if (!v.is_string()) {
        error = "$schema: expected a string";
        return std::nullopt;
      }
    } else if (k == "app") {
      if (!v.is_object()) {
        error = "app: expected an object";
        return std::nullopt;
      }
      for (const auto &a : v.fields()) {
        std::string w = "app." + a.first;
        if (a.first == "id") {
          if (!get_string(a.second, w, m.app.id, error, 128)) return std::nullopt;
          if (!valid_app_id(m.app.id)) {
            error = w + ": expected a reverse-DNS id such as com.example.notes";
            return std::nullopt;
          }
        } else if (a.first == "name") {
          if (!get_string(a.second, w, m.app.name, error)) return std::nullopt;
        } else if (a.first == "version") {
          if (!get_string(a.second, w, m.app.version, error, 64)) return std::nullopt;
        } else {
          error = w + ": unknown key";
          return std::nullopt;
        }
      }
    } else if (k == "windows") {
      if (!v.is_array()) {
        error = "windows: expected an array";
        return std::nullopt;
      }
      for (size_t i = 0; i < v.items().size(); i++) {
        const json::Value &x = v.items()[i];
        std::string where = "windows[" + std::to_string(i) + "]";
        if (!x.is_object()) {
          error = where + ": expected an object";
          return std::nullopt;
        }
        WindowSpec s;
        for (const auto &f : x.fields()) {
          std::string w = where + "." + f.first;
          if (f.first == "label") {
            if (!get_string(f.second, w, s.label, error, 64)) return std::nullopt;
            if (!ops::check_format("window-label", s.label)) {
              error = w + ": expected 1-64 characters of [A-Za-z0-9_-]";
              return std::nullopt;
            }
          } else if (f.first == "title") {
            if (!get_string(f.second, w, s.title, error)) return std::nullopt;
          } else if (f.first == "url") {
            if (!get_string(f.second, w, s.url, error, 2048)) return std::nullopt;
            if (!ops::check_format("app-url", s.url)) {
              error = w + ": expected a path inside the app such as /index.html";
              return std::nullopt;
            }
          } else if (f.first == "width") {
            if (!get_int(f.second, w, 100, 16384, s.width, error)) return std::nullopt;
          } else if (f.first == "height") {
            if (!get_int(f.second, w, 100, 16384, s.height, error)) return std::nullopt;
          } else if (f.first == "visible") {
            if (!f.second.is_bool()) {
              error = w + ": expected true or false";
              return std::nullopt;
            }
            s.visible = f.second.as_bool();
          } else {
            error = w + ": unknown key";
            return std::nullopt;
          }
        }
        if (s.label.empty()) {
          error = where + ".label: required";
          return std::nullopt;
        }
        for (const auto &o : m.windows)
          if (o.label == s.label) {
            error = where + ".label: duplicate \"" + s.label + "\"";
            return std::nullopt;
          }
        m.windows.push_back(std::move(s));
      }
    } else if (k == "capabilities") {
      auto caps = policy::parse_capabilities(v, error);
      if (!caps) return std::nullopt;
      m.capabilities = std::move(*caps);
    } else if (k == "security") {
      if (!v.is_object()) {
        error = "security: expected an object";
        return std::nullopt;
      }
      for (const auto &s : v.fields()) {
        if (s.first == "csp") {
          std::string csp;
          if (!get_string(s.second, "security.csp", csp, error, 8192)) return std::nullopt;
          for (char c : csp)
            if (c == '\r' || c == '\n') {
              error = "security.csp: must be a single line";
              return std::nullopt;
            }
          m.csp = csp;
        } else {
          error = "security." + s.first + ": unknown key";
          return std::nullopt;
        }
      }
    } else if (k == "frontend") {
      if (!v.is_object()) {
        error = "frontend: expected an object";
        return std::nullopt;
      }
      for (const auto &f : v.fields()) {
        std::string w = "frontend." + f.first;
        if (f.first == "root") {
          if (!get_string(f.second, w, m.frontend.root, error, 512)) return std::nullopt;
          if (!valid_project_path(m.frontend.root)) {
            error = w + ": expected a relative path inside the project";
            return std::nullopt;
          }
        } else if (f.first == "devServer") {
          if (!get_string(f.second, w, m.frontend.dev_server, error, 16)) return std::nullopt;
          if (m.frontend.dev_server != "auto" && m.frontend.dev_server != "vite" && m.frontend.dev_server != "none") {
            error = w + ": expected \"auto\", \"vite\" or \"none\"";
            return std::nullopt;
          }
        } else if (f.first == "dist") {
          if (!get_string(f.second, w, m.frontend.dist, error, 512)) return std::nullopt;
          if (!valid_project_path(m.frontend.dist)) {
            error = w + ": expected a relative path inside the project";
            return std::nullopt;
          }
        } else if (f.first == "buildCommand") {
          if (!get_string(f.second, w, m.frontend.build_command, error, 1024)) return std::nullopt;
          for (char c : m.frontend.build_command)
            if (c == '\r' || c == '\n' || c == '\0') {
              error = w + ": must be a single line";
              return std::nullopt;
            }
        } else if (f.first == "devUrl") {
          if (!get_string(f.second, w, m.frontend.dev_url, error, 2048)) return std::nullopt;
          if (!valid_dev_url(m.frontend.dev_url)) {
            error = w + ": expected http://127.0.0.1:<port>, http://localhost:<port> or http://[::1]:<port>";
            return std::nullopt;
          }
        } else {
          error = w + ": unknown key";
          return std::nullopt;
        }
      }
    } else if (k == "modules") {
      if (!v.is_object()) {
        error = k + ": expected an object";
        return std::nullopt;
      }
      m.modules = v;
    } else if (k == "bundle" || k == "plugins") {
      if (!v.is_object()) {
        error = k + ": expected an object";
        return std::nullopt;
      }
      if (k == "plugins") m.has_plugins = !v.fields().empty();
    } else {
      error = k + ": unknown key";
      return std::nullopt;
    }
  }
  return m;
}

}  // namespace tureen
