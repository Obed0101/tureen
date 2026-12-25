// Phase 4 commands other than `dev`: session clients (snapshot, act,
// screenshot, logs, reload, eval, call, updates, session), info, doctor and
// create. Every command accepts --json; see
// specs/product/DEVELOPER_EXPERIENCE.md#cli.
#include "commands.h"

#include <cctype>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>

#include "manifest.h"
#include "policy.h"
#include "session.h"
#include "session_decode.h"
#include "ui.h"
#if defined(TUREEN_DIST)
#include "plugin.h"
#include "store.h"
#endif
#if defined(TUREEN_PAIRING)
namespace tureen::pairing {
std::vector<std::string> peers(const std::string &role, const std::string &project);
}
#endif

#if defined(_WIN32)
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace tureen::cli {

using json::Value;

namespace {

const std::vector<std::string> kCommon = {"--project", "--session", "--window"};


std::optional<int64_t> to_int(const std::string &s) {
  if (s.empty() || s.size() > 18) return std::nullopt;
  int64_t v = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    v = v * 10 + (c - '0');
  }
  return v;
}

// Shared prologue: parse options, find the session.
struct Client {
  Args args;
  bool json_out = false;
  SessionInfo session;
};

std::optional<Client> client(const std::vector<std::string> &argv, std::vector<std::string> flags,
                             std::vector<std::string> valued, int &code, const char *help) {
  flags.push_back("--json");
  flags.push_back("--help");
  valued.insert(valued.end(), kCommon.begin(), kCommon.end());
  std::string perr;
  auto a = parse_args(argv, flags, valued, perr);
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (!a) {
    code = report({"E_USAGE", perr, "", kUsage}, json_out);
    return std::nullopt;
  }
  if (a->has("--help")) {
    std::fputs(help, stdout);
    code = 0;
    return std::nullopt;
  }
  Error err;
  auto s = pick_session(*a, err);
  if (!s) {
    code = report(err, json_out);
    return std::nullopt;
  }
  return Client{*a, json_out, *s};
}

Value with_window(const Client &c, Value v = Value::object()) {
  if (auto w = c.args.get("--window")) v.set("window", Value::string(*w));
  return v;
}

int call_and_print(const Client &c, const std::string &op, const Value &args,
                   const std::function<void(const Value &)> &human, int timeout_ms = 30000) {
  Error err;
  auto v = session_call(c.session, op, args, err, timeout_ms);
  if (!v) return report(err, c.json_out);
  if (c.json_out)
    print_ok(v->is_object() ? *v : [&] {
      Value o = Value::object();
      o.set("value", *v);
      return o;
    }());
  else
    human(*v);
  return 0;
}

std::string text_of(const Value *v) { return v && v->is_string() ? v->text() : std::string(); }
long long int_of(const Value *v) { return v && v->is_number() ? static_cast<long long>(v->as_int().value_or(0)) : 0; }
bool bool_of(const Value *v) { return v && v->is_bool() && v->as_bool(); }

const char *kSnapshotHelp =
    "Usage: tureen snapshot [--window <label>] [--find <text>] [--depth <n>] [--json]\n\n"
    "Prints the accessibility tree of a window with element refs (e1, e2, ...)\n"
    "for `tureen act`. Refs are valid for the printed generation.\n";
const char *kActHelp =
    "Usage: tureen act <action> [ref] [text] [options]\n\n"
    "Actions: click, type, select, press, hover, focus, scroll, drag (--to <ref>).\n"
    "  tureen act click e5\n"
    "  tureen act type e3 \"Ada\"        (or --text)\n"
    "  tureen act select e7 --value b\n"
    "  tureen act press --key Enter [ref]\n"
    "  tureen act scroll --dy 400 [ref]\n"
    "Options: --gen <n> (generation of the ref), --window <label>, --json\n";
const char *kScreenshotHelp =
    "Usage: tureen screenshot [--window <label>] [--out <file.png>] [--json]\n";
const char *kLogsHelp =
    "Usage: tureen logs [--since <cursor>] [--level error|warn|info|debug] [--source console|runtime|vite|plugin]\n"
    "                   [--limit <n>] [--follow] [--json]\n";
const char *kReloadHelp = "Usage: tureen reload [--level 2|3] [--json]\n";
const char *kEvalHelp = "Usage: tureen eval <expression> [--window <label>] [--json]\n";
const char *kCallHelp =
    "Usage: tureen call <operation> [json-args] [--window <label>] [--json]\n\n"
    "Calls a registry operation from the window, under its capabilities.\n";
const char *kUpdatesHelp = "Usage: tureen updates [--since <seq>] [--json]\n";
const char *kSessionHelp =
    "Usage: tureen session list [--json]\n"
    "       tureen session stop [<id>] [--json]\n"
    "       tureen session info [<id>] [--json]\n"
    "       tureen session lock|unlock [<id>] [--json]\n"
    "`tureen daemon status|stop` are aliases of `session list|stop`.\n";

}  // namespace

int inspect_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {"--since", "--limit", "--level"}, code,
      "Usage: tureen inspect [sessions|elements|console|ipc|permissions|updates|events|plugins|storage|performance]\n"
      "  [--window label] [--level level] [--since cursor] [--limit n] [--session id] [--json]\n"
      "Without a panel, prints a private URL to open in your browser. Do not share it.\n");
  if (!c) return code;
  const auto &pos = c->args.positional;
  if (pos.size() > 1) return report({"E_USAGE", "expected one panel", "", kUsage}, c->json_out);
  if (pos.empty()) return call_and_print(*c, "inspector.open", Value::object(), [](const Value &v) {
    std::puts(text_of(v.get("url")).c_str());
  });
  Value args = with_window(*c);
  args.set("panel", Value::string(pos[0]));
  if (auto l = c->args.get("--level")) args.set("level", Value::string(*l));
  for (const char *k : {"--since", "--limit"}) if (auto s = c->args.get(k)) {
    auto n = to_int(*s);
    if (!n) return report({"E_USAGE", "expected non-negative integer", "", kUsage}, c->json_out);
    args.set(std::string(k).substr(2), Value::number(*n));
  }
  return call_and_print(*c, "inspector.query", args, [](const Value &v) { std::puts(json::write(v).c_str()); });
}

