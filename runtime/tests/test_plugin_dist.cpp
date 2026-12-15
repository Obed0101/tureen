// Lockfile v2, plugin registry generation and build staging tests.
#if defined(_WIN32)
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "check.h"
#include "plugin.h"
#include "store.h"

using namespace tureen;
using namespace tureen::cli;
namespace fs = std::filesystem;

namespace {

std::string read_all(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

void write_all(const std::string &path, const std::string &data) {
  fs::create_directories(fs::path(path).parent_path());
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

struct TempDir {
  fs::path path;
  TempDir() {
#if defined(_WIN32)
    int pid = _getpid();
#else
    int pid = static_cast<int>(::getpid());
#endif
    path = fs::temp_directory_path() / ("tureen-plugin-dist-" + std::to_string(pid) + "-" +
                                        std::to_string(std::rand()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

}  // namespace

TEST(lockfile_v2_rules) {
  Error err;
  auto v1 = store::parse_lockfile_full(R"({"lockfileVersion":1,"runtimes":[]})", err);
  CHECK(v1 && v1->version == 1 && v1->plugins.empty());
  // A v1 file must not carry plugins (an old CLI would silently ignore them).
  CHECK(!store::parse_lockfile_full(R"({"lockfileVersion":1,"runtimes":[],"plugins":[]})", err));
  CHECK(!store::parse_lockfile_full(R"({"lockfileVersion":3,"runtimes":[],"plugins":[]})", err));
  CHECK(!store::parse_lockfile_full(R"({"lockfileVersion":2,"runtimes":[]})", err));
  CHECK(!store::parse_lockfile_full(R"({"lockfileVersion":2,"runtimes":[],"plugins":[],"extra":1})", err));
  std::string v2 = R"({
    "lockfileVersion": 2,
    "runtimes": [],
    "plugins": [{
      "name": "echo", "version": "1.0.0", "abi": 1,
      "manifest": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "files": [
        {"path": "ops/echo.json", "size": 12, "blake3": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},
        {"path": "prebuilt/linux-x64/echo-sidecar", "target": "linux-x64", "size": 34, "blake3": "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"}
      ]
    }]
  })";
  auto parsed = store::parse_lockfile_full(v2, err);
  CHECK(parsed && parsed->version == 2 && parsed->plugins.size() == 1 && parsed->plugins[0].files.size() == 2);
  if (parsed) CHECK_EQ(parsed->plugins[0].files[1].target, std::string("linux-x64"));
  // Unknown plugin entry/file keys and bad hex/paths are rejected.
  CHECK(!store::parse_lockfile_full(
      R"({"lockfileVersion":2,"runtimes":[],"plugins":[{"name":"echo","version":"1.0.0","abi":1,"manifest":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","files":[],"x":1}]})",
      err));
  CHECK(!store::parse_lockfile_full(
      R"({"lockfileVersion":2,"runtimes":[],"plugins":[{"name":"echo","version":"1.0.0","abi":1,"manifest":"zz","files":[{"path":"a","size":1,"blake3":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}]})",
      err));

  TempDir td;
  Error e;
  auto lock = store::parse_lockfile_full(v2, e);
  CHECK(lock.has_value());
  if (lock) {
    // Writer always emits version 2 and preserves plugin pins.
    CHECK(store::write_lockfile_full(td.path.string(), *lock, e));
    auto raw = read_all((td.path / "tureen.lock").string());
    CHECK(contains(raw, "\"lockfileVersion\": 2"));
    CHECK(contains(raw, "\"plugins\": ["));
    auto reread = store::read_lockfile_full(td.path.string(), e);
    CHECK(reread && reread->plugins.size() == 1 && reread->plugins[0].name == "echo");
    // A v1 file is upgraded on the next write.
    write_all((td.path / "tureen.lock").string(), R"({"lockfileVersion":1,"runtimes":[]})");
    store::Lockfile upgraded;
    upgraded.version = 2;
    upgraded.plugins = lock->plugins;
    CHECK(store::write_lockfile_full(td.path.string(), upgraded, e));
    auto after = store::read_lockfile_full(td.path.string(), e);
    CHECK(after && after->version == 2 && after->plugins.size() == 1);
  }
}

