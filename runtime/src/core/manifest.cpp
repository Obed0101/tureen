// tureen.json parsing for the runtime and the CLI.
#include "manifest.h"

#include <array>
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

bool valid_plugin_name(std::string_view name) {
  if (name.empty() || name.size() > 32 || name[0] < 'a' || name[0] > 'z') return false;
  for (char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  static constexpr std::array kReserved = {
      "app", "window", "event", "path", "os", "fs", "dialog", "clipboard", "shell",
      "notification", "menu", "tray", "shortcut", "process", "http", "websocket",
      "store", "sql", "deeplink", "dragdrop", "updater", "log", "devbridge", "tureen"};
  for (const char *r : kReserved)
    if (name == r) return false;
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

bool get_bool(const json::Value &v, const std::string &where, bool &out, std::string &error) {
  if (!v.is_bool()) {
    error = where + ": expected true or false";
    return false;
  }
  out = v.as_bool();
  return true;
}

bool get_color(const json::Value &v, const std::string &where, std::string &out, std::string &error) {
  if (!v.is_string() || !ops::check_format("color", v.text())) {
    error = where + ": expected a color such as #1e1e1e or #1e1e1eff";
    return false;
  }
  out = v.text();
  return true;
}

// macOS traffic lights: an object with exactly the integer keys x and y.
bool get_traffic_light_position(const json::Value &v, const std::string &where, int &x, int &y, std::string &error) {
  if (!v.is_object()) {
    error = where + ": expected an object with integer x and y";
    return false;
  }
  for (const auto &f : v.fields())
    if (f.first != "x" && f.first != "y") {
      error = where + "." + f.first + ": unknown key";
      return false;
    }
  const json::Value *xv = v.get("x");
  const json::Value *yv = v.get("y");
  if (!xv) {
    error = where + ".x: required";
    return false;
  }
  if (!yv) {
    error = where + ".y: required";
    return false;
  }
  return get_int(*xv, where + ".x", 0, 1024, x, error) && get_int(*yv, where + ".y", 0, 1024, y, error);
}

// LSMinimumSystemVersion: one or more dot-separated numbers ("13", "13.0").
bool valid_system_version(std::string_view v) {
  if (v.empty() || v.size() > 16 || v[0] < '0' || v[0] > '9') return false;
  bool after_dot = false;
  for (char c : v) {
    if (c == '.') {
      if (after_dot) return false;  // empty segment
      after_dot = true;
    } else if (c >= '0' && c <= '9') {
      after_dot = false;
    } else {
      return false;
    }
  }
  return !after_dot;
}

// A bundle entry: a project-relative file or directory, never "." (which
// would copy the whole project, including the build directory).
bool get_bundle_path(const json::Value &v, const std::string &where, std::string &out, std::string &error) {
  if (!get_string(v, where, out, error, 512)) return false;
  if (out == "." || !valid_project_path(out)) {
    error = where + ": expected a file or directory inside the project";
    return false;
  }
  return true;
}

bool get_bundle_list(const json::Value &v, const std::string &where, std::vector<std::string> &out, std::string &error) {
  if (!v.is_array()) {
    error = where + ": expected an array of paths";
    return false;
  }
  if (v.items().size() > 256) {
    error = where + ": at most 256 entries";
    return false;
  }
  for (size_t i = 0; i < v.items().size(); i++) {
    std::string p;
    if (!get_bundle_path(v.items()[i], where + "[" + std::to_string(i) + "]", p, error)) return false;
    out.push_back(std::move(p));
  }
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
  std::vector<std::string> plugin_names;
  // Parse plugins first so capabilities may name declared plugin permissions
  // (<plugin>:*). The exact permission set is validated once plugin ops load.
  if (const json::Value *pv = pr.value.get("plugins")) {
    if (!pv->is_object()) {
      error = "plugins: expected an object";
      return std::nullopt;
    }
    for (const auto &kv : pv->fields()) {
      const std::string &name = kv.first;
      std::string where = "plugins." + name;
      if (!valid_plugin_name(name)) {
        error = where + ": expected a lowercase plugin name that is not a core module";
        return std::nullopt;
      }
      if (!kv.second.is_object()) {
        error = where + ": expected an object with a path";
        return std::nullopt;
      }
      PluginSpec ps;
      ps.name = name;
      bool has_path = false;
      for (const auto &f : kv.second.fields()) {
        std::string w = where + "." + f.first;
        if (f.first == "path") {
          std::string path;
          if (!get_string(f.second, w, path, error, 512)) return std::nullopt;
          if (path == "." || !valid_project_path(path)) {
            error = w + ": expected a project-relative directory inside the project";
            return std::nullopt;
          }
          ps.path = std::move(path);
          has_path = true;
        } else if (f.first == "start") {
          if (!f.second.is_string() || (f.second.text() != "lazy" && f.second.text() != "eager")) {
            error = w + ": expected \"lazy\" or \"eager\"";
            return std::nullopt;
          }
          ps.start = f.second.text();
        } else {
          error = w + ": unknown key";
          return std::nullopt;
        }
      }
      if (!has_path) {
        error = where + ".path: required";
        return std::nullopt;
      }
      plugin_names.push_back(name);
      m.plugins.push_back(std::move(ps));
    }
    m.has_plugins = !m.plugins.empty();
  }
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
          } else if (f.first == "minWidth") {
            if (!get_int(f.second, w, 0, 16384, s.min_width, error)) return std::nullopt;
          } else if (f.first == "minHeight") {
            if (!get_int(f.second, w, 0, 16384, s.min_height, error)) return std::nullopt;
          } else if (f.first == "visible") {
            if (!get_bool(f.second, w, s.visible, error)) return std::nullopt;
          } else if (f.first == "center") {
            if (!get_bool(f.second, w, s.center, error)) return std::nullopt;
          } else if (f.first == "backgroundColor") {
            if (!get_color(f.second, w, s.background_color, error)) return std::nullopt;
          } else if (f.first == "titleBarStyle") {
            if (!f.second.is_string()) {
              error = w + ": expected \"visible\", \"hidden\" or \"overlay\"";
              return std::nullopt;
            }
            const std::string &t = f.second.text();
            if (t == "visible") s.title_bar_style = TitleBarStyle::Visible;
            else if (t == "hidden") s.title_bar_style = TitleBarStyle::Hidden;
            else if (t == "overlay") s.title_bar_style = TitleBarStyle::Overlay;
            else {
              error = w + ": expected \"visible\", \"hidden\" or \"overlay\"";
              return std::nullopt;
            }
          } else if (f.first == "hiddenTitle") {
            if (!get_bool(f.second, w, s.hidden_title, error)) return std::nullopt;
          } else if (f.first == "theme") {
            if (!f.second.is_string()) {
              error = w + ": expected \"system\", \"light\" or \"dark\"";
              return std::nullopt;
            }
            const std::string &t = f.second.text();
            if (t == "system") s.theme = WindowTheme::System;
            else if (t == "light") s.theme = WindowTheme::Light;
            else if (t == "dark") s.theme = WindowTheme::Dark;
            else {
              error = w + ": expected \"system\", \"light\" or \"dark\"";
              return std::nullopt;
            }
          } else if (f.first == "state") {
            if (!get_bool(f.second, w, s.state, error)) return std::nullopt;
          } else if (f.first == "preventOverflow") {
            if (!get_bool(f.second, w, s.prevent_overflow, error)) return std::nullopt;
          } else if (f.first == "trafficLightPosition") {
            if (!get_traffic_light_position(f.second, w, s.traffic_light_x, s.traffic_light_y, error))
              return std::nullopt;
            s.has_traffic_light_position = true;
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
      auto caps = policy::parse_capabilities(v, error, &plugin_names);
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
    } else if (k == "bundle") {
      if (!v.is_object()) {
        error = "bundle: expected an object";
        return std::nullopt;
      }
      for (const auto &f : v.fields()) {
        std::string w = "bundle." + f.first;
        if (f.first == "externalBin") {
          if (!get_bundle_list(f.second, w, m.bundle.external_bin, error)) return std::nullopt;
        } else if (f.first == "resources") {
          if (!get_bundle_list(f.second, w, m.bundle.resources, error)) return std::nullopt;
        } else if (f.first == "icon") {
          if (!get_bundle_path(f.second, w, m.bundle.icon, error)) return std::nullopt;
          if (m.bundle.icon.size() < 5 || m.bundle.icon.compare(m.bundle.icon.size() - 5, 5, ".icns") != 0) {
            error = w + ": expected a .icns file";
            return std::nullopt;
          }
        } else if (f.first == "copyright") {
          if (!get_string(f.second, w, m.bundle.copyright, error, 512)) return std::nullopt;
          for (char c : m.bundle.copyright)
            if (c == '\r' || c == '\n' || c == '\0') {
              error = w + ": must be a single line";
              return std::nullopt;
            }
        } else if (f.first == "macos") {
          if (!f.second.is_object()) {
            error = w + ": expected an object";
            return std::nullopt;
          }
          for (const auto &g : f.second.fields()) {
            std::string wm = w + "." + g.first;
            if (g.first == "minimumSystemVersion") {
              if (!get_string(g.second, wm, m.bundle.macos.minimum_system_version, error, 16)) return std::nullopt;
              if (!valid_system_version(m.bundle.macos.minimum_system_version)) {
                error = wm + ": expected a version such as 13.0";
                return std::nullopt;
              }
            } else if (g.first == "category") {
              if (!get_string(g.second, wm, m.bundle.macos.category, error, 256)) return std::nullopt;
              for (char c : m.bundle.macos.category)
                if (static_cast<unsigned char>(c) < 0x20) {
                  error = wm + ": expected a single line";
                  return std::nullopt;
                }
            } else {
              error = wm + ": unknown key";
              return std::nullopt;
            }
          }
        } else {
          error = w + ": unknown key";
          return std::nullopt;
        }
      }
    } else if (k == "plugins") {
      // Parsed above before capabilities so plugin permissions can resolve.
    } else {
      error = k + ": unknown key";
      return std::nullopt;
    }
  }
  return m;
}

}  // namespace tureen
