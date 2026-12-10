// tureen-dev-runtime: the development runtime that `tureen dev` starts
// (specs/devloop/LIVE_RELOAD.md, specs/agents/AGENT_PROTOCOL.md).
//
// Unlike the sample apps it reads tureen.json and the pages from the
// project directory at run time, or loads pages from a loopback dev server.
// It connects as a client to the session socket of `tureen dev` and opens
// no listening socket itself.
//
// Environment (set by `tureen dev`):
//   TUREEN_PROJECT     absolute project directory (required)
//   TUREEN_DEV_SOCKET  Unix socket of the session (required)
//   TUREEN_DEV_TOKEN   session token sent in the hello line (required)
//   TUREEN_DEV_URL     dev server origin and base, e.g. http://127.0.0.1:5173
//
// Protocol: one JSON object per line in both directions.
//   host -> runtime  {"id":n,"op":"windows|page|eval|screenshot|reload|manifest|quit","args":{...}}
//   runtime -> host  {"id":n,"ok":true,"value":...} or {"id":n,"ok":false,"error":{code,message}}
//                    {"type":"hello"|"page"|"window-closed", ...} events
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#if defined(_WIN32)
int main() {
  std::fprintf(stderr, "tureen-dev-runtime: not implemented on Windows yet\n");
  return 4;
}
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "core_modules.h"
#include "std_modules.h"
#include "manifest.h"
#include "runtime.h"
#include "read_beneath.h"
#include "history.h"

extern "C" const unsigned char tureen_dev_bridge_js[];
extern "C" const size_t tureen_dev_bridge_js_len;
extern "C" const unsigned char tureen_test_driver_js[];
extern "C" const size_t tureen_test_driver_js_len;

using tureen::json::Value;
namespace json = tureen::json;