int snapshot_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {"--boxes"}, {"--find", "--depth", "--gen", "--scope", "--mode"}, code, kSnapshotHelp);
  if (!c) return code;
  Value args = with_window(*c);
  if (auto f = c->args.get("--find")) args.set("find", Value::string(*f));
  if (auto s = c->args.get("--scope")) args.set("scope", Value::string(*s));
  if (auto mode = c->args.get("--mode")) args.set("mode",Value::string(*mode));
  if (c->args.has("--boxes")) args.set("boxes",Value::boolean(true));
  for (const char *k : {"--depth", "--gen"})
    if (auto d = c->args.get(k)) {
      auto n = to_int(*d);
      if (!n) return report({"E_USAGE", std::string(k) + " expects a number", "", kUsage}, c->json_out);
      args.set(std::string(k).substr(2), Value::number(*n));
    }
  return call_and_print(*c, "ui.snapshot", args, [](const Value &v) {
    std::printf("gen: %lld\nurl: %s\ntree:\n%s\n", int_of(v.get("gen")),
                text_of(v.get("url")).c_str(), text_of(v.get("tree")).c_str());
  });
}

int act_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {"--text", "--key", "--value", "--gen", "--dx", "--dy", "--to"}, code, kActHelp);
  if (!c) return code;
  const auto &pos = c->args.positional;
  if (pos.empty()) return report({"E_USAGE", "act needs an action", "tureen act --help", kUsage}, c->json_out);
  Value args = with_window(*c);
  args.set("action", Value::string(pos[0]));
  if (auto to = c->args.get("--to")) args.set("to",Value::string(*to));
  if (pos.size() > 1) args.set("ref", Value::string(pos[1]));
  std::optional<std::string> text = c->args.get("--text");
  if (!text && pos.size() > 2) text = pos[2];
  if (text) args.set("text", Value::string(*text));
  if (auto k = c->args.get("--key")) args.set("key", Value::string(*k));
  if (auto v = c->args.get("--value")) args.set("value", Value::string(*v));
  for (const char *k : {"--gen", "--dx", "--dy"})
    if (auto d = c->args.get(k)) {
      bool neg = !d->empty() && (*d)[0] == '-';
      auto n = to_int(neg ? d->substr(1) : *d);
      if (!n) return report({"E_USAGE", std::string(k) + " expects a number", "", kUsage}, c->json_out);
      args.set(std::string(k).substr(2), Value::number(neg ? -*n : *n));
    }
  return call_and_print(*c, "ui.act", args, [](const Value &v) {
    const Value *re = v.get("reidentified");
    std::printf("ok (gen %lld%s)\n", int_of(v.get("gen")), bool_of(re) ? ", re-identified" : "");
    const Value *ev = v.get("events");
    if (ev && ev->is_array())
      for (const auto &e : ev->items())
        std::printf("  [%s] %s\n", text_of(e.get("level")).c_str(), text_of(e.get("message")).c_str());
  });
}

int screenshot_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {"--out"}, code, kScreenshotHelp);
  if (!c) return code;
  Error err;
  auto v = session_call(c->session, "ui.screenshot", with_window(*c), err);
  if (!v) return report(err, c->json_out);
  std::string out = c->args.get("--out").value_or("screenshot.png");
  auto bytes = decode_screenshot(text_of(v->get("base64")));
  if (!bytes || bytes->empty()) return report({"E_INTERNAL", "the session sent no image", "", kFailure}, c->json_out);
  if (!write_file(out, std::string(bytes->begin(), bytes->end())))
    return report({"E_IO", "cannot write " + out, "", kFailure}, c->json_out);
  Value r = Value::object();
  r.set("path", Value::string(out));
  r.set("bytes", Value::number(static_cast<int64_t>(bytes->size())));
  r.set("mime", Value::string("image/png"));
  if (c->json_out)
    print_ok(r);
  else
    std::printf("%s (%zu bytes)\n", out.c_str(), bytes->size());
  return 0;
}

int logs_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {"--follow"}, {"--since", "--level", "--source", "--limit"}, code, kLogsHelp);
  if (!c) return code;
  Value args = Value::object();
  int64_t since = 0;
  if (auto s = c->args.get("--since")) {
    std::string v = s->rfind("cursor:", 0) == 0 ? s->substr(7) : *s;
    auto n = to_int(v);
    if (!n) return report({"E_USAGE", "--since expects a cursor number", "", kUsage}, c->json_out);
    since = *n;
  }
  if (auto l = c->args.get("--level")) args.set("level", Value::string(*l));
  if (auto s = c->args.get("--source")) args.set("source", Value::string(*s));
  if (auto l = c->args.get("--limit")) {
    auto n = to_int(*l);
    if (!n) return report({"E_USAGE", "--limit expects a number", "", kUsage}, c->json_out);
    args.set("limit", Value::number(*n));
  }
  bool follow = c->args.has("--follow");
  for (;;) {
    Value a = args;
    a.set("since", Value::number(since));
    Error err;
    auto v = session_call(c->session, "logs.query", a, err);
    if (!v) return follow && err.code == "E_SESSION_UNAVAILABLE" ? 0 : report(err, c->json_out);
    const Value *entries = v->get("entries");
    if (c->json_out && !follow) {
      print_ok(*v);
      return 0;
    }
    if (entries && entries->is_array())
      for (const auto &e : entries->items()) {
        if (c->json_out) {
          std::printf("%s\n", json::write(e).c_str());
        } else {
          std::string src = text_of(e.get("source"));
          std::printf("%s [%s] %s%s\n", text_of(e.get("ts")).c_str(), text_of(e.get("level")).c_str(),
                      text_of(e.get("message")).c_str(), src.empty() ? "" : ("  (" + src + ")").c_str());
        }
      }
    std::fflush(stdout);
    if (const Value *cur = v->get("cursor"); cur && cur->is_number()) since = cur->as_int().value_or(since);
    if (!follow) {
      if (!c->json_out) std::fprintf(stderr, "cursor: %lld\n", static_cast<long long>(since));
      return 0;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
}

int reload_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {"--level"}, code, kReloadHelp);
  if (!c) return code;
  Value args = Value::object();
  auto lv = to_int(c->args.get("--level").value_or("2"));
  if (!lv) return report({"E_USAGE", "--level expects 2 or 3", "", kUsage}, c->json_out);
  args.set("level", Value::number(*lv));
  return call_and_print(*c, "dev.reload", args, [](const Value &) { std::printf("reloaded\n"); });
}

