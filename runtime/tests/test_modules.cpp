// Phase 6 standard and optional modules against the fake PAL: scopes,
// session grants from dialogs, desktop services, store, process and http.
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <random>

#ifdef TUREEN_HAVE_UPDATER
#include <openssl/evp.h>

#include "blake3.h"
#include "update_slots.h"
#endif

#include "check.h"
#include "../src/safety/callback_context.h"
#include "core_modules.h"
#include "fake_pal.h"
#include "manifest.h"
#include "ops.h"
#include "runtime.h"
#include "std_modules.h"
#include "window_state.h"
// Bundle staging is header-only so this test shares it with `tureen build`
// without linking the CLI's distribution library (no CMake target change).
#include "../../cli/src/bundle.h"
#include "../../cli/src/macos_build.h"

using namespace tureen;
namespace fsys = std::filesystem;

namespace {

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

std::string temp_dir() {
#if defined(_WIN32)
  // Forward slashes: the tests join paths with "/".
  std::random_device rd;
  for (int i = 0; i < 100; i++) {
    auto t = fsys::temp_directory_path() / ("tureen-modules-" + std::to_string(rd()));
    std::error_code ec;
    if (fsys::create_directory(t, ec)) {
      auto real = fsys::canonical(t, ec);
      return (ec ? t : real).generic_u8string();
    }
  }
  return {};
#else
  std::string t = (fsys::temp_directory_path() / "tureen-modules-XXXXXX").string();
  char *p = mkdtemp(t.data());
  if (!p) return {};
  // The fs module checks scopes on resolved paths; on macOS the temporary
  // directory sits behind the /var -> /private/var symlink.
  std::error_code ec;
  auto real = fsys::canonical(p, ec);
  return ec ? std::string(p) : real.string();
#endif
}

#if defined(_WIN32)
const char *const kEcho = "echo";  // process is not implemented on Windows
#else
const char *const kEcho = "/bin/echo";
#endif

std::string quote(const std::string &s) { return json::write(json::Value::string(s)); }

// The form the runtime reports paths in: backslashes on Windows.
std::string native(const std::string &p) {
#if defined(_WIN32)
  return fsys::u8path(p).make_preferred().u8string();
#else
  return p;
#endif
}

struct Fixture {
  std::string root;  // in the fs scope
  std::string outside;
  std::unique_ptr<Runtime> rt;
  StdContext ctx;
  tureen_window *w = nullptr;
  int next_id = 1;