namespace {

std::string base64(const std::string &in) {
  static const char *k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    uint32_t n = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
    out += k[n >> 18];
    out += k[(n >> 12) & 63];
    out += k[(n >> 6) & 63];
    out += k[n & 63];
  }
  if (i + 1 == in.size()) {
    uint32_t n = uint8_t(in[i]) << 16;
    out += k[n >> 18];
    out += k[(n >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    uint32_t n = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
    out += k[n >> 18];
    out += k[(n >> 12) & 63];
    out += k[(n >> 6) & 63];
    out += '=';
  }
  return out;
}

// Resolves symlinks; true if `path` is `root` or inside it.
bool inside(const std::string &root, const std::string &path, std::string &real) {
  char buf[PATH_MAX];
  if (!realpath(path.c_str(), buf)) return false;
  real = buf;
  return real == root || (real.size() > root.size() && real.compare(0, root.size(), root) == 0 && real[root.size()] == '/');
}

class DevHost {
 public:
  tureen::Runtime rt;
  tureen::dev::History history;
  std::string project, socket_path, token, dev_url;
  std::string root;  // realpath of frontend.root
  tureen::Manifest manifest;
  tureen::AppDirs dirs;
  int fd = -1;
  std::mutex write_mu;
  bool reloading = false;
  bool replay = false;
  std::string asset;  // last asset served; the PAL copies it before the next one

  void send(const Value &v) {
    std::string line = json::write(v);
    line += '\n';
    std::lock_guard<std::mutex> lock(write_mu);
    size_t off = 0;
    while (off < line.size()) {
      ssize_t n = ::write(fd, line.data() + off, line.size() - off);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) return;  // the host went away; the reader thread quits
      off += static_cast<size_t>(n);
    }
  }

  void reply(const Value &id, Value value) {
    Value v = Value::object();
    v.set("id", id);
    v.set("ok", Value::boolean(true));
    v.set("value", std::move(value));
    send(v);
  }

  void fail(const Value &id, const char *code, const std::string &message) {
    Value e = Value::object();
    e.set("code", Value::string(code));
    e.set("message", Value::string(message));
    Value v = Value::object();
    v.set("id", id);
    v.set("ok", Value::boolean(false));
    v.set("error", std::move(e));
    send(v);
  }

  void event(const char *type, Value v) {
    v.set("type", Value::string(type));
    send(v);
  }

  bool apply_manifest(const std::string &text, std::string &error) {
    auto m = tureen::parse_manifest(text, error);
    if (!m) return false;
#ifdef TUREEN_PREVIEW_PROFILE
    constexpr std::string_view tiers = TUREEN_PREVIEW_MODULES;
    constexpr std::string_view profile = TUREEN_PREVIEW_PROFILE;
    auto available = [&](const std::string &module) {
      std::string key = "|" + module + ":";
      size_t pos = module.find_first_of("|:") == std::string::npos ? tiers.find(key) : tiers.npos;
      std::string_view tier;
      if (pos != tiers.npos) {
        pos += key.size();
        tier = tiers.substr(pos, tiers.find('|', pos) - pos);
      }
      if (tier == "core" || (tier == "std" && profile != "minimal") || (tier == "opt" && profile == "full")) return true;
      const char *needed = tier == "std" ? "standard or full Preview" : tier == "opt" ? "full Preview" : "a custom dev build";
      error = "Preview (" TUREEN_PREVIEW_PROFILE ") lacks " + module + "; use " + needed;
      return false;
    };
    if (m->has_plugins) {
      error = "native plugins require a custom dev build";
      return false;
    }
    for (const auto &setting : m->modules.fields())
      if (!available(setting.first)) return false;
    for (const auto &cap : m->capabilities) {
      if (!cap.platforms.empty() && std::find(cap.platforms.begin(), cap.platforms.end(), "linux") == cap.platforms.end())
        continue;
      for (const auto &permission : cap.permissions)
        if (!available(permission.substr(0, permission.find(':')))) return false;
    }
#endif
    if (!manifest.app.id.empty() && m->app.id != manifest.app.id) {
      error = "app.id changed: restart tureen dev";
      return false;
    }
    auto config = tureen::parse_module_config(m->modules, error);
    if (!config) {
      error = "modules: " + error;
      return false;
    }
    // The registered modules keep using the first configuration.
    std::string modules_text = tureen::json::write(m->modules);
    if (std_registered && modules_text != modules_seen) {
      error = "modules changed: restart tureen dev";
      return false;
    }
    if (!std_registered) std_ctx.config = std::move(*config);
    modules_seen = modules_text;
    tureen::policy::Policy p;
    p.capabilities = m->capabilities;
    p.variables = tureen::scope_variables(dirs);
#if defined(__APPLE__)
    p.case_insensitive_paths = true;
#endif
    rt.set_policy(std::move(p));
    rt.set_csp(replay ? "default-src 'self'; connect-src 'none'; frame-src 'none'; object-src 'none'; form-action 'none'; worker-src 'none'; base-uri 'none'"
                      : m->csp ? *m->csp : tureen::Runtime::default_csp());
    manifest = std::move(*m);
    return true;
  }

  // Standard modules: registered once, after the first manifest. Never
  // freed: module threads may still use it while the runtime shuts down.
  tureen::StdContext &std_ctx = *new tureen::StdContext;
  std::string modules_seen;
  bool std_registered = false;

  std::string base_url() const { return dev_url.empty() ? std::string("tureen://app") : dev_url; }

  bool open_windows() {
    std::vector<tureen::WindowSpec> specs = manifest.windows;
    if (specs.empty()) {
      tureen::WindowSpec s;
      s.label = "main";
      s.title = manifest.app.name;
      specs.push_back(s);
    }
    for (const auto &s : specs) {
      tureen::WindowOptions o;
      o.label = s.label;
      o.title = s.title.empty() ? manifest.app.name : s.title;
      o.width = s.width;
      o.height = s.height;
      o.url = base_url() + s.url;
      o.devtools = true;
      if (!rt.open_window(o)) return false;
    }
    return true;
  }

  std::optional<uint64_t> target(const Value &args) {
    const Value *w = args.get("window");
    if (w && w->is_string()) return rt.window_by_label(w->text());
    auto all = rt.windows();
    if (all.empty()) return std::nullopt;
    for (const auto &i : all)
      if (i.label == "main") return i.id;
    return all.front().id;
  }

  void handle(const std::string &line) {
    json::Limits lim;
    lim.max_bytes = 8u << 20;
    auto pr = json::parse(line, lim);
    if (!pr.ok() || !pr.value.is_object()) return;
    const Value &msg = pr.value;
    Value id = msg.get("id") ? *msg.get("id") : Value();
    const Value *opv = msg.get("op");
    std::string op = opv && opv->is_string() ? opv->text() : "";
    static const Value kEmpty = Value::object();
    const Value &args = msg.get("args") && msg.get("args")->is_object() ? *msg.get("args") : kEmpty;

    if (op == "ipc" || op == "permissions" || op == "events") {
      auto number = [&](const char *k, int64_t fallback) {
        const auto *v = args.get(k);
        return v ? v->as_int().value_or(fallback) : fallback;
      };
      auto w = args.get("window");
      auto out = history.query(op, w ? w->text() : "", number("since", 0), number("limit", 100));
      if (op == "permissions") {
        Value caps = Value::array();
        for (const auto &c : rt.policy().capabilities) {
          auto item = Value::object();
          item.set("id", Value::string(c.id));
          auto strings = [](const std::vector<std::string> &v) {
            auto a = Value::array();
            for (const auto &s : v) a.push(Value::string(s));
            return a;
          };
          item.set("windows", strings(c.windows));
          item.set("origins", strings(c.origins.empty() ? std::vector<std::string>{"tureen://app"} : c.origins));
          item.set("permissions", strings(c.permissions));
          item.set("deny", strings(c.deny));
          item.set("platforms", strings(c.platforms));
          auto scopes = Value::object();
          for (const auto &[name, rules] : c.scopes) {
            auto s = Value::object();
            s.set("allow", strings(rules.allow));
            s.set("deny", strings(rules.deny));
            // User-picked paths are private even when inspecting a grant.
            s.set("pickedPaths", Value::number(static_cast<int64_t>(rules.exact.size() + rules.trees.size())));
            scopes.set(name, std::move(s));
          }
          item.set("scopes", std::move(scopes));
          item.set("session", Value::boolean(c.session));
          caps.push(std::move(item));
        }
        out.set("capabilities", std::move(caps));
      }
      reply(id, std::move(out));
    } else if (op == "windows") {
      Value list = Value::array();
      for (const auto &i : rt.windows()) {
        Value w = Value::object();
        w.set("label", Value::string(i.label));
        w.set("title", Value::string(i.title));
        w.set("width", Value::number(i.width));
        w.set("height", Value::number(i.height));
        list.push(std::move(w));
      }
      Value v = Value::object();
      v.set("windows", std::move(list));
      reply(id, std::move(v));
    } else if (op == "page") {
      auto w = target(args);
      const Value *pop = args.get("op");
      if (!w) return fail(id, "E_NOT_FOUND", "no such window");
      if (!pop || !pop->is_string()) return fail(id, "E_INVALID_ARGUMENT", "page needs op");
      const Value *pargs = args.get("args");
      std::string js = "window.__tureen_dev&&window.__tureen_dev.run(" + json::write(id) + "," + json::write(*pop) +
                       "," + (pargs ? json::write(*pargs) : std::string("{}")) + ");";
      if (!rt.eval_in_window(*w, js)) fail(id, "E_INTERNAL", "eval failed");
    } else if (op == "eval") {
      auto w = target(args);
      const Value *code = args.get("js");
      if (!w) return fail(id, "E_NOT_FOUND", "no such window");
      if (!code || !code->is_string()) return fail(id, "E_INVALID_ARGUMENT", "eval needs js");
      // The expression is compiled by the engine directly, so the page's
      // CSP does not block it. A syntax error produces no reply; the host
      // times out.
      std::string js = "window.__tureen_dev&&window.__tureen_dev.settle(" + json::write(id) +
                       ",(async()=>(\n" + code->text() + "\n))());";
      if (!rt.eval_in_window(*w, js)) fail(id, "E_INTERNAL", "eval failed");
    } else if (op == "screenshot") {
      auto w = target(args);
      if (!w) return fail(id, "E_NOT_FOUND", "no such window");
      if (!rt.snapshot_window(*w, [this, id](bool ok, std::string png) {
            if (!ok) return fail(id, "E_INTERNAL", "snapshot failed");
            Value v = Value::object();
            v.set("mime", Value::string("image/png"));
            v.set("bytes", Value::number(static_cast<int64_t>(png.size())));
            v.set("base64", Value::string(base64(png)));
            reply(id, std::move(v));
          }))
        fail(id, "E_UNSUPPORTED", "screenshots are not available on this platform");
    } else if (op == "reload") {
      int n = 0;
      for (const auto &i : rt.windows())
        if (rt.eval_in_window(i.id, "location.reload();")) n++;
      Value v = Value::object();
      v.set("windows", Value::number(n));
      reply(id, std::move(v));
    } else if (op == "manifest") {
      // Level 3: re-read tureen.json, then recreate the windows.
      auto text = tureen::read_beneath(project, "tureen.json", 4u << 20);
      std::string error = "cannot read tureen.json";
      if (!text || !apply_manifest(*text, error)) return fail(id, "E_CONFIG", error);
      reloading = true;
      for (const auto &i : rt.windows()) rt.close_window(i.id);
      reloading = false;
      if (!open_windows()) return fail(id, "E_INTERNAL", "cannot reopen windows");
      Value v = Value::object();
      v.set("windows", Value::number(static_cast<int64_t>(rt.windows().size())));
      reply(id, std::move(v));
    } else if (op == "quit") {
      reply(id, Value());
      rt.quit(0);
    } else {
      fail(id, "E_UNSUPPORTED", "unknown op " + op);
    }
  }

  void serve_assets() {
    rt.set_assets([this](std::string_view path) -> std::optional<tureen::AssetFile> {
      std::string p = std::string(path);
      if (p == "/" || p.empty()) p = "/index.html";
      std::string real;
      if (!inside(root, root + p, real)) return std::nullopt;
      auto data = tureen::read_beneath(project, std::filesystem::path(real).lexically_relative(project), 64u << 20);
      if (!data) return std::nullopt;
      asset = std::move(*data);
      return tureen::AssetFile{asset, {}};
    });
  }

  void reader() {
    std::string buf;
    char chunk[65536];
    for (;;) {
      ssize_t n = ::read(fd, chunk, sizeof chunk);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      buf.append(chunk, static_cast<size_t>(n));
      if (buf.size() > (16u << 20)) break;
      size_t nl;
      while ((nl = buf.find('\n')) != std::string::npos) {
        auto *line = new std::pair<DevHost *, std::string>(this, buf.substr(0, nl));
        buf.erase(0, nl + 1);
        if (tureen_pal_post_main(
                [](void *p) {
                  std::unique_ptr<std::pair<DevHost *, std::string>> l(static_cast<std::pair<DevHost *, std::string> *>(p));
                  l->first->handle(l->second);
                },
                line) != TUREEN_OK)
          delete line;
      }
    }
    // The session ended: quit.
    tureen_pal_post_main([](void *p) { static_cast<DevHost *>(p)->rt.quit(0); }, this);
  }
};

const char *env(const char *n) {
  const char *v = std::getenv(n);
  return v && *v ? v : nullptr;
}

}  // namespace