int eval_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {}, code, kEvalHelp);
  if (!c) return code;
  if (c->args.positional.size() != 1)
    return report({"E_USAGE", "eval needs one expression", "", kUsage}, c->json_out);
  Value args = with_window(*c);
  args.set("js", Value::string(c->args.positional[0]));
  return call_and_print(*c, "dev.eval", args, [](const Value &v) {
    const Value *r = v.get("result");
    std::printf("%s\n", r ? json::write(*r).c_str() : "null");
  }, 15000);
}

int call_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {}, code, kCallHelp);
  if (!c) return code;
  const auto &pos = c->args.positional;
  if (pos.empty() || pos.size() > 2) return report({"E_USAGE", "call needs an operation", "", kUsage}, c->json_out);
  Value args = with_window(*c);
  args.set("operation", Value::string(pos[0]));
  if (pos.size() == 2) {
    auto pr = json::parse(pos[1]);
    if (!pr.ok() || !pr.value.is_object())
      return report({"E_USAGE", "arguments must be a JSON object", "", kUsage}, c->json_out);
    args.set("args", pr.value);
  }
  return call_and_print(*c, "dev.call", args, [](const Value &v) {
    const Value *r = v.get("result");
    std::printf("%s\n", r ? json::write(*r).c_str() : "null");
  });
}

int updates_main(const std::vector<std::string> &argv) {
  int code = 0;
  auto c = client(argv, {}, {"--since"}, code, kUpdatesHelp);
  if (!c) return code;
  Value args = Value::object();
  if (auto s = c->args.get("--since")) {
    auto n = to_int(*s);
    if (!n) return report({"E_USAGE", "--since expects a number", "", kUsage}, c->json_out);
    args.set("since", Value::number(*n));
  }
  return call_and_print(*c, "dev.updates", args, [](const Value &v) {
    const Value *u = v.get("updates");
    if (u && u->is_array())
      for (const auto &x : u->items()) {
        std::string files;
        if (const Value *f = x.get("files"))
          for (const auto &n : f->items()) files += (files.empty() ? "" : ", ") + text_of(&n);
        std::string fail = bool_of(x.get("ok")) ? "" : " FAILED: " + text_of(x.get("error"));
        std::printf("#%lld level %lld %s %lld ms %s%s\n", int_of(x.get("seq")), int_of(x.get("level")),
                    text_of(x.get("reason")).c_str(), int_of(x.get("ms")), files.c_str(), fail.c_str());
      }
  });
}

int session_main(const std::vector<std::string> &argv) {
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help"}, {"--project", "--session"}, perr);
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help") || a->positional.empty()) {
    std::fputs(kSessionHelp, a->has("--help") ? stdout : stderr);
    return a->has("--help") ? 0 : kUsage;
  }
  std::string sub = a->positional[0];
  if (sub == "list" || sub == "status") {
    Error err;
    if (!session_dir(err)) return report(err, json_out);
    auto list = list_sessions();
    if (json_out) {
      Value l = Value::array();
      for (const auto &s : list) l.push(session_json(s));
      Value v = Value::object();
      v.set("sessions", std::move(l));
      print_ok(v);
    } else if (list.empty()) {
      std::printf("no dev sessions\n");
    } else {
      for (const auto &s : list)
        std::printf("%s  pid %lld  %s  %s  %s\n", s.id.c_str(), static_cast<long long>(s.pid), s.mode.c_str(),
                    s.url.c_str(), s.project.c_str());
    }
    return 0;
  }
  if (sub == "stop" || sub == "info" || sub == "lock" || sub == "unlock") {
    Error err;
    std::optional<SessionInfo> s;
    if (a->positional.size() > 1) {
      s = find_session(a->positional[1], err);
    } else if (sub == "stop" && !a->has("--session") && !a->has("--project")) {
      // `tureen daemon stop` without arguments stops every session.
      Error derr;
      if (!session_dir(derr)) return report(derr, json_out);
      auto list = list_sessions();
      Value stopped = Value::array();
      for (const auto &x : list) {
        Error e;
        if (!session_call(x, "session.stop", Value::object(), e, 5000)) return report(e,json_out);
        stopped.push(Value::string(x.id));
      }
      Value v = Value::object();
      v.set("stopped", std::move(stopped));
      if (json_out)
        print_ok(v);
      else
        std::printf("stopped %zu session(s)\n", v.get("stopped")->items().size());
      return 0;
    } else {
      s = pick_session(*a, err);
    }
    if (!s) return report(err, json_out);
    auto v = session_call(*s, "session." + sub, Value::object(), err, 5000);
    if (!v) return report(err, json_out);
    if (json_out) {
      print_ok(sub == "stop" ? session_json(*s) : *v);
    } else if (sub == "stop") {
      std::printf("stopped %s\n", s->id.c_str());
    } else {
      std::printf("%s\n", json::write(*v).c_str());
    }
    return 0;
  }
  return report({"E_USAGE", "unknown session command " + sub, "tureen session --help", kUsage}, json_out);
}

