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
#include "core_modules.h"
#include "fake_pal.h"
#include "manifest.h"
#include "ops.h"
#include "runtime.h"
#include "std_modules.h"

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
                        "deeplink:read", "updater:*", "event:emit"],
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
          "echo": {"program": ")" + std::string(kEcho) + R"(", "args": ["hello", {"enum": ["a", "b"]}]},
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
    CHECK(rt->open_window({}).has_value());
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
  // Save grants write access to the chosen path only.
  std::string target = f.outside + "/saved.txt";
  fake::next_file_dialog({target});
  CHECK(contains(f.call("dialog.save", R"({"defaultName":"saved.txt"})"), quote(native(target))));
  CHECK(f.ok(f.call("fs.writeTextFile", R"({"path":)" + quote(target) + R"(,"contents":"ok"})")));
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

TEST(tray_decode_budget) {
  std::string header("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
  header.resize(33);
  header[19] = header[23] = 1;
  CHECK(mod::bounded_tray_png(header));
  header[16] = 1;
  CHECK(!mod::bounded_tray_png(header));
  CHECK(!mod::bounded_tray_png(header.substr(0, 20)));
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
  std::ifstream in(f.root + "/logs/app.log");
  std::string line;
  std::getline(in, line);
  CHECK(contains(line, "hello log"));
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
  std::string payload = "new contents";
  auto manifest = [&](const std::string &version, const std::string &hash) {
    return std::string(R"({"name":"dev.tureen.tests.modules","version":")") + version + R"(","target":")" +
           test_target() + R"(","notes":"Fixes","files":[{"path":"data.txt","size":)" +
           std::to_string(payload.size()) + R"(,"blake3":")" + hash + R"(","url":"data.txt"}]})";
  };
  std::string body = manifest("1.1.0", blake3_hex(payload));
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
  r = f.call("updater.install");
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
                        "scopes": {"window": {"allow": ["main", "settings", "prefs"]}}}]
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
    CHECK(contains(call("window.list", "{}"), R"("label":"prefs","title":"Tureen","width":800,"height":600,"visible":false)"));
    // Only paths: an authority after the origin is rejected by the schema.
    CHECK(contains(call("window.create", R"({"label":"prefs","url":"@evil.example/"})"), "E_INVALID_ARGUMENT"));
    CHECK(contains(call("window.create", R"({"label":"prefs","url":"//evil.example/"})"), "E_INVALID_ARGUMENT"));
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

TEST_MAIN