  explicit Fixture(Profile profile = Profile::Full, std::function<void(StdContext &)> tweak = {}) {
    fake::reset();
    root = temp_dir();
    outside = temp_dir();
    std::string manifest = R"({
      "app": {"id": "dev.tureen.tests.modules", "version": "1.0.0"},
      "capabilities": [{
        "id": "all", "windows": ["*"],
        "permissions": ["fs:*", "dialog:*", "clipboard:*", "shell:open", "notification:show", "menu:set",
                        "dragdrop:receive", "tray:set", "store:*", "log:write", "process:*", "http:fetch",
                        "deeplink:read", "updater:*", "event:emit", "os:read"],
        "scopes": {
          "fs": {"allow": [)" + quote(root + "/**") + "," + quote(root) + R"(]},
          "shell": {"allow": ["https://*", "https://**"]},
          "store": {"allow": ["default", "settings"]},
          "process": {"allow": ["echo", "greet"]},
          "http": {"allow": ["https://api.example.com/**"]}
        }
      }],
      "modules": {
        "process": {"commands": {
          "echo": {"program": ")" + std::string(kEcho) + R"(", "allowOverride": true,
                   "args": ["hello", {"enum": ["a", "b"]}]},
          "greet": {"program": "sh", "args": ["-c", "printf '%s' \"$NAME\""], "env": {"NAME": "tureen"}}
        }},
        "deeplink": {"schemes": ["tureen-test"]}
      }
    })";
    std::string error;
    auto m = parse_manifest(manifest, error);
    CHECK(m.has_value());
    if (!m) std::printf("manifest: %s\n", error.c_str());
    rt = std::make_unique<Runtime>();
    policy::Policy p;
    p.capabilities = m->capabilities;
    rt->set_policy(std::move(p));
    rt->set_dev_mode(true);
    ctx.app = m->app;
    ctx.dirs.app_data = root + "/appdata";
    ctx.dirs.app_log = root + "/logs";
    ctx.dirs.app_cache = root + "/cache";
    ctx.dirs.app_config = root + "/config";
    ctx.dirs.temp = root;
    auto config = parse_module_config(m->modules, error);
    CHECK(config.has_value());
    if (config) ctx.config = std::move(*config);
    ctx.deeplinks = {"tureen-test://open/1"};
    if (tweak) tweak(ctx);
    register_core_modules(*rt, ctx.app, ctx.dirs);
    register_std_modules(*rt, ctx, profile);
    CHECK(rt->init() == TUREEN_OK);
    // The fixture window stands in for a tureen.json windows[] entry, so
    // persisted grants can apply to it.
    WindowOptions opts;
    opts.from_manifest = true;
    CHECK(rt->open_window(opts).has_value());
    w = fake::window(0);
  }
  ~Fixture() {
    if (rt) fake::settle([&] { return rt->stats().tasks_alive == 0; }, 5000);
    for (int i = 0; i < 3; i++) fake::drain_once(1);
    rt.reset();
    fake::reset();
    std::error_code ec;
    fsys::remove_all(root, ec);
    fsys::remove_all(outside, ec);
  }
  std::string call(const std::string &op, const std::string &args = "{}") {
    std::string msg = R"({"k":"call","id":)" + std::to_string(next_id++) + R"(,"op":")" + op + R"(","args":)" + args + "}";
    int t = fake::send(w, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 10000);
    return fake::reply(t).value_or("<none>");
  }
  bool ok(const std::string &reply) {
    bool good = contains(reply, R"("ok":true)");
    if (!good) std::printf("  reply: %.300s\n", reply.c_str());  // context for the CHECK below
    return good;
  }
  bool events_contain(const std::string &part) {
    for (const auto &e : fake::evaluated(w))
      if (contains(e, part)) return true;
    return false;
  }
};

void write_file(const std::string &path, const std::string &text) { std::ofstream(path, std::ios::binary) << text; }

std::string read_text(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A tiny POSIX executable that ignores its arguments. Windows has no
// process module, so the file is only written for compilation there.
void make_executable(const std::string &path, const std::string &body) {
#if defined(_WIN32)
  write_file(path, body);
#else
  write_file(path, "#!/bin/sh\n" + body + "\n");
  CHECK(::chmod(path.c_str(), 0755) == 0);
#endif
}

// A private app data directory whose override file is already in place, so
// the load path of register_process sees it.
struct PresetAppData {
  std::string dir = temp_dir();
  explicit PresetAppData(const std::string &override_text) {
    CHECK(!dir.empty());
    std::error_code ec;
    fsys::create_directories(fsys::u8path(dir) / ".tureen", ec);
    CHECK(!ec);
    write_file((fsys::u8path(dir) / ".tureen" / "program-overrides.json").u8string(), override_text);
  }
  ~PresetAppData() {
    std::error_code ec;
    fsys::remove_all(dir, ec);
  }
};

// An app data directory that outlives one runtime, for restart tests.
struct PersistentAppData {
  std::string dir = temp_dir();
  PersistentAppData() { CHECK(!dir.empty()); }
  ~PersistentAppData() {
    std::error_code ec;
    fsys::remove_all(dir, ec);
  }
  std::string file(const std::string &name) const {
    return (fsys::u8path(dir) / ".tureen" / name).u8string();
  }
  void write(const std::string &name, const std::string &text) {
    std::error_code ec;
    fsys::create_directories(fsys::u8path(dir) / ".tureen", ec);
    CHECK(!ec);
    write_file(file(name), text);
  }
  std::string read(const std::string &name) const { return read_text(file(name)); }
};

std::string grant_entry(uint64_t id, const std::string &path, const char *access = "fs:read", bool recursive = false,
                        int64_t added = 1) {
  return R"({"id":)" + std::to_string(id) + R"(,"path":)" + quote(path) + R"(,"access":")" + access +
         R"(","recursive":)" + (recursive ? "true" : "false") + R"(,"addedAt":)" + std::to_string(added) + "}";
}

std::string grants_for_window(const std::string &label, const std::string &entries) {
  return R"({"version":1,"app":"dev.tureen.tests.modules","windows":{)" + quote(label) + ":[" + entries + "]}}";
}

// The id of a grant in a dialog.listGrants reply, by path and kind.
std::optional<uint64_t> grant_id_for(const std::string &reply, const std::string &path, bool persisted) {
  auto parsed = json::parse(reply);
  if (!parsed.ok()) return std::nullopt;
  const json::Value *value = parsed.value.get("value");
  if (!value || !value->is_array()) return std::nullopt;
  for (const auto &o : value->items()) {
    const json::Value *p = o.get("path"), *id = o.get("id"), *pe = o.get("persisted");
    if (!p || !id || !pe || !p->is_string() || !id->is_number() || !pe->is_bool()) continue;
    if (p->text() == path && pe->as_bool() == persisted) return static_cast<uint64_t>(*id->as_int());
  }
  return std::nullopt;
}

// How many entries dialog.listGrants reports for one path, access and kind.
int grant_count(const std::string &reply, const std::string &path, const char *access, bool persisted) {
  auto parsed = json::parse(reply);
  if (!parsed.ok()) return 0;
  const json::Value *value = parsed.value.get("value");
  if (!value || !value->is_array()) return 0;
  int count = 0;
  for (const auto &o : value->items()) {
    const json::Value *p = o.get("path"), *a = o.get("access"), *pe = o.get("persisted");
    if (!p || !a || !pe || !p->is_string() || !a->is_string() || !pe->is_bool()) continue;
    if (p->text() == path && a->text() == access && pe->as_bool() == persisted) count++;
  }
  return count;
}

// Adds commands from a {"process":{"commands":...}} snippet and allows them
// in the fixture's process scope.
void merge_commands(Fixture &f, const std::string &text) {
  std::string error;
  auto extra = parse_module_config(json::parse(text).value, error);
  CHECK(extra.has_value());
  if (!extra) {
    std::printf("  commands: %s\n", error.c_str());
    return;
  }
  auto p = f.rt->policy();
  for (const auto &kv : extra->commands) {
    f.ctx.config.commands[kv.first] = kv.second;
    for (auto &c : p.capabilities)
      for (auto &s : c.scopes)
        if (s.first == "process") s.second.allow.push_back(kv.first);
  }
  f.rt->set_policy(std::move(p));
}

std::string json_strings(const std::vector<std::string> &values) {
  std::string o = "[";
  for (size_t i = 0; i < values.size(); i++) o += (i ? "," : "") + quote(values[i]);
  return o + "]";
}

}  // namespace

// Dialogs, clipboard, shell, notifications, menus, tray, drag and drop and
// http.fetch are declared for Linux, macOS and Windows (runtime/ops); elsewhere
// the runtime answers E_UNSUPPORTED before the fake PAL is reached.
#define LINUX_MODULES_ONLY()                                                     \
  do {                                                                           \
    if (ops::current_platform() != ops::kLinux &&                                \
        ops::current_platform() != ops::kMacos &&                                \
        ops::current_platform() != ops::kWindows) {                              \
      std::printf("  skipped: uses modules declared for desktop platforms\n");   \
      return;                                                                    \
    }                                                                            \
  } while (0)

// Symbolic links need a privilege on Windows; process is POSIX only.
#if defined(_WIN32)
#define POSIX_ONLY()                                \
  do {                                              \
    std::printf("  skipped: POSIX only\n");         \
    return;                                         \
  } while (0)
#else
#define POSIX_ONLY() \
  do {               \
  } while (0)
#endif

TEST(module_config) {
  std::string error;
  auto parse = [&](const char *text) {
    error.clear();
    return parse_module_config(json::parse(text).value, error);
  };
  CHECK(parse("null").has_value());
#if defined(_WIN32)
  CHECK(parse(R"({"process":{"commands":{"ls":{"program":"C:/bin/ls.exe","args":["-l",{"path":"read"},{"regex":"[a-z]+"}]}}}})"));
#else
  CHECK(parse(R"({"process":{"commands":{"ls":{"program":"/bin/ls","args":["-l",{"path":"read"},{"regex":"[a-z]+"}]}}}})"));
#endif
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"../bin/ls"}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[{"path":"exec"}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[{"regex":"("}]}}}})"));
  CHECK(!parse(R"({"deeplink":{"schemes":["https"]}})"));
  CHECK(!parse(R"({"deeplink":{"schemes":["bad scheme"]}})"));
  CHECK(parse(R"({"deeplink":{"schemes":["Tureen-Test"],"singleInstance":true}})"));
  CHECK(!parse(R"({"deeplink":{"singleInstance":"yes"}})"));
  CHECK(!parse(R"({"updater":{"endpoint":"http://updates.example.com/app.json","pubkeys":["x"]}})"));
  CHECK(!parse(R"({"updater":{"endpoint":"https://updates.example.com/app.json"}})"));
  CHECK(!parse(R"({"updater":{"endpoint":"http://localhost:invalid/app.json","pubkeys":["test"]}})"));
  CHECK(parse(R"({"updater":{"endpoint":"http://localhost:8443/app.json","pubkeys":["test"]}})"));
  CHECK(!parse(R"({"nope":{}})"));
  CHECK(!error.empty());
  CHECK(parse_profile("full") == Profile::Full);
  CHECK(parse_profile("standard") == Profile::Standard);
  CHECK(parse_profile("other") == Profile::Minimal);
}

// Process templates: groups, blocks and the exclusive list. Errors name the
// offending key; every entry is checked by parse_module_config.
TEST(process_template_config) {
  std::string error;
  auto parse = [&](const char *text) {
    error.clear();
    return parse_module_config(json::parse(text).value, error);
  };
  CHECK(parse(R"({"process":{"commands":{"render":{"program":"ffmpeg","args":[
    "-hide_banner","-y",
    {"group":"video","max":64,"min":1,"item":["-ss",{"regex":"[0-9.]+"},"-i",{"path":"read"}]},
    {"group":"maps","max":2,"min":1,"item":["-map",{"regex":"^\\[[a-z]+\\]$"}]},
    {"block":"crf","item":["-crf",{"regex":"[0-9]+"}]},
    {"block":"bitrate","item":["-b:v",{"regex":"[0-9]+k"}]},
    {"block":"required","required":true,"item":["-x"]},
    {"path":"write"}],
    "exclusive":["crf","bitrate"]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":2,"item":["-i"],"nope":1}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":0,"item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":129,"item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":"2","item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":2,"min":3,"item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","item":["-i"]},{"group":"g","item":["-j"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b","item":["-i"]},{"block":"b","item":["-j"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"bad name","item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","item":[{"group":"inner","item":["-i"]}]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b","required":"yes","item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b","item":["-i"]}],"exclusive":["b","nope"]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b","item":["-i"]}],"exclusive":["b"]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b","item":["-i"]},{"block":"c","item":["-j"]}],"exclusive":["b","b"]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","item":["-i"]},{"block":"b","item":["-j"]}],"exclusive":["g","b"]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","max":2,"min":-1,"item":["-i"]}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"block":"b"}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g"}]}}}})"));
  CHECK(!parse(R"({"process":{"commands":{"x":{"program":"/bin/ls","args":[
    {"group":"g","item":[]}]}}}})"));
}

// A command's program is one candidate or a list of up to 16. A candidate is
// an absolute path, a path under $EXEDIR, $RESOURCE or $APPDATA, or a bare
// name without separators.
TEST(process_program_config) {
  std::string error;
  auto parse = [&](const std::string &body) {
    error.clear();
    return parse_module_config(json::parse(R"({"process":{"commands":{"x":)" + body + "}}}").value, error);
  };
#if defined(_WIN32)
  CHECK(parse(R"({"program":"C:/Windows/System32/echo.exe"})"));
#else
  CHECK(parse(R"({"program":"/bin/echo"})"));
#endif
  CHECK(parse(R"({"program":"echo"})"));
  CHECK(parse(R"({"program":"$EXEDIR/ffmpeg"})"));
  CHECK(parse(R"({"program":"$RESOURCE/bin/ffmpeg"})"));
  CHECK(parse(R"({"program":"$APPDATA/bin/ffmpeg"})"));
  CHECK(parse(R"({"program":["$EXEDIR/ffmpeg","$RESOURCE/bin/ffmpeg","$APPDATA/bin/ffmpeg","ffmpeg"]})"));
  std::string sixteen = "[";
  for (int i = 0; i < 16; i++) sixteen += (i ? "," : "") + quote("candidate" + std::to_string(i));
  sixteen += "]";
  CHECK(parse(R"({"program":)" + sixteen + "}"));
  CHECK(parse(R"({"program":"echo","allowOverride":true})"));
  CHECK(parse(R"({"program":"echo","allowOverride":false})"));

  CHECK(!parse(R"({"program":""})"));
  CHECK(!parse(R"({"program":[]})"));
  CHECK(!parse(R"({"program":"bin/ffmpeg"})"));
  CHECK(!parse(R"({"program":"./ffmpeg"})"));
  CHECK(!parse(R"({"program":"$HOME/ffmpeg"})"));
  CHECK(!parse(R"({"program":"$DOCUMENT/ffmpeg"})"));
  CHECK(parse(R"({"program":"$EXEDIR"})"));  // expands to a directory; resolution skips it
  CHECK(!parse(R"({"program":["echo",""]})"));
  CHECK(!parse(R"({"program":["echo",7]})"));
  std::string seventeen = "[";
  for (int i = 0; i < 17; i++) seventeen += (i ? "," : "") + quote("candidate" + std::to_string(i));
  seventeen += "]";
  CHECK(!parse(R"({"program":)" + seventeen + "}"));
  CHECK(!parse(R"({"program":"echo","allowOverride":"yes"})"));
  CHECK(!parse(R"({"program":"echo","allowOverride":true,"nope":1})"));
}

TEST(fs_round_trip) {
  Fixture f;
  std::string a = f.root + "/a.txt", b = f.root + "/b.txt", d = f.root + "/dir";
  CHECK(f.ok(f.call("fs.writeTextFile", R"({"path":)" + quote(a) + R"(,"contents":"héllo"})")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(a) + "}"), R"("value":"héllo")"));
  CHECK(f.ok(f.call("fs.writeTextFile", R"({"path":)" + quote(a) + R"(,"contents":"!","append":true})")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(a) + "}"), R"("value":"héllo!")"));
  CHECK(contains(f.call("fs.writeTextFile", R"({"path":)" + quote(a) + R"(,"contents":"x","createNew":true})"),
                 "E_ALREADY_EXISTS"));
  CHECK(contains(f.call("fs.exists", R"({"path":)" + quote(a) + "}"), R"("value":true)"));
  CHECK(contains(f.call("fs.stat", R"({"path":)" + quote(a) + "}"), R"("type":"file")"));
  CHECK(f.ok(f.call("fs.mkdir", R"({"path":)" + quote(d + "/x/y") + R"(,"recursive":true})")));
  CHECK(f.ok(f.call("fs.copyFile", R"({"from":)" + quote(a) + R"(,"to":)" + quote(b) + "}")));
  CHECK(!f.ok(f.call("fs.copyFile", R"({"from":)" + quote(a) + R"(,"to":)" + quote(a) + R"(,"overwrite":true})")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(a) + "}"), "héllo!"));
  CHECK(f.ok(f.call("fs.rename", R"({"from":)" + quote(b) + R"(,"to":)" + quote(d + "/b.txt") + "}")));
  std::string list = f.call("fs.readDir", R"({"path":)" + quote(d) + "}");
  CHECK(contains(list, R"("name":"b.txt")") && contains(list, R"("name":"x")"));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(f.root + "/none") + "}"), "E_NOT_FOUND"));
  CHECK(f.ok(f.call("fs.remove", R"({"path":)" + quote(d) + R"(,"recursive":true})")));
  CHECK(contains(f.call("fs.exists", R"({"path":)" + quote(d) + "}"), R"("value":false)"));
}

TEST(fs_text_crosses_read_buffer) {
  Fixture f;
  const std::string path = quote(f.root + "/chunks.txt");
  const std::string text = std::string(65535, 'x') + "é!";
  CHECK(f.ok(f.call("fs.writeTextFile", R"({"path":)" + path + R"(,"contents":)" + quote(text) + "}")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + path + "}"), quote(text)));
}

TEST(fs_scope) {
  Fixture f;
  std::string secret = f.outside + "/secret.txt";
  write_file(secret, "no");
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(secret) + "}"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(f.root + "/../" +
                                                fsys::path(f.outside).filename().string() + "/secret.txt") + "}"),
                 "E_PERMISSION_DENIED"));
#if !defined(_WIN32)
  // A symlink inside the scope that points outside is denied too.
  std::string link = f.root + "/link.txt";
  CHECK(symlink(secret.c_str(), link.c_str()) == 0);
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(link) + "}"), "E_PERMISSION_DENIED"));
#endif
  // Copying out of the scope needs fs:write on the target.
  write_file(f.root + "/in.txt", "x");
  CHECK(contains(f.call("fs.copyFile", R"({"from":)" + quote(f.root + "/in.txt") + R"(,"to":)" +
                                           quote(f.outside + "/out.txt") + "}"),
                 "E_PERMISSION_DENIED"));
  CHECK(!fsys::exists(f.outside + "/out.txt"));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":"relative.txt"})"), "E_"));
}

TEST(dialog_session_grants) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string picked = f.outside + "/picked.txt";
  write_file(picked, "chosen");
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), "E_PERMISSION_DENIED"));
  fake::next_file_dialog({picked});
  std::string r = f.call("dialog.open", R"({"title":"Pick","filters":[{"name":"Text","extensions":["txt"]}]})");
  CHECK(contains(r, quote(native(picked))));
  if (!contains(r, quote(native(picked)))) std::printf("  dialog.open: %.300s\n", r.c_str());
  CHECK_EQ(fake::last_dialog_title(), std::string("Pick"));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), R"("value":"chosen")"));
  // Read access only: writing the picked file is still denied.
  CHECK(contains(f.call("fs.writeTextFile", R"({"path":)" + quote(picked) + R"(,"contents":"x"})"),
                 "E_PERMISSION_DENIED"));
  std::string grants = f.call("dialog.listGrants");
  CHECK(contains(grants, R"("access":"read")"));
  // A policy reload (dev mode) keeps the grant.
  f.rt->set_policy(f.rt->policy());
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), R"("value":"chosen")"));
  CHECK(f.ok(f.call("dialog.revokeGrant", R"({"id":1})")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), "E_PERMISSION_DENIED"));
  // Cancelled dialogs return an empty list and grant nothing.
  fake::next_file_dialog({});
  CHECK(contains(f.call("dialog.open"), R"("value":[])"));
  // Save grants read and write access to the chosen path only.
  std::string target = f.outside + "/saved.txt";
  fake::next_file_dialog({target});
  CHECK(contains(f.call("dialog.save", R"({"defaultName":"saved.txt"})"), quote(native(target))));
  CHECK(f.ok(f.call("fs.writeTextFile", R"({"path":)" + quote(target) + R"(,"contents":"ok"})")));
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(target) + "}"), R"("value":"ok")"));
  CHECK(contains(f.call("fs.stat", R"({"path":)" + quote(target) + "}"), R"("type":"file")"));
  std::string saved = f.call("dialog.listGrants");
  CHECK_EQ(grant_count(saved, native(target), "read", false), 1);
  CHECK_EQ(grant_count(saved, native(target), "write", false), 1);
  // A repeated save pick refreshes nothing and adds no duplicate grants.
  fake::next_file_dialog({target});
  CHECK(contains(f.call("dialog.save"), quote(native(target))));
  saved = f.call("dialog.listGrants");
  CHECK_EQ(grant_count(saved, native(target), "read", false), 1);
  CHECK_EQ(grant_count(saved, native(target), "write", false), 1);
  // shell.open and shell.reveal need fs:read, which the save pick now grants.
  CHECK(f.ok(f.call("shell.open", R"({"path":)" + quote(target) + "}")));
  CHECK(f.ok(f.call("shell.reveal", R"({"path":)" + quote(target) + "}")));
  // A sibling outside the pick is still denied for read and write.
  write_file(f.outside + "/other.txt", "no");
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(f.outside + "/other.txt") + "}"),
                 "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("fs.writeTextFile", R"({"path":)" + quote(f.outside + "/other.txt") + R"(,"contents":"x"})"),
                 "E_PERMISSION_DENIED"));
  fake::next_message_answer(1);
  CHECK(contains(f.call("dialog.confirm", R"({"message":"Sure?"})"), R"("value":true)"));
  fake::next_message_answer(0);
  CHECK(contains(f.call("dialog.confirm", R"({"message":"Sure?"})"), R"("value":false)"));
}

TEST(dialog_identity_and_navigation) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string picked = f.outside + "/folder/file";
  fsys::create_directory(f.outside + "/folder");
  write_file(picked, "chosen");
  fake::next_file_dialog({picked});
  fake::send(f.w, R"({"k":"call","id":123,"op":"dialog.open","args":{}})");
  fake::new_document(f.w);
  fake::drain_once(1);
  CHECK(f.rt->session_grants(f.rt->window_id_of(f.w)).empty());
  fake::next_file_dialog({picked});
  CHECK(f.ok(f.call("dialog.open")));
#if !defined(_WIN32)
  // On POSIX a backslash is part of the name, not a separator.
  std::string distinct = f.outside + "/folder\\file";
  write_file(distinct, "different");
  CHECK(!f.ok(f.call("fs.readTextFile", R"({"path":)" + quote(distinct) + "}")));
#endif
}

TEST(watch_ends_with_its_grant) {
  LINUX_MODULES_ONLY();
  Fixture f;
  fake::next_file_dialog({f.outside});
  CHECK(contains(f.call("dialog.open", R"({"directory":true})"), quote(native(f.outside))));
  std::string w = f.call("fs.watch", R"({"path":)" + quote(f.outside) + "}");
  CHECK(f.ok(w));
  write_file(f.outside + "/one.txt", "1");
  fake::settle([&] { return f.events_contain("one.txt"); }, 3000);
  CHECK(f.events_contain("one.txt"));
  CHECK(f.ok(f.call("dialog.revokeGrant", R"({"id":1})")));
  write_file(f.outside + "/two.txt", "2");
  fake::settle([&] { return f.events_contain("two.txt"); }, 1500);
  CHECK(!f.events_contain("two.txt"));
  // The watch is gone: unwatch no longer finds it.
  CHECK(contains(f.call("fs.unwatch", R"({"watch":1})"), "E_NOT_FOUND"));
}

// A persisted pick loads before the first window, lists with its stable id,
// survives a restart and is deleted by dialog.revokeGrant (ADR 0013).
TEST(persisted_grants_restart_list_revoke) {
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string picked = media.dir + "/clip.txt";
  write_file(picked, "media");
  ad.write("grants.json", grants_for_window("main", grant_entry(41, picked)));
  auto read = [&](Fixture &f) { return f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"); };
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(read(f), R"("value":"media")"));
    std::string grants = f.call("dialog.listGrants");
    CHECK(contains(grants, R"("id":41)"));
    CHECK(contains(grants, R"("persisted":true)"));
    CHECK(contains(grants, R"("addedAt":1)"));
    CHECK(f.ok(f.call("dialog.revokeGrant", R"({"id":41})")));
    CHECK(contains(read(f), "E_PERMISSION_DENIED"));
    CHECK(!contains(ad.read("grants.json"), "clip.txt"));
  }
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(read(f), "E_PERMISSION_DENIED"));  // the deletion was written
  }
  // A dialog pick with persist true is written and survives a restart.
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    fake::next_file_dialog({picked});
    CHECK(contains(f.call("dialog.open", R"({"persist":true})"), quote(native(picked))));
    CHECK(contains(read(f), R"("value":"media")"));
    std::string grants = f.call("dialog.listGrants");
    CHECK(contains(grants, R"("persisted":true)"));
    // A session pick appears next to the persisted one.
    std::string extra = media.dir + "/extra.txt";
    write_file(extra, "extra");
    fake::next_file_dialog({extra});
    CHECK(f.ok(f.call("dialog.open")));
    grants = f.call("dialog.listGrants");
    CHECK(contains(grants, R"("persisted":true)"));
    CHECK(contains(grants, R"("persisted":false)"));
    CHECK(contains(ad.read("grants.json"), quote(picked)));
#if !defined(_WIN32)
    struct stat sb {};
    CHECK(::stat(ad.file("grants.json").c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600);
    CHECK(::stat((ad.dir + "/.tureen").c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0700);
#endif
  }
  uint64_t id = 0;
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(read(f), R"("value":"media")"));
    auto found = grant_id_for(f.call("dialog.listGrants"), native(picked), true);
    CHECK(found.has_value());
    if (found) id = *found;
  }
  CHECK(id != 0);
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(f.ok(f.call("dialog.revokeGrant", R"({"id":)" + std::to_string(id) + "}")));
    CHECK(contains(read(f), "E_PERMISSION_DENIED"));
  }
}

TEST(persisted_save_grant) {
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string target = media.dir + "/out.txt";
  auto write = [&](Fixture &f) {
    return f.call("fs.writeTextFile", R"({"path":)" + quote(target) + R"(,"contents":"ok"})");
  };
  auto read = [&](Fixture &f) { return f.call("fs.readTextFile", R"({"path":)" + quote(target) + "}"); };
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    fake::next_file_dialog({target});
    CHECK(contains(f.call("dialog.save", R"({"persist":true})"), quote(native(target))));
    CHECK(f.ok(write(f)));
    // Save grants fs:write and fs:read: the app can read back the file.
    CHECK(contains(read(f), R"("value":"ok")"));
    std::string grants = f.call("dialog.listGrants");
    CHECK_EQ(grant_count(grants, native(target), "read", true), 1);
    CHECK_EQ(grant_count(grants, native(target), "write", true), 1);
    // A repeated pick refreshes the existing entries instead of adding more.
    fake::next_file_dialog({target});
    CHECK(contains(f.call("dialog.save", R"({"persist":true})"), quote(native(target))));
    grants = f.call("dialog.listGrants");
    CHECK_EQ(grant_count(grants, native(target), "read", true), 1);
    CHECK_EQ(grant_count(grants, native(target), "write", true), 1);
    std::string file = ad.read("grants.json");
    CHECK(contains(file, R"("access":"fs:read")"));
    CHECK(contains(file, R"("access":"fs:write")"));
    CHECK(f.ok(f.call("fs.stat", R"({"path":)" + quote(target) + "}")));
    CHECK(f.ok(f.call("shell.open", R"({"path":)" + quote(target) + "}")));
    CHECK(f.ok(f.call("shell.reveal", R"({"path":)" + quote(target) + "}")));
  }
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(f.ok(write(f)));
    CHECK(contains(read(f), R"("value":"ok")"));
    CHECK(f.ok(f.call("fs.stat", R"({"path":)" + quote(target) + "}")));
  }
}

TEST(persisted_grants_need_capability_and_manifest_window) {
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string picked = media.dir + "/clip.txt";
  std::string other = media.dir + "/other.txt";
  write_file(picked, "media");
  write_file(other, "other");
  ad.write("grants.json", R"({"version":1,"app":"dev.tureen.tests.modules","windows":{"main":[)" +
                              grant_entry(1, picked) + R"(],"other":[)" + grant_entry(2, other) + "]}}");
  auto read = [&](Fixture &f, const std::string &path) {
    return f.call("fs.readTextFile", R"({"path":)" + quote(path) + "}");
  };
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(read(f, picked), R"("value":"media")"));
    // Only the matching manifest label applies.
    CHECK(!contains(f.call("dialog.listGrants"), "other.txt"));
    CHECK(contains(read(f, other), "E_PERMISSION_DENIED"));
    // A window without fs:read cannot use the persisted entry.
    auto p = f.rt->policy();
    for (auto &c : p.capabilities) c.permissions = {"dialog:*", "dragdrop:receive"};
    f.rt->set_policy(std::move(p));
    CHECK(contains(read(f, picked), "E_PERMISSION_DENIED"));
  }
  {
    // Deny rules still win over a persisted grant.
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    auto p = f.rt->policy();
    p.capabilities.front().scopes.at("fs").deny.push_back(picked);
    f.rt->set_policy(std::move(p));
    std::string r = read(f, picked);
    CHECK(contains(r, "E_PERMISSION_DENIED"));
    CHECK(contains(r, "scope-denied"));
  }
  {
    // window.create (or any later window) never inherits a manifest label's
    // persisted grant, even with the permission.
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(read(f, picked), R"("value":"media")"));
    fake::close(f.w);
    fake::drain_once(1);
    WindowOptions o;
    o.label = "main";
    CHECK(f.rt->open_window(o).has_value());
    f.w = fake::window(1);
    CHECK(f.w != nullptr);
    CHECK(contains(read(f, picked), "E_PERMISSION_DENIED"));
    CHECK(contains(f.call("dialog.listGrants"), R"("value":[])"));
  }
}

TEST(persisted_grants_symlink_swap_and_restore) {
#if defined(_WIN32)
  std::printf("  skipped: symbolic links need a privilege on Windows\n");
  return;
#else
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string picked = media.dir + "/clip.txt";
  std::string secret = media.dir + "/secret.txt";
  write_file(picked, "media");
  write_file(secret, "secret");
  ad.write("grants.json", grants_for_window("main", grant_entry(1, picked)));
  Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
  auto read = [&](const std::string &path) {
    return f.call("fs.readTextFile", R"({"path":)" + quote(path) + "}");
  };
  CHECK(contains(read(picked), R"("value":"media")"));
  // The user picked the file, not whatever a later symlink points at.
  std::error_code ec;
  fsys::remove(fsys::u8path(picked), ec);
  CHECK(!ec);
  fsys::create_symlink(fsys::u8path(secret), fsys::u8path(picked), ec);
  if (ec) {
    std::printf("  skipped: cannot create a symlink here\n");
    return;
  }
  std::string swapped = read(picked);
  CHECK(contains(swapped, "E_PERMISSION_DENIED"));
  CHECK(!contains(swapped, R"("value":"secret")"));
  // Replacing the link with the original file restores the grant.
  fsys::remove(fsys::u8path(picked), ec);
  write_file(picked, "media");
  CHECK(contains(read(picked), R"("value":"media")"));
  // A deny rule for the granted path wins over the persisted grant.
  auto p = f.rt->policy();
  p.capabilities.front().scopes.at("fs").deny.push_back(picked);
  f.rt->set_policy(std::move(p));
  std::string denied = read(picked);
  CHECK(contains(denied, "E_PERMISSION_DENIED"));
  CHECK(contains(denied, "scope-denied"));
#endif
}

TEST(persisted_grants_file_guards) {
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string picked = media.dir + "/clip.txt";
  write_file(picked, "media");
  auto expect_ignored = [&](const std::string &text, const std::string &reason) {
    ad.write("grants.json", text);
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), "E_PERMISSION_DENIED"));
    std::string log = read_text(f.ctx.dirs.app_log + "/app.log");
    CHECK(contains(log, "ignoring the grants file"));
    CHECK(contains(log, reason));
  };
  expect_ignored("not json", "not valid JSON");
  expect_ignored(std::string((1u << 20) + 1, 'x'), "larger than 1 MiB");
  expect_ignored(R"({"version":1,"app":"other","windows":{}})", "another app id");
  expect_ignored(R"({"version":1,"app":"dev.tureen.tests.modules","windows":{},"extra":1})",
                 "expected exactly a version, app and windows object");
  expect_ignored(grants_for_window("main", grant_entry(1, picked) + "," + grant_entry(1, picked + "2")),
                 "duplicate entry id");
  expect_ignored(grants_for_window("main", grant_entry(1, picked) + "," + grant_entry(2, picked)), "duplicate entry");
  expect_ignored(grants_for_window("main",
                                   R"({"id":1,"path":)" + quote(picked) +
                                       R"(,"access":"fs:read","recursive":false,"addedAt":1,"extra":true})"),
                 "exactly id, path");
  expect_ignored(grants_for_window("main",
                                   R"({"id":1,"path":)" + quote(picked) +
                                       R"(,"access":"execute","recursive":false,"addedAt":1})"),
                 "not fs:read or fs:write");
  std::string many;
  for (int i = 0; i < 1025; i++)
    many += (i ? "," : "") + grant_entry(static_cast<uint64_t>(i + 1), media.dir + "/f" + std::to_string(i));
  expect_ignored(grants_for_window("main", many), "more than 1024");
}

TEST(grants_private_path) {
  LINUX_MODULES_ONLY();
  Fixture f(Profile::Standard);
  std::string picked = f.outside + "/picked.txt";
  write_file(picked, "chosen");
  fake::next_file_dialog({picked});
  CHECK(f.ok(f.call("dialog.open", R"({"persist":true})")));
  std::string dir = f.ctx.dirs.app_data + "/.tureen";
  std::string file = dir + "/grants.json";
  CHECK(fsys::exists(file));

  auto denied = [&](const std::string &op, const std::string &args) {
    std::string r = f.call(op, args);
    CHECK(contains(r, "E_PERMISSION_DENIED"));
    CHECK(contains(r, "reserved-path"));
  };
  denied("fs.readTextFile", R"({"path":)" + quote(file) + "}");
  denied("fs.readFile", R"({"path":)" + quote(file) + "}");
  denied("fs.readTextFile", R"({"path":)" + quote(dir) + "}");
  denied("fs.readDir", R"({"path":)" + quote(dir) + "}");
  denied("fs.writeTextFile", R"({"path":)" + quote(file) + R"(,"contents":"forge"})");
  denied("fs.writeFile", R"({"path":)" + quote(file) + R"(,"append":true})");
  denied("fs.remove", R"({"path":)" + quote(file) + "}");
  denied("fs.remove", R"({"path":)" + quote(f.ctx.dirs.app_data) + R"(,"recursive":true})");
  CHECK(fsys::exists(file));
  // A sibling with the same prefix is not private.
  CHECK(f.ok(f.call("fs.writeTextFile",
                    R"({"path":)" + quote(f.ctx.dirs.app_data + "/.tureen-other") + R"(,"contents":"ok"})")));

  // The asset route uses the same scope check.
  int asset = fake::request(f.w, "GET", "tureen://app/__tureen/file?path=" + file);
  auto response = fake::response(asset);
  CHECK(response.has_value());
  if (response) CHECK_EQ(response->status, 403);

  // Writes, creates and removals under the private directory are denied, not
  // just access to the grants file itself.
  denied("fs.writeTextFile", R"({"path":)" + quote(dir + "/new.txt") + R"(,"contents":"forge"})");
  denied("fs.mkdir", R"({"path":)" + quote(dir + "/sub") + R"(,"recursive":true})");
  denied("fs.remove", R"({"path":)" + quote(dir + "/new.txt") + "}");

  // Every window gets the denial, including one created later.
  auto id = f.rt->open_window({});
  CHECK(id.has_value());
  tureen_window *second = fake::window(1);
  CHECK(second != nullptr);
  if (second) {
    std::string msg = R"({"k":"call","id":1,"op":"fs.readTextFile","args":{"path":)" + quote(file) + "}}";
    int t = fake::send(second, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    std::string r = fake::reply(t).value_or("");
    CHECK(contains(r, "E_PERMISSION_DENIED"));
    CHECK(contains(r, "reserved-path"));
  }
  // The denied writes did not change the store.
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(picked) + "}"), R"("value":"chosen")"));
}

TEST(grants_private_path_process) {
  POSIX_ONLY();
  Fixture f;
  std::string picked = f.outside + "/picked.txt";
  write_file(picked, "chosen");
  fake::next_file_dialog({picked});
  CHECK(f.ok(f.call("dialog.open", R"({"persist":true})")));
  std::string file = f.ctx.dirs.app_data + "/.tureen/grants.json";
  merge_commands(f, R"({"process":{"commands":{"readarg":{"program":")" + std::string(kEcho) +
                        R"(","args":[{"path":"read"}]}}}})");
  std::string r = f.call("process.run", R"({"command":"readarg","args":[)" + quote(file) + "]}");
  CHECK(contains(r, "E_PERMISSION_DENIED"));
  CHECK(contains(r, "reserved-path"));
}

TEST(subtree_denials) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string folder = f.root + "/folder";
  fsys::create_directory(folder);
  std::string denied = folder + "/secret";
  auto policy = f.rt->policy();
  auto &scope = policy.capabilities.front().scopes.at("fs");
  scope.deny.push_back(denied);
  scope.allow.push_back(f.outside + "/missing/leaf");
  f.rt->set_policy(std::move(policy));
  CHECK(f.ok(f.call("fs.watch", R"({"path":)" + quote(folder) + "}")));
  write_file(denied, "kept");
  write_file(folder + "/public", "visible");
  fake::settle([&] { return f.events_contain("public"); }, 2000);
  CHECK(f.events_contain("public") && !f.events_contain("secret"));
  CHECK(contains(f.call("fs.remove", R"({"recursive":true,"path":)" + quote(folder) + "}"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("fs.rename", R"({"from":)" + quote(folder) + R"(,"to":)" + quote(f.root + "/new") + "}"),
                 "E_PERMISSION_DENIED"));
  CHECK(fsys::is_regular_file(denied));
  CHECK(!f.ok(f.call("fs.mkdir", R"({"recursive":true,"path":)" + quote(f.outside + "/missing/leaf") + "}")));
  CHECK(!fsys::exists(f.outside + "/missing"));
  CHECK(f.ok(f.call("fs.unwatch", R"({"watch":1})")));
}

TEST(desktop_context_rejects_cancelled_and_duplicate_callbacks) {
  using namespace tureen::safety::callback;
  auto old = park(1);
  CHECK(old.valid());
  forget(old);
  auto current = park(2);
  CHECK(current.valid());
  CHECK_EQ(current.index, old.index);
  CHECK(!peek<int>(old.to_context()));
  CHECK(!unpark<int>(old.to_context()));
  CHECK(peek<int>(current.to_context()) == 2);
  CHECK(unpark<int>(current.to_context()) == 2);
  CHECK(!unpark<int>(current.to_context()));
}

TEST(desktop_services) {
  LINUX_MODULES_ONLY();
  Fixture f;
  CHECK(f.ok(f.call("clipboard.writeText", R"({"text":"copied"})")));
  CHECK(contains(f.call("clipboard.readText"), R"("value":"copied")"));
  CHECK(f.ok(f.call("clipboard.writeHtml", R"({"html":"<b>x</b>","text":"x"})")));
  CHECK(contains(f.call("clipboard.readHtml"), "<b>x</b>"));
  CHECK(contains(f.call("clipboard.readText"), R"("value":"x")"));

  CHECK(f.ok(f.call("shell.open", R"({"url":"https://example.org/page"})")));
  CHECK(fake::opened_uris().size() == 1);
  CHECK(!f.ok(f.call("shell.open", R"({"url":"http://example.org/"})")));  // not in the shell scope
  CHECK(fake::opened_uris().size() == 1);

  CHECK(contains(f.call("notification.permissionState"), R"("value":"granted")"));
  std::string n = f.call("notification.show", R"({"title":"Done","body":"Build finished"})");
  CHECK(f.ok(n));
  CHECK(fake::notifications().size() == 1);
  fake::click_notification(1);
  fake::drain_once(1);
  CHECK(f.events_contain("notification.click"));
  fake::set_notification_state(-1);
  CHECK(contains(f.call("notification.permissionState"), R"("value":"unavailable")"));

  CHECK(f.ok(f.call("menu.setWindowMenu",
                    R"({"items":[{"label":"File","items":[{"id":"save","label":"Save","accelerator":"Ctrl+S"}]}]})")));
  CHECK(fake::menu_size(f.w) == 1);
  fake::click_menu(f.w, "save");
  fake::drain_once(1);
  CHECK(f.events_contain("menu.click"));
  fake::next_popup_choice("copy");
  CHECK(contains(f.call("menu.popup", R"({"items":[{"id":"copy","label":"Copy"}]})"), R"("value":"copy")"));

  std::string inside = f.root + "/dropped.txt", out = f.outside + "/dropped.txt";
  write_file(inside, "x");
  write_file(out, "x");
  fake::drop(f.w, {inside});
  CHECK(!f.events_contain("dragdrop.drop"));  // not enabled yet
  CHECK(f.ok(f.call("dragdrop.enable")));
  fake::drop(f.w, {inside, out});
  fake::drain_once(1);
  CHECK(f.events_contain("dragdrop.drop"));
  auto dropped = [&](const std::string &p) { return f.events_contain(quote(p)) || f.events_contain(quote(native(p))); };
  CHECK(dropped(inside));
  CHECK(!dropped(out));  // outside fs:read: filtered

  CHECK(f.ok(f.call("tray.set", R"({"tooltip":"Tureen"})")));
  CHECK(fake::tray_visible());
  CHECK(f.ok(f.call("tray.remove")));
  CHECK(!fake::tray_visible());

  CHECK(contains(f.call("deeplink.getCurrent"), "tureen-test://open/1"));
}

TEST(menu_roles_and_mutation) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::function<const fake::MenuItemView *(const std::vector<fake::MenuItemView> &, const std::string &)> find;
  find = [&find](const std::vector<fake::MenuItemView> &nodes, const std::string &id) -> const fake::MenuItemView * {
    for (const auto &n : nodes) {
      if (n.id == id) return &n;
      if (const auto *found = find(n.items, id)) return found;
    }
    return nullptr;
  };
  CHECK(f.ok(f.call("menu.setWindowMenu", R"({"items":[
    {"role":"app","label":"TestApp","items":[{"id":"settings","label":"Settings","accelerator":"Cmd+,"}]},
    {"label":"File","items":[
      {"id":"recent","label":"Open Recent","items":[{"id":"r1","label":"one.txt"}]},
      {"id":"save","label":"Save","accelerator":"Ctrl+S"}]},
    {"label":"Edit","items":[
      {"role":"copy","label":"Copy"},
      {"role":"paste","label":"Paste"},
      {"id":"toggle","label":"Wrap","checked":true}]}
  ]})")));
  auto tree = fake::menu_tree(f.w);
  CHECK(tree.size() == 3);
  CHECK(tree[0].role == "app" && tree[0].submenu);
  CHECK(tree[0].items.size() == 1 && tree[0].items[0].id == "settings");
  CHECK(tree[1].label == "File");
  const fake::MenuItemView *copy = find(tree, "recent");
  CHECK(copy != nullptr && copy->submenu);
  const fake::MenuItemView *role_copy = find(tree, "copy");
  CHECK(role_copy == nullptr);  // role items have no id, so they cannot emit menu.click
  CHECK(tree[2].items[0].role == "copy" && tree[2].items[0].id.empty());
  CHECK(tree[2].items[0].label == "Copy" && tree[2].items[0].enabled);

  // Custom ids keep menu.click.
  fake::click_menu(f.w, "save");
  fake::drain_once(1);
  CHECK(f.events_contain("menu.click"));
  CHECK(f.events_contain(quote("save")));

  // setItem updates each field and keeps the rest of the menu.
  CHECK(f.ok(f.call("menu.setItem",
                    R"({"id":"toggle","label":"Soft wrap","enabled":false,"checked":false,"accelerator":"Ctrl+W"})")));
  tree = fake::menu_tree(f.w);
  const fake::MenuItemView *toggle = find(tree, "toggle");
  CHECK(toggle != nullptr);
  CHECK(toggle->label == "Soft wrap" && !toggle->enabled && toggle->checked == 0);
  CHECK(toggle->accelerator == "Ctrl+W");
  CHECK(find(tree, "save") != nullptr && find(tree, "recent") != nullptr);
  CHECK(tree[0].role == "app");  // the app menu survives a mutation
  CHECK(f.ok(f.call("menu.setItem", R"({"id":"toggle","accelerator":""})")));
  CHECK(find(fake::menu_tree(f.w), "toggle")->accelerator.empty());

  CHECK(contains(f.call("menu.setItem", R"({"id":"nope","label":"x"})"), "E_NOT_FOUND"));
  CHECK(contains(f.call("menu.setItem", R"({"id":"recent","label":"x"})"), "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setItem", R"({"id":"save","checked":true})"), "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setItem", R"({"id":"copy","label":"x"})"), "E_NOT_FOUND"));

  // Open Recent: replace one submenu without touching the rest.
  CHECK(f.ok(f.call("menu.setSubmenuItems",
                    R"({"id":"recent","items":[{"id":"r2","label":"two.txt"},{"id":"r3","label":"three.txt"}]})")));
  tree = fake::menu_tree(f.w);
  CHECK(find(tree, "r1") == nullptr);
  CHECK(find(tree, "r2") != nullptr && find(tree, "r3") != nullptr);
  CHECK(find(tree, "save") != nullptr && find(tree, "toggle") != nullptr);
  CHECK(contains(f.call("menu.setSubmenuItems", R"({"id":"save","items":[]})"), "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setSubmenuItems", R"({"id":"recent","items":[{"id":"recent","label":"again"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setSubmenuItems", R"({"id":"nope","items":[]})"), "E_NOT_FOUND"));
  // The replacement honours the 4-level and 512-item caps.
  CHECK(contains(f.call("menu.setSubmenuItems",
                        R"({"id":"recent","items":[{"label":"a","items":[{"label":"b","items":[{"label":"c","items":[{"label":"d"}]}]}]}]})"),
                 "E_INVALID_ARGUMENT"));

  // Validation: roles cannot carry an id, accelerator or items, and the app
  // role is unique, top-level only.
  CHECK(contains(f.call("menu.setWindowMenu", R"({"items":[{"id":"x","role":"copy","label":"Copy"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu", R"({"items":[{"role":"nope","label":"Nope"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu", R"({"items":[{"role":"copy","label":"Copy","accelerator":"Ctrl+C"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu",
                        R"({"items":[{"role":"app","label":"A"},{"role":"app","label":"B"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu",
                        R"({"items":[{"label":"File","items":[{"role":"app","label":"A"}]}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu",
                        R"({"items":[{"id":"dup","label":"A"},{"id":"dup","label":"B"}]})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("menu.setWindowMenu",
                        R"({"items":[{"label":"a","items":[{"label":"b","items":[{"label":"c","items":[{"label":"d","items":[{"label":"e"}]}]}]}]}]})"),
                 "E_INVALID_ARGUMENT"));
  auto huge_menu = [](bool extra) {
    std::string s = R"({"items":[)";
    for (int g = 0; g < 8; g++) {
      if (g) s += ",";
      s += R"({"label":"Group","items":[)";
      int n = 63 + (extra && g == 0 ? 1 : 0);
      for (int i = 0; i < n; i++) s += std::string(i ? "," : "") + R"({"label":"-"})";
      s += "]}";
    }
    return s + "]}";
  };
  CHECK(f.ok(f.call("menu.setWindowMenu", huge_menu(false))));  // 512 items: the cap
  CHECK(fake::menu_size(f.w) == 8);
  CHECK(contains(f.call("menu.setWindowMenu", huge_menu(true)), "E_INVALID_ARGUMENT"));  // 513
  CHECK(fake::menu_size(f.w) == 8);  // the rejected menu leaves the old one

  // Empty submenus are allowed (removeAt of the last entry).
  CHECK(f.ok(f.call("menu.setWindowMenu",
                    R"({"items":[{"label":"File","items":[{"id":"recent","label":"Open Recent","items":[{"label":"x"}]}]}]})")));
  CHECK(f.ok(f.call("menu.setSubmenuItems", R"({"id":"recent","items":[]})")));
  auto after = fake::menu_tree(f.w);
  const fake::MenuItemView *recent = find(after, "recent");
  CHECK(recent != nullptr && recent->submenu && recent->items.empty());
  CHECK(f.ok(f.call("menu.setWindowMenu", R"({"items":[]})")));
  CHECK(fake::menu_size(f.w) == 0);
}

TEST(drop_grants) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string inside = f.root + "/inside.txt";
  std::string dropped = f.outside + "/dropped.txt";
  write_file(inside, "inside");
  write_file(dropped, "dropped");
  CHECK(!f.ok(f.call("dragdrop.enable", R"({"grant":"forever"})")));  // enum
  // "none" delivers the allowed path but adds nothing.
  CHECK(f.ok(f.call("dragdrop.enable")));
  fake::drop(f.w, {inside});
  fake::drain_once(1);
  CHECK(f.events_contain(quote(native(inside))));
  CHECK(contains(f.call("dialog.listGrants"), R"("value":[])"));
  // "session" grants the delivered path before the event.
  CHECK(f.ok(f.call("dragdrop.enable", R"({"grant":"session"})")));
  fake::drop(f.w, {dropped});
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(dropped) + "}"), R"("value":"dropped")"));
  fake::drain_once(1);
  CHECK(f.events_contain(quote(native(dropped))));
  // Omitting grant keeps the mode already set: a bare enable (what the Tauri
  // shim does on every subscription) does not reset the session grant.
  CHECK(f.ok(f.call("dragdrop.enable")));
  std::string again = f.outside + "/again.txt";
  write_file(again, "again");
  fake::drop(f.w, {again});
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(again) + "}"), R"("value":"again")"));
  // The same holds for persistent grants: set it, enable with no grant, and
  // the next outside drop is still stored across restarts.
  CHECK(f.ok(f.call("dragdrop.enable", R"({"grant":"persistent"})")));
  CHECK(f.ok(f.call("dragdrop.enable")));
  std::string kept = f.outside + "/kept.txt";
  write_file(kept, "kept");
  fake::drop(f.w, {kept});
  CHECK(contains(f.call("dialog.listGrants"), "kept.txt"));
  CHECK(contains(read_text(f.ctx.dirs.app_data + "/.tureen/grants.json"), "kept.txt"));
  std::string grants = f.call("dialog.listGrants");
  CHECK(contains(grants, R"("persisted":false)"));
  auto id = grant_id_for(grants, native(dropped), false);
  CHECK(id.has_value());
  if (id) {
    CHECK(f.ok(f.call("dialog.revokeGrant", R"({"id":)" + std::to_string(*id) + "}")));
    CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(dropped) + "}"), "E_PERMISSION_DENIED"));
  }
  // A withheld path is never granted.
  std::string secret = f.outside + "/secret.txt";
  write_file(secret, "secret");
  auto p = f.rt->policy();
  p.capabilities.front().scopes.at("fs").deny.push_back(secret);
  f.rt->set_policy(std::move(p));
  CHECK(f.ok(f.call("dragdrop.enable", R"({"grant":"persistent"})")));
  fake::drop(f.w, {secret});
  fake::drain_once(1);
  CHECK(!contains(f.call("dialog.listGrants"), "secret.txt"));
  CHECK(!fsys::exists(f.ctx.dirs.app_data + "/.tureen/grants.json") ||
        !contains(read_text(f.ctx.dirs.app_data + "/.tureen/grants.json"), "secret.txt"));
}

TEST(drop_grants_persist_across_restart) {
  LINUX_MODULES_ONLY();
  PersistentAppData ad, media;
  std::string dropped = media.dir + "/clip.txt";
  write_file(dropped, "clip");
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(f.ok(f.call("dragdrop.enable", R"({"grant":"persistent"})")));
    fake::drop(f.w, {dropped});
    fake::drain_once(1);
    CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(dropped) + "}"), R"("value":"clip")"));
    CHECK(contains(f.call("dialog.listGrants"), R"("persisted":true)"));
    CHECK(contains(ad.read("grants.json"), quote(dropped)));
  }
  {
    Fixture f(Profile::Standard, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(dropped) + "}"), R"("value":"clip")"));
  }
}

TEST(drag_phases_and_positions) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string inside = f.root + "/inside.txt";
  std::string outside = f.outside + "/outside.txt";
  write_file(inside, "inside");
  write_file(outside, "outside");
  auto drag_events = [&] {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto &e : fake::evaluated(f.w)) {
      size_t n = e.find("\"name\":\"dragdrop.");
      if (n == std::string::npos) continue;
      size_t a = n + 8;  // just past `"name":"`
      size_t b = e.find('"', a);
      out.emplace_back(e.substr(a, b - a), e);
    }
    return out;
  };
  fake::drag_enter(f.w, {inside}, {true, 1, 1});
  CHECK(drag_events().empty());  // drops are not enabled yet

  CHECK(f.ok(f.call("dragdrop.enable")));
  fake::drag_enter(f.w, {inside, outside}, {true, 4, 5});
  fake::drag_over(f.w, {}, {true, 6, 7});
  fake::drag_leave(f.w);
  auto events = drag_events();
  CHECK(events.size() == 3);
  CHECK(events[0].first == "dragdrop.enter" && events[1].first == "dragdrop.over" &&
        events[2].first == "dragdrop.leave");
  // Enter and over name only paths inside fs:read; no grant is added.
  CHECK(contains(events[0].second, quote(native(inside))));
  CHECK(!contains(events[0].second, quote(native(outside))));
  CHECK(contains(events[0].second, R"("position":{"x":4,"y":5})"));
  CHECK(contains(events[1].second, R"("paths":[])"));
  CHECK(contains(events[1].second, R"("position":{"x":6,"y":7})"));
  // Leave reports the last known position when the platform reports none.
  CHECK(contains(events[2].second, R"("position":{"x":6,"y":7})"));
  CHECK(contains(f.call("dialog.listGrants"), R"("value":[])"));  // enter and over never grant

  // The drop keeps the P4a grant behavior and the paths rule, and carries the
  // last over position.
  CHECK(f.ok(f.call("dragdrop.enable")));  // grant none
  fake::drag_enter(f.w, {inside}, {true, 1, 2});
  fake::drag_over(f.w, {}, {true, 9, 10});
  fake::drop(f.w, {inside, outside});
  fake::drain_once(1);
  events = drag_events();
  CHECK(events.size() == 6);
  CHECK(events[3].first == "dragdrop.enter" && events[4].first == "dragdrop.over" && events[5].first == "dragdrop.drop");
  CHECK(contains(events[5].second, quote(native(inside))));
  CHECK(!contains(events[5].second, quote(native(outside))));
  CHECK(contains(events[5].second, R"("denied":1)"));
  CHECK(contains(events[5].second, R"("position":{"x":9,"y":10})"));

  // A session grant from a folder drop is usable right after the event.
  CHECK(f.ok(f.call("dragdrop.enable", R"({"grant":"session"})")));
  std::string dropped = f.outside + "/granted.txt";
  write_file(dropped, "granted");
  fake::drag_over(f.w, {}, {true, 11, 12});
  fake::drop(f.w, {f.outside});
  CHECK(contains(f.call("fs.readTextFile", R"({"path":)" + quote(dropped) + "}"), R"("value":"granted")"));

  CHECK(f.ok(f.call("dragdrop.disable")));
  size_t before = drag_events().size();
  fake::drag_enter(f.w, {inside}, {true, 1, 1});
  CHECK(drag_events().size() == before);  // disabled: no phases

  CHECK(f.ok(f.call("dragdrop.enable")));
  auto policy = f.rt->policy();
  policy.capabilities.front().deny.push_back("dragdrop:receive");
  f.rt->set_policy(std::move(policy));
  fake::drag_enter(f.w, {inside}, {true, 1, 1});
  CHECK(drag_events().size() == before);  // denied: no phases
}

TEST(os_accent_color) {
  LINUX_MODULES_ONLY();
  Fixture f;
  CHECK(contains(f.call("os.accentColor"), R"("accent":null)"));
  fake::set_accent(std::string("#0A5BD3"));
  CHECK(contains(f.call("os.accentColor"), R"("accent":"#0A5BD3")"));
  fake::set_accent(std::nullopt);
  CHECK(contains(f.call("os.accentColor"), R"("accent":null)"));
}

TEST(shell_paths_and_reveal) {
  LINUX_MODULES_ONLY();
  Fixture f;
  std::string file = f.root + "/doc.txt";
  std::string folder = f.root + "/folder";
  std::string outside = f.outside + "/doc.txt";
  write_file(file, "doc");
  write_file(outside, "doc");
  fsys::create_directories(folder);

  CHECK(f.ok(f.call("shell.open", R"({"path":)" + quote(file) + "}")));
  CHECK(f.ok(f.call("shell.open", R"({"path":)" + quote(folder) + "}")));
  auto opened = fake::opened_uris();
  CHECK(opened.size() == 2 && opened[0] == native(file) && opened[1] == native(folder));

  CHECK(contains(f.call("shell.open", R"({"path":)" + quote(outside) + "}"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("shell.open", R"({"path":"relative.txt"})"), "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("shell.open", R"({"path":)" + quote(f.root + "/missing.txt") + "}"), "E_NOT_FOUND"));
  CHECK(contains(f.call("shell.open", R"({"url":"https://example.org/page","path":)" + quote(file) + "}"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("shell.open"), "E_INVALID_ARGUMENT"));
  CHECK(fake::opened_uris().size() == 2);  // only the two allowed paths reached the PAL

  CHECK(f.ok(f.call("shell.reveal", R"({"path":)" + quote(file) + "}")));
  CHECK(fake::opened_uris().size() == 3 && fake::opened_uris().back() == "reveal:" + native(file));
  CHECK(contains(f.call("shell.reveal", R"({"path":)" + quote(outside) + "}"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("shell.reveal", R"({"path":)" + quote(f.root + "/missing.txt") + "}"), "E_NOT_FOUND"));
  CHECK(contains(f.call("shell.reveal", R"({"path":"relative.txt"})"), "E_INVALID_ARGUMENT"));
  CHECK(fake::opened_uris().size() == 3);
}

TEST(tray_decode_budget) {
  std::string header("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
  header.resize(33);
  header[19] = header[23] = 1;
  CHECK(mod::bounded_tray_png(header));
  header[16] = 1;
  CHECK(!mod::bounded_tray_png(header));
  CHECK(!mod::bounded_tray_png(header.substr(0, 20)));
}

TEST(deeplink_argument_bounds) {
  ModuleConfig config;
  config.deeplink_schemes = {"demo"};
  std::string url = "demo:open";
  std::vector<char *> args(20, url.data());
  args[1] = nullptr;
  CHECK(deeplinks_from_args(0, nullptr, config).empty());
  CHECK(deeplinks_from_args(2, args.data(), config).empty());
  CHECK_EQ(deeplinks_from_args(3, args.data(), config).size(), size_t{1});
  CHECK_EQ(deeplinks_from_args(20, args.data(), config).size(), size_t{16});
}

TEST(deeplink_single_instance) {
  // First instance: later launches forward their URLs; only declared
  // schemes reach the page.
  {
    Fixture f(Profile::Full, [](StdContext &c) { c.config.single_instance = true; });
    CHECK(!claim_single_instance(*f.rt, f.ctx));
    CHECK(fake::single_instance_urls() == std::vector<std::string>{"tureen-test://open/1"});
    fake::forward_urls({"TUREEN-TEST://open/2", "https://example.com/", "tureen-test://bad\nline"});
    fake::settle([&] { return f.events_contain("open/2"); }, 2000);
    CHECK(f.events_contain("TUREEN-TEST://open/2"));
    CHECK(!f.events_contain("example.com"));
    CHECK(!f.events_contain("bad"));
  }
  // A second launch hands its URLs over and exits.
  {
    Fixture f(Profile::Full, [](StdContext &c) { c.config.single_instance = true; });
    fake::set_single_instance(1);
    CHECK(claim_single_instance(*f.rt, f.ctx));
  }
  // Without the setting nothing is claimed.
  {
    Fixture f;
    fake::set_single_instance(1);
    CHECK(!claim_single_instance(*f.rt, f.ctx));
  }
}

TEST(queued_callbacks_after_runtime_teardown) {
  Fixture f;
  fake::next_file_dialog({f.root});
  fake::send(f.w, R"({"k":"call","id":123,"op":"dialog.open","args":{}})");
  f.ctx.config.single_instance = true;
  CHECK(!claim_single_instance(*f.rt, f.ctx));
  auto old = std::move(f.rt);
  old.reset();
  fake::forward_urls({"tureen-test://more"});
  fake::drain_once(1);
  CHECK_EQ(fake::timers_pending(), 0u);
  CHECK(!f.events_contain("tureen-test://more"));
}

TEST(standard_profile_has_no_optional_modules) {
  LINUX_MODULES_ONLY();
  Fixture f(Profile::Standard);
  CHECK(f.ok(f.call("clipboard.writeText", R"({"text":"x"})")));
  CHECK(!f.ok(f.call("store.keys")));
  CHECK(!f.ok(f.call("process.run", R"({"command":"echo","args":["a"]})")));
}

TEST(store_and_log) {
  Fixture f;
  CHECK(f.ok(f.call("store.set", R"({"key":"theme","value":{"dark":true}})")));
  CHECK(contains(f.call("store.get", R"({"key":"theme"})"), R"("dark":true)"));
  CHECK(contains(f.call("store.keys"), "theme"));
  CHECK(f.ok(f.call("store.set", R"({"store":"settings","key":"n","value":1})")));
  CHECK(!f.ok(f.call("store.set", R"({"store":"other","key":"n","value":1})")));  // not in scope
  CHECK(f.ok(f.call("store.delete", R"({"key":"theme"})")));
  CHECK(contains(f.call("store.get", R"({"key":"theme"})"), R"("value":null)"));
  CHECK(fsys::exists(f.root + "/appdata/store/settings.json"));
  CHECK(f.ok(f.call("log.write", R"({"level":"info","message":"hello log","fields":{"n":1}})")));
  mod::app_log(f.ctx, "info", "internal record");
  std::ifstream in(f.root + "/logs/app.log");
  std::string line;
  std::getline(in, line);
  CHECK(contains(line, "hello log"));
  CHECK(json::parse(line).ok());
  std::getline(in, line);
  CHECK(contains(line, "internal record"));
  CHECK(json::parse(line).ok());
}

TEST(store_bounded_regular_files) {
  Fixture f;
  std::string dir = f.root + "/appdata/store";
  fsys::create_directories(dir);
  write_file(dir + "/settings.json", "{}");
  fsys::resize_file(dir + "/settings.json", (8u << 20) + 1);
  CHECK(contains(f.call("store.keys", R"({"store":"settings"})"), "E_LIMIT"));
#if !defined(_WIN32)
  write_file(f.outside + "/kept", "unchanged");
  fsys::create_symlink(f.outside + "/kept", dir + "/default.json.tmp");
#ifdef __linux__
  CHECK(f.ok(f.call("store.set", R"({"key":"a","value":1})")));
#else
  CHECK(!f.ok(f.call("store.set", R"({"key":"a","value":1})")));
#endif
  CHECK_EQ(fsys::file_size(f.outside + "/kept"), 9u);
  CHECK(mkfifo((f.root + "/pipe").c_str(), 0600) == 0);
  CHECK(!f.ok(f.call("fs.readTextFile", R"({"path":)" + quote(f.root + "/pipe") + "}")));
#endif
}

TEST(process_commands) {
  POSIX_ONLY();
  Fixture f;
  // `args` holds only the variable arguments; literals come from tureen.json.
  std::string r = f.call("process.run", R"({"command":"echo","args":["a"]})");
  CHECK(contains(r, R"("code":0)") && contains(r, R"(hello a\n)"));
  if (!contains(r, R"("code":0)")) std::printf("process.run: %s\n", r.c_str());
  CHECK(!f.ok(f.call("process.run", R"({"command":"echo","args":["c"]})")));      // not in the enum
  CHECK(!f.ok(f.call("process.run", R"({"command":"echo","args":["a","x"]})")));  // too many
  CHECK(!f.ok(f.call("process.run", R"({"command":"echo"})")));                   // too few
  CHECK(!f.ok(f.call("process.run", R"({"command":"rm"})")));                            // undeclared
  std::string g = f.call("process.run", R"({"command":"greet"})");
  CHECK(contains(g, R"("stdout":"tureen")"));
  if (!contains(g, R"("stdout":"tureen")")) std::printf("greet: %s\n", g.c_str());
  std::string s = f.call("process.spawn", R"({"command":"echo","args":["b"]})");
  CHECK(f.ok(s));
  fake::settle([&] { return f.events_contain("process.exit"); }, 5000);
  CHECK(f.events_contain("process.output"));
  CHECK(f.events_contain("process.exit"));
}

TEST(process_run_drains_both_streams_across_chunks) {
  POSIX_ONLY();
  Fixture f(Profile::Full, [](StdContext &c) {
    c.config.commands.at("greet").args.back().value = "printf before >&2; cat; printf after >&2";
  });
  const std::string input = std::string(65536, 'a') + "tail";
  const auto reply = f.call("process.run", R"({"command":"greet","timeoutMs":5000,"stdin":)" + quote(input) + "}");
  CHECK(contains(reply, R"("stdout":)" + quote(input)));
  CHECK(contains(reply, R"("stderr":"beforeafter")"));
  CHECK(contains(reply, R"("code":0)"));
}

TEST(process_deadline_after_output_closes) {
  POSIX_ONLY();
  Fixture f(Profile::Full, [](StdContext &c) {
    c.config.commands.at("greet").args.back().value = "exec 0<&- 1>&- 2>&-; sleep 2";
  });
  CHECK(contains(f.call("process.run", R"({"command":"greet","timeoutMs":300,"stdin":"hello"})"),
                 R"("timedOut":true)"));
}

TEST(process_stdin_closed_by_child) {
  POSIX_ONLY();
  Fixture f(Profile::Full, [](StdContext &c) {
    c.config.commands.at("greet").args.back().value = "exec 0<&-; echo ready; sleep 2";
  });
  CHECK(f.ok(f.call("process.spawn", R"({"command":"greet"})")));
  fake::settle([&] { return f.events_contain("ready"); }, 1000);
  CHECK(f.events_contain("ready"));
  CHECK(contains(f.call("process.write", R"({"handle":1,"data":"one"})"), "E_IO"));
  CHECK(f.ok(f.call("process.kill", R"({"handle":1})")));
  fake::settle([&] { return f.events_contain("process.exit"); }, 2000);
  CHECK(f.events_contain("process.exit"));
}

// Groups and blocks at prepare time: row counts, widths, value kinds, paths,
// required blocks, the exclusive list and unknown names.
TEST(process_templates_prepare) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{
    "tpl":{"program":"/bin/echo","args":["head",
      {"group":"rows","max":3,"min":1,"item":[{"enum":["a","b"]},{"path":"read"}]},
      {"block":"opt","item":["--opt",{"regex":"[0-9]+"}]},
      "tail"]},
    "req":{"program":"/bin/echo","args":["x",{"block":"must","required":true,"item":["-m"]}]},
    "ex":{"program":"/bin/echo","args":[
      {"block":"one","item":["-1"]},{"block":"two","item":["-2"]}],"exclusive":["one","two"]}}}})");
  std::string pa = f.root + "/a.txt", pb = f.root + "/b.txt";
  write_file(pa, "a");
  write_file(pb, "b");
  std::string row_a = json_strings({"a", pa}), row_b = json_strings({"b", pb});

  std::string r = f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + "]}}");
  CHECK(f.ok(r));
  CHECK(contains(r, "head a " + pa + " tail\\n"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl"})"), "groups.rows"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[]}})"), "groups.rows"));
  CHECK(f.ok(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + "," + row_b + "," + row_a +
                                                     "]}}")));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + "," + row_b + "," + row_a +
                                            "," + row_a + "]}}"),
                 "groups.rows"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[["a"]]}})"), "expected 2 values"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[["c",)" + quote(pa) + "]]}}"),
                 "E_INVALID_ARGUMENT"));
  std::string denied = f.call("process.run", R"({"command":"tpl","groups":{"rows":[["a",)" + quote(f.outside + "/x.txt") +
                                            "]]}}");
  CHECK(contains(denied, "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + R"(],"nope":[]}})"),
                 "unknown group"));
  std::string many_groups;
  for (int i = 0; i < 33; i++) many_groups += (i ? "," : "") + quote("g" + std::to_string(i)) + ":[]";
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{)" + many_groups + "}}"),
                 "more than 32 properties"));

  CHECK(f.ok(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + R"(]},"blocks":{"opt":["7"]}})")));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + R"(]},"blocks":{"opt":[]}})"),
                 "expected 1 values"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + R"(]},"blocks":{"opt":["x"]}})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("process.run", R"({"command":"tpl","groups":{"rows":[)" + row_a + R"(]},"blocks":{"nope":[]}})"),
                 "unknown block"));
  std::string extra = f.call("process.run", R"({"command":"tpl","args":["x"],"groups":{"rows":[)" + row_a + "]}}");
  CHECK(contains(extra, "scalar arguments"));

  CHECK(contains(f.call("process.run", R"({"command":"req"})"), "blocks.must"));
  CHECK(f.ok(f.call("process.run", R"({"command":"req","blocks":{"must":[]}})")));
  CHECK(contains(f.call("process.run", R"({"command":"ex","blocks":{"one":[],"two":[]}})"), "at most one"));
  CHECK(f.ok(f.call("process.run", R"({"command":"ex","blocks":{"one":[]}})")));
}

// The render shape from the app: a fixed head, repeated video, image and audio
// groups, a filter graph, one or two maps, and rate-control/audio blocks.
TEST(process_render_shape) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"render":{"program":"sh","args":[
    "-c","printf '%s\\n' \"$@\"","sh",
    "-hide_banner","-nostdin","-y","-loglevel","error",
    {"group":"video","max":64,"min":1,"item":["-ss",{"regex":"[0-9.]+"},"-t",{"regex":"[0-9.]+"},"-i",{"path":"read"}]},
    {"group":"image","max":64,"item":["-loop","1","-framerate",{"regex":"[0-9./]+"},"-t",{"regex":"[0-9.]+"},"-i",{"path":"read"}]},
    {"group":"audio","max":16,"item":["-ss",{"regex":"[0-9.]+"},"-t",{"regex":"[0-9.]+"},"-i",{"path":"read"}]},
    "-filter_complex",{"path":"write"},
    {"group":"maps","max":2,"min":1,"item":["-map",{"regex":"^\\[[a-z]+\\]$"}]},
    {"block":"crf","item":["-crf",{"regex":"[0-9]+"}]},
    {"block":"bitrate","item":["-b:v",{"regex":"[0-9]+[kM]"}]},
    {"block":"aac","item":["-c:a","aac","-b:a",{"regex":"[0-9]+k"},"-ar",{"regex":"[0-9]+"},"-ac",{"regex":"[0-9]+"}]},
    {"block":"faststart","item":["-movflags","+faststart"]},
    "-t",{"regex":"[0-9.]+"},
    {"path":"write"}],
    "exclusive":["crf","bitrate"]}}}})");
  std::string filter = f.root + "/filter.txt", out = f.root + "/out.mp4";
  std::string video, image;
  for (int i = 0; i < 24; i++) {
    if (i) video += ",";
    video += json_strings({"0." + std::to_string(i), "2.5", f.root + "/v" + std::to_string(i) + ".mp4"});
  }
  for (int i = 0; i < 6; i++) {
    if (i) image += ",";
    image += json_strings({"1/30", "0.5", f.root + "/i" + std::to_string(i) + ".png"});
  }
  std::string groups = R"({"video":[)" + video + R"(],"image":[)" + image + R"(],"audio":[)" +
                       json_strings({"0", "2.5", f.root + "/a.m4a"}) + R"(],"maps":[["[vout]"],["[aout]"]]})";
  std::string args = R"({"command":"render","args":)" + json_strings({filter, "3.0", out}) + R"(,"groups":)" +
                     groups + R"(,"blocks":{"crf":["23"],"aac":)" + json_strings({"128k", "48000", "2"}) +
                     R"(,"faststart":[]}})";
  std::string r = f.call("process.run", args);
  CHECK(f.ok(r));
  if (!f.ok(r)) std::printf("render: %.400s\n", r.c_str());
  CHECK(contains(r, "-hide_banner\\n-nostdin\\n-y\\n-loglevel\\nerror\\n"));
  CHECK(contains(r, "-ss\\n0.0\\n-t\\n2.5\\n-i\\n" + f.root + "/v0.mp4\\n"));
  CHECK(contains(r, "-ss\\n0.23\\n-t\\n2.5\\n-i\\n" + f.root + "/v23.mp4\\n"));
  CHECK(contains(r, "-loop\\n1\\n-framerate\\n1/30\\n-t\\n0.5\\n-i\\n" + f.root + "/i5.png\\n"));
  CHECK(contains(r, "-filter_complex\\n" + filter + "\\n"));
  CHECK(contains(r, "-map\\n[vout]\\n-map\\n[aout]\\n"));
  CHECK(contains(r, "-crf\\n23\\n"));
  CHECK(!contains(r, "-b:v"));
  CHECK(contains(r, "-c:a\\naac\\n-b:a\\n128k\\n-ar\\n48000\\n-ac\\n2\\n"));
  CHECK(contains(r, "-movflags\\n+faststart\\n"));
  CHECK(contains(r, out + "\\n\""));

  // The same command without audio, with a bitrate block and one map.
  std::string small = R"({"video":[)" + json_strings({"0.0", "2.5", f.root + "/v0.mp4"}) + R"(],"image":[)" +
                      json_strings({"1/30", "0.5", f.root + "/i0.png"}) + R"(],"maps":[["[vout]"]]})";
  std::string r2 = f.call("process.run", R"({"command":"render","args":)" + json_strings({filter, "3.0", out}) +
                                             R"(,"groups":)" + small + R"(,"blocks":{"bitrate":["2500k"]}})");
  CHECK(f.ok(r2));
  CHECK(contains(r2, "-b:v\\n2500k\\n"));
  CHECK(!contains(r2, "-c:a") && !contains(r2, "-crf") && !contains(r2, "[aout]"));
  CHECK(contains(f.call("process.run", R"({"command":"render","args":)" + json_strings({filter, "3.0", out}) +
                                            R"(,"groups":)" + small +
                                            R"(,"blocks":{"crf":["20"],"bitrate":["2500k"]}})"),
                 "at most one"));
}

// stdoutFile keeps binary output out of the UTF-8 result path.
TEST(process_stdout_file) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"raw":{"program":"sh","args":["-c","printf '\\377\\376'"]}}}})");
  std::string out = f.root + "/raw.bin";
  std::string r = f.call("process.run", R"({"command":"raw","stdoutFile":)" + quote(out) + "}");
  CHECK(f.ok(r));
  CHECK(contains(r, R"("stdout":"")"));
  CHECK(contains(r, R"("stdoutFile":)" + quote(out)));
  std::ifstream in(out, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK(bytes.size() == 2);
  if (bytes.size() == 2)
    CHECK(static_cast<unsigned char>(bytes[0]) == 0xff && static_cast<unsigned char>(bytes[1]) == 0xfe);
#if !defined(_WIN32)
  struct stat st {};
  CHECK(::stat(out.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
#endif
  // An existing file is truncated to the new output.
  std::string truncated = f.root + "/truncated.bin";
  write_file(truncated, "stale contents that must be truncated");
  CHECK(f.ok(f.call("process.run", R"({"command":"raw","stdoutFile":)" + quote(truncated) + "}")));
  std::ifstream in2(truncated, std::ios::binary);
  std::string bytes2((std::istreambuf_iterator<char>(in2)), std::istreambuf_iterator<char>());
  CHECK(bytes2.size() == 2);
  CHECK(contains(f.call("process.run", R"({"command":"raw","stdoutFile":)" + quote(f.outside + "/x.bin") + "}"),
                 "E_PERMISSION_DENIED"));
  std::string rel = f.call("process.run", R"({"command":"raw","stdoutFile":"relative.bin"})");
  CHECK(contains(rel, "E_INVALID_ARGUMENT"));
  // A failed spawn removes the file it created.
  merge_commands(f, R"({"process":{"commands":{"missing":{"program":"/nonexistent/tureen-not-here"}}}})");
  std::string gone = f.root + "/gone.bin";
  CHECK(!f.ok(f.call("process.run", R"({"command":"missing","stdoutFile":)" + quote(gone) + "}")));
  CHECK(!fsys::exists(gone));
  // An existing path is not deleted when the spawn fails; only the truncation
  // from opening the output has happened.
  std::string keep = f.root + "/keep.bin";
  write_file(keep, "keep");
  CHECK(!f.ok(f.call("process.run", R"({"command":"missing","stdoutFile":)" + quote(keep) + "}")));
  CHECK(fsys::exists(keep));
}

// term is delivered to the process group; a command that ignores it stays up
// until kill. The shell restarts its sleep child after each signal, so the
// process group stays alive regardless of which command the signal reaches.
TEST(process_signals) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"stubborn":{"program":"sh","args":["-c","trap '' TERM; printf ready; while :; do sleep 1; done"]}}}})");
  CHECK(f.ok(f.call("process.spawn", R"({"command":"stubborn"})")));
  fake::settle([&] { return f.events_contain("ready"); }, 2000);
  CHECK(f.events_contain("ready"));
  CHECK(contains(f.call("process.kill", R"({"handle":1,"signal":"stop"})"), "E_INVALID_ARGUMENT"));
  CHECK(f.ok(f.call("process.kill", R"({"handle":1,"signal":"term"})")));
  CHECK(!fake::settle([&] { return f.events_contain("process.exit"); }, 300));
  CHECK(f.ok(f.call("process.kill", R"({"handle":1})")));
  fake::settle([&] { return f.events_contain("process.exit"); }, 3000);
  CHECK(f.events_contain("process.exit"));
}

// The declared cwd reaches the child (macOS via posix_spawn_file_actions_addchdir_np).
TEST(process_cwd) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"pwdcmd":{"program":"sh","args":["-c","pwd"],"cwd":)" + quote(f.root) +
                       "}}}}");
  std::string r = f.call("process.run", R"({"command":"pwdcmd"})");
  CHECK(f.ok(r));
  CHECK(contains(r, R"("stdout":)" + quote(f.root + "\n")));
}

// Declared variables and the small base environment; PATH is not implicit.
TEST(process_environment) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"envcmd":{"program":"/usr/bin/env","args":[],
    "env":{"NAME":"tureen","LC_ALL":"C"},"inheritEnv":["HOME"]}}}})");
  std::string r = f.call("process.run", R"({"command":"envcmd"})");
  CHECK(f.ok(r));
  CHECK(contains(r, "NAME=tureen\\n"));
  CHECK(contains(r, "LC_ALL=C\\n"));
  CHECK(!contains(r, "PATH="));
  if (const char *home = std::getenv("HOME")) {
    CHECK(contains(r, "HOME=" + std::string(home) + "\\n"));
    size_t first = r.find("HOME=");
    CHECK(first != std::string::npos && r.find("HOME=", first + 1) == std::string::npos);
  }
  if (const char *tmp = std::getenv("TMPDIR")) CHECK(contains(r, "TMPDIR=" + std::string(tmp) + "\\n"));
}

TEST(process_spawn_groups_and_blocks) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"sp":{"program":"sh","args":["-c","printf '%s,' \"$@\"","sh",
    {"group":"rows","max":8,"min":1,"item":[{"enum":["a","b","c"]}]},
    {"block":"flag","item":["-f"]}]}}}})");
  CHECK(f.ok(f.call("process.spawn",
                    R"({"command":"sp","groups":{"rows":[["a"],["b"],["c"]]},"blocks":{"flag":[]}})")));
  fake::settle([&] { return f.events_contain("process.exit"); }, 5000);
  CHECK(f.events_contain("a,b,c,-f,"));
  CHECK(f.events_contain("process.exit"));
}

// Caps: 1024 argv entries in total, 1 MiB of argument bytes, 8192 bytes per
// caller value (the last one is enforced by the operation schema).
TEST(process_templates_limits) {
  POSIX_ONLY();
  Fixture f;
  merge_commands(f, R"({"process":{"commands":{"wide":{"program":"/bin/echo","args":[
    {"group":"rows","max":128,"item":[{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"},{"regex":"[a-z]"}]}]}}}})");
  std::string rows;
  for (int i = 0; i < 128; i++) {
    if (i) rows += ",";
    rows += "[\"a\",\"a\",\"a\",\"a\",\"a\",\"a\",\"a\",\"a\"]";
  }
  CHECK(contains(f.call("process.run", R"({"command":"wide","groups":{"rows":[)" + rows + "]}}"), "E_LIMIT"));

  // Literal template text counts against 1 MiB but not against the message.
  std::string big(4096, 'x');
  merge_commands(f, R"({"process":{"commands":{"heavy":{"program":"/bin/echo","args":[
    {"group":"rows","max":128,"item":[)" + quote(big) + "," + quote(big) + "," + quote(big) + R"(]}]}}}})");
  std::string empty_rows;
  for (int i = 0; i < 128; i++) {
    if (i) empty_rows += ",";
    empty_rows += "[]";
  }
  CHECK(contains(f.call("process.run", R"({"command":"heavy","groups":{"rows":[)" + empty_rows + "]}}"), "E_LIMIT"));

  merge_commands(f, R"({"process":{"commands":{"perarg":{"program":"/bin/echo","args":[{"regex":"a+"}]}}}})");
  CHECK(f.ok(f.call("process.run", R"({"command":"perarg","args":[)" + quote(std::string(8192, 'a')) + "]}")));
  CHECK(contains(f.call("process.run", R"({"command":"perarg","args":[)" + quote(std::string(8193, 'a')) + "]}"),
                 "E_INVALID_ARGUMENT"));
}

// Program candidates: order, $EXEDIR/$RESOURCE/$APPDATA expansion, PATH
// fallback, missing and non-executable entries.
TEST(process_program_resolution) {
  POSIX_ONLY();
  Fixture f;
  std::string dir = f.root + "/programs", res = f.outside + "/resources";
  fsys::create_directories(dir);
  fsys::create_directories(res + "/bin");
  fsys::create_directories(f.ctx.dirs.app_data + "/bin");
  make_executable(dir + "/a", "printf A");
  make_executable(dir + "/b", "printf B");
  make_executable(dir + "/ffmpeg", "printf X");
  make_executable(res + "/bin/ff", "printf R");
  make_executable(f.ctx.dirs.app_data + "/bin/ff", "printf D");
  make_executable(dir + "/tureen-test-path-prog", "printf P");
  write_file(dir + "/plain", "#!/bin/sh\nprintf P\n");  // no executable bit
  fsys::create_directories(dir + "/sub");
  f.ctx.dirs.executable = dir;
  f.ctx.dirs.resource = res;
  merge_commands(f, R"({"process":{"commands":{
    "order":{"program":[)" + quote(dir + "/missing") + "," + quote(dir + "/plain") + "," + quote(dir + "/b") + "," +
                          quote(dir + "/a") + R"(]},
    "first":{"program":[)" + quote(dir + "/a") + "," + quote(dir + "/b") + R"(]},
    "exedir":{"program":"$EXEDIR/ffmpeg"},
    "resource":{"program":"$RESOURCE/bin/ff"},
    "appdata":{"program":"$APPDATA/bin/ff"},
    "pathfallback":{"program":["$EXEDIR/missing", "tureen-test-path-prog"]},
    "none":{"program":[)" + quote(dir + "/missing") + "," + quote(dir + "/plain") + "," + quote(dir + "/sub") + R"(]}
  }}})");
  std::string r = f.call("process.run", R"({"command":"order"})");
  CHECK(contains(r, R"("stdout":"B")"));
  CHECK(contains(f.call("process.run", R"({"command":"first"})"), R"("stdout":"A")"));
  CHECK(contains(f.call("process.run", R"({"command":"exedir"})"), R"("stdout":"X")"));
  CHECK(contains(f.call("process.run", R"({"command":"resource"})"), R"("stdout":"R")"));
  CHECK(contains(f.call("process.run", R"({"command":"appdata"})"), R"("stdout":"D")"));
#if !defined(_WIN32)
  std::string old_path = env_utf8("PATH");
  CHECK(setenv("PATH", dir.c_str(), 1) == 0);
  CHECK(contains(f.call("process.run", R"({"command":"pathfallback"})"), R"("stdout":"P")"));
  CHECK(setenv("PATH", old_path.c_str(), 1) == 0);
#endif
  std::string none = f.call("process.run", R"({"command":"none"})");
  CHECK(contains(none, "E_NOT_FOUND") && contains(none, "no program candidate"));
  // A candidate that names another variable is a manifest error, so it never
  // reaches PATH or the child.
  std::string error;
  CHECK(!parse_module_config(
      json::parse(R"({"process":{"commands":{"x":{"program":"$HOME/ffmpeg"}}}})").value, error));
}

// The override store: set and clear, validation, canonical path, file mode,
// audit lines and the process:configure permission.
TEST(process_program_override) {
  POSIX_ONLY();
  Fixture f;
  std::string script = f.root + "/override.sh";
  make_executable(script, "printf O");
  std::string dir = f.ctx.dirs.app_data + "/.tureen";
  std::string file = dir + "/program-overrides.json";

  CHECK(f.ok(f.call("process.setProgramOverride",
                    R"({"command":"echo","path":)" + quote(script) + "}")));
  std::string stored = read_text(file);
  CHECK(contains(stored, R"("version":1)"));
  CHECK(contains(stored, quote(script)));
#if !defined(_WIN32)
  struct stat sb {};
  CHECK(::stat(file.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600);
  CHECK(::stat(dir.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0700);
#endif
  std::string r = f.call("process.run", R"({"command":"echo","args":["a"]})");
  CHECK(contains(r, R"("stdout":"O")"));

  // Setting through a symlink stores the canonical target.
  std::string link = f.root + "/override-link";
  std::error_code ec;
  fsys::create_symlink(fsys::u8path(script), fsys::u8path(link), ec);
  if (!ec) {
    CHECK(f.ok(f.call("process.setProgramOverride",
                      R"({"command":"echo","path":)" + quote(link) + "}")));
    CHECK(contains(read_text(file), quote(script)));
  }

  // A path outside the window's fs scope needs the user's dialog grant.
  std::string outside = f.outside + "/outside.sh";
  make_executable(outside, "printf X");
  std::string denied = f.call("process.setProgramOverride",
                              R"({"command":"echo","path":)" + quote(outside) + "}");
  CHECK(contains(denied, "E_PERMISSION_DENIED"));
  CHECK(!contains(read_text(file), quote(outside)));

  // Rejections never echo the supplied path.
  CHECK(contains(f.call("process.setProgramOverride", R"({"command":"echo","path":"bin/echo"})"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("process.setProgramOverride",
                        R"({"command":"echo","path":)" + quote(f.root) + "}"),
                 "E_INVALID_ARGUMENT"));
  std::string plain = f.root + "/plain.sh";
  write_file(plain, "#!/bin/sh\nprintf N\n");
  CHECK(contains(f.call("process.setProgramOverride",
                        R"({"command":"echo","path":)" + quote(plain) + "}"),
                 "E_INVALID_ARGUMENT"));
  CHECK(contains(f.call("process.setProgramOverride",
                        R"({"command":"nope","path":)" + quote(script) + "}"),
                 "E_NOT_FOUND"));
  CHECK(contains(f.call("process.setProgramOverride",
                        R"({"command":"greet","path":)" + quote(script) + "}"),
                 "E_INVALID_ARGUMENT"));

  // Audit: info records name the command and the canonical path.
  std::string log = read_text(f.ctx.dirs.app_log + "/app.log");
  CHECK(contains(log, R"("level":"info")"));
  CHECK(contains(log, "program override set"));
  CHECK(contains(log, R"("command":"echo")"));
  CHECK(contains(log, quote(script)));

  CHECK(f.ok(f.call("process.clearProgramOverride", R"({"command":"echo"})")));
  CHECK(!contains(read_text(file), script));
  CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), "hello a"));
  std::string log_after = read_text(f.ctx.dirs.app_log + "/app.log");
  CHECK(contains(log_after, "program override cleared"));
  size_t cleared = log_after.rfind("program override cleared");
  CHECK(cleared != std::string::npos && contains(log_after.substr(cleared), quote(script)));
  CHECK(f.ok(f.call("process.clearProgramOverride", R"({"command":"echo"})")));  // idempotent
  CHECK(contains(f.call("process.clearProgramOverride", R"({"command":"nope"})"), "E_NOT_FOUND"));

  // process:configure is required; process:run still works.
  auto p = f.rt->policy();
  for (auto &c : p.capabilities) c.permissions = {"process:run", "process:spawn"};
  f.rt->set_policy(std::move(p));
  CHECK(contains(f.call("process.setProgramOverride",
                        R"({"command":"echo","path":)" + quote(script) + "}"),
                 "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("process.clearProgramOverride", R"({"command":"echo"})"), "E_PERMISSION_DENIED"));
  CHECK(f.ok(f.call("process.run", R"({"command":"echo","args":["b"]})")));
}

// An override that disappears or loses its executable bit is ignored at use
// time; the manifest candidates still run.
TEST(process_program_override_at_use) {
  POSIX_ONLY();
  Fixture f;
  std::string script = f.root + "/override.sh";
  make_executable(script, "printf O");
  CHECK(f.ok(f.call("process.setProgramOverride",
                    R"({"command":"echo","path":)" + quote(script) + "}")));
  std::error_code ec;
  fsys::remove(script, ec);
  CHECK(!ec);
  std::string r = f.call("process.run", R"({"command":"echo","args":["a"]})");
  CHECK(contains(r, "hello a"));
  CHECK(contains(read_text(f.ctx.dirs.app_log + "/app.log"), "ignoring a missing or non-executable program override"));
}

// The store loads once, before any command runs, and never trusts a
// malformed, oversized, duplicate or over-cap file.
TEST(process_program_override_load) {
  POSIX_ONLY();
  {
    // A valid preloaded override wins over the manifest program.
    std::string script = temp_dir() + "/preloaded.sh";
    make_executable(script, "printf L");
    PresetAppData ad(R"({"version":1,"overrides":{"echo":)" + quote(script) + "}}");
    Fixture f(Profile::Full, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), R"("stdout":"L")"));
    std::error_code ec;
    fsys::remove(script, ec);
  }
  {
    PresetAppData ad("not json");
    Fixture f(Profile::Full, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    std::string script = f.root + "/after.sh";
    make_executable(script, "printf A");
    CHECK(f.ok(f.call("process.setProgramOverride",
                      R"({"command":"echo","path":)" + quote(script) + "}")));
    CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), R"("stdout":"A")"));
    CHECK(contains(read_text(f.ctx.dirs.app_log + "/app.log"), "ignoring the override file"));
  }
  {
    // Duplicate keys are a parse error, not "last one wins".
    PresetAppData ad(R"({"version":1,"overrides":{"echo":"/bin/echo","echo":"/bin/echo"}})");
    Fixture f(Profile::Full, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), "hello a"));
    CHECK(contains(read_text(f.ctx.dirs.app_log + "/app.log"), "duplicate keys"));
  }
  {
    PresetAppData ad(R"({"version":1,"overrides":{},"pad":")" + std::string(1u << 20, 'x') + R"("})");
    Fixture f(Profile::Full, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), "hello a"));
    CHECK(contains(read_text(f.ctx.dirs.app_log + "/app.log"), "larger than 1 MiB"));
  }
  {
    std::string entries;
    for (int i = 0; i < 257; i++) entries += (i ? "," : "") + quote("cmd" + std::to_string(i)) + ":\"/bin/echo\"";
    PresetAppData ad(R"({"version":1,"overrides":{)" + entries + "}}");
    Fixture f(Profile::Full, [&](StdContext &c) { c.dirs.app_data = ad.dir; });
    CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), "hello a"));
    CHECK(contains(read_text(f.ctx.dirs.app_log + "/app.log"), "more than 256 entries"));
  }
}

// The page cannot read or write the runtime-private override directory
// through fs, even when $APPDATA/** is in the scope, and a second window
// gets the same denial.
TEST(process_program_override_private_path) {
  POSIX_ONLY();
  Fixture f;
  std::string script = f.root + "/override.sh";
  make_executable(script, "printf O");
  CHECK(f.ok(f.call("process.setProgramOverride",
                    R"({"command":"echo","path":)" + quote(script) + "}")));
  std::string dir = f.ctx.dirs.app_data + "/.tureen";
  std::string file = dir + "/program-overrides.json";
  CHECK(fsys::exists(file));

  auto denied = [&](const std::string &op, const std::string &args) {
    std::string r = f.call(op, args);
    CHECK(contains(r, "E_PERMISSION_DENIED"));
    CHECK(contains(r, "reserved-path"));
  };
  denied("fs.readTextFile", R"({"path":)" + quote(file) + "}");
  denied("fs.readFile", R"({"path":)" + quote(file) + "}");
  denied("fs.readTextFile", R"({"path":)" + quote(dir) + "}");
  denied("fs.readDir", R"({"path":)" + quote(dir) + "}");
  denied("fs.writeTextFile", R"({"path":)" + quote(file) + R"(,"contents":"forge"})");
  denied("fs.writeFile", R"({"path":)" + quote(file) + R"(,"append":true})");
  denied("fs.remove", R"({"path":)" + quote(file) + "}");
  // A recursive remove of the app data directory would delete the store.
  denied("fs.remove", R"({"path":)" + quote(f.ctx.dirs.app_data) + R"(,"recursive":true})");
  CHECK(fsys::exists(file));
  // A sibling with the same prefix is not private.
  CHECK(f.ok(f.call("fs.writeTextFile",
                    R"({"path":)" + quote(f.ctx.dirs.app_data + "/.tureen-other") + R"(,"contents":"ok"})")));

  // The asset route uses the same scope check.
  int asset = fake::request(f.w, "GET", "tureen://app/__tureen/file?path=" + file);
  auto response = fake::response(asset);
  CHECK(response.has_value());
  if (response) CHECK_EQ(response->status, 403);

  // A window created later gets the same denial.
  auto id = f.rt->open_window({});
  CHECK(id.has_value());
  tureen_window *second = fake::window(1);
  CHECK(second != nullptr);
  if (second) {
    std::string msg = R"({"k":"call","id":1,"op":"fs.readTextFile","args":{"path":)" + quote(file) + "}}";
    int t = fake::send(second, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    std::string r = fake::reply(t).value_or("");
    CHECK(contains(r, "E_PERMISSION_DENIED"));
    CHECK(contains(r, "reserved-path"));
  }

  // The denied writes did not change the store.
  CHECK(contains(f.call("process.run", R"({"command":"echo","args":["a"]})"), R"("stdout":"O")"));
}

TEST(http_scope_and_redirects) {
  LINUX_MODULES_ONLY();
  Fixture f;
  fake::set_http([](const fake::HttpCall &c) {
    fake::HttpReply r;
    if (c.url == "https://api.example.com/v1/items") {
      r.headers = "Content-Type: application/json\n";
      r.body = R"({"items":[]})";
    } else if (c.url == "https://api.example.com/v1/moved") {
      r.http_status = 302;
      r.headers = "Location: /v1/items\n";
    } else if (c.url == "https://api.example.com/v1/away") {
      r.http_status = 302;
      r.headers = "Location: https://evil.example.net/\n";
    } else {
      r.http_status = 404;
    }
    return r;
  });
  std::string r = f.call("http.fetch", R"({"url":"https://api.example.com/v1/items"})");
  CHECK(contains(r, R"("status":200)") && contains(r, "content-type"));
  r = f.call("http.fetch", R"({"url":"https://api.example.com/v1/moved"})");
  CHECK(contains(r, R"("url":"https://api.example.com/v1/items")"));
  CHECK(contains(f.call("http.fetch", R"({"url":"https://api.example.com/v1/away"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("http.fetch", R"({"url":"https://other.example.com/"})"), "E_PERMISSION_DENIED"));
  CHECK(!f.ok(f.call("http.fetch", R"({"url":"https://api.example.com/v1/items","headers":{"Host":"x"}})")));
  for (const auto &c : fake::http_calls()) CHECK(!contains(c.url, "evil") && !contains(c.url, "other"));
}

TEST(http_native_boundaries) {
  LINUX_MODULES_ONLY();
  Fixture f;
  auto scoped = f.rt->policy();
  scoped.capabilities.front().scopes["http"].allow.push_back("https://*.example.net/**");
  f.rt->set_policy(std::move(scoped));
  CHECK(contains(f.call("http.fetch", R"({"url":"https://other.invalid?q=.example.net/item"})"),
                 "E_PERMISSION_DENIED"));
  CHECK(!f.ok(f.call("shell.open", R"({"url":"https://example.org/a/../b"})")));
  CHECK(fake::opened_uris().empty());
  CHECK(!f.ok(f.call("http.fetch", R"({"url":"https://api.example.com/a/%2e/b"})")));
  CHECK(fake::http_calls().empty());
  fake::set_http([](const fake::HttpCall &) {
    fake::HttpReply r;
    r.body = std::string("\xed\xa0\x80", 3);
    return r;
  });
  CHECK(contains(f.call("http.fetch", R"({"url":"https://api.example.com/data"})"), "E_INVALID_ARGUMENT"));
  CHECK(f.ok(f.call("http.fetch", R"({"url":"https://api.example.com/data","responseType":"base64"})")));
  auto policy = f.rt->policy();
  policy.capabilities.front().scopes["http"].allow.push_back("https://files.example.com/**");
  f.rt->set_policy(std::move(policy));
  fake::set_http([](const fake::HttpCall &call) {
    fake::HttpReply r;
    if (call.url == "https://api.example.com/moved") {
      CHECK(contains(call.headers, "X-Private"));
      r.http_status = 302;
      r.headers = "Location: https://files.example.com/file\n";
    } else {
      CHECK_EQ(call.url, std::string("https://files.example.com/file"));
      CHECK(call.headers.empty());
    }
    return r;
  });
  CHECK(f.ok(f.call("http.fetch", R"({"url":"https://api.example.com/moved","headers":{"X-Private":"test"}})")));
}

TEST(native_event_provenance) {
  LINUX_MODULES_ONLY();
  Fixture f;
  CHECK(f.ok(f.call("event.emit", R"({"name":"app:ready"})")));
  CHECK(contains(f.call("event.emit", R"({"name":"deeplink.open"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("event.emit", R"({"name":"dragdrop.enter"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("event.emit", R"({"name":"dragdrop.over"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("event.emit", R"({"name":"dragdrop.leave"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call("event.emit", R"({"name":"window.close-requested"})"), "E_PERMISSION_DENIED"));
  CHECK(!f.events_contain("deeplink.open"));
  CHECK(f.ok(f.call("dragdrop.enable")));
  auto policy = f.rt->policy();
  policy.capabilities.front().deny.push_back("dragdrop:receive");
  f.rt->set_policy(std::move(policy));
  fake::drop(f.w, {f.root});
  CHECK(!f.events_contain("dragdrop.drop"));
}

#ifdef TUREEN_HAVE_UPDATER
namespace {

// Test-only minisign signer (the runtime only verifies): Ed25519 over
// BLAKE2b-512 of the message, as in https://jedisct1.github.io/minisign/ .
struct Signer {
  EVP_PKEY *key = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
  std::string key_id = "\x01\x02\x03\x04\x05\x06\x07\x08";
  ~Signer() { EVP_PKEY_free(key); }
  static std::string b64(const std::string &raw) {
    std::string out(4 * ((raw.size() + 2) / 3) + 1, '\0');
    int n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()),
                            reinterpret_cast<const unsigned char *>(raw.data()), static_cast<int>(raw.size()));
    out.resize(static_cast<size_t>(n));
    return out;
  }
  std::string raw_sign(const std::string &msg) {
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    size_t len = 64;
    std::string sig(64, '\0');
    EVP_DigestSignInit(c, nullptr, nullptr, nullptr, key);
    EVP_DigestSign(c, reinterpret_cast<unsigned char *>(sig.data()), &len,
                   reinterpret_cast<const unsigned char *>(msg.data()), msg.size());
    EVP_MD_CTX_free(c);
    return sig;
  }
  std::string public_key() {
    std::string pk(32, '\0');
    size_t len = 32;
    EVP_PKEY_get_raw_public_key(key, reinterpret_cast<unsigned char *>(pk.data()), &len);
    return b64("Ed" + key_id + pk);
  }
  std::string sign(const std::string &msg) {
    std::string digest(64, '\0');
    unsigned int dl = 64;
    EVP_Digest(msg.data(), msg.size(), reinterpret_cast<unsigned char *>(digest.data()), &dl, EVP_blake2b512(),
               nullptr);
    std::string sig = raw_sign(digest);
    std::string trusted = "timestamp:1\tfile:app.json";
    return "untrusted comment: test\n" + b64("ED" + key_id + sig) + "\ntrusted comment: " + trusted + "\n" +
           b64(raw_sign(sig + trusted)) + "\n";
  }
};

std::string blake3_hex(const std::string &data) {
  blake3_hasher h;
  blake3_hasher_init(&h);
  blake3_hasher_update(&h, data.data(), data.size());
  uint8_t out[32];
  blake3_hasher_finalize(&h, out, sizeof out);
  static const char *hex = "0123456789abcdef";
  std::string s;
  for (uint8_t b : out) {
    s += hex[b >> 4];
    s += hex[b & 15];
  }
  return s;
}

const char *test_target() { return update::target(); }

}  // namespace

TEST(updater_signed_manifest) {
  Signer signer;
  std::string app_dir;
  Fixture f(Profile::Full, [&](StdContext &c) {
    c.config.updater_endpoint = "https://updates.example.com/app.json";
    c.config.updater_pubkeys = {signer.public_key()};
    c.app_dir = c.dirs.temp + "/app";
    app_dir = c.app_dir;
  });
  fsys::create_directories(app_dir);
  write_file(app_dir + "/data.txt", "old");
  std::string payload = std::string(65536, 'x') + "new contents";
  auto manifest = [&](const std::string &version, const std::string &hash) {
    return std::string(R"({"name":"dev.tureen.tests.modules","version":")") + version + R"(","target":")" +
           test_target() + R"(","notes":"Fixes","files":[{"path":"data.txt","size":)" +
           std::to_string(payload.size()) + R"(,"blake3":")" + hash + R"(","url":"data.txt"}]})";
  };
  std::string body = manifest("1.1.0", blake3_hex(payload));
  CHECK(mod::valid_update_manifest(body, f.ctx));
  for (const char *bad : {"null", "-1", "1.5", "536870913"}) {
    std::string malformed = body;
    const auto size = std::to_string(payload.size());
    malformed.replace(malformed.find(size), size.size(), bad);
    CHECK(!mod::valid_update_manifest(malformed, f.ctx));
  }
  std::string sig = signer.sign(body);
  std::function<void()> on_second_download;
  fake::set_http([&](const fake::HttpCall &c) {
    fake::HttpReply r;
    if (c.url == "https://updates.example.com/app.json") r.body = body;
    else if (c.url == "https://updates.example.com/app.json.minisig") r.body = sig;
    else if (c.url == "https://updates.example.com/data.txt") r.body = payload;
    else if (c.url == "https://updates.example.com/second.txt") {
      if (on_second_download) on_second_download();
      r.body = payload;
    } else r.http_status = 404;
    return r;
  });
  // Cancel while the manifest response is pending. Its callback must release
  // the install guard without starting the signature or payload requests.
  int pending = fake::send(f.w, R"({"k":"call","id":100,"op":"updater.install","args":{}})");
  fake::send(f.w, R"({"k":"cancel","id":100})");
  fake::drain_once(1);
  CHECK(contains(fake::reply(pending).value_or(""), "E_CANCELLED"));
  CHECK_EQ(fake::http_calls().size(), 1u);
  CHECK(update::pointer(app_dir, ".tureen-trial").empty());
  std::string r = f.call("updater.check");
  CHECK(contains(r, R"("available":true)") && contains(r, R"("version":"1.1.0")"));
  if (!contains(r, R"("available":true)")) std::printf("updater.check: %s\n", r.c_str());
  const auto manifest_id = blake3_hex(body);
  CHECK(contains(r, manifest_id));
  CHECK(contains(r, "\"totalBytes\":" + std::to_string(payload.size())));
  CHECK(contains(f.call("event.emit", R"({"name":"updater.progress"})"), "E_PERMISSION_DENIED"));
  const auto checked = "{\"manifestId\":" + quote(manifest_id) + "}";
  const auto calls = fake::http_calls().size();
  body += " ";  // Same version, different signed bytes: require fresh consent.
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.installChecked", checked), "manifest changed"));
  CHECK_EQ(fake::http_calls().size(), calls + 2);
  CHECK(!f.events_contain("updater.progress"));
  CHECK(update::pointer(app_dir, ".tureen-trial").empty());
  body.pop_back();
  sig = signer.sign(body);
  r = f.call("updater.installChecked", checked);
  CHECK(f.events_contain("updater.progress"));
  CHECK(f.events_contain(manifest_id));
  CHECK(f.events_contain(std::to_string(payload.size())));
  CHECK(contains(r, R"("restartRequired":true)"));
  if (!contains(r, "restartRequired")) std::printf("updater.install: %s\n", r.c_str());
  std::ifstream in(app_dir + "/.tureen-slot-a/data.txt");
  std::string now((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  CHECK_EQ(now, payload);
  CHECK(contains(f.call("updater.install"), "E_NOT_FOUND"));
  body = manifest("1.0.9", blake3_hex(payload));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), R"("available":false)"));
  CHECK(contains(f.call("updater.install"), "E_NOT_FOUND"));
  CHECK_EQ(update::pointer(app_dir, ".tureen-trial"), fsys::path(".tureen-slot-a"));
  // The trial has no working executable. First launch stays on the base
  // version and never tries the broken version again.
  auto exe = fsys::path(app_dir) / "example";
  char arg[] = "example";
  char *args[]{arg, nullptr};
  CHECK_EQ(update::launch(exe, args), -1);
  CHECK(update::pointer(app_dir, ".tureen-trial").empty());
  CHECK(update::pointer(app_dir, ".tureen-current").empty());

  // A tampered manifest fails the signature check.
  body = manifest("1.2.0", blake3_hex(payload));
  CHECK(contains(f.call("updater.check"), "E_SIGNATURE"));
  // A signed manifest with a wrong hash is refused and nothing changes.
  body = manifest("1.2.0", std::string(64, '0'));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.install"), "hash mismatch"));
  std::ifstream again(app_dir + "/data.txt");
  std::string kept((std::istreambuf_iterator<char>(again)), std::istreambuf_iterator<char>());
  CHECK_EQ(kept, std::string("old"));
  body = manifest("1.2.0", std::string(64, 'g'));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), "E_INVALID_ARGUMENT"));
  // Not newer than the running version: nothing to install.
  body = manifest("1.0.0", blake3_hex(payload));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), R"("available":false)"));
  f.ctx.app.version = "2.0.0-rc.10";
  body = manifest("2.0.0-rc.2", blake3_hex(payload));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), R"("available":false)"));
  body = manifest("2.0.0-rc.11+build", blake3_hex(payload));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), R"("available":true)"));
  auto entry = body.substr(body.find("[{") + 1);
  entry.resize(entry.find("}]") + 1);
  body.insert(body.rfind(']'), "," + entry);
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), "E_INVALID_ARGUMENT"));
  body = manifest("3.0.0", blake3_hex(payload));
  entry = body.substr(body.find("[{") + 1);
  entry.resize(entry.find("}]") + 1);
  entry.replace(entry.find("data.txt"), 8, "keep-dir");
  entry.replace(entry.rfind("data.txt"), 8, "second.txt");
  body.insert(body.rfind(']'), "," + entry);
  sig = signer.sign(body);
#if defined(_WIN32)
  // Creating a symbolic link needs a privilege on Windows.
  for (int change : {0, 2}) {
#else
  for (int change : {0, 1, 2}) {
#endif
    on_second_download = [&] {
      for (const auto &dir : fsys::directory_iterator(app_dir)) {
        if (dir.path().filename().string().rfind(".tureen-update-", 0) != 0) continue;
        auto staged = dir.path() / "data.txt";
        if (change == 0) write_file(staged.string(), std::string(payload.size(), 'X'));
        if (change == 1) {
          write_file(f.outside + "/same-content", payload);
          fsys::rename(staged, f.outside + "/original");
          fsys::create_symlink(f.outside + "/same-content", staged);
        }
        if (change == 2) write_file((dir.path() / "extra").string(), "not signed");
      }
    };
    CHECK(contains(f.call("updater.install"), "E_IO"));
    CHECK(update::pointer(app_dir, ".tureen-trial").empty());
    // The pool thread removes the failed staging directory and releases the
    // install lock after the reply; wait for both so the next round neither
    // sees an old directory nor gets E_BUSY.
    fake::settle([&] {
      for (const auto &dir : fsys::directory_iterator(app_dir))
        if (dir.path().filename().string().rfind(".tureen-update-", 0) == 0) return false;
      update::Lock probe(update::root(app_dir));
      return probe.held();
    }, 10000);
  }
  on_second_download = {};
  fsys::create_directory(app_dir + "/keep-dir");
  CHECK(contains(f.call("updater.install"), "flat package of regular files"));
  CHECK(update::pointer(app_dir, ".tureen-trial").empty());
  CHECK(update::pointer(app_dir, ".tureen-current").empty());
  CHECK(fsys::is_directory(app_dir + "/keep-dir"));
  std::ifstream old_file(app_dir + "/data.txt");
  std::string old_text;
  std::getline(old_file, old_text);
  CHECK_EQ(old_text, std::string("old"));
  body = manifest("3.0.bad", blake3_hex(payload));
  sig = signer.sign(body);
  CHECK(contains(f.call("updater.check"), "E_INVALID_ARGUMENT"));
  // "{target}" in the endpoint names this build's target.
  f.ctx.config.updater_endpoint = "https://updates.example.com/{target}.json";
  body = manifest("9.0.0", blake3_hex(payload));
  sig = signer.sign(body);
  const std::string per_target = std::string("https://updates.example.com/") + test_target() + ".json";
  fake::set_http([&](const fake::HttpCall &c) {
    fake::HttpReply r;
    if (c.url == per_target) r.body = body;
    else if (c.url == per_target + ".minisig") r.body = sig;
    else r.http_status = 404;
    return r;
  });
  CHECK(contains(f.call("updater.check"), R"("version":"9.0.0")"));
}

#endif

// window.create loads pages from the dev server origin when the runtime has
// one, and window.show / window.hide keep the window and its page.
TEST(window_visibility_and_dev_origin) {
  fake::reset();
  {
    std::string error;
    auto m = parse_manifest(R"({
      "app": {"id": "dev.tureen.test.windows"},
      "windows": [{"label": "main"}, {"label": "settings", "url": "/settings.html", "visible": false}],
      "capabilities": [{"id": "main", "windows": ["main"], "permissions": ["window:*"],
                        "scopes": {"window": {"allow": ["main", "settings", "prefs", "chrome", "defaults"]}}}]
    })", error);
    CHECK(m.has_value());
    if (!m) return;
    CHECK(m->windows[0].visible);
    CHECK(!m->windows[1].visible);
    Runtime rt;
    policy::Policy p;
    p.capabilities = m->capabilities;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, m->app, dirs);
    CHECK(rt.set_dev_origin("http://127.0.0.1:5173"));
    CHECK(rt.init() == TUREEN_OK);
    for (const auto &s : m->windows) {
      WindowOptions o;
      o.label = s.label;
      o.url = rt.page_origin() + s.url;
      o.visible = s.visible;
      CHECK(rt.open_window(o).has_value());
    }
    tureen_window *w = fake::window(0);
    tureen_window *settings = fake::window(1);
    CHECK(fake::visible(w));
    CHECK(!fake::visible(settings));
    int id = 1;
    auto call = [&](const std::string &op, const std::string &args) {
      std::string msg = R"({"k":"call","id":)" + std::to_string(id++) + R"(,"op":")" + op + R"(","args":)" + args + "}";
      int t = fake::send(w, msg);
      fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
      return fake::reply(t).value_or("<none>");
    };
    CHECK(contains(call("window.getInfo", R"({"label":"settings"})"), R"("visible":false)"));
    CHECK(contains(call("window.show", R"({"label":"settings"})"), R"("ok":true)"));
    CHECK(fake::visible(settings));
    CHECK(contains(call("window.getInfo", R"({"label":"settings"})"), R"("visible":true)"));
    CHECK(contains(call("window.hide", R"({"label":"settings"})"), R"("ok":true)"));
    CHECK(!fake::visible(settings));
    CHECK_EQ(rt.windows().size(), size_t(2));  // hidden, not closed
    CHECK(contains(call("window.focus", R"({"label":"settings"})"), R"("ok":true)"));
    CHECK(fake::visible(settings));
    CHECK(contains(call("window.hide", R"({"label":"missing"})"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.hide", R"({"label":"prefs"})"), "E_NOT_FOUND"));
    // window.create: the dev server origin, hidden on request.
    CHECK(contains(call("window.create", R"({"label":"prefs","url":"/prefs.html","visible":false})"), R"("ok":true)"));
    tureen_window *prefs = fake::window(2);
    CHECK_EQ(fake::url(prefs), std::string("http://127.0.0.1:5173/prefs.html"));
    CHECK(!fake::visible(prefs));
    CHECK(contains(call("window.list", "{}"), R"("label":"prefs","title":"Tureen","width":800,"height":600,"visible":false,"fullscreen":false,"maximized":false)"));
    // P5c: window.getInfo and window.list report the native fullscreen state.
    fake::set_fullscreen(prefs, true);
    CHECK(contains(call("window.getInfo", R"({"label":"prefs"})"), R"("fullscreen":true)"));
    CHECK(contains(call("window.list", "{}"), R"("label":"prefs","title":"Tureen","width":800,"height":600,"visible":false,"fullscreen":true,"maximized":false)"));
    fake::set_fullscreen(prefs, false);
    CHECK(contains(call("window.getInfo", R"({"label":"prefs"})"), R"("fullscreen":false)"));
    // The native zoom/maximize state is separate from fullscreen.
    CHECK(contains(call("window.setMaximized", R"({"label":"prefs","maximized":true})"), R"("ok":true)"));
    CHECK(fake::maximized(prefs));
    CHECK(contains(call("window.getInfo", R"({"label":"prefs"})"), R"("maximized":true)"));
    CHECK(contains(call("window.toggleMaximize", R"({"label":"prefs"})"), R"("ok":true)"));
    CHECK(!fake::maximized(prefs));
    CHECK(contains(call("window.getInfo", R"({"label":"prefs"})"), R"("maximized":false)"));
    // Only paths: an authority after the origin is rejected by the schema.
    CHECK(contains(call("window.create", R"({"label":"prefs","url":"@evil.example/"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","url":"//evil.example/"})"), "E_INVALID_ARGUMENT"));
    // P5a: window chrome and state fields reach the PAL description.
    CHECK(contains(call("window.create", R"({"label":"chrome","width":640,"height":480,"minWidth":500,
          "minHeight":300,"center":false,"backgroundColor":"#112233","titleBarStyle":"overlay",
          "hiddenTitle":true,"theme":"dark","state":true,"preventOverflow":false,
          "trafficLightPosition":{"x":16,"y":28}})"), R"("ok":true)"));
    tureen_window *chrome = fake::window(3);
    if (chrome) {
      fake::Chrome c = fake::chrome(chrome);
      CHECK_EQ(c.min_width, 500);
      CHECK_EQ(c.min_height, 300);
      CHECK(!c.center);
      CHECK_EQ(c.background_color, std::string("#112233"));
      CHECK_EQ(c.title_bar_style, static_cast<int>(TitleBarStyle::Overlay));
      CHECK(c.hidden_title);
      CHECK_EQ(c.theme, static_cast<int>(WindowTheme::Dark));
      CHECK(!c.prevent_overflow);
      CHECK(c.has_traffic_light_position);
      CHECK_EQ(c.traffic_light_x, 16);
      CHECK_EQ(c.traffic_light_y, 28);
      CHECK_EQ(fake::geometry(chrome).width, 640);
      CHECK_EQ(fake::geometry(chrome).height, 480);
    }
    // Defaults: centered, preventOverflow on, no minimum, platform colors.
    CHECK(contains(call("window.create", R"({"label":"defaults","width":320,"height":240})"), R"("ok":true)"));
    if (tureen_window *d = fake::window(4)) {
      fake::Chrome c = fake::chrome(d);
      CHECK(c.center);
      CHECK(c.prevent_overflow);
      CHECK_EQ(c.min_width, 0);
      CHECK_EQ(c.min_height, 0);
      CHECK(c.background_color.empty());
      CHECK_EQ(c.title_bar_style, static_cast<int>(TitleBarStyle::Visible));
      CHECK(!c.hidden_title);
      CHECK_EQ(c.theme, static_cast<int>(WindowTheme::System));
      CHECK(!c.has_traffic_light_position);
    }
    // Every new field is validated by the schema.
    CHECK(contains(call("window.create", R"({"label":"prefs","titleBarStyle":"transparent"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","theme":"sepia"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","backgroundColor":"red"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","backgroundColor":"#12345"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","minWidth":-1})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","minHeight":20000})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","hiddenTitle":"yes"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","state":1})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","preventOverflow":0})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","center":"yes"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","shadow":true})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","trafficLightPosition":16})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","trafficLightPosition":{"x":16}})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","trafficLightPosition":{"x":-1,"y":0}})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","trafficLightPosition":{"x":0,"y":2000}})"), "E_INVALID_ARGUMENT"));
  }
  fake::reset();
  {
    // Without a dev origin (packaged apps): tureen://app as before.
    Runtime rt;
    policy::Policy p;
    std::string error;
    auto caps = policy::parse_capabilities(
        json::parse(R"([{"id":"c","windows":["main"],"permissions":["window:create"]}])").value, error);
    CHECK(caps.has_value());
    if (caps) p.capabilities = *caps;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, AppInfo{}, dirs);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window({}).has_value());
    CHECK_EQ(rt.page_origin(), std::string("tureen://app"));
    int t = fake::send(fake::window(0), R"({"k":"call","id":1,"op":"window.create","args":{"label":"two","url":"/two.html"}})");
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    CHECK(contains(fake::reply(t).value_or(""), R"("ok":true)"));
    CHECK_EQ(fake::url(fake::window(1)), std::string("tureen://app/two.html"));
    CHECK(fake::visible(fake::window(1)));
  }
  fake::reset();
}

// P5b: window.startDragging resolves the target like the other window ops and
// hands the gesture to the PAL. A platform that cannot drag reports
// E_UNSUPPORTED; the runtime never answers OK without asking the PAL.
TEST(window_start_dragging) {
  fake::reset();
  Runtime rt;
  std::string error;
  auto caps = policy::parse_capabilities(json::parse(R"([
    {"id":"main","windows":["main"],"permissions":["window:*"],
     "scopes":{"window":{"allow":["main","ghost"]}}},
    {"id":"other","windows":["other"],"permissions":["window:*"],
     "scopes":{"window":{"allow":["other"]}}},
    {"id":"reader","windows":["reader"],"permissions":["window:read"],
     "scopes":{"window":{"allow":["reader"]}}}
  ])").value, error);
  CHECK(caps.has_value());
  if (!caps) return;
  policy::Policy p;
  p.capabilities = *caps;
  rt.set_policy(std::move(p));
  AppDirs dirs;
  register_core_modules(rt, AppInfo{}, dirs);
  CHECK(rt.init() == TUREEN_OK);
  for (const char *label : {"main", "other", "reader"}) {
    WindowOptions o;
    o.label = label;
    CHECK(rt.open_window(o).has_value());
  }
  tureen_window *main = fake::window(0);
  tureen_window *other = fake::window(1);
  tureen_window *reader = fake::window(2);
  CHECK(main && other && reader);

  int id = 1;
  auto call = [&](tureen_window *from, const std::string &args) {
    std::string msg = R"({"k":"call","id":)" + std::to_string(id++) +
                      R"(,"op":"window.startDragging","args":)" + args + "}";
    int t = fake::send(from, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    return fake::reply(t).value_or("<none>");
  };

  // The default target is the calling window; an explicit label picks another.
  CHECK(contains(call(main, "{}"), R"("ok":true)"));
  CHECK_EQ(fake::start_drag_calls(main), 1);
  CHECK(contains(call(main, R"({"label":"main"})"), R"("ok":true)"));
  CHECK_EQ(fake::start_drag_calls(main), 2);
  // A label outside the window scope is denied before the PAL is called.
  CHECK(contains(call(main, R"({"label":"other"})"), "E_PERMISSION_DENIED"));
  CHECK_EQ(fake::start_drag_calls(other), 0);
  // A label in the scope without a window is E_NOT_FOUND.
  CHECK(contains(call(main, R"({"label":"ghost"})"), "E_NOT_FOUND"));
  // A window without window:modify cannot drag itself.
  CHECK(contains(call(reader, "{}"), "E_PERMISSION_DENIED"));
  CHECK(contains(call(main, R"({"x":1})"), "E_INVALID_ARGUMENT"));
  // The op reports the PAL status instead of succeeding silently.
  fake::set_start_drag_status(TUREEN_UNSUPPORTED);
  CHECK(contains(call(main, "{}"), "E_UNSUPPORTED"));
  CHECK_EQ(fake::start_drag_calls(main), 3);
  fake::set_start_drag_status(TUREEN_ERROR);
  CHECK(contains(call(main, "{}"), "E_INTERNAL"));
  fake::set_start_drag_status(TUREEN_OK);
  // A window with window:modify drags itself through its own capability.
  CHECK(contains(call(other, "{}"), R"("ok":true)"));
  CHECK_EQ(fake::start_drag_calls(other), 1);
  CHECK(contains(call(other, R"({"label":"other"})"), R"("ok":true)"));
  CHECK_EQ(fake::start_drag_calls(other), 2);
  fake::reset();
}

// P5a: window.setTheme changes the native appearance of an existing window.
// It resolves the target like the other window ops, validates the theme and
// propagates a platform refusal as E_UNSUPPORTED.
TEST(window_set_theme) {
  fake::reset();
  Runtime rt;
  std::string error;
  auto caps = policy::parse_capabilities(json::parse(R"([
    {"id":"main","windows":["main"],"permissions":["window:*"],
     "scopes":{"window":{"allow":["main","other","ghost"]}}},
    {"id":"other","windows":["other"],"permissions":["window:*"],
     "scopes":{"window":{"allow":["other"]}}},
    {"id":"reader","windows":["reader"],"permissions":["window:read"],
     "scopes":{"window":{"allow":["reader"]}}}
  ])").value, error);
  CHECK(caps.has_value());
  if (!caps) return;
  policy::Policy p;
  p.capabilities = *caps;
  rt.set_policy(std::move(p));
  AppDirs dirs;
  register_core_modules(rt, AppInfo{}, dirs);
  CHECK(rt.init() == TUREEN_OK);
  for (const char *label : {"main", "other", "reader"}) {
    WindowOptions o;
    o.label = label;
    CHECK(rt.open_window(o).has_value());
  }
  tureen_window *main = fake::window(0);
  tureen_window *other = fake::window(1);
  tureen_window *reader = fake::window(2);
  CHECK(main && other && reader);

  int id = 1;
  auto call = [&](tureen_window *from, const std::string &args) {
    std::string msg = R"({"k":"call","id":)" + std::to_string(id++) +
                      R"(,"op":"window.setTheme","args":)" + args + "}";
    int t = fake::send(from, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    return fake::reply(t).value_or("<none>");
  };

  // The calling window and an explicit target both update.
  CHECK(contains(call(main, R"({"theme":"dark"})"), R"("ok":true)"));
  CHECK_EQ(fake::chrome(main).theme, static_cast<int>(WindowTheme::Dark));
  CHECK(contains(call(main, R"({"label":"other","theme":"light"})"), R"("ok":true)"));
  CHECK_EQ(fake::chrome(other).theme, static_cast<int>(WindowTheme::Light));
  CHECK(contains(call(other, R"({"theme":"system"})"), R"("ok":true)"));
  CHECK_EQ(fake::chrome(other).theme, static_cast<int>(WindowTheme::System));
  // Permission, scope, target and schema failures.
  CHECK(contains(call(reader, R"({"theme":"dark"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(call(main, R"({"label":"reader","theme":"dark"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(call(other, R"({"label":"main","theme":"dark"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(call(main, R"({"label":"ghost","theme":"dark"})"), "E_NOT_FOUND"));
  CHECK(contains(call(main, R"({"theme":"sepia"})"), "E_INVALID_ARGUMENT"));
  CHECK(contains(call(main, "{}"), "E_INVALID_ARGUMENT"));
  // Platform refusal and backend errors are reported without changing state.
  fake::set_theme_status(TUREEN_UNSUPPORTED);
  CHECK(contains(call(main, R"({"theme":"light"})"), "E_UNSUPPORTED"));
  CHECK_EQ(fake::chrome(main).theme, static_cast<int>(WindowTheme::Dark));
  fake::set_theme_status(TUREEN_ERROR);
  CHECK(contains(call(main, R"({"theme":"light"})"), "E_INTERNAL"));
  fake::set_theme_status(TUREEN_OK);
  CHECK(contains(call(main, R"({"theme":"light"})"), R"("ok":true)"));
  CHECK_EQ(fake::chrome(main).theme, static_cast<int>(WindowTheme::Light));
  fake::reset();
}

// P4b: the close guard (ADR 0016). The page must answer a close request with
// window.close force or window.cancelClose. Native close requests, window.close
// and app quit share one per-window pending flag.
TEST(window_close_guard) {
  fake::reset();
  {
    Runtime rt;
    std::string error;
    auto caps = policy::parse_capabilities(json::parse(R"([
      {"id":"windows","windows":["main","other","spare"],
       "permissions":["window:*"],
       "scopes":{"window":{"allow":["main","other","spare"]}}}
    ])").value, error);
    CHECK(caps.has_value());
    if (!caps) return;
    policy::Policy p;
    p.capabilities = *caps;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, AppInfo{}, dirs);
    std::vector<Responder> parked;
    rt.register_op("test.park", {}, [&](Request &r) { parked.push_back(r.responder); });
    CHECK(rt.init() == TUREEN_OK);
    for (const char *label : {"main", "other", "spare"}) {
      WindowOptions o;
      o.label = label;
      CHECK(rt.open_window(o).has_value());
    }
    WindowOptions hidden;
    hidden.label = "private";
    CHECK(rt.open_window(hidden).has_value());
    tureen_window *main = fake::window(0);
    tureen_window *spare = fake::window(2);
    CHECK(main && spare);

    int id = 1;
    auto call = [&](const std::string &op, const std::string &args, tureen_window *from = nullptr) {
      std::string msg = R"({"k":"call","id":)" + std::to_string(id++) + R"(,"op":")" + op + R"(","args":)" + args + "}";
      int t = fake::send(from ? from : main, msg);
      fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
      return fake::reply(t).value_or("<none>");
    };
    auto events = [](tureen_window *w) {
      int n = 0;
      for (const auto &e : fake::evaluated(w))
        if (e.find("\"name\":\"window.close-requested\"") != std::string::npos) n++;
      return n;
    };

    // Permission and scope: window:close for a label outside the window scope
    // is denied, and the schema requires "enabled" for setCloseGuard.
    CHECK(contains(call("window.setCloseGuard", R"({"label":"private","enabled":true})"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.close", R"({"label":"private"})"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.cancelClose", R"({"label":"private"})"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.setCloseGuard", R"({})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.setCloseGuard", R"({"enabled":true})"), R"("ok":true)"));
    CHECK_EQ(events(main), 0);
    // cancelClose with nothing pending is a no-op.
    CHECK(contains(call("window.cancelClose", "{}"), R"("ok":true)"));
    CHECK_EQ(events(main), 0);

    // A guarded window.close keeps the window open and emits once.
    CHECK(contains(call("window.close", "{}"), R"("ok":true)"));
    CHECK_EQ(events(main), 1);
    CHECK_EQ(rt.windows().size(), size_t(4));
    CHECK(rt.window_by_label("main").has_value());
    // A second request coalesces: no second event, no timeout.
    CHECK(contains(call("window.close", "{}"), R"("ok":true)"));
    CHECK_EQ(events(main), 1);
    fake::advance(3600000);
    CHECK(rt.window_by_label("main").has_value());
    CHECK_EQ(events(main), 1);
    CHECK_EQ(fake::timers_pending(), size_t(0));  // no close timer

    // A reload drops the stale request (its listener lived in the old
    // document) but keeps the guard: the next close asks again.
    fake::new_document(main);
    CHECK(contains(call("window.close", "{}"), R"("ok":true)"));
    CHECK_EQ(events(main), 2);

    // The native close button (and Cmd+W) vetoes through the same gate.
    CHECK(!fake::request_close(main));
    CHECK_EQ(events(main), 2);
    CHECK(!fake::request_close(main));
    CHECK_EQ(events(main), 2);
    // An unguarded window allows the native close.
    CHECK(fake::request_close(fake::window(1)));

    // cancelClose clears the pending request; the next close asks again.
    CHECK(contains(call("window.cancelClose", "{}"), R"("ok":true)"));
    CHECK(contains(call("window.close", "{}"), R"("ok":true)"));
    CHECK_EQ(events(main), 3);
    CHECK(rt.window_by_label("main").has_value());

    // A close prompt does not stop in-flight work; the forced close does
    // (a window closed while a render runs).
    (void)fake::send(main, R"({"k":"call","id":500,"op":"test.park"})");
    CHECK(fake::settle([&] { return parked.size() == 1; }, 5000));
    CHECK(!parked[0].cancelled());

    // Force close ignores the guard and closes; the pending state goes away.
    CHECK(contains(call("window.close", R"({"force":true})"), R"("ok":true)"));
    CHECK(!rt.window_by_label("main").has_value());
    CHECK(parked[0].cancelled());
    CHECK_EQ(rt.windows().size(), size_t(3));

    // Disabling the guard while a request is pending clears it; close then
    // runs immediately.
    CHECK(contains(call("window.setCloseGuard", R"({"label":"spare","enabled":true})", fake::window(1)), R"("ok":true)"));
    CHECK(contains(call("window.close", R"({"label":"spare"})", fake::window(1)), R"("ok":true)"));
    CHECK_EQ(events(spare), 1);
    CHECK(rt.window_by_label("spare").has_value());
    CHECK(contains(call("window.setCloseGuard", R"({"label":"spare","enabled":false})", fake::window(1)), R"("ok":true)"));
    CHECK(contains(call("window.close", R"({"label":"spare"})", fake::window(1)), R"("ok":true)"));
    CHECK(!rt.window_by_label("spare").has_value());
    CHECK_EQ(events(spare), 1);
  }

  // App quit: every guarded window is asked, a veto cancels the quit without
  // destroying windows, and a forced close resumes it.
  fake::reset();
  {
    Runtime rt;
    std::string error;
    auto caps = policy::parse_capabilities(json::parse(R"([
      {"id":"windows","windows":["main","other"],
       "permissions":["window:*"],
       "scopes":{"window":{"allow":["main","other"]}}}
    ])").value, error);
    CHECK(caps.has_value());
    if (!caps) return;
    policy::Policy p;
    p.capabilities = *caps;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, AppInfo{}, dirs);
    CHECK(rt.init() == TUREEN_OK);
    for (const char *label : {"main", "other"}) {
      WindowOptions o;
      o.label = label;
      CHECK(rt.open_window(o).has_value());
    }
    tureen_window *main = fake::window(0);
    auto events = [](tureen_window *w) {
      int n = 0;
      for (const auto &e : fake::evaluated(w))
        if (e.find("\"name\":\"window.close-requested\"") != std::string::npos) n++;
      return n;
    };
    int id = 1;
    auto call = [&](const std::string &op, const std::string &args) {
      std::string msg = R"({"k":"call","id":)" + std::to_string(id++) + R"(,"op":")" + op + R"(","args":)" + args + "}";
      int t = fake::send(main, msg);
      fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
      return fake::reply(t).value_or("<none>");
    };
    CHECK(contains(call("window.setCloseGuard", R"({"enabled":true})"), R"("ok":true)"));

    rt.quit(3);
    CHECK_EQ(fake::quit_code(), -1);  // cancelled
    CHECK_EQ(rt.windows().size(), size_t(2));
    CHECK_EQ(events(main), 1);
    // A second quit while one is pending coalesces and stays cancelled.
    rt.quit(3);
    CHECK_EQ(fake::quit_code(), -1);
    CHECK_EQ(events(main), 1);
    // The platform terminate path goes through the same gate.
    CHECK(!fake::request_quit());
    CHECK_EQ(fake::quit_code(), -1);
    CHECK_EQ(events(main), 1);

    // cancelClose refuses the quit; a later quit asks again.
    CHECK(contains(call("window.cancelClose", "{}"), R"("ok":true)"));
    rt.quit(3);
    CHECK_EQ(fake::quit_code(), -1);
    CHECK_EQ(events(main), 2);

    // The page allows the quit by force-closing; the last guarded window is
    // gone, so the pending quit resumes and the remaining window allows it.
    CHECK(contains(call("window.close", R"({"force":true})"), R"("ok":true)"));
    CHECK(!rt.window_by_label("main").has_value());
    CHECK_EQ(fake::quit_code(), 3);
    CHECK_EQ(rt.windows().size(), size_t(1));  // tureen_pal_quit stops, it does not destroy
  }

  // A platform terminate (Cmd+Q) that a guarded window vetoes stays pending;
  // a forced close later resumes the quit with exit code 0.
  fake::reset();
  {
    Runtime rt;
    std::string error;
    auto caps = policy::parse_capabilities(json::parse(R"([
      {"id":"windows","windows":["main"],"permissions":["window:*"],
       "scopes":{"window":{"allow":["main"]}}}
    ])").value, error);
    CHECK(caps.has_value());
    if (!caps) return;
    policy::Policy p;
    p.capabilities = *caps;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, AppInfo{}, dirs);
    CHECK(rt.init() == TUREEN_OK);
    WindowOptions o;
    o.label = "main";
    CHECK(rt.open_window(o).has_value());
    int t = fake::send(fake::window(0), R"({"k":"call","id":1,"op":"window.setCloseGuard","args":{"enabled":true}})");
    CHECK(fake::settle([&] { return fake::reply(t).has_value(); }, 5000));
    CHECK(!fake::request_quit());
    CHECK_EQ(fake::quit_code(), -1);
    auto id = rt.window_by_label("main");
    CHECK(id.has_value());
    if (!id) return;
    CHECK(rt.request_close(*id, true));
    CHECK(!rt.window_by_label("main").has_value());
    CHECK_EQ(fake::quit_code(), 0);
  }

  // Quit with no guarded window proceeds immediately, through the platform
  // terminate callback too.
  fake::reset();
  {
    Runtime rt;
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window({}).has_value());
    rt.quit(5);
    CHECK_EQ(fake::quit_code(), 5);
  }
  fake::reset();
  {
    Runtime rt;
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window({}).has_value());
    CHECK(fake::request_quit());
    CHECK_EQ(fake::quit_code(), 0);
  }

  // Without window:close, all three operations are denied.
  fake::reset();
  {
    Runtime rt;
    std::string error;
    auto caps = policy::parse_capabilities(json::parse(R"([
      {"id":"read-only","windows":["main"],"permissions":["window:read"],
       "scopes":{"window":{"allow":["main"]}}}
    ])").value, error);
    CHECK(caps.has_value());
    if (!caps) return;
    policy::Policy p;
    p.capabilities = *caps;
    rt.set_policy(std::move(p));
    AppDirs dirs;
    register_core_modules(rt, AppInfo{}, dirs);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window({}).has_value());
    int id = 1;
    auto call = [&](const std::string &op, const std::string &args) {
      std::string msg = R"({"k":"call","id":)" + std::to_string(id++) + R"(,"op":")" + op + R"(","args":)" + args + "}";
      int t = fake::send(fake::window(0), msg);
      fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
      return fake::reply(t).value_or("<none>");
    };
    CHECK(contains(call("window.setCloseGuard", R"({"enabled":true})"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.cancelClose", "{}"), "E_PERMISSION_DENIED"));
    CHECK(contains(call("window.close", "{}"), "E_PERMISSION_DENIED"));
  }
  fake::reset();
}

// P5a: window state restore. The file is page-writable, so only validated
// entries restore; geometry is clamped to the visible screen and saved after
// a debounced move/resize, on close and on quit.
TEST(window_state_persistence) {
  fake::reset();
  std::string dir = temp_dir();
  std::string file = dir + "/window-state.json";
  auto quiet = [](const char *, const std::string &) {};
  auto read_states = [&]() {
    std::map<std::string, winstate::Entry> states;
    std::vector<std::string> ignored;
    std::string why;
    if (!winstate::parse(read_text(file), states, ignored, why)) states.clear();
    return states;
  };
  auto write_state = [&](const std::string &text) { write_file(file, text); };
  auto state_window = [](const char *label, bool center = false) {
    WindowOptions o;
    o.label = label;
    o.state = true;
    o.center = center;
    return o;
  };

  // First run: no file, no restore. A move/resize saves once after 500 ms.
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    tureen_window *w = fake::window(0);
    CHECK(w);
    CHECK_EQ(fake::geometry(w).x, 0);
    fake::move_window(w, 40, 50);
    fake::resize_window(w, 900, 700);
    CHECK_EQ(fake::timers_pending(), size_t(1));
    fake::advance(499);
    CHECK(!fsys::exists(fsys::u8path(file)));
    fake::advance(1);
    CHECK_EQ(fake::timers_pending(), size_t(0));
    auto states = read_states();
    CHECK_EQ(states.size(), size_t(1));
    if (states.count("main")) {
      CHECK_EQ(states["main"].x, 40);
      CHECK_EQ(states["main"].y, 50);
      CHECK_EQ(states["main"].width, 900);
      CHECK_EQ(states["main"].height, 700);
      CHECK(!states["main"].maximized);
      CHECK(states["main"].visible == std::optional<bool>(true));
      CHECK(states["main"].decorations == std::optional<bool>(true));
    }
    // A close saves the final geometry at once and drops the pending timer.
    fake::move_window(w, 60, 70);
    CHECK_EQ(fake::timers_pending(), size_t(1));
    fake::close(w);
    CHECK_EQ(fake::timers_pending(), size_t(0));
    states = read_states();
    CHECK(states.count("main"));
    if (states.count("main")) {
      CHECK_EQ(states["main"].x, 60);
      CHECK_EQ(states["main"].y, 70);
    }
  }

  // Restore on a second monitor: the saved position is kept when the screen
  // is there.
  write_state(R"({"version":1,"windows":{"main":{"x":2000,"y":100,"width":900,"height":700,"maximized":false}}})");
  fake::reset();
  fake::add_screen(0, 0, 1920, 1080);
  fake::add_screen(1920, 0, 1920, 1080);
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main", true)).has_value());
    fake::Rect g = fake::geometry(fake::window(0));
    CHECK_EQ(g.x, 2000);
    CHECK_EQ(g.y, 100);
    CHECK_EQ(g.width, 900);
    CHECK_EQ(g.height, 700);
  }

  // Off-screen on a disconnected monitor: clamp into the single work area.
  write_state(R"({"version":1,"windows":{"main":{"x":5000,"y":5000,"width":800,"height":600}}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    fake::Rect g = fake::geometry(fake::window(0));
    CHECK_EQ(g.x, 1920 - 800);
    CHECK_EQ(g.y, 1080 - 600);
    CHECK_EQ(g.width, 800);
    CHECK_EQ(g.height, 600);
  }

  // center applies only when there is no usable saved geometry. A saved
  // 50 px width is invalid and is dropped by the parser, so center wins.
  write_state(R"({"version":1,"windows":{"main":{"x":10,"y":10,"width":50,"height":600}}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main", true)).has_value());
    fake::Rect g = fake::geometry(fake::window(0));
    CHECK_EQ(g.x, (1920 - 800) / 2);
    CHECK_EQ(g.y, (1080 - 600) / 2);
  }
  // A label without an entry also centers.
  write_state(R"({"version":1,"windows":{}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("fresh", true)).has_value());
    fake::Rect g = fake::geometry(fake::window(0));
    CHECK_EQ(g.x, (1920 - 800) / 2);
    CHECK_EQ(g.y, (1080 - 600) / 2);
  }

  // A maximized window restores maximized with its normal geometry, and a
  // save while maximized keeps that geometry instead of the zoomed frame.
  write_state(
      R"({"version":1,"windows":{"main":{"x":300,"y":200,"width":900,"height":700,"maximized":true}}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    tureen_window *w = fake::window(0);
    CHECK(fake::maximized(w));
    fake::Rect g = fake::geometry(w);
    CHECK_EQ(g.x, 300);
    CHECK_EQ(g.y, 200);
    CHECK_EQ(g.width, 900);
    fake::set_decorations(w, false);
    fake::close(w);
    auto states = read_states();
    CHECK(states.count("main"));
    if (states.count("main")) {
      CHECK(states["main"].maximized);
      CHECK_EQ(states["main"].x, 300);
      CHECK_EQ(states["main"].y, 200);
      CHECK_EQ(states["main"].width, 900);
      CHECK_EQ(states["main"].height, 700);
      CHECK(states["main"].fullscreen == std::optional<bool>(false));
      CHECK(states["main"].decorations == std::optional<bool>(false));
    }
  }

  // Maximizing before any move/resize still saves the creation geometry.
  write_state(R"({"version":1,"windows":{}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    fake::set_maximized(fake::window(0), true);
    fake::advance(500);
    auto states = read_states();
    CHECK(states.count("main"));
    if (states.count("main")) {
      CHECK(states["main"].maximized);
      CHECK_EQ(states["main"].width, 800);
      CHECK_EQ(states["main"].height, 600);
    }
    // Fullscreen keeps the normal geometry too.
    fake::set_maximized(fake::window(0), false);
    fake::set_fullscreen(fake::window(0), true);
    fake::advance(500);
    states = read_states();
    CHECK(states.count("main"));
    if (states.count("main")) {
      CHECK(!states["main"].maximized);
      CHECK(states["main"].fullscreen == std::optional<bool>(true));
      CHECK_EQ(states["main"].width, 800);
      CHECK_EQ(states["main"].height, 600);
    }
  }

  // A damaged or oversized file is ignored, not trusted, and the window
  // opens centered.
  for (const std::string &damaged : {std::string("not json"), std::string((1u << 20) + 1, 'x'),
                                     std::string(R"({"version":2,"windows":{}})"),
                                     std::string(R"({"version":1,"windows":{"main":{"x":1}}})")}) {
    write_state(damaged);
    fake::reset();
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main", true)).has_value());
    fake::Rect g = fake::geometry(fake::window(0));
    CHECK_EQ(g.x, (1920 - 800) / 2);
    CHECK_EQ(g.y, (1080 - 600) / 2);
  }

  // Quit saves every stateful window before the platform quit.
  write_state(R"({"version":1,"windows":{}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    fake::move_window(fake::window(0), 21, 31);
    rt.quit(4);
    CHECK_EQ(fake::quit_code(), 4);
    auto states = read_states();
    CHECK(states.count("main"));
    if (states.count("main")) {
      CHECK_EQ(states["main"].x, 21);
      CHECK_EQ(states["main"].y, 31);
    }
  }
  // The platform terminate path saves too.
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    fake::move_window(fake::window(0), 22, 32);
    CHECK(fake::request_quit());
    CHECK_EQ(fake::quit_code(), 0);
    auto states = read_states();
    CHECK(states.count("main") && states["main"].x == 22 && states["main"].y == 32);
  }

  // A window without state writes nothing.
  write_state(R"({"version":1,"windows":{}})");
  fake::reset();
  {
    Runtime rt;
    rt.configure_window_state(dir, quiet);
    CHECK(rt.init() == TUREEN_OK);
    WindowOptions o;
    o.label = "plain";
    o.center = false;
    CHECK(rt.open_window(o).has_value());
    fake::move_window(fake::window(0), 5, 5);
    CHECK_EQ(fake::timers_pending(), size_t(0));
    fake::close(fake::window(0));
    CHECK(read_states().empty());
  }

  // The core modules wire the store to $APPDATA/window-state.json.
  fake::reset();
  std::string appdata = temp_dir();
  {
    Runtime rt;
    AppDirs dirs;
    dirs.app_data = appdata;
    register_core_modules(rt, AppInfo{}, dirs);
    CHECK(rt.init() == TUREEN_OK);
    CHECK(rt.open_window(state_window("main")).has_value());
    fake::move_window(fake::window(0), 11, 12);
    fake::close(fake::window(0));
    CHECK(fsys::exists(fsys::u8path(appdata + "/window-state.json")));
  }
  std::error_code ec;
  fsys::remove_all(fsys::u8path(dir), ec);
  fsys::remove_all(fsys::u8path(appdata), ec);
  fake::reset();
}

// $EXEDIR is the executable's own directory; $RESOURCE keeps the resource
// directory (Contents/Resources in a macOS bundle). path.executableDir
// reports the former.
TEST(path_executable_dir) {
  CHECK_EQ(resource_dir_from("/opt/Example.app/Contents/MacOS"),
           std::string("/opt/Example.app/Contents/Resources"));
  CHECK_EQ(resource_dir_from("/opt/example"), std::string("/opt/example"));
  CHECK_EQ(resource_dir_from(""), std::string(""));

  AppDirs dirs;
  dirs.executable = "/opt/Example.app/Contents/MacOS";
  dirs.resource = "/opt/Example.app/Contents/Resources";
  auto vars = scope_variables(dirs);
  CHECK_EQ(vars["$EXEDIR"], dirs.executable);
  CHECK_EQ(vars["$RESOURCE"], dirs.resource);
  AppDirs empty;
  const auto empty_vars = scope_variables(empty);
  CHECK(empty_vars.find("$EXEDIR") == empty_vars.end());

  fake::reset();
  std::string error;
  auto caps = policy::parse_capabilities(
      json::parse(R"([{"id":"c","windows":["main"],"permissions":["path:read"]}])").value, error);
  CHECK(caps.has_value());
  Runtime rt;
  if (caps) {
    policy::Policy p;
    p.capabilities = *caps;
    rt.set_policy(std::move(p));
  }
  register_core_modules(rt, AppInfo{}, dirs);
  CHECK(rt.init() == TUREEN_OK);
  CHECK(rt.open_window({}).has_value());
  int t = fake::send(fake::window(0), R"({"k":"call","id":1,"op":"path.executableDir","args":{}})");
  fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
  std::string reply = fake::reply(t).value_or("<none>");
  CHECK(contains(reply, dirs.executable));
  CHECK(contains(reply, "\"ok\":true"));
  fake::reset();
}

// `tureen build` stages bundle.externalBin next to the executable (0755) and
// bundle.resources under Contents/Resources on macOS (the app root
// elsewhere), refuses missing paths and symbolic links that leave the
// project, and fills the plist keys.
TEST(bundle_staging) {
  const std::string project = temp_dir(), outside = temp_dir();
  CHECK(!project.empty() && !outside.empty());
  if (project.empty() || outside.empty()) return;
  const fsys::path root = fsys::u8path(project);
  auto put = [&](const std::string &rel, const std::string &text) {
    fsys::path p = root / fsys::u8path(rel);
    std::error_code ec;
    fsys::create_directories(p.parent_path(), ec);
    write_file(p.u8string(), text);
  };
  put("bin/ffmpeg", "#!/bin/sh\n");
  put("assets/models/a.json", "{}");
  put("LICENSE.txt", "MIT\n");
  put("icons/icon.icns", "icns");
#if !defined(_WIN32)
  CHECK(::chmod((root / "bin/ffmpeg").c_str(), 0644) == 0);
#endif
  std::string error;
  auto m = parse_manifest(R"({
    "app": {"id": "dev.tureen.tests.bundle", "name": "Bundle Test", "version": "1.2.3"},
    "bundle": {
      "externalBin": ["bin/ffmpeg"],
      "resources": ["assets", "LICENSE.txt"],
      "icon": "icons/icon.icns",
      "copyright": "Copyright 2026 Tureen",
      "macos": {"minimumSystemVersion": "13.0", "category": "public.app-category.video"}
    }
  })", error);
  CHECK(m.has_value());
  if (!m) {
    std::printf("  manifest: %s\n", error.c_str());
    std::error_code ignored;
    fsys::remove_all(root, ignored);
    fsys::remove_all(fsys::u8path(outside), ignored);
    return;
  }
  auto artifact = [](const std::string &stage, const char *rel) {
    return fsys::is_regular_file(fsys::u8path(stage) / fsys::u8path(rel));
  };
  const std::string stage = temp_dir();
  CHECK(!stage.empty());
  bool staged = cli::stage_bundle(*m, project, stage, "Bundle Test.app/Contents/MacOS",
                                  "Bundle Test.app/Contents/Resources", true, error);
  if (!staged) std::printf("  stage: %s\n", error.c_str());
  CHECK(staged);
  CHECK(artifact(stage, "Bundle Test.app/Contents/MacOS/ffmpeg"));
  CHECK(artifact(stage, "Bundle Test.app/Contents/Resources/assets/models/a.json"));
  CHECK(artifact(stage, "Bundle Test.app/Contents/Resources/LICENSE.txt"));
  CHECK(artifact(stage, "Bundle Test.app/Contents/Resources/icon.icns"));
#if !defined(_WIN32)
  struct stat sb {};
  CHECK(::stat((fsys::u8path(stage) / "Bundle Test.app/Contents/MacOS/ffmpeg").c_str(), &sb) == 0);
  CHECK_EQ(static_cast<unsigned>(sb.st_mode & 0777), 0755u);
#endif
  std::string plist = cli::bundle_info_plist(*m, "bundle-test");
  CHECK(contains(plist, "<key>CFBundleDisplayName</key><string>Bundle Test</string>"));
  CHECK(contains(plist, "<key>CFBundleIconFile</key><string>icon.icns</string>"));
  CHECK(contains(plist, "<key>LSMinimumSystemVersion</key><string>13.0</string>"));
  CHECK(contains(plist, "<key>LSApplicationCategoryType</key><string>public.app-category.video</string>"));
  CHECK(contains(plist, "<key>NSHumanReadableCopyright</key><string>Copyright 2026 Tureen</string>"));
  // Defaults when the bundle section is bare.
  if (auto bare = parse_manifest(R"({"bundle":{}})", error)) {
    std::string minimal = cli::bundle_info_plist(*bare, "app");
    CHECK(contains(minimal, "<key>LSMinimumSystemVersion</key><string>11.0</string>"));
    CHECK(!contains(minimal, "CFBundleIconFile"));
    CHECK(!contains(minimal, "LSApplicationCategoryType"));
    CHECK(!contains(minimal, "NSHumanReadableCopyright"));
  } else {
    CHECK(false);
  }
  // Non-macOS layout: resources keep their paths under the app root and the
  // icon is validated but not copied.
  const std::string flat = temp_dir();
  CHECK(!flat.empty());
  error.clear();
  bool flat_staged = cli::stage_bundle(*m, project, flat, "bundle-test", "bundle-test", false, error);
  if (!flat_staged) std::printf("  flat stage: %s\n", error.c_str());
  CHECK(flat_staged);
  CHECK(artifact(flat, "bundle-test/ffmpeg"));
  CHECK(artifact(flat, "bundle-test/assets/models/a.json"));
  CHECK(artifact(flat, "bundle-test/LICENSE.txt"));
  CHECK(!artifact(flat, "bundle-test/icon.icns"));
  // A missing entry fails before anything is archived.
  auto missing = parse_manifest(R"({"bundle":{"externalBin":["bin/missing"]}})", error);
  CHECK(missing.has_value());
  if (missing) {
    const std::string scratch = temp_dir();
    error.clear();
    CHECK(!cli::stage_bundle(*missing, project, scratch, "app", "app", false, error));
    CHECK(contains(error, "does not exist"));
  }
  // A symbolic link that leaves the project is refused.
#if !defined(_WIN32)
  write_file((fsys::u8path(outside) / "secret.txt").u8string(), "secret");
  std::error_code ec;
  fsys::create_symlink(fsys::u8path(outside) / "secret.txt", root / "assets/escape", ec);
  CHECK(!ec);
  const std::string linked = temp_dir();
  error.clear();
  CHECK(!cli::stage_bundle(*m, project, linked, "app", "app", false, error));
  CHECK(contains(error, "outside the project"));
#endif
  std::error_code ignored;
  fsys::remove_all(root, ignored);
  fsys::remove_all(fsys::u8path(outside), ignored);
  fsys::remove_all(fsys::u8path(stage), ignored);
  fsys::remove_all(fsys::u8path(flat), ignored);
}

// P7a: stage a complete .app through the production helper with a fake
// runtime artifact. The layout, plist keys, notices and modes are the same
// ones `tureen build --format app` writes.
TEST(macos_app_staging) {
  const std::string project = temp_dir(), stage = temp_dir();
  CHECK(!project.empty() && !stage.empty());
  if (project.empty() || stage.empty()) return;
  const fsys::path root = fsys::u8path(project);
  auto put = [&](const std::string &rel, const std::string &text) {
    fsys::path p = root / fsys::u8path(rel);
    std::error_code ec;
    fsys::create_directories(p.parent_path(), ec);
    write_file(p.u8string(), text);
  };
  put("bin/ffmpeg", "#!/bin/sh\n");
  put("assets/models/a.json", "{}");
  put("icons/icon.icns", "icns");
  put("fake-runtime", "fake runtime bytes");
  std::string error;
  auto m = parse_manifest(R"({
    "app": {"id": "dev.tureen.tests.macos", "name": "Bundle/Test", "version": "1.2.3"},
    "bundle": {
      "externalBin": ["bin/ffmpeg"],
      "resources": ["assets"],
      "icon": "icons/icon.icns",
      "copyright": "Copyright 2026 Tureen",
      "macos": {"minimumSystemVersion": "13.0", "category": "public.app-category.video"}
    }
  })", error);
  CHECK(m.has_value());
  if (!m) {
    std::error_code ignored;
    fsys::remove_all(root, ignored);
    fsys::remove_all(fsys::u8path(stage), ignored);
    return;
  }
  const auto layout = cli::macos_build::app_layout(*m, "bundle-test");
  CHECK_EQ(layout.top, std::string("Bundle-Test.app"));  // '/' is not a path separator in a name
  CHECK_EQ(layout.exe_rel, std::string("Bundle-Test.app/Contents/MacOS/bundle-test"));
  CHECK_EQ(layout.pack_rel, std::string("Bundle-Test.app/Contents/Resources/bundle-test.tpak"));
  cli::Error staging;
  const std::string runtime = (root / "fake-runtime").u8string();
  bool staged = cli::macos_build::stage_app(*m, project, stage, layout, runtime, "PACK", "NOTICES", staging);
  if (!staged) std::printf("  staging: %s\n", staging.message.c_str());
  CHECK(staged);
  const fsys::path app = fsys::u8path(stage) / fsys::u8path(layout.top);
  const auto file = [&](const char *rel) { return (app / rel).u8string(); };
  CHECK(fsys::is_regular_file(file("Contents/MacOS/bundle-test")));
  CHECK(fsys::is_regular_file(file("Contents/MacOS/ffmpeg")));
  CHECK(fsys::is_regular_file(file("Contents/Resources/assets/models/a.json")));
  CHECK(fsys::is_regular_file(file("Contents/Resources/icon.icns")));
  CHECK(fsys::is_regular_file(file("Contents/Resources/THIRD_PARTY_NOTICES.txt")));
  CHECK_EQ(read_text(file("Contents/MacOS/bundle-test")), std::string("fake runtime bytes"));
  CHECK_EQ(read_text(file("Contents/Resources/bundle-test.tpak")), std::string("PACK"));
  CHECK_EQ(read_text(file("Contents/Resources/THIRD_PARTY_NOTICES.txt")), std::string("NOTICES"));
  const std::string plist = read_text(file("Contents/Info.plist"));
  CHECK(contains(plist, "<key>CFBundleExecutable</key><string>bundle-test</string>"));
  CHECK(contains(plist, "<key>CFBundleIdentifier</key><string>dev.tureen.tests.macos</string>"));
  CHECK(contains(plist, "<key>CFBundleDisplayName</key><string>Bundle/Test</string>"));
  CHECK(contains(plist, "<key>CFBundleIconFile</key><string>icon.icns</string>"));
  CHECK(contains(plist, "<key>LSMinimumSystemVersion</key><string>13.0</string>"));
  CHECK(contains(plist, "<key>LSApplicationCategoryType</key><string>public.app-category.video</string>"));
  CHECK(contains(plist, "<key>NSHumanReadableCopyright</key><string>Copyright 2026 Tureen</string>"));
#if !defined(_WIN32)
  struct stat sb {};
  CHECK(::stat(file("Contents/MacOS/bundle-test").c_str(), &sb) == 0);
  CHECK_EQ(static_cast<unsigned>(sb.st_mode & 0777), 0755u);
  CHECK(::stat(file("Contents/MacOS/ffmpeg").c_str(), &sb) == 0);
  CHECK_EQ(static_cast<unsigned>(sb.st_mode & 0777), 0755u);
#endif
  // A missing bundle entry surfaces as E_BUNDLE through the same helper.
  auto missing = parse_manifest(R"({"bundle":{"externalBin":["bin/missing"]}})", error);
  CHECK(missing.has_value());
  if (missing) {
    const std::string missing_stage = temp_dir();
    cli::Error bad;
    CHECK(!cli::macos_build::stage_app(*missing, project, missing_stage, layout, runtime, "PACK", "", bad));
    CHECK_EQ(bad.code, std::string("E_BUNDLE"));
    std::error_code remove_ec;
    fsys::remove_all(fsys::u8path(missing_stage), remove_ec);
  }
  std::error_code ignored;
  fsys::remove_all(root, ignored);
  fsys::remove_all(fsys::u8path(stage), ignored);
}

#if !defined(_WIN32)
// P7a: sign every nested Mach-O and nested bundle deepest first, then the
// app, never with --deep. A failing signer must not report success.
TEST(macos_codesign_order) {
  const std::string app = temp_dir(), fake = temp_dir(), outside = temp_dir();
  CHECK(!app.empty() && !fake.empty() && !outside.empty());
  if (app.empty() || fake.empty() || outside.empty()) return;
  auto put = [&](const std::string &rel, const std::string &text) {
    fsys::path p = fsys::u8path(app) / fsys::u8path(rel);
    std::error_code ec;
    fsys::create_directories(p.parent_path(), ec);
    write_file(p.u8string(), text);
  };
  const std::string macho = std::string("\xCF\xFA\xED\xFE\x07\x00\x00\x01", 8) + std::string(64, '\0');
  put("Contents/MacOS/app", macho);
  put("Contents/MacOS/helper", macho);
  put("Contents/Frameworks/libx.dylib", macho);
  put("Contents/Frameworks/Helper.app/Contents/MacOS/helper", macho);
  put("Contents/Resources/data.txt", "not Mach-O");
  write_file((fsys::u8path(outside) / "linked").u8string(), macho);
  std::error_code ec;
  fsys::create_symlink(fsys::u8path(outside) / "linked", fsys::u8path(app) / "Contents/MacOS/link", ec);
  const auto targets = cli::macos_build::sign_targets(app);
  CHECK_EQ(targets.size(), 5u);  // 4 Mach-O files + the nested Helper.app
  bool nested_bundle = false;
  for (const auto &t : targets) nested_bundle = nested_bundle || t.rel == "Contents/Frameworks/Helper.app";
  CHECK(nested_bundle);
  const std::string log = fake + "/order.log";
  write_file(fake + "/codesign", "#!/bin/sh\nprintf '%s\\n' \"$*\" >> '" + log + "'\nexit 0\n");
  CHECK(::chmod((fake + "/codesign").c_str(), 0755) == 0);
  const std::string old_path = env_utf8("PATH");
  CHECK(setenv("PATH", (fake + ":" + old_path).c_str(), 1) == 0);
  int binaries = 0, bundles = 0;
  std::string error;
  bool signed_ok = cli::macos_build::codesign_app(app, "Developer ID Test", binaries, bundles, error);
  CHECK(setenv("PATH", old_path.c_str(), 1) == 0);
  if (!signed_ok) std::printf("  codesign: %s\n", error.c_str());
  CHECK(signed_ok);
  CHECK_EQ(binaries, 4);
  CHECK_EQ(bundles, 1);
  const std::string order = read_text(log);
  std::vector<std::string> lines;
  for (size_t at = 0; at < order.size();) {
    size_t end = order.find('\n', at);
    if (end == std::string::npos) end = order.size();
    if (end > at) lines.push_back(order.substr(at, end - at));
    at = end + 1;
  }
  CHECK_EQ(lines.size(), 6u);
  for (const auto &line : lines) {
    CHECK(contains(line, "--force --options runtime --timestamp --sign Developer ID Test "));
    CHECK(!contains(line, "--deep"));
  }
  if (lines.size() == 6) {
    CHECK(contains(lines[0], "Helper.app/Contents/MacOS/helper"));
    CHECK(contains(lines[1], "Contents/Frameworks/Helper.app"));
    CHECK(contains(lines[5], app));
  }
  CHECK(!contains(order, "linked"));  // a symbolic link is not followed
  // A signer failure is E_SIGN_FAILED and signs nothing further.
  write_file(fake + "/codesign", "#!/bin/sh\nexit 5\n");
  CHECK(::chmod((fake + "/codesign").c_str(), 0755) == 0);
  CHECK(setenv("PATH", (fake + ":" + old_path).c_str(), 1) == 0);
  error.clear();
  CHECK(!cli::macos_build::codesign_app(app, "Developer ID Test", binaries, bundles, error));
  CHECK(setenv("PATH", old_path.c_str(), 1) == 0);
  CHECK(contains(error, "exit 5"));
  std::error_code ignored;
  fsys::remove_all(fsys::u8path(app), ignored);
  fsys::remove_all(fsys::u8path(fake), ignored);
  fsys::remove_all(fsys::u8path(outside), ignored);
}

// P7a: notarytool must report "status: Accepted"; stapling validates. A tool
// that exits 0 without a decision or is missing cannot silently pass.
TEST(macos_notarize_tools) {
  const std::string fake = temp_dir();
  CHECK(!fake.empty());
  if (fake.empty()) return;
  const std::string log = fake + "/xcrun.log";
  write_file(fake + "/xcrun",
             "#!/bin/sh\nprintf '%s\\n' \"$*\" >> '" + log + "'\n"
             "if [ \"$1\" = notarytool ]; then echo 'status: Accepted'; exit 0; fi\n"
             "if [ \"$1\" = stapler ]; then echo 'ok'; exit 0; fi\n"
             "exit 2\n");
  CHECK(::chmod((fake + "/xcrun").c_str(), 0755) == 0);
  const std::string old_path = env_utf8("PATH");
  CHECK(setenv("PATH", (fake + ":" + old_path).c_str(), 1) == 0);
  std::string error;
  CHECK(cli::macos_build::notarize("/tmp/p7a.zip", "tureen-test", error));
  CHECK(cli::macos_build::staple("/tmp/P7a.app", error));
  CHECK(setenv("PATH", old_path.c_str(), 1) == 0);
  const std::string calls = read_text(log);
  CHECK(contains(calls, "notarytool submit /tmp/p7a.zip --wait --keychain-profile tureen-test"));
  CHECK(contains(calls, "stapler staple /tmp/P7a.app"));
  CHECK(contains(calls, "stapler validate /tmp/P7a.app"));
  // Exit 0 with an Invalid status is not a notarization.
  write_file(fake + "/xcrun", "#!/bin/sh\nif [ \"$1\" = notarytool ]; then echo 'status: Invalid'; exit 0; fi\nexit 0\n");
  CHECK(::chmod((fake + "/xcrun").c_str(), 0755) == 0);
  CHECK(setenv("PATH", (fake + ":" + old_path).c_str(), 1) == 0);
  error.clear();
  CHECK(!cli::macos_build::notarize("/tmp/p7a.zip", "tureen-test", error));
  CHECK(contains(error, "status: Accepted"));
  // A rejected submission is an error.
  write_file(fake + "/xcrun", "#!/bin/sh\nexit 1\n");
  CHECK(::chmod((fake + "/xcrun").c_str(), 0755) == 0);
  CHECK(setenv("PATH", (fake + ":" + old_path).c_str(), 1) == 0);
  error.clear();
  CHECK(!cli::macos_build::notarize("/tmp/p7a.zip", "tureen-test", error));
  CHECK(contains(error, "notarization failed"));
  // A missing xcrun is reported, not ignored.
  CHECK(setenv("PATH", "/nonexistent", 1) == 0);
  error.clear();
  CHECK(!cli::macos_build::notarize("/tmp/p7a.zip", "tureen-test", error));
  CHECK(contains(error, "xcrun is not available"));
  CHECK(setenv("PATH", old_path.c_str(), 1) == 0);
  std::error_code ignored;
  fsys::remove_all(fsys::u8path(fake), ignored);
}

// P7a: the `signing` object in `tureen build --json` names the steps that
// ran and omits the others.
TEST(macos_signing_report) {
  const std::string full = json::write(
      cli::macos_build::signing_report(true, "Developer ID Test", 4, 1, false, true, "tureen-notary"));
  CHECK(contains(full, "\"codesign\":\"Developer ID Test\""));
  CHECK(contains(full, "\"binaries\":4"));
  CHECK(contains(full, "\"nestedBundles\":1"));
  CHECK(contains(full, "\"notarized\":true"));
  CHECK(contains(full, "\"profile\":\"tureen-notary\""));
  CHECK(contains(full, "\"stapled\":true"));
  CHECK(!contains(full, "signCommand"));
  const std::string hook = json::write(cli::macos_build::signing_report(false, "", 0, 0, true, false, ""));
  CHECK(contains(hook, "\"signCommand\":true"));
  CHECK(!contains(hook, "codesign"));
  CHECK(!contains(hook, "notarized"));
  CHECK(!contains(hook, "binaries"));
}

#if defined(__APPLE__)
// P7a: a real hdiutil DMG from a staged .app. The image must verify, carry the
// volume name and contain the app. Skipped where hdiutil is missing.
TEST(macos_dmg) {
  if (::access("/usr/bin/hdiutil", X_OK) != 0) {
    std::printf("  macos_dmg: skipped, no /usr/bin/hdiutil\n");
    return;
  }
  const std::string work = temp_dir();
  CHECK(!work.empty());
  if (work.empty()) return;
  const std::string app = work + "/P7a Test.app";
  std::error_code ec;
  fsys::create_directories(fsys::u8path(app) / "Contents/MacOS", ec);
  write_file(app + "/Contents/MacOS/p7a", "payload");
  const std::string dmg = work + "/p7a.dmg";
  std::string error;
  bool made = cli::macos_build::make_dmg(app, "P7a Test", dmg, error);
  if (!made) std::printf("  dmg: %s\n", error.c_str());
  CHECK(made);
  CHECK(fsys::is_regular_file(dmg));
  const std::string bytes = read_text(dmg);
  CHECK(bytes.size() > 512);
  CHECK(bytes.substr(bytes.size() > 512 ? bytes.size() - 512 : 0).find("koly") != std::string::npos);
  CHECK(std::system(("hdiutil verify \"" + dmg + "\" >/dev/null 2>&1").c_str()) == 0);
  const std::string mount = work + "/mount";
  fsys::create_directories(mount, ec);
  const std::string inspect = "hdiutil attach -nobrowse -readonly -mountpoint \"" + mount + "\" \"" + dmg +
                              "\" >/dev/null 2>&1 && test -f \"" + mount +
                              "/P7a Test.app/Contents/MacOS/p7a\"; rc=$?; hdiutil detach \"" + mount +
                              "\" >/dev/null 2>&1; exit $rc";
  CHECK(std::system(inspect.c_str()) == 0);
  error.clear();
  CHECK(!cli::macos_build::make_dmg(app + "/missing", "P7a Test", work + "/missing.dmg", error));
  error.clear();
  CHECK(!cli::macos_build::make_dmg(app, "P7a Test", work + "/no-extension", error));
  CHECK(contains(error, ".dmg"));
  std::error_code ignored;
  fsys::remove_all(fsys::u8path(work), ignored);
}
#endif
#endif

// Detached watch and process threads that finish after their Runtime is gone:
// what they post back must be dropped without touching the Runtime (ASan and
// ThreadSanitizer builds catch a use after free or a race here).
TEST(late_thread_completion_after_runtime_teardown) {
  Fixture f;
  CHECK(f.ok(f.call("fs.watch", R"({"path":)" + quote(f.root) + "}")));
#if !defined(_WIN32)
  CHECK(f.ok(f.call("process.spawn", R"({"command":"greet"})")));
#endif
  // The watch thread reports this file on its next scan, after the teardown.
  write_file(f.root + "/late.txt", "1");
  auto count = [&] {
    size_t n = 0;
    for (const auto &e : fake::evaluated(f.w)) n += contains(e, "late.txt") || contains(e, "process.");
    return n;
  };
  size_t before = count();
  auto old = std::move(f.rt);
  old.reset();
  // Give the threads time to scan, read and post back, then run what they posted.
  for (int i = 0; i < 10; i++) fake::drain_once(100);
  CHECK_EQ(count(), before);
  CHECK(!f.events_contain("late.txt"));
}

TEST_MAIN