// ---------------------------------------------------------------------------
// info, doctor

std::optional<std::string> find_dev_runtime(const std::string *project) {
  if (const char *e = std::getenv("TUREEN_DEV_RUNTIME"))
    if (*e && is_file(e)) return std::string(e);
  std::string self = self_exe();
  size_t slash = self.find_last_of("/\\");
  if (slash != std::string::npos) {
#if defined(_WIN32)
    std::string c = self.substr(0, slash) + "\\tureen-dev-runtime.exe";
#else
    std::string c = self.substr(0, slash) + "/tureen-dev-runtime";
#endif
    if (is_file(c)) return c;
  }
#if defined(TUREEN_DIST)
  if (auto s = store::dev_runtime_from_store(project)) return s;
#endif
  return which("tureen-dev-runtime");
}

namespace {

std::optional<Value> probe_runtime(const std::string &bin) {
  std::string out;
  if (run_capture({bin, "--probe"}, out, 10000) != 0) return std::nullopt;
  auto pr = json::parse(out.substr(0, out.find('\n')));
  if (!pr.ok() || !pr.value.is_object()) return std::nullopt;
  return pr.value;
}

Value project_json(const std::string &dir, const Manifest &m) {
  Value p = Value::object();
  p.set("path", Value::string(dir));
  p.set("id", Value::string(m.app.id));
  p.set("name", Value::string(m.app.name));
  p.set("version", Value::string(m.app.version));
  Value w = Value::array();
  for (const auto &x : m.windows) w.push(Value::string(x.label));
  p.set("windows", std::move(w));
  Value f = Value::object();
  f.set("root", Value::string(m.frontend.root));
  f.set("devServer", Value::string(m.frontend.dev_server));
  if (!m.frontend.dev_url.empty()) f.set("devUrl", Value::string(m.frontend.dev_url));
  p.set("frontend", std::move(f));
  p.set("capabilities", Value::number(static_cast<int64_t>(m.capabilities.size())));
  if (!m.plugins.empty()) {
    Value pl = Value::array();
    for (const auto &x : m.plugins) pl.push(Value::string(x.name));
    p.set("plugins", std::move(pl));
  }
  return p;
}

}  // namespace

int info_main(const std::vector<std::string> &argv) {
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help"}, {"--project"}, perr);
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::printf("Usage: tureen info [--project <dir>] [--json]\n");
    return 0;
  }
  Value out = Value::object();
  out.set("cli", Value::string(version()));
  Error err;
  auto dir = find_project(a->get("--project").value_or("."));
  if (dir) {
    auto text = read_file(join_path(*dir, "tureen.json"));
    std::string merr;
    auto m = text ? parse_manifest(*text, merr) : std::nullopt;
    if (!m) return report({"E_CONFIG", "tureen.json: " + (text ? merr : "cannot read"), "", kConfig}, json_out);
    out.set("project", project_json(*dir, *m));
  } else {
    out.set("project", Value());
  }
  Value rt = Value::object();
  auto bin = find_dev_runtime();
  rt.set("path", bin ? Value::string(*bin) : Value());
  if (bin)
    if (auto p = probe_runtime(*bin))
      for (const auto &f : p->fields()) rt.set(f.first, f.second);
  out.set("devRuntime", std::move(rt));
  Value sessions = Value::array();
  for (const auto &s : list_sessions())
    if (!dir || same_path(s.project, *dir)) sessions.push(session_json(s));
  out.set("sessions", std::move(sessions));
  if (json_out) {
    print_ok(out);
    return 0;
  }
  std::printf("tureen %s\n", version());
  if (const Value *p = out.get("project"); p && p->is_object())
    std::printf("project:  %s (%s %s) at %s\nfrontend: root %s, dev server %s\n", text_of(p->get("name")).c_str(),
                text_of(p->get("id")).c_str(), text_of(p->get("version")).c_str(), text_of(p->get("path")).c_str(),
                text_of(p->get("frontend")->get("root")).c_str(), text_of(p->get("frontend")->get("devServer")).c_str());
  else
    std::printf("project:  none (no tureen.json here or above)\n");
  const Value *r = out.get("devRuntime");
  std::printf("runtime:  %s%s%s\n", bin ? bin->c_str() : "not found",
              r->get("runtime") ? (" " + text_of(r->get("runtime"))).c_str() : "",
              r->get("webview") ? (", " + text_of(r->get("webview"))).c_str() : "");
  for (const auto &s : out.get("sessions")->items())
    std::printf("session:  %s %s %s\n", text_of(s.get("session")).c_str(), text_of(s.get("mode")).c_str(),
                text_of(s.get("url")).c_str());
  return 0;
}