#ifdef TUREEN_PAIRING
namespace tureen::pairing { int device_main(int,char **); }
#endif
int main(int argc, char **argv) {
#ifdef TUREEN_PAIRING
  if(argc>1 && (std::string(argv[1])=="--pair" || std::string(argv[1])=="--serve" || std::string(argv[1])=="--accepted" || std::string(argv[1])=="--forget")) return tureen::pairing::device_main(argc,argv);
#endif
  if (argc == 2 && std::strcmp(argv[1], "--probe") == 0) {
    // Used by `tureen doctor` and `tureen info`. Loading this binary at all
    // shows the WebView libraries resolve.
    std::printf("{\"runtime\":\"%s\",\"webview\":\"%s\"}\n", tureen::runtime_version(),
                tureen_pal_webview_version());
    return 0;
  }
#ifdef TUREEN_PREVIEW_PROFILE
  if (argc == 3 && std::strcmp(argv[1], "--check-project") == 0) {
    auto text = tureen::read_beneath(argv[2], "tureen.json", 1u << 20);
    DevHost h;
    h.manifest.app.id.clear();
    std::string error = "cannot read tureen.json";
    if (text && h.apply_manifest(*text, error)) return 0;
    std::fprintf(stderr, "Preview: %s\n", error.c_str());
    return 3;
  }
#endif
  if (argc != 1) {
    std::fprintf(stderr, "Usage: tureen-dev-runtime [--probe]\n");
    return 2;
  }
  DevHost h;
  const std::string testing = env("TUREEN_TEST_MODE") ? env("TUREEN_TEST_MODE") : "";
  h.replay = testing == "hermetic";
  const char *project = env("TUREEN_PROJECT");
  const char *sock = env("TUREEN_DEV_SOCKET");
  const char *token = env("TUREEN_DEV_TOKEN");
  if (!project || !sock || !token) {
    std::fprintf(stderr, "tureen-dev-runtime: started by `tureen dev`, not directly\n");
    return 2;
  }
  h.project = project;
  h.socket_path = sock;
  h.token = token;
  if (const char *u = env("TUREEN_DEV_URL")) {
    if (h.replay) return 3;
    std::string url = u;
    while (!url.empty() && url.back() == '/') url.pop_back();
    if (!tureen::valid_dev_url(url) || url.find('/', 8) != std::string::npos || !h.rt.set_dev_origin(url)) {
      std::fprintf(stderr, "tureen-dev-runtime: TUREEN_DEV_URL must be a loopback origin\n");
      return 2;
    }
    h.dev_url = url;
  }

  auto text = tureen::read_beneath(h.project, "tureen.json", 4u << 20);
  std::string error = "cannot read tureen.json";
  h.manifest.app.id.clear();
  // App directories depend on the app id, so parse once to get it.
  if (text) {
    if (auto m = tureen::parse_manifest(*text, error)) h.dirs = tureen::resolve_app_dirs(m->app.id);
  }
  if (!text || !h.apply_manifest(*text, error)) {
    std::fprintf(stderr, "tureen-dev-runtime: tureen.json: %s\n", error.c_str());
    return 3;
  }
  std::string root_path = h.project + "/" + h.manifest.frontend.root;
  if (!inside(h.project, root_path, h.root)) {
    std::fprintf(stderr, "tureen-dev-runtime: frontend.root must resolve inside the project\n");
    return 3;
  }

  h.fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (h.fd >= 0) ::fcntl(h.fd, F_SETFD, FD_CLOEXEC);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  if (h.fd < 0 || h.socket_path.size() >= sizeof addr.sun_path) return 4;
  std::memcpy(addr.sun_path, h.socket_path.c_str(), h.socket_path.size() + 1);
  if (::connect(h.fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
    std::fprintf(stderr, "tureen-dev-runtime: cannot connect to the session: %s\n", std::strerror(errno));
    return 4;
  }

  ::signal(SIGPIPE, SIG_IGN);  // a closed session shows up as a write error
  h.rt.set_dev_mode(true);
  std::string adapter(reinterpret_cast<const char *>(tureen_test_driver_js), tureen_test_driver_js_len);
  h.rt.set_test_invoke_adapter("invoke => (" + adapter + ")(invoke," + (testing.empty() ? "true," : "false,") +
                               json::write(Value::string(tureen::runtime_version())) + ")");
  h.rt.set_dev_trace([&h](Value v) {
    v.set("monotonicUs", Value::number(tureen_pal_now_ns() / 1000));
    h.history.add(std::move(v));
  });
  h.rt.add_init_script(std::string(reinterpret_cast<const char *>(tureen_dev_bridge_js), tureen_dev_bridge_js_len));
  if (!h.replay) tureen::register_core_modules(h.rt, h.manifest.app, h.dirs);
  h.std_ctx.app = h.manifest.app;
  h.std_ctx.dirs = h.dirs;
#ifdef TUREEN_PREVIEW_PROFILE
  auto profile = tureen::parse_profile(TUREEN_PREVIEW_PROFILE);
#else
  auto profile = tureen::Profile::Full;
#endif
  if (!h.replay) tureen::register_std_modules(h.rt, h.std_ctx, profile);
  h.std_registered = true;
  h.serve_assets();
  h.rt.on_event("tureen-dev", [&h](uint64_t wid, const Value &payload) {
    Value v = Value::object();
    auto info = h.rt.window_info(wid);
    v.set("window", Value::string(info ? info->label : ""));
    v.set("msg", payload);
    if (payload.is_object() && payload.get("k") && payload.get("k")->is_string() &&
        payload.get("k")->text() == "result" && payload.get("id")) {
      // A page result answers a host request directly.
      Value r = Value::object();
      r.set("id", *payload.get("id"));
      const Value *ok = payload.get("ok");
      r.set("ok", Value::boolean(ok && ok->is_bool() && ok->as_bool()));
      if (const Value *x = payload.get("value")) r.set("value", *x);
      if (const Value *x = payload.get("error")) r.set("error", *x);
      h.send(r);
      return;
    }
    h.event("page", std::move(v));
  });
  h.rt.on_last_window_closed([&h] {
    if (h.reloading) return;
    h.event("window-closed", Value::object());
    h.rt.quit(0);
  });
  if (h.rt.init() != TUREEN_OK) {
    std::fprintf(stderr, "tureen-dev-runtime: platform init failed\n");
    return 4;
  }
  Value hello = Value::object();
  hello.set("token", Value::string(h.token));
  hello.set("pid", Value::number(static_cast<int64_t>(getpid())));
  hello.set("version", Value::string(tureen::runtime_version()));
  hello.set("url", Value::string(h.base_url()));
  h.event("hello", std::move(hello));
  if (!h.open_windows()) {
    std::fprintf(stderr, "tureen-dev-runtime: cannot open windows\n");
    return 4;
  }
  std::thread reader(&DevHost::reader, &h);
  int rc = h.rt.run();
  ::shutdown(h.fd, SHUT_RDWR);  // wakes the reader; its last post fails once the loop stopped
  reader.join();
  return rc;
}
#endif