TEST(registry_generation_and_staging) {
  TempDir td;
  fs::path app = td.path / "app";
  fs::path pkg = app / "plugins" / "echo";
  fs::create_directories(pkg / "ops");
  fs::create_directories(app / "web");
  write_all((app / "tureen.json").string(), R"({
    "app": {"id":"com.example.echo","name":"Echo","version":"1.0.0"},
    "windows": [{"label":"main"}],
    "frontend": {"root":"web","devServer":"none"},
    "capabilities": [{"id":"main","windows":["main"],"permissions":["echo:call","echo:stream"]}],
    "plugins": {"echo":{"path":"plugins/echo","start":"lazy"}}
  })");
  std::string src = TUREEN_TEST_SOURCE_DIR;
  std::string ops = read_all(src + "/tests/sidecar/ops/echo.json");
  std::string man = read_all(src + "/tests/sidecar/tureen-plugin.json");
  write_all((pkg / "ops/echo.json").string(), ops);
  write_all((pkg / "tureen-plugin.json").string(), man);
  std::string binary = TUREEN_TEST_SIDECAR;
  std::string bin_data = read_all(binary);
  for (const char *t : {"linux-x64/echo-sidecar", "macos-arm64/echo-sidecar", "windows-x64/echo-sidecar.exe"}) {
    std::string dst = (pkg / "prebuilt" / t).string();
    write_all(dst, bin_data);
#ifndef _WIN32
    ::chmod(dst.c_str(), 0755);
#endif
  }
  std::string err;
  auto m = parse_manifest(read_all((app / "tureen.json").string()), err);
  CHECK(m.has_value());
  if (!m) return;
  // Build a valid v2 lockfile for the local package.
  store::Lockfile lock;
  lock.version = 2;
  store::PluginLockEntry pe;
  pe.name = "echo";
  pe.version = "1.0.0";
  pe.abi = 1;
  pe.manifest = store::blake3_hex(man);
  pe.files.push_back({"ops/echo.json", "", ops.size(), store::blake3_hex(ops)});
  for (const auto &kv : std::map<std::string, std::string>{{"linux-x64", "prebuilt/linux-x64/echo-sidecar"},
                                                            {"macos-arm64", "prebuilt/macos-arm64/echo-sidecar"},
                                                            {"windows-x64", "prebuilt/windows-x64/echo-sidecar.exe"}}) {
    std::string bytes = read_all((pkg / kv.second).string());
    pe.files.push_back({kv.second, kv.first, bytes.size(), store::blake3_hex(bytes)});
  }
  lock.plugins.push_back(pe);
  Error e;
  CHECK(store::write_lockfile_full(app.string(), lock, e));

#if defined(_WIN32)
  const std::string host_target = "windows-x64";
  const std::string host_binary_rel = "sidecars/echo/echo-sidecar.exe";
#elif defined(__APPLE__)
  const std::string host_target = "macos-arm64";
  const std::string host_binary_rel = "sidecars/echo/echo-sidecar";
#else
  const std::string host_target = "linux-x64";
  const std::string host_binary_rel = "sidecars/echo/echo-sidecar";
#endif
  std::vector<PluginBuildInfo> infos;
  std::string registry;
  bool reg_ok = build_plugin_registry(app.string(), *m, host_target, "", infos, registry, e);
  if (!reg_ok) std::fprintf(stderr, "build_plugin_registry failed: %s: %s\n", e.code.c_str(), e.message.c_str());
  CHECK(reg_ok);
  CHECK(infos.size() == 1 && infos[0].binary_rel == host_binary_rel);
  auto reg = json::parse(registry);
  CHECK(reg.ok() && reg.value.get("plugins") && reg.value.get("plugins")->items().size() == 1);
  if (reg.ok() && reg.value.get("plugins") && !reg.value.get("plugins")->items().empty()) {
    const auto &p = reg.value.get("plugins")->items()[0];
    CHECK(p.get("binary") && p.get("binary")->text() == host_binary_rel);
    CHECK(p.get("blake3") && p.get("blake3")->text() == store::blake3_hex(bin_data));
    CHECK(p.get("ops") && p.get("ops")->is_object());
  }
  // Unsupported target.
  CHECK(!build_plugin_registry(app.string(), *m, "linux-arm64", "", infos, registry, e));
  CHECK_EQ(e.code, std::string("E_UNSUPPORTED"));

  fs::path stage = td.path / "stage";
  fs::create_directories(stage);
  CHECK(stage_plugin_binaries(infos, stage.string(), "app", e));
  fs::path staged = stage / "app" / host_binary_rel;
  // The sign hook contract covers the main executable and every staged sidecar.
  auto sign_targets = build_sign_targets(stage.string(), "app/app", "app", infos);
  CHECK(sign_targets.size() == 2);
  if (sign_targets.size() == 2) {
    CHECK_EQ(fs::u8path(sign_targets[0].first).generic_string(), (stage / "app" / "app").generic_string());
    CHECK(sign_targets[0].second.empty());
    CHECK_EQ(fs::u8path(sign_targets[1].first).generic_string(), staged.generic_string());
    CHECK_EQ(sign_targets[1].second, std::string("echo"));
  }
  CHECK(fs::is_regular_file(staged));
  CHECK(read_all(staged.string()) == bin_data);
#ifndef _WIN32
  struct stat st {};
  CHECK(::stat(staged.c_str(), &st) == 0 && (st.st_mode & 0111) != 0);
#endif
  // Refuses an existing destination and verifies hashes on staging.
  CHECK(!stage_plugin_binaries(infos, stage.string(), "app", e));
  if (infos.size() == 1) {
    infos[0].blake3 = std::string(64, '0');
    fs::remove_all(stage / "app");
    fs::create_directories(stage / "app");
    CHECK(!stage_plugin_binaries(infos, stage.string(), "app", e));
    CHECK_EQ(e.code, std::string("E_LOCK_MISMATCH"));
  }
  // Tampered package binary fails registry generation against tureen.lock.
  std::string host_source = host_target == "windows-x64" ? "prebuilt/windows-x64/echo-sidecar.exe"
                           : host_target == "macos-arm64" ? "prebuilt/macos-arm64/echo-sidecar"
                                                           : "prebuilt/linux-x64/echo-sidecar";
  write_all((pkg / host_source).string(), bin_data + "x");
  CHECK(!build_plugin_registry(app.string(), *m, host_target, "", infos, registry, e));
  CHECK_EQ(e.code, std::string("E_LOCK_MISMATCH"));
}

TEST_MAIN