int doctor_main(const std::vector<std::string> &argv) {
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help"}, {"--project"}, perr);
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help")) {
    std::printf(
        "Usage: tureen doctor [--project <dir>] [--json]\n\n"
        "Checks the project, bundle paths, frontend toolchain, dev runtime and WebView, display,\n"
        "sessions, store and paired devices. Prints a table with a fix for each problem.\n"
        "Exit 0 when there are no errors (warnings allowed); otherwise the exit code of the\n"
        "first error (3 configuration, 4 environment). --json adds a summary and the checks.\n");
    return 0;
  }
  Value checks = Value::array();
  int worst = 0;  // 0 ok, 1 warn, 2 error
  int exit_code = 0;
  auto add = [&](const char *id, int level, const std::string &msg, const std::string &fix = {}, int code = 0) {
    Value c = Value::object();
    c.set("id", Value::string(id));
    c.set("status", Value::string(level == 0 ? "ok" : level == 1 ? "warn" : "error"));
    c.set("message", Value::string(msg));
    if (!fix.empty()) c.set("fix", Value::string(fix));
    checks.push(std::move(c));
    if (level > worst) worst = level;
    if (level == 2 && !exit_code) exit_code = code ? code : kEnvironment;
  };

  // Project
  auto dir = find_project(a->get("--project").value_or("."));
  std::optional<Manifest> m;
  if (!dir) {
    add("project", 1, "no tureen.json here or above", "run `tureen create <dir>`");
  } else {
    auto text = read_file(join_path(*dir, "tureen.json"));
    std::string merr;
    m = text ? parse_manifest(*text, merr) : std::nullopt;
    if (!m)
      add("project", 2, "tureen.json: " + (text ? merr : "cannot read"), "", kConfig);
    else
      add("project", 0, m->app.id + " " + m->app.version + " at " + *dir);
  }
  // Overlapping grants: two capabilities giving the same permission to the
  // same window and origin. Not an error, but a later edit to one of them
  // does not revoke the permission (specs/security/SECURITY_MODEL.md).
  if (m) {
    auto covers = [](const std::string &grant, const std::string &perm) {
      if (grant == perm) return true;
      size_t c = grant.find(':');
      return c != std::string::npos && grant.compare(c, std::string::npos, ":*") == 0 &&
             perm.compare(0, c + 1, grant, 0, c + 1) == 0;
    };
    auto applies = [](const policy::Capability &c, const std::string &label) {
      for (const auto &w : c.windows)
        if (policy::glob_match(w, label, '\0')) return true;
      return false;
    };
    auto origins_overlap = [](const policy::Capability &a, const policy::Capability &b) {
      std::vector<std::string> x = a.origins.empty() ? std::vector<std::string>{"tureen://app"} : a.origins;
      std::vector<std::string> y = b.origins.empty() ? std::vector<std::string>{"tureen://app"} : b.origins;
      for (const auto &o : x)
        for (const auto &q : y)
          if (o == q || o == "*" || q == "*") return true;
      return false;
    };
    int overlaps = 0;
    const auto &caps = m->capabilities;
    for (const auto &w : m->windows)
      for (size_t i = 0; i < caps.size(); i++)
        for (size_t j = i + 1; j < caps.size(); j++) {
          if (!applies(caps[i], w.label) || !applies(caps[j], w.label) || !origins_overlap(caps[i], caps[j])) continue;
          for (const auto &p : caps[i].permissions)
            for (const auto &q : caps[j].permissions) {
              if (!covers(p, q) && !covers(q, p)) continue;
              if (++overlaps > 20) continue;
              add("grants", 1,
                  "window \"" + w.label + "\": capabilities \"" + caps[i].id + "\" and \"" + caps[j].id +
                      "\" both grant " + (covers(p, q) ? q : p),
                  "keep each permission in one capability so removing it there revokes it");
            }
        }
    if (overlaps > 20) add("grants", 1, std::to_string(overlaps - 20) + " more overlapping grants");
    if (overlaps == 0) add("grants", 0, "no overlapping grants");
  }
  // Bundle: every declared path exists at build time and external binaries
  // carry the executable bit (no mode bits on Windows).
  if (m && dir) {
    const size_t entries = m->bundle.external_bin.size() + m->bundle.resources.size() +
                           (m->bundle.icon.empty() ? 0 : 1);
    int failures = 0;
    auto missing = [&](const char *id, const char *key, size_t index, bool indexed, const std::string &rel) {
      std::string where = std::string("tureen.json: ") + key + (indexed ? "[" + std::to_string(index) + "]" : "");
      add(id, 2, where + " \"" + rel + "\" does not exist", "create it or remove the entry", kConfig);
      failures++;
    };
    for (size_t i = 0; i < m->bundle.external_bin.size(); i++) {
      const std::string &rel = m->bundle.external_bin[i];
      std::string path = join_path(*dir, rel);
      if (!is_file(path)) {
        missing("bundle.externalBin", "bundle.externalBin", i, true, rel);
        continue;
      }
#if !defined(_WIN32)
      if (::access(path.c_str(), X_OK) != 0) {
        add("bundle.externalBin", 2,
            "tureen.json: bundle.externalBin[" + std::to_string(i) + "] \"" + rel + "\" is not executable",
            "chmod +x " + rel, kConfig);
        failures++;
      }
#endif
    }
    for (size_t i = 0; i < m->bundle.resources.size(); i++) {
      const std::string &rel = m->bundle.resources[i];
      std::string path = join_path(*dir, rel);
      if (!is_file(path) && !is_dir(path)) missing("bundle.resources", "bundle.resources", i, true, rel);
    }
    if (!m->bundle.icon.empty() && !is_file(join_path(*dir, m->bundle.icon)))
      missing("bundle.icon", "bundle.icon", 0, false, m->bundle.icon);
    if (entries && !failures)
      add("bundle", 0, std::to_string(entries) + (entries == 1 ? " bundle path exists" : " bundle paths exist"));
  }
#if defined(TUREEN_DIST)
  if (m && dir && !m->plugins.empty()) {
    Error pe;
    PluginCatalog cat;
    if (!load_plugin_catalog(*dir, *m, cat, pe, true)) {
      add("plugins", 2, "plugins: " + pe.message, pe.fix, kConfig);
    } else {
      add("plugins", 0, std::to_string(m->plugins.size()) + " plugin package" +
                             (m->plugins.size() == 1 ? "" : "s") + " verified against tureen.lock");
    }
  }
#endif
  // Frontend
  if (m && dir) {
    std::string vite = join_path(*dir, "node_modules/.bin/vite");
    // Same choice as `tureen dev`: "auto" uses Vite when it is installed.
    bool uses_vite = m->frontend.dev_server == "vite" || (m->frontend.dev_server == "auto" && is_file(vite));
    bool lists_vite =
        read_file(join_path(*dir, "package.json")).value_or("").find("\"vite\"") != std::string::npos;
    if (!uses_vite && lists_vite && m->frontend.dev_server == "auto")
      add("vite", 1, "package.json lists Vite but it is not installed; `tureen dev` will serve files from disk",
          "run `npm install`");
    if (!m->frontend.dev_url.empty()) {
      add("frontend", 0, "dev server at " + m->frontend.dev_url + " (started by you)");
    } else if (uses_vite) {
      if (is_file(vite))
        add("frontend", 0, "Vite installed");
      else
        add("frontend", 2, "the project uses Vite but node_modules/.bin/vite is missing", "run `npm install`");
      auto node = which("node");
      std::string out;
      if (!node || run_capture({*node, "--version"}, out, 5000) != 0)
        add("node", 2, "Node.js not found on PATH", "install Node.js 20 or newer");
      else
        add("node", 0, "Node.js " + out.substr(0, out.find('\n')));
    } else {
      std::string root = join_path(*dir, m->frontend.root);
      if (!is_dir(root))
        add("frontend", 2, "frontend.root \"" + m->frontend.root + "\" does not exist", "", kConfig);
      else if (!is_file(join_path(root, "index.html")))
        add("frontend", 1, "no index.html in frontend.root \"" + m->frontend.root + "\"");
      else
        add("frontend", 0, "static files in " + m->frontend.root + " (no dev server)");
    }
  }
  // Dev runtime and WebView. Loading the runtime at all shows that the
  // system WebView libraries resolve; --probe reports their version.
  // Without the project: looking up the locked version would write tureen.lock.
  auto bin = find_dev_runtime();
  if (!bin) {
    add("runtime", 2, "tureen-dev-runtime not found next to tureen, in the store or on PATH",
        "run `tureen runtime fetch --flavor dev`, or set TUREEN_DEV_RUNTIME");
  } else if (auto p = probe_runtime(*bin)) {
    add("runtime", 0, "tureen-dev-runtime " + text_of(p->get("runtime")) + " (" + *bin + ")");
    std::string wv = text_of(p->get("webview"));
    if (wv.empty())
      add("webview", 1, "the dev runtime did not report a WebView version");
    else
      add("webview", 0, wv);
  } else {
    add("runtime", 2, "tureen-dev-runtime does not start (" + *bin + ")",
        "check the system WebView libraries (WebKitGTK 2.40 or newer on Linux)");
    add("webview", 2, "the system WebView could not be loaded",
#if defined(_WIN32)
        "install the Microsoft Edge WebView2 Runtime"
#elif defined(__APPLE__)
        "WKWebView ships with macOS; check that the dev runtime matches this macOS version"
#else
        "install WebKitGTK 4.1 (Debian and Ubuntu: libwebkit2gtk-4.1-0)"
#endif
    );
  }
#if !defined(_WIN32) && !defined(__APPLE__)
  const char *disp = std::getenv("DISPLAY");
  const char *wl = std::getenv("WAYLAND_DISPLAY");
  if ((!disp || !*disp) && (!wl || !*wl))
    add("display", 2, "no DISPLAY or WAYLAND_DISPLAY: windows cannot open", "run in a desktop session or under Xvfb");
  else
    add("display", 0, std::string("display ") + (wl && *wl ? wl : disp));
#endif
  Error err;
  auto sd = session_dir(err);
  if (sd) {
    size_t running = 0;
    for (const auto &s : list_sessions())
      if (!dir || s.project == *dir) running++;
    add("sessions", 0, "session directory " + *sd + ", " + std::to_string(running) + " running" +
                           (dir ? " for this project" : ""));
  } else {
    add("sessions", 2, err.message, err.fix);
  }
#if defined(TUREEN_DIST)
  // Store: read-only summary (size, budget, incomplete runtimes).
  {
    Error se;
    auto st = store::Store::open(se);
    std::optional<store::Lock> lock;
    if (st) lock = st->lock(false, se);
    if (!st || !lock) {
      add("store", 1, se.message, se.fix);
    } else {
      auto arts = st->list();
      size_t incomplete = 0, dev = 0;
      for (const auto &x : arts) {
        if (!st->complete(x)) incomplete++;
        if (x.id.flavor == "dev" && x.id.target == store::host_target()) dev++;
      }
      uint64_t size = st->size(), budget = st->budget();
      std::string msg = std::to_string(arts.size()) + " runtimes (" + std::to_string(dev) + " dev for " +
                        store::host_target() + "), " + ui::bytes(size) + " of " + ui::bytes(budget) + " at " +
                        st->home();
      if (incomplete)
        add("store", 1, msg + "; " + std::to_string(incomplete) + " incomplete",
            "run `tureen cache verify`, then `tureen runtime fetch` for the missing ones");
      else if (size > budget)
        add("store", 1, msg + "; over budget", "run `tureen cache gc` or raise it with `tureen cache budget <size>`");
      else
        add("store", 0, msg);
    }
  }
#endif
#if defined(TUREEN_PAIRING)
  // Devices: paired grants for this project (Linux development channel).
  if (m && dir) {
    auto pins = pairing::peers("host", *dir + "\n" + m->app.id);
    bool adb = which("adb").has_value();
    std::string msg = std::to_string(pins.size()) + " paired device" + (pins.size() == 1 ? "" : "s") +
                      (adb ? ", adb on PATH" : ", adb not on PATH (only needed for `tureen pair --usb`)");
    add("devices", 0, msg, pins.empty() ? "optional: run `tureen pair` to preview on a phone" : "");
  }
#endif
  std::array<int, 3> counts{};
  for (const auto &c : checks.items()) {
    std::string st = text_of(c.get("status"));
    counts.at(st == "ok" ? 0 : st == "warn" ? 1 : 2)++;
  }
  if (json_out) {
    Value v = Value::object();
    v.set("healthy", Value::boolean(worst < 2));
    v.set("cli", Value::string(version()));
    Value sum = Value::object();
    sum.set("ok", Value::number(counts[0]));
    sum.set("warn", Value::number(counts[1]));
    sum.set("error", Value::number(counts[2]));
    v.set("summary", std::move(sum));
    v.set("checks", std::move(checks));
    print_ok(v);
    return exit_code;
  }
  // Human output: a table on stdout, wrapped to the terminal width when
  // stdout is a terminal, unwrapped (stable for logs and diffs) otherwise.
  std::vector<std::vector<ui::Cell>> rows;
  for (const auto &c : checks.items()) {
    std::string st = text_of(c.get("status"));
    ui::Style style = st == "ok" ? ui::Style::Green : st == "warn" ? ui::Style::Yellow : ui::Style::Red;
    rows.push_back({{st == "error" ? "ERROR" : st, style}, {text_of(c.get("id"))}, {text_of(c.get("message"))}});
    if (c.get("fix")) rows.push_back({{""}, {""}, {"fix: " + text_of(c.get("fix")), ui::Style::Cyan}});
  }
  std::printf("tureen doctor (tureen %s)\n", version());
  std::fputs(ui::table(stdout, {"STATUS", "CHECK", "DETAIL"}, rows, ui::tty(stdout) ? ui::width(stdout) : 0).c_str(),
             stdout);
  std::string sum = std::to_string(counts[0]) + " ok, " + std::to_string(counts[1]) + " warning" +
                    (counts[1] == 1 ? "" : "s") + ", " + std::to_string(counts[2]) + " error" +
                    (counts[2] == 1 ? "" : "s");
  ui::Style ss = counts[2] ? ui::Style::Red : counts[1] ? ui::Style::Yellow : ui::Style::Green;
  std::printf("%s%s\n", ui::paint(stdout, ss, sum).c_str(),
              exit_code ? (" (exit " + std::to_string(exit_code) + ")").c_str() : "");
  return exit_code;
}

// ---------------------------------------------------------------------------
// create

namespace {

struct TemplateFile {
  const char *path;
  const char *text;
};

const char *kVanillaManifest = R"({
  "app": { "id": "@ID@", "name": "@NAME@", "version": "0.1.0" },
  "windows": [{ "label": "main", "title": "@NAME@", "width": 900, "height": 640 }],
  "frontend": { "root": "web" },
  "capabilities": [
    {
      "id": "main",
      "description": "The main window reads app and OS information.",
      "windows": ["main"],
      "permissions": ["app:read", "os:read"]
    }
  ]
}
)";

const char *kViteManifest = R"({
  "app": { "id": "@ID@", "name": "@NAME@", "version": "0.1.0" },
  "windows": [{ "label": "main", "title": "@NAME@", "width": 900, "height": 640 }],
  "frontend": { "root": ".", "devServer": "vite", "dist": "dist", "buildCommand": "npm run build" },
  "capabilities": [
    {
      "id": "main",
      "description": "The main window reads app and OS information.",
      "windows": ["main"],
      "permissions": ["app:read", "os:read"]
    }
  ]
}
)";

const char *kIndex = R"(<!doctype html>
<html lang="en">
  <head>
    <meta charset="utf-8" />
    <title>@NAME@</title>
    @STYLE@
  </head>
  <body>
    <main>
      <h1>@NAME@</h1>
      <p id="info">Loading…</p>
      <button id="increment" type="button">Increment</button>
      <output id="count" role="status">Count: 0</output>
      <label>Name <input id="name" type="text" placeholder="Your name" /></label>
      <p id="greeting"></p>
    </main>
    <script type="module" src="@SCRIPT@"></script>
  </body>
</html>
)";

const char *kMain = R"(// The page talks to the runtime through window.__tureen, which the
// runtime injects; @tureen/api wraps it with types once it is published.
@IMPORT@const tureen = window.__tureen;
let count = 0;

document.getElementById("increment").addEventListener("click", () => {
  count += 1;
  document.getElementById("count").textContent = "Count: " + count;
});

document.getElementById("name").addEventListener("input", (e) => {
  const name = e.target.value.trim();
  document.getElementById("greeting").textContent = name ? "Hello, " + name + "!" : "";
});

if (tureen) {
  tureen
    .invoke("app.getInfo")
    .then((info) => {
      document.getElementById("info").textContent = info.name + " " + info.version + " on Tureen " + info.runtimeVersion;
    })
    .catch((e) => console.error("app.getInfo failed:", e.code, e.message));
} else {
  document.getElementById("info").textContent = "Open this page with `tureen dev`.";
}
)";

const char *kCss = R"(:root {
  --accent: #3b5bdb;
  font-family: system-ui, sans-serif;
}
body {
  margin: 2rem;
}
button {
  background: var(--accent);
  color: white;
  border: 0;
  border-radius: 6px;
  padding: 0.5rem 1rem;
}
output {
  margin-left: 1rem;
}
label {
  display: block;
  margin-top: 1.5rem;
}
)";

const char *kGitignore = "node_modules/\ndist/\n";

const char *kVitePackage = R"({
  "name": "@PKG@",
  "private": true,
  "version": "0.1.0",
  "type": "module",
  "scripts": {
    "dev": "tureen dev",
    "build": "vite build"
  },
  "devDependencies": {
    "vite": "^7.0.0"
  }
}
)";

const char *kViteConfig = R"(// Vite configuration. `tureen dev` starts Vite on 127.0.0.1 with a free
// port and points the dev runtime at it.
export default {
  clearScreen: false,
};
)";

std::string replace_all(std::string s, const std::string &from, const std::string &to) {
  size_t p = 0;
  while ((p = s.find(from, p)) != std::string::npos) {
    s.replace(p, from.size(), to);
    p += to.size();
  }
  return s;
}

bool make_dirs(const std::string &path) {
  std::string cur;
  for (size_t i = 0; i <= path.size(); i++) {
    if (i == path.size() || path[i] == '/' || path[i] == '\\') {
      // A drive ("C:") has no directory entry of its own: stat fails on it.
      bool drive = cur.size() == 2 && cur[1] == ':';
      if (!cur.empty() && !drive && !is_dir(cur)) {
#if defined(_WIN32)
        if (_mkdir(cur.c_str()) != 0 && !is_dir(cur)) return false;
#else
        if (::mkdir(cur.c_str(), 0755) != 0 && !is_dir(cur)) return false;
#endif
      }
    }
    if (i < path.size()) cur += path[i];
  }
  return true;
}

}  // namespace

int create_main(const std::vector<std::string> &argv) {
  std::string perr;
  auto a = parse_args(argv, {"--json", "--help"}, {"--template", "--name", "--id"}, perr);
  bool json_out = false;
  for (const auto &x : argv) json_out = json_out || x == "--json";
  if (!a) return report({"E_USAGE", perr, "", kUsage}, json_out);
  if (a->has("--help") || a->positional.size() != 1) {
    std::fputs("Usage: tureen create <dir> [--template vanilla|vite] [--name <name>] [--id <app id>] [--json]\n\n"
               "vanilla: static files in web/, no Node.js needed.\n"
               "vite:    Vite project; run `npm install` before `tureen dev`.\n",
               a->has("--help") ? stdout : stderr);
    return a->has("--help") ? 0 : kUsage;
  }
  std::string dir = a->positional[0];
  std::string tmpl = a->get("--template").value_or("vanilla");
  if (tmpl != "vanilla" && tmpl != "vite")
    return report({"E_USAGE", "unknown template " + tmpl, "use vanilla or vite", kUsage}, json_out);
  std::string base = dir;
  while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
  size_t slash = base.find_last_of("/\\");
  if (slash != std::string::npos) base = base.substr(slash + 1);
  std::string pkg;
  for (char ch : base) {
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
      pkg += c;
    else if (!pkg.empty() && pkg.back() != '-')
      pkg += '-';
  }
  while (!pkg.empty() && pkg.back() == '-') pkg.pop_back();
  if (pkg.empty() || !(pkg[0] >= 'a' && pkg[0] <= 'z')) pkg = "app" + std::string(pkg.empty() ? "" : "-") + pkg;
  std::string name = a->get("--name").value_or(base.empty() ? "Tureen app" : base);
  std::string id = a->get("--id").value_or("com.example." + pkg);
  if (!valid_app_id(id))
    return report({"E_USAGE", "invalid app id " + id, "use a reverse-DNS id such as com.example.notes", kUsage},
                  json_out);
  for (char c : name)
    if (c == '"' || c == '\\' || c == '<' || c == '>' || static_cast<unsigned char>(c) < 0x20)
      return report({"E_USAGE", "the name may not contain quotes, backslashes or angle brackets", "", kUsage},
                    json_out);
  if (is_dir(dir) && is_file(join_path(dir, "tureen.json")))
    return report({"E_EXISTS", dir + " already has a tureen.json", "", kUsage}, json_out);
  if (is_file(dir)) return report({"E_EXISTS", dir + " is a file", "", kUsage}, json_out);

  std::vector<std::pair<std::string, std::string>> files;
  auto sub = [&](const char *t) {
    std::string s = replace_all(t, "@NAME@", name);
    s = replace_all(s, "@ID@", id);
    return replace_all(s, "@PKG@", pkg);
  };
  if (tmpl == "vanilla") {
    files.emplace_back("tureen.json", sub(kVanillaManifest));
    std::string idx = replace_all(sub(kIndex), "@STYLE@", "<link rel=\"stylesheet\" href=\"/style.css\" />");
    files.emplace_back("web/index.html", replace_all(idx, "@SCRIPT@", "/main.js"));
    files.emplace_back("web/main.js", replace_all(kMain, "@IMPORT@", ""));
    files.emplace_back("tests/counter.test.js", R"(import { test, expect } from "@tureen/test";
test("increments the counter", async ({ app }) => {
  const win = await app.window("main");
  const button = win.getByRole("button", { name: "Increment" });
  const count = win.getByRole("status");
  await expect(count).toHaveText("Count: 0");
  await button.click();
  await expect(count).toHaveText("Count: 1");
  await button.click();
  await expect(count).toHaveText("Count: 2");
});
)");
    files.emplace_back("web/style.css", kCss);
  } else {
    files.emplace_back("tureen.json", sub(kViteManifest));
    files.emplace_back("package.json", sub(kVitePackage));
    files.emplace_back("vite.config.js", kViteConfig);
    std::string idx = replace_all(sub(kIndex), "    @STYLE@\n", "");
    files.emplace_back("index.html", replace_all(idx, "@SCRIPT@", "/src/main.js"));
    files.emplace_back("src/main.js", replace_all(kMain, "@IMPORT@", "import \"./style.css\";\n\n"));
    files.emplace_back("src/style.css", kCss);
  }
  files.emplace_back(".gitignore", kGitignore);
  Value written = Value::array();
  for (const auto &f : files) {
    std::string path = join_path(dir, f.first);
    size_t s = path.find_last_of("/\\");
    if (s != std::string::npos && !make_dirs(path.substr(0, s)))
      return report({"E_IO", "cannot create " + path.substr(0, s), "", kFailure}, json_out);
    if (!write_file(path, f.second, true))
      return report({"E_IO", "cannot write " + path + " (it may already exist)", "", kFailure}, json_out);
    written.push(Value::string(f.first));
  }
  if (json_out) {
    Value v = Value::object();
    v.set("path", Value::string(real_path(dir).value_or(dir)));
    v.set("template", Value::string(tmpl));
    v.set("id", Value::string(id));
    v.set("files", std::move(written));
    print_ok(v);
  } else {
    std::printf("created %s (%s)\n\n  cd %s\n%s  tureen dev\n", dir.c_str(), tmpl.c_str(), dir.c_str(),
                tmpl == "vite" ? "  npm install\n" : "");
  }
  return 0;
}

}  // namespace tureen::cli
