// Plugin package model, sidecar protocol, runtime dispatch, streams, events,
// cancellation, crash/backoff/quarantine and user-grant policy tests.
#include <blake3.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#if defined(_WIN32)
#include <process.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "check.h"
#include "fake_pal.h"
#include "manifest.h"
#include "plugin_model.h"
#include "runtime.h"
#include "sidecar_protocol.h"
#include "sidecar_supervisor.h"

using namespace tureen;

namespace {

std::string read_text(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string file_hash(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  blake3_hasher h;
  blake3_hasher_init(&h);
  char buf[65536];
  while (f) {
    f.read(buf, sizeof buf);
    std::streamsize n = f.gcount();
    if (n > 0) blake3_hasher_update(&h, buf, static_cast<size_t>(n));
  }
  unsigned char out[BLAKE3_OUT_LEN];
  blake3_hasher_finalize(&h, out, sizeof out);
  static const char *hex = "0123456789abcdef";
  std::string s;
  for (unsigned char c : out) {
    s.push_back(hex[c >> 4]);
    s.push_back(hex[c & 15]);
  }
  return s;
}

uint64_t file_size(const std::string &path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  return static_cast<uint64_t>(f.tellg());
}

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

std::string call_url(const std::string &env) {
  static const char *hex = "0123456789ABCDEF";
  std::string q;
  for (unsigned char c : env) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
        c == '.' || c == '~') {
      q.push_back(static_cast<char>(c));
    } else {
      q.push_back('%');
      q.push_back(hex[c >> 4]);
      q.push_back(hex[c & 15]);
    }
  }
  return "tureen://app/__tureen/call?env=" + q;
}

std::string stream_url(uint64_t sid, uint64_t seq, uint64_t ack) {
  return "tureen://app/__tureen/stream/" + std::to_string(sid) + "/" + std::to_string(seq) +
         "?ack=" + std::to_string(ack);
}

std::string slash_path(std::string p) {
  for (char &c : p)
    if (c == '\\') c = '/';
  return p;
}

const std::string &test_data_root() {
  static const std::string root = [] {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    std::string r = ec ? std::string("/tmp") : slash_path(base.u8string());
    while (!r.empty() && r.back() == '/') r.pop_back();
    r += "/tureen-plugin-test-data";
    std::filesystem::create_directories(r, ec);
    auto canonical = std::filesystem::weakly_canonical(r, ec);
    return ec ? r : slash_path(canonical.u8string());
  }();
  return root;
}

std::string test_path(const char *rel) { return test_data_root() + "/" + rel; }

struct TempDir {
  std::string path;
  TempDir() {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    if (ec) base = std::filesystem::path(".");
    std::random_device rd;
    for (int attempt = 0; attempt < 100; attempt++) {
      std::string candidate = slash_path(base.u8string()) + "/tureen-plugin-test-" + std::to_string(rd()) + "-" +
                              std::to_string(attempt);
      if (std::filesystem::create_directory(candidate, ec)) {
        auto canonical = std::filesystem::weakly_canonical(candidate, ec);
        path = ec ? candidate : slash_path(canonical.u8string());
        break;
      }
    }
  }
  ~TempDir() {
    std::error_code ec;
    if (!path.empty()) std::filesystem::remove_all(path, ec);
  }
};

std::string make_binary_variant(const TempDir &dir, const std::string &suffix) {
  std::string src = TUREEN_TEST_SIDECAR;
  size_t slash = src.find_last_of("/\\");
  std::string name = slash == std::string::npos ? src : src.substr(slash + 1);
  std::filesystem::path p(name);
  std::string stem = p.stem().string();
  std::string ext = p.extension().string();
  std::string dst = dir.path + "/" + stem + "-" + suffix + ext;
  std::error_code ec;
  std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
  CHECK(!ec);
#if !defined(_WIN32)
  ::chmod(dst.c_str(), 0755);
#endif
  return dst;
}

struct FixtureOptions {
  bool grants = false;
  bool plugin_deny = false;
  Limits limits{};
  std::string binary;
  bool manifest_window = false;
  bool configure_grants = false;
  std::string app_data = test_data_root();
  bool wrong_hash = false;
  std::string capability_id = "all";
};

struct Fixture {
  std::unique_ptr<Runtime> rt;
  tureen_window *w = nullptr;
  uint64_t wid = 0;
  std::vector<std::string> logs;
  std::string binary;
  std::string base;
  std::string app_data;
  bool use_grants = false;

  explicit Fixture(const FixtureOptions &o = FixtureOptions{}) : app_data(o.app_data), use_grants(o.grants) {
    fake::reset();
    binary = o.binary.empty() ? std::string(TUREEN_TEST_SIDECAR) : o.binary;
    size_t slash = binary.find_last_of("/\\");
    base = slash == std::string::npos ? "." : binary.substr(0, slash);
    std::string name = slash == std::string::npos ? binary : binary.substr(slash + 1);
    std::string ops_text = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/ops/echo.json");

    json::Value root = json::Value::object();
    json::Value arr = json::Value::array();
    json::Value pv = json::Value::object();
    pv.set("name", json::Value::string("echo"));
    pv.set("version", json::Value::string("1.0.0"));
    pv.set("minRuntime", json::Value::string("0.6.0"));
    pv.set("abi", json::Value::number(1));
    pv.set("binary", json::Value::string(name));
    pv.set("size", json::Value::number(static_cast<int64_t>(file_size(binary))));
    pv.set("blake3", json::Value::string(o.wrong_hash ? std::string(64, '0') : file_hash(binary)));
    pv.set("start", json::Value::string("lazy"));
    json::Value perms = json::Value::array();
    perms.push(json::Value::string("echo:call"));
    perms.push(json::Value::string("echo:stream"));
    pv.set("permissions", std::move(perms));
    auto opj = json::parse(ops_text);
    CHECK(opj.ok());
    pv.set("ops", opj.value);
    arr.push(std::move(pv));
    root.set("plugins", std::move(arr));

    rt = std::make_unique<Runtime>(o.limits);
    policy::Policy p;
#if defined(_WIN32) || defined(__APPLE__)
    p.case_insensitive_paths = true;
#endif
    policy::Capability cap;
    cap.id = o.capability_id;
    cap.windows = {"*"};
    cap.permissions = {"echo:call", "echo:stream"};
    if (o.grants) {
      cap.permissions.push_back("fs:read");
      cap.scopes["fs"].deny.push_back(test_path("secret/**"));
    }
    if (o.plugin_deny) cap.scopes["echo"].deny.push_back(test_path("secret/**"));
    p.capabilities.push_back(std::move(cap));
    rt->set_policy(std::move(p));
    if (o.configure_grants) rt->configure_grant_store(app_data, "com.example.test");
    rt->set_app_info("com.example.test", "1.0.0", app_data, base);
    rt->set_plugin_logger([this](const std::string &level, const std::string &msg) { logs.push_back(level + ":" + msg); });
    std::string perr = rt->configure_plugins(json::write(root), base);
    if (!perr.empty()) std::fprintf(stderr, "configure_plugins: %s\n", perr.c_str());
    CHECK(perr.empty());
    CHECK(rt->init() == TUREEN_OK);
    WindowOptions wo;
    wo.label = "main";
    wo.from_manifest = o.manifest_window;
    auto id = rt->open_window(wo);
    CHECK(id.has_value());
    wid = id.value_or(0);
    w = fake::window(0);
  }
  Fixture(bool grants, Limits limits = {}) : Fixture([&] {
            FixtureOptions o;
            o.grants = grants;
            o.limits = limits;
            return o;
          }()) {}
  ~Fixture() {
    rt->shutdown_plugins();
    // Deliver or discard main-thread posts while the runtime is alive so the
    // fake PAL queue does not retain callbacks across tests.
    for (int i = 0; i < 8; i++) fake::drain_once(0);
    rt.reset();
    fake::reset();
  }
  std::string call(const std::string &msg) {
    int t = fake::send(w, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    return fake::reply(t).value_or("<none>");
  }
  std::string call_op(const std::string &op, const std::string &args = "{}", int timeout_ms = 0, int id = 1) {
    std::string msg = "{\"k\":\"call\",\"id\":" + std::to_string(id) + ",\"op\":\"" + op + "\",\"args\":" + args;
    if (timeout_ms) msg += ",\"timeoutMs\":" + std::to_string(timeout_ms);
    msg += "}";
    return call(msg);
  }
  std::string call_on(tureen_window *win, const std::string &op, const std::string &args, int id) {
    std::string msg = "{\"k\":\"call\",\"id\":" + std::to_string(id) + ",\"op\":\"" + op + "\",\"args\":" + args + "}";
    int t = fake::send(win, msg);
    fake::settle([&] { return fake::reply(t).has_value(); }, 5000);
    return fake::reply(t).value_or("<none>");
  }
};
std::string runtime_target_name() {
#if defined(_WIN32)
  return "windows-x64";
#elif defined(__APPLE__)
  return "macos-arm64";
#else
  return "linux-x64";
#endif
}

struct DirectSupervisor {
  plugin::CompiledOps compiled;
  std::unique_ptr<sidecar::Supervisor> sup;
  std::mutex mu;
  std::condition_variable cv;
  struct Res {
    uint64_t id = 0;
    bool ok = false;
    std::string code;
  };
  std::vector<Res> results;
  std::vector<std::string> logs;

  DirectSupervisor(const std::string &ops_text, const std::string &plugin_name, const std::string &binary,
                   const std::function<void(sidecar::SupervisorConfig &)> &tweak = {}) {
    std::string err;
    auto file = plugin::parse_ops(ops_text, plugin_name, err);
    CHECK(file.has_value());
    if (file) CHECK(compiled.build(plugin_name, *file, err));
    sidecar::SupervisorConfig cfg;
    cfg.plugin = plugin_name;
    cfg.version = "1.0.0";
    cfg.abi = 1;
    cfg.binary_path = binary;
    cfg.binary_size = file_size(binary);
    cfg.binary_blake3 = file_hash(binary);
    cfg.runtime_version = runtime_version();
    cfg.target = runtime_target_name();
    cfg.app_id = "com.example.test";
    cfg.app_version = "1.0.0";
    cfg.app_data = test_data_root();
    cfg.resources = test_data_root();
    cfg.compiled = &compiled;
    cfg.log = [this](const std::string &level, const std::string &message) {
      std::lock_guard<std::mutex> lk(mu);
      logs.push_back(level + ":" + message);
    };
    cfg.post_main = [](std::function<void()> fn) {
      fn();
      return true;
    };
    if (tweak) tweak(cfg);
    sidecar::Callbacks cb;
    cb.on_result = [this](uint64_t id, const sidecar::CallResult &r) {
      std::lock_guard<std::mutex> lk(mu);
      results.push_back({id, r.ok, r.code});
      cv.notify_all();
    };
    cb.on_event = [](uint64_t, const std::string &, const json::Value &) {};
    cb.on_chunk = [](uint64_t, uint32_t, std::string, bool) {};
    cb.on_stream_error = [](uint64_t, uint32_t, const std::string &) {};
    sup = std::make_unique<sidecar::Supervisor>(std::move(cfg), std::move(cb));
  }
  bool wait_results(size_t n, int ms = 30000) {
    std::unique_lock<std::mutex> lk(mu);
    return cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return results.size() >= n; });
  }
  std::vector<Res> snapshot() {
    std::lock_guard<std::mutex> lk(mu);
    return results;
  }
};

const char *kHelperOps =
    R"({"module":"helper","summary":"x","tier":"plugin","permissions":{"helper:call":"x"},"ops":[{"op":"helper.deferFail","summary":"x","params":{"type":"object","properties":{}},"result":{"type":"null"},"permission":"helper:call","platforms":["linux","macos","windows"],"since":"0.6.0","stability":"experimental"},{"op":"helper.deferOk","summary":"x","params":{"type":"object","properties":{}},"result":{"type":"object","properties":{"text":{"type":"string"}},"required":["text"]},"permission":"helper:call","platforms":["linux","macos","windows"],"since":"0.6.0","stability":"experimental"},{"op":"helper.ping","summary":"x","params":{"type":"object","properties":{"text":{"type":"string"}}},"result":{"type":"object","properties":{"text":{"type":"string"}},"required":["text"]},"permission":"helper:call","platforms":["linux","macos","windows"],"since":"0.6.0","stability":"experimental"},{"op":"helper.body","summary":"x","params":{"type":"object","properties":{}},"result":{"type":"object","properties":{"len":{"type":"integer"}},"required":["len"]},"permission":"helper:call","platforms":["linux","macos","windows"],"body":true,"since":"0.6.0","stability":"experimental"}]})";


struct UploadPump {
  Fixture &f;
  int64_t call_id = 0;
  std::string port = "data";
  std::vector<std::string> chunks;
  size_t next_chunk = 0;
  uint64_t seq = 0;
  size_t cursor = 0;
  size_t pulls = 0;
  size_t posts = 0;
  bool eof_sent = false;
  std::vector<std::string> aborts;
  std::vector<int> statuses;
  bool auto_drive = true;

  UploadPump(Fixture &f_, int64_t call, std::vector<std::string> data)
      : f(f_), call_id(call), chunks(std::move(data)) {}

  void post_piece(bool force_eof = false) {
    std::string body;
    bool last = false;
    if (!force_eof && next_chunk < chunks.size()) {
      body = chunks[next_chunk++];
    } else {
      last = true;
      eof_sent = true;
    }
    std::string url = "tureen://app/__tureen/upload?call=" + std::to_string(call_id) + "&port=" + port +
                      "&seq=" + std::to_string(seq) + "&last=" + (last ? "1" : "0");
    int t = fake::request(f.w, "POST", url, body);
    auto r = fake::response(t);
    int status = r ? r->status : 0;
    statuses.push_back(status);
    posts++;
    if (status == 204) seq++;
  }

  void step() {
    fake::settle([] { return false; }, 5);
    auto ev = fake::evaluated(f.w);
    for (; cursor < ev.size(); cursor++) {
      auto doc = json::parse(ev[cursor]);
      if (!doc.ok() || !doc.value.is_object()) continue;
      const auto *k = doc.value.get("k");
      if (!k || !k->is_string()) continue;
      if (k->text() == "upload-pull") {
        const auto *c = doc.value.get("call");
        const auto *p = doc.value.get("port");
        if (!c || !p || c->as_int().value_or(-1) != call_id || p->text() != port) continue;
        pulls++;
        if (auto_drive) post_piece(false);
      } else if (k->text() == "upload-abort") {
        const auto *c = doc.value.get("call");
        if (!c || c->as_int().value_or(-1) != call_id) continue;
        const auto *code = doc.value.get("code");
        aborts.push_back(code && code->is_string() ? code->text() : "");
      }
    }
  }

  bool wait_reply(int ticket, int ms = 5000) {
    for (int i = 0; i < ms / 5; i++) {
      step();
      if (fake::reply(ticket).has_value()) return true;
    }
    return fake::reply(ticket).has_value();
  }

  bool wait_for(const std::function<bool()> &pred, int ms = 3000) {
    for (int i = 0; i < ms / 5; i++) {
      step();
      if (pred()) return true;
    }
    return pred();
  }
};

std::string upload_call_msg(int64_t id, const std::string &args, const std::string &ports = R"(["data"])") {
  return "{\"k\":\"call\",\"id\":" + std::to_string(id) + ",\"op\":\"echo.upload\",\"args\":" + args +
         ",\"streams\":" + ports + "}";
}

uint32_t upload_checksum(const std::string &data) {
  uint32_t c = 0;
  for (unsigned char b : data) c = c * 31u + b;
  return c;
}

}  // namespace

TEST(model_validation) {
  std::string ops_text = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/ops/echo.json");
  std::string man_text = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/tureen-plugin.json");
  std::string err;
  auto ops = plugin::parse_ops(ops_text, "echo", err);
  if (!ops) std::fprintf(stderr, "ops: %s\n", err.c_str());
  CHECK(ops.has_value());
  auto man = plugin::parse_manifest(man_text, err);
  if (!man) std::fprintf(stderr, "manifest: %s\n", err.c_str());
  CHECK(man.has_value());
  if (ops && man) {
    CHECK(plugin::validate_package(*man, *ops, err));
    plugin::CompiledOps compiled;
    CHECK(compiled.build("echo", *ops, err));
    const auto *call = compiled.find("echo.call");
    const auto *stream = compiled.find("echo.stream");
    CHECK(call && stream);
    if (call) {
      json::Value a = json::parse(R"({"text":"hi"})").value;
      std::string why;
      CHECK(call->validate_params(a, why));
      CHECK(call->validate_result_json(json::parse(R"({"text":"hi"})").value, why));
      CHECK(!call->validate_result_json(json::parse(R"({"text":5})").value, why));
    }
    if (stream) {
      std::string why;
      CHECK(stream->validate_result_json(json::parse(R"({"count":2})").value, why));
      CHECK(!stream->validate_result_json(json::parse(R"({"count":2,"data":1})").value, why));
      CHECK(compiled.has_event("echo.progress"));
      CHECK(compiled.validate_event("echo.progress", json::parse(R"({"n":1})").value, why));
      CHECK(!compiled.validate_event("echo.progress", json::parse(R"({"n":"x"})").value, why));
      CHECK(!compiled.has_event("echo.unknown"));
    }
  }
  // Bad definitions: optional stream, body + input stream, unknown key, bad grant opt-in.
  auto bad_ops = [&](const std::string &json) {
    std::string e;
    return !plugin::parse_ops(json, "t", e).has_value();
  };
  CHECK(bad_ops(R"({"module":"t","summary":"x","tier":"plugin","permissions":{"t:p":"x"},"ops":[{"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream"}}},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  {
    std::string e;
    auto input_ops = plugin::parse_ops(
        R"({"module":"t","summary":"x","tier":"plugin","permissions":{"t:p":"x"},"ops":[{"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream"}},"required":["s"]},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})",
        "t", e);
    CHECK(input_ops.has_value());
  }
  CHECK(bad_ops(R"({"module":"t","summary":"x","tier":"plugin","permissions":{"t:p":"x"},"ops":[{"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream"},"x":{"type":"string"}},"required":["s","x"]},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"body":true,"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(R"({"module":"t","summary":"x","tier":"plugin","permissions":{"t:p":"x"},"ops":[{"op":"t.a","summary":"x","params":{"type":"object","properties":{"p":{"type":"string"}},"required":["p"]},"result":{"type":"null"},"permission":"t:p","scope":{"name":"t","kind":"path","param":"p","acceptsUserGrants":["fs:execute"]},"platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  // Strict tureen.json plugins shape.
  Manifest m;
  auto pm = parse_manifest(R"({"plugins":{"echo":{"path":"plugins/echo","start":"lazy"}}})", err);
  CHECK(pm.has_value());
  if (pm) CHECK_EQ(pm->plugins.size(), size_t(1));
  CHECK(!parse_manifest(R"({"plugins":{"echo":{"path":"../x"}}})", err));
  CHECK(!parse_manifest(R"({"plugins":{"echo":{"path":"plugins/echo","extra":1}}})", err));
  CHECK(!parse_manifest(R"({"plugins":{"fs":{"path":"plugins/fs"}}})", err));
  CHECK(!parse_manifest(R"({"plugins":{"echo":{"path":"plugins/echo","start":"fast"}}})", err));
}

TEST(json_call_and_events) {
  Fixture f;
  CHECK(contains(f.call_op("echo.call", R"({"text":"hello"})"), R"("value":{"text":"hello"})"));
  CHECK(contains(f.call_op("echo.call", R"({"action":"runtime"})", 0, 9),
                 std::string(R"("value":{"text":")") + runtime_version() + R"("})"));
  auto r = f.call_op("echo.call", R"({"text":"e","action":"event"})", 0, 2);
  CHECK(contains(r, R"("value":{"text":"e"})"));
  bool seen = false;
  for (const auto &line : fake::evaluated(f.w))
    if (contains(line, R"("name":"echo.progress")") && contains(line, R"("n":1)")) seen = true;
  CHECK(seen);
  auto before = fake::evaluated(f.w).size();
  CHECK(contains(f.call_op("echo.call", R"({"text":"late","action":"eventAfter"})", 0, 3), R"("ok":true)"));
  fake::settle([] { return false; }, 40);
  bool late_seen = false;
  for (size_t i = before; i < fake::evaluated(f.w).size(); i++)
    if (contains(fake::evaluated(f.w)[i], "echo.progress")) late_seen = true;
  CHECK(!late_seen);
  CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
}

TEST(output_stream_and_backpressure) {
  Fixture f;
  std::string reply = f.call_op("echo.stream", R"({"chunks":5,"size":100})");
  CHECK(contains(reply, R"("ok":true)"));
  auto line = reply.substr(reply.find('{'));
  auto pr = json::parse(line);
  CHECK(pr.ok());
  const json::Value *val = pr.ok() ? pr.value.get("value") : nullptr;
  CHECK(val && val->is_object());
  if (!val || !val->is_object()) return;
  CHECK_EQ(val->get("count")->as_int().value_or(0), 5);
  uint64_t sid = static_cast<uint64_t>(val->get("data")->as_int().value_or(0));
  CHECK(sid > 0);
  for (uint64_t seq = 0; seq < 5; seq++) {
    int t = fake::request(f.w, "GET", stream_url(sid, seq, seq));
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 3000));
    auto r = fake::response(t);
    CHECK(r && r->status == 200);
    if (r) {
      CHECK_EQ(r->body.size(), size_t(100));
      if (!r->body.empty()) CHECK_EQ(r->body[0], static_cast<char>('a' + seq));
      CHECK(contains(r->headers, seq == 4 ? "x-tureen-last: 1" : "x-tureen-last: 0"));
    }
  }
  fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000);
  CHECK_EQ(f.rt->stats().streams_alive, 0u);
  CHECK_EQ(fake::timers_pending(), 0u);
  // Page-side stream cancel sends stream-close to the sidecar and frees state.
  std::string reply2 = f.call_op("echo.stream", R"({"chunks":100,"size":32})", 0, 2);
  auto pr2 = json::parse(reply2.substr(reply2.find('{')));
  uint64_t sid2 = static_cast<uint64_t>(pr2.value.get("value")->get("data")->as_int().value_or(0));
  CHECK(sid2 > 0);
  int t = fake::request(f.w, "GET", "tureen://app/__tureen/stream/" + std::to_string(sid2) + "/close");
  CHECK(fake::response(t) && fake::response(t)->status == 204);
  CHECK(fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000));
  CHECK(contains(f.call_op("echo.call", R"({"text":"after"})", 0, 3), R"("value":{"text":"after"})"));
}

TEST(body_and_whole_bytes_ordering) {
  Fixture f;
  std::string body(9000, 'x');
  for (size_t i = 0; i < body.size(); i++) body[i] = static_cast<char>('a' + (i % 26));
  int t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":1,"op":"echo.bodylen","args":{"tag":"t"}})"), body);
  CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
  auto r = fake::response(t);
  CHECK(r && r->status == 200 && contains(r->body, R"("len":9000)"));
  // A body larger than the stream window exercises repeated input credits.
  std::string big(200000, 'b');
  t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":9,"op":"echo.bodylen","args":{}})"), big);
  CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
  auto bigr = fake::response(t);
  CHECK(bigr && bigr->status == 200 && contains(bigr->body, R"("len":200000)"));
  std::string rev(body.rbegin(), body.rend());
  t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":2,"op":"echo.reverse"})"), body);
  CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
  auto rb = fake::response(t);
  CHECK(rb && rb->status == 200);
  if (rb) {
    CHECK(contains(rb->headers, "x-tureen-ok: 1"));
    CHECK(rb->body == rev);
    if (rb->body != rev) std::fprintf(stderr, "reverse len %zu vs %zu\n", rb->body.size(), rev.size());
  }
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
  CHECK_EQ(f.rt->stats().streams_alive, 0u);
}

TEST(timeout_cancel_and_crash_recovery) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"echo.call","args":{"action":"hang"},"timeoutMs":60})");
  CHECK(!fake::reply(t));
  fake::advance(60);
  CHECK(contains(fake::reply(t).value_or(""), "E_TIMEOUT"));
  CHECK(contains(f.call_op("echo.call", R"({"text":"still"})", 0, 2), R"("value":{"text":"still"})"));
  // Crash -> E_PLUGIN_CRASHED, backoff -> E_BUSY, restart after backoff.
  auto crash = f.call_op("echo.call", R"({"action":"crash"})", 0, 3);
  CHECK(contains(crash, "E_PLUGIN_CRASHED"));
  CHECK_EQ(f.rt->plugin_state("echo"), std::string("backoff"));
  auto busy = f.call_op("echo.call", R"({"text":"no"})", 0, 4);
  CHECK(contains(busy, "E_BUSY"));
  std::this_thread::sleep_for(std::chrono::milliseconds(320));
  CHECK(contains(f.call_op("echo.call", R"({"text":"back"})", 0, 5), R"("value":{"text":"back"})"));
  CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
}

TEST(protocol_violations_quarantine) {
  {
    Fixture f;
    auto r = f.call_op("echo.call", R"({"action":"badresult"})");
    CHECK(contains(r, "E_PROTOCOL"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
    CHECK(contains(f.call_op("echo.call", R"({"text":"x"})", 0, 2), "E_BUSY"));
  }
  {
    Fixture f;
    auto r = f.call_op("echo.call", R"({"action":"protocol"})");
    CHECK(contains(r, "E_PROTOCOL"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
  }
}

TEST(window_needs_plugin_cancel_and_platform_ops) {
  Fixture f;
  auto r = f.call_op("echo.macOnly");
  CHECK(contains(r, "E_UNSUPPORTED"));
  // Hang a call, then navigate: the page call is cancelled and the sidecar
  // receives cancel without leaking timers.
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"echo.call","args":{"action":"hang"}})");
  fake::new_document(f.w);
  CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
  fake::settle([] { return false; }, 40);
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
  CHECK_EQ(fake::timers_pending(), 0u);
  CHECK(contains(f.call_op("echo.call", R"({"text":"after"})", 0, 2), R"("value":{"text":"after"})"));
}

TEST(user_grants_opt_in_and_deny) {
  Fixture f(true);
  std::string clip = test_path("media/clip.mp4");
  std::string secret = test_path("secret/a.mp4");
  auto call_path = [&](const std::string &p, int id) {
    return f.call_op("echo.path", "{\"path\":\"" + p + "\"}", 0, id);
  };
  CHECK(contains(call_path(clip, 1), "E_PERMISSION_DENIED"));
  uint64_t grant = f.rt->add_session_grant(f.wid, "fs:read", "fs", clip, false);
  CHECK(grant != 0);
  CHECK(contains(call_path(clip, 2), R"("ok":true)"));
  // Deny rule in the fs scope still wins over an accepted user grant.
  f.rt->add_session_grant(f.wid, "fs:read", "fs", secret, false);
  CHECK(contains(call_path(secret, 3), "E_PERMISSION_DENIED"));
  // Revoking the grant removes plugin access.
  CHECK(f.rt->revoke_session_grant(f.wid, grant));
  CHECK(contains(call_path(clip, 4), "E_PERMISSION_DENIED"));
}


TEST(protocol_codec_and_model_rejections) {
  using namespace sidecar;
  std::string err;
  Header h;
  std::string ctl = encode_frame(kKindControl, 0, 0, 0, "{\"k\":\"welcome\"}");
  CHECK(decode_header(std::string_view(ctl).substr(0, kHeaderSize), h, err));
  CHECK(h.kind == kKindControl && h.length == 15 && h.flags == 0 && h.stream == 0 && h.seq == 0);
  CHECK_EQ(ctl.size(), kHeaderSize + 15);
  std::string bin = encode_frame(kKindBinary, kFlagLast, 9, 3, "abc");
  CHECK(decode_header(std::string_view(bin).substr(0, kHeaderSize), h, err));
  CHECK(h.kind == kKindBinary && h.flags == kFlagLast && h.stream == 9 && h.seq == 3 && h.length == 3);
  CHECK(!decode_header("short", h, err));
  // Reserved header bits, unknown kinds, invalid flags and oversize/zero lengths.
  auto mutate = [](std::string f, size_t at, unsigned char v) {
    f[at] = static_cast<char>(v);
    return f;
  };
  CHECK(!decode_header(std::string_view(mutate(ctl, 6, 1)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(ctl, 4, 3)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(ctl, 5, 1)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(ctl, 8, 1)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(ctl, 12, 1)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(ctl, 0, 0)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(bin, 5, 2)).substr(0, kHeaderSize), h, err));
  CHECK(!decode_header(std::string_view(mutate(bin, 8, 0)).substr(0, kHeaderSize), h, err));
  std::string big = bin;
  big[0] = static_cast<char>((kMaxBinaryBytes + 1) & 0xff);
  big[1] = static_cast<char>(((kMaxBinaryBytes + 1) >> 8) & 0xff);
  big[2] = static_cast<char>(((kMaxBinaryBytes + 1) >> 16) & 0xff);
  big[3] = static_cast<char>(((kMaxBinaryBytes + 1) >> 24) & 0xff);
  CHECK(!decode_header(std::string_view(big).substr(0, kHeaderSize), h, err));
  std::string bigctl = ctl;
  uint32_t over = kMaxControlBytes + 1;
  for (int i = 0; i < 4; i++) bigctl[i] = static_cast<char>((over >> (8 * i)) & 0xff);
  CHECK(!decode_header(std::string_view(bigctl).substr(0, kHeaderSize), h, err));
  // Strict control JSON: object only, no duplicates, valid UTF-8, bounded depth.
  json::Value v;
  CHECK(parse_control("{\"k\":\"welcome\",\"n\":1}", v, err));
  CHECK(!parse_control("[]", v, err));
  CHECK(!parse_control("{\"a\":1,\"a\":2}", v, err));
  CHECK(!parse_control(std::string("{\"a\":\"\xff\"}"), v, err));
  CHECK(!parse_control("{", v, err));
  CHECK(!parse_control("{\"a\":1} trailing", v, err));
  std::string deep = "{\"a\":";
  for (int i = 0; i < 70; i++) deep += "[";
  deep += "1";
  for (int i = 0; i < 70; i++) deep += "]";
  deep += "}";
  CHECK(!parse_control(deep, v, err));

  // Plugin operation schema rejections.
  auto bad_ops = [&](const std::string &json) {
    std::string e;
    return !plugin::parse_ops(json, "t", e).has_value();
  };
  const std::string head = R"({"module":"t","summary":"x","tier":"plugin","permissions":{"t:p":"x"},"ops":[)";
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream","nullable":true}},"required":["s"]},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream"}},"required":["s"],"additionalProperties":{"type":"string"}},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream","enum":["x"]}},"required":["s"]},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"a":{"type":"array","items":{"type":"stream"}}}},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"s":{"type":"stream"},"x":{"type":"string"}},"required":["s","x"]},"result":{"type":"null"},"permission":"t:p","scope":{"name":"t","kind":"url","param":"x","acceptsUserGrants":["fs:read"]},"platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  CHECK(bad_ops(head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{"x":{"type":"string"}},"required":["x"]},"result":{"type":"null"},"permission":"t:p","scope":{"name":"t","kind":"path","param":"x","acceptsUserGrants":["fs:read","fs:read"]},"platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})"));
  // More than eight stream ports.
  {
    std::string ports = head + R"({"op":"t.a","summary":"x","params":{"type":"object","properties":{)";
    std::string req;
    for (int i = 0; i < 9; i++) {
      if (i) { ports += ","; req += ","; }
      ports += "\"s" + std::to_string(i) + "\":{\"type\":\"stream\"}";
      req += "\"s" + std::to_string(i) + "\"";
    }
    ports += "},\"required\":[" + req + "]}," + R"("result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})";
    CHECK(bad_ops(ports));
  }
  // More than 256 operations.
  {
    std::string many = head;
    for (int i = 0; i < 257; i++) {
      if (i) many += ",";
      many += R"({"op":"t.op)" + std::to_string(i) + R"(","summary":"x","params":{"type":"object","properties":{}},"result":{"type":"null"},"permission":"t:p","platforms":["linux"],"since":"0.6.0","stability":"experimental"})";
    }
    many += "]}";
    CHECK(bad_ops(many));
  }
  // Manifest target/package rules.
  auto bad_manifest = [](const std::string &json) {
    std::string e;
    return !plugin::parse_manifest(json, e).has_value();
  };
  CHECK(bad_manifest(R"({"name":"echo","version":"1.0.0","kind":"sidecar","abi":1,"minRuntime":"0.6.0","ops":"ops/echo.json","permissions":["echo:call"],"targets":{"linux-x64":"../sidecar"}})"));
  CHECK(bad_manifest(R"({"name":"echo","version":"1.0.0","kind":"sidecar","abi":1,"minRuntime":"0.6.0","ops":"ops/echo.json","permissions":["echo:call"],"targets":{"windows-x64":"prebuilt/echo-sidecar"}})"));
  CHECK(bad_manifest(R"({"name":"echo","version":"1.0.0","kind":"sidecar","abi":1,"minRuntime":"0.6.0","ops":"ops/echo.json","permissions":["echo:call"],"targets":{"linux-x64":"prebuilt/sidecar"},"extra":1})"));
  CHECK(bad_manifest(R"({"name":"app","version":"1.0.0","kind":"sidecar","abi":1,"minRuntime":"0.6.0","ops":"ops/app.json","permissions":["app:call"],"targets":{"linux-x64":"prebuilt/sidecar"}})"));
}

TEST(registry_load_rejections) {
  std::string binary = TUREEN_TEST_SIDECAR;
  size_t slash = binary.find_last_of("/\\");
  std::string base = slash == std::string::npos ? "." : binary.substr(0, slash);
  std::string name = slash == std::string::npos ? binary : binary.substr(slash + 1);
  std::string ops_text = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/ops/echo.json");
  auto registry = [&](const std::string &plugin_name, const std::string &ops, const std::string &binary_rel = "",
                      const std::string &extra_cap_perm = "") {
    json::Value pv = json::Value::object();
    pv.set("name", json::Value::string(plugin_name));
    pv.set("version", json::Value::string("1.0.0"));
    pv.set("minRuntime", json::Value::string("0.6.0"));
    pv.set("abi", json::Value::number(1));
    pv.set("binary", json::Value::string(binary_rel.empty() ? name : binary_rel));
    pv.set("size", json::Value::number(static_cast<int64_t>(file_size(binary))));
    pv.set("blake3", json::Value::string(file_hash(binary)));
    pv.set("start", json::Value::string("lazy"));
    auto opj = json::parse(ops);
    json::Value opsv = opj.ok() ? opj.value : json::Value::object();
    if (!opsv.get("module")) opsv.set("module", json::Value::string(plugin_name));
    if (!opsv.get("permissions")) {
      json::Value p = json::Value::object();
      p.set(plugin_name + ":call", json::Value::string("x"));
      opsv.set("permissions", std::move(p));
    }
    json::Value perms = json::Value::array();
    if (const json::Value *ps = opsv.get("permissions"))
      for (const auto &kv : ps->fields()) perms.push(json::Value::string(kv.first));
    pv.set("permissions", std::move(perms));
    if (!opsv.get("ops")) {
      json::Value arr = json::Value::array();
      json::Value o = json::Value::object();
      o.set("op", json::Value::string(plugin_name + ".ping"));
      o.set("summary", json::Value::string("x"));
      json::Value params = json::Value::object();
      params.set("type", json::Value::string("object"));
      params.set("properties", json::Value::object());
      o.set("params", std::move(params));
      json::Value result = json::Value::object();
      result.set("type", json::Value::string("null"));
      o.set("result", std::move(result));
      o.set("permission", json::Value::string(plugin_name + ":call"));
      json::Value pl = json::Value::array();
      pl.push(json::Value::string("linux"));
      o.set("platforms", std::move(pl));
      o.set("since", json::Value::string("0.6.0"));
      o.set("stability", json::Value::string("experimental"));
      arr.push(std::move(o));
      opsv.set("ops", std::move(arr));
    }
    pv.set("ops", std::move(opsv));
    json::Value arr = json::Value::array();
    arr.push(std::move(pv));
    json::Value root = json::Value::object();
    root.set("plugins", std::move(arr));
    (void)extra_cap_perm;
    return json::write(root);
  };
  auto try_configure = [&](const std::string &reg, const std::string &cap_perm = "echo:call") {
    Runtime rt;
    policy::Policy p;
    policy::Capability cap;
    cap.id = "all";
    cap.windows = {"*"};
    cap.permissions = {cap_perm};
    p.capabilities.push_back(std::move(cap));
    rt.set_policy(std::move(p));
    rt.set_app_info("com.example.test", "1.0.0", test_data_root(), base);
    return rt.configure_plugins(reg, base);
  };
  CHECK(contains(try_configure("not json"), "not valid JSON"));
  CHECK(contains(try_configure("{}"), "no plugins array"));
  CHECK(contains(try_configure(std::string((4u << 20) + 1, ' ')), "larger than 4 MiB"));
  CHECK(contains(try_configure(registry("echo", ops_text, "/abs/sidecar")), "package-relative"));
  CHECK(contains(try_configure(registry("echo", ops_text, "sidecar"), "echo:missing"), "not declared by any plugin"));
  {
    std::string future = registry("echo", ops_text);
    size_t at = future.find(R"("minRuntime":"0.6.0")");
    CHECK(at != std::string::npos);
    if (at != std::string::npos)
      future.replace(at, strlen(R"("minRuntime":"0.6.0")"), R"("minRuntime":"99.0.0")");
    CHECK(contains(try_configure(future), "requires runtime 99.0.0"));
  }
  // Input stream ports are accepted after M2.
  {
    std::string input_ops = R"({"module":"echo","summary":"x","tier":"plugin","permissions":{"echo:call":"x"},"ops":[{"op":"echo.echoIn","summary":"x","params":{"type":"object","properties":{"data":{"type":"stream"}},"required":["data"]},"result":{"type":"null"},"permission":"echo:call","platforms":["linux"],"since":"0.6.0","stability":"experimental"}]})";
    CHECK(try_configure(registry("echo", input_ops)).empty());
  }
  // Wrong hash is not detected by configure; it fails verification before spawn.
  {
    FixtureOptions o;
    o.wrong_hash = true;
    Fixture f(o);
    auto r = f.call_op("echo.call", R"({"text":"x"})");
    CHECK(contains(r, "E_SIGNATURE") || contains(r, "E_NOT_FOUND"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
  }
}

TEST(streams_lifecycle_and_errors) {
  {
    FixtureOptions o;
    o.limits.stream_idle_ms = 200;
    Fixture f(o);
    // Two streams on one result: completing one leaves the context and the
    // other stream alive; the idle timer then closes only the stalled stream.
    auto reply = f.call_op("echo.twoStreams", R"({"chunks":2})", 0, 1);
    CHECK(contains(reply, R"("ok":true)"));
    auto pr = json::parse(reply.substr(reply.find('{')));
    CHECK(pr.ok());
    const json::Value *val = pr.ok() ? pr.value.get("value") : nullptr;
    CHECK(val && val->is_object());
    if (!val || !val->is_object()) return;
    uint64_t a = static_cast<uint64_t>(val->get("a") ? val->get("a")->as_int().value_or(0) : 0);
    uint64_t b = static_cast<uint64_t>(val->get("b") ? val->get("b")->as_int().value_or(0) : 0);
    CHECK(a > 0 && b > 0 && a != b);
    for (uint64_t seq = 0; seq < 2; seq++) {
      int t = fake::request(f.w, "GET", stream_url(a, seq, seq));
      CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 3000));
      auto r = fake::response(t);
      CHECK(r && r->status == 200 && contains(r->headers, seq == 1 ? "x-tureen-last: 1" : "x-tureen-last: 0"));
    }
    fake::settle([&] { return f.rt->stats().streams_alive == 1; }, 2000);
    CHECK_EQ(f.rt->stats().streams_alive, 1u);
    fake::advance(200);
    fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000);
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
    CHECK_EQ(fake::timers_pending(), 0u);
    CHECK(contains(f.call_op("echo.call", R"({"text":"after"})", 0, 2), R"("value":{"text":"after"})"));

    // A stalled single stream times out without disturbing the call result.
    auto r2 = f.call_op("echo.stream", R"({"chunks":1,"stall":true})", 0, 3);
    CHECK(contains(r2, R"("ok":true)"));
    auto p2 = json::parse(r2.substr(r2.find('{')));
    uint64_t sid = 0;
    if (p2.ok() && p2.value.get("value") && p2.value.get("value")->get("data"))
      sid = static_cast<uint64_t>(p2.value.get("value")->get("data")->as_int().value_or(0));
    CHECK(sid > 0);
    fake::advance(200);
    fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000);
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
    CHECK_EQ(fake::timers_pending(), 0u);
    CHECK(contains(f.call_op("echo.call", R"({"text":"still"})", 0, 4), R"("value":{"text":"still"})"));

    // Events are delivered while an output stream keeps the context open;
    // an event after LAST is dropped without a protocol error.
    auto r3 = f.call_op("echo.stream", R"({"chunks":1,"events":true,"eventAfter":true})", 0, 5);
    CHECK(contains(r3, R"("ok":true)"));
    fake::settle([&] {
      for (const auto &line : fake::evaluated(f.w))
        if (contains(line, R"("name":"echo.progress")")) return true;
      return false;
    }, 2000);
    bool saw_event = false;
    for (const auto &line : fake::evaluated(f.w))
      if (contains(line, R"("name":"echo.progress")")) saw_event = true;
    CHECK(saw_event);
    auto p3 = json::parse(r3.substr(r3.find('{')));
    uint64_t sid3 = 0;
    if (p3.ok() && p3.value.get("value") && p3.value.get("value")->get("data"))
      sid3 = static_cast<uint64_t>(p3.value.get("value")->get("data")->as_int().value_or(0));
    int t3 = fake::request(f.w, "GET", stream_url(sid3, 0, 0));
    CHECK(fake::settle([&] { return fake::response(t3).has_value(); }, 3000));
    CHECK(fake::response(t3) && fake::response(t3)->status == 200);
    fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000);
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));

    // An error result closes the open output stream with the error's status.
    auto r4 = f.call_op("echo.stream", R"({"chunks":1,"fail":true})", 0, 6);
    CHECK(contains(r4, "E_IO"));
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
    CHECK(contains(f.call_op("echo.call", R"({"text":"recovered"})", 0, 7), R"("value":{"text":"recovered"})"));
  }
  // Crash after a successful result with an open stream: the result stays
  // resolved, the stream fails with 502 once, and the plugin restarts.
  {
    FixtureOptions o;
    o.limits.stream_idle_ms = 5000;
    Fixture f(o);
    auto reply = f.call_op("echo.stream", R"({"chunks":1,"crash":true})", 0, 1);
    CHECK(contains(reply, R"("ok":true)"));
    auto pr = json::parse(reply.substr(reply.find('{')));
    uint64_t sid = 0;
    if (pr.ok() && pr.value.get("value") && pr.value.get("value")->get("data"))
      sid = static_cast<uint64_t>(pr.value.get("value")->get("data")->as_int().value_or(0));
    CHECK(sid > 0);
    int t = fake::request(f.w, "GET", stream_url(sid, 0, 0));
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 3000));
    auto r = fake::response(t);
    CHECK(r && r->status == 502);
    fake::settle([&] { return f.rt->stats().streams_alive == 0; }, 2000);
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("backoff"));
    std::this_thread::sleep_for(std::chrono::milliseconds(320));
    CHECK(contains(f.call_op("echo.call", R"({"text":"back"})", 0, 2), R"("value":{"text":"back"})"));
  }
}

TEST(whole_bytes_error_and_ordering) {
  {
    Fixture f;
    std::string body = "hello bytes";
    int t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":1,"op":"echo.reverse","args":{"order":"error"}})"),
                          body);
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
    auto r = fake::response(t);
    CHECK(r && contains(r->body, "E_IO"));
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
  }
  {
    Fixture f;
    int t = fake::request(f.w,
                          "POST", call_url(R"({"k":"call","id":1,"op":"echo.reverse","args":{"order":"resultFirst"}})"),
                          "hello");
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
    auto r = fake::response(t);
    CHECK(r && contains(r->body, "E_PROTOCOL"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
    CHECK_EQ(f.rt->stats().streams_alive, 0u);
  }
}

TEST(sidecar_protocol_actions_quarantine) {
  for (const char *action : {"unknownEvent", "badEvent", "extraResult", "badJson", "badError"}) {
    Fixture f;
    std::string r = f.call_op("echo.call", std::string(R"({"text":"x","action":")") + action + "\"}");
    CHECK(contains(r, "E_PROTOCOL"));
    if (!contains(r, "E_PROTOCOL")) std::fprintf(stderr, "action %s: %s\n", action, r.c_str());
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
    CHECK(contains(f.call_op("echo.call", R"({"text":"no"})", 0, 2), "E_BUSY"));
  }
  {
    Fixture f;
    auto r = f.call_op("echo.call", R"({"text":"x","action":"duplicateResult"})");
    CHECK(contains(r, R"("ok":true)"));
    fake::settle([&] { return f.rt->plugin_state("echo") == "quarantined"; }, 2000);
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
    CHECK(contains(f.call_op("echo.call", R"({"text":"no"})", 0, 2), "E_BUSY"));
  }
  {
    Fixture f;
    auto r = f.call_op("echo.call", R"({"text":"hi","action":"noise"})");
    CHECK(contains(r, R"("value":{"text":"hi"})"));
    fake::settle([&] {
      for (const auto &l : f.logs)
        if (contains(l, "stderr:")) return true;
      return false;
    }, 2000);
    size_t bytes = 0;
    bool saw = false;
    for (const auto &l : f.logs) {
      bytes += l.size();
      if (contains(l, "stderr:")) saw = true;
    }
    CHECK(saw);
    CHECK(bytes < 100000);  // 800 KB written, bounded to 64 KiB per second plus prefixes
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
  }
}

TEST(handshake_op_set_mismatch) {
  TempDir dir;
  for (const char *variant : {"missingop", "extraop", "dupop"}) {
    FixtureOptions o;
    o.binary = make_binary_variant(dir, variant);
    Fixture f(o);
    auto r = f.call_op("echo.call", R"({"text":"x"})");
    CHECK(contains(r, "E_PROTOCOL"));
    if (!contains(r, "E_PROTOCOL")) std::fprintf(stderr, "variant %s: %s\n", variant, r.c_str());
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
  }
}

TEST(shutdown_kills_process_group) {
#if !defined(_WIN32)
  TempDir dir;
  auto child_pid = std::make_shared<int>(0);
  {
    FixtureOptions o;
    o.binary = make_binary_variant(dir, "spawnchild");
    Fixture f(o);
    CHECK(contains(f.call_op("echo.call", R"({"text":"x"})"), R"("value":{"text":"x"})"));
    fake::settle(
        [&] {
          for (const auto &l : f.logs) {
            size_t pos = l.find("child ");
            if (pos != std::string::npos) {
              int pid = std::atoi(l.c_str() + pos + 6);
              if (pid > 0) *child_pid = pid;
            }
          }
          return *child_pid > 0;
        },
        3000);
    CHECK(*child_pid > 0);
  }
  if (*child_pid > 0) {
    bool gone = false;
    for (int i = 0; i < 200; i++) {
      if (::kill(*child_pid, 0) != 0 && errno == ESRCH) {
        gone = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(gone);
  }
#endif
}

TEST(multi_window_cancellation_isolation) {
  Fixture f;
  WindowOptions wo;
  wo.label = "second";
  auto wid2 = f.rt->open_window(wo);
  CHECK(wid2.has_value());
  tureen_window *w2 = fake::window(1);
  int t1 = fake::send(f.w, R"({"k":"call","id":1,"op":"echo.call","args":{"action":"hang"}})");
  int t2 = fake::send(w2, R"({"k":"call","id":1,"op":"echo.call","args":{"action":"hang"}})");
  fake::settle([&] { return false; }, 60);
  // Navigation in the first window cancels only its call.
  fake::new_document(f.w);
  CHECK(fake::settle([&] { return fake::reply(t1).has_value(); }, 3000));
  CHECK(contains(fake::reply(t1).value_or(""), "E_CANCELLED"));
  fake::settle([&] { return false; }, 40);
  CHECK(!fake::reply(t2).has_value());
  CHECK(contains(f.call_on(w2, "echo.call", R"({"text":"other"})", 2), R"("value":{"text":"other"})"));
  int t = fake::send(w2, R"({"k":"cancel","id":1})");
  fake::settle([&] { return fake::reply(t).has_value(); }, 1000);
  CHECK(fake::settle([&] { return fake::reply(t2).has_value(); }, 3000));
  CHECK(contains(fake::reply(t2).value_or(""), "E_CANCELLED"));
  CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
}

TEST(user_grants_extended) {
  std::string clip = test_path("media/clip.mp4");
  std::string secret = test_path("secret/a.mp4");
  auto path_args = [](const std::string &p) { return "{\"path\":\"" + p + "\"}"; };
  // A user grant never replaces the capability's fs:read permission.
  {
    Fixture f;
    CHECK(f.rt->add_session_grant(f.wid, "fs:read", "fs", clip, false) != 0);
    CHECK(contains(f.call_op("echo.path", path_args(clip)), "E_PERMISSION_DENIED"));
  }
  // A plugin path scope without acceptsUserGrants does not accept fs grants.
  {
    Fixture f(true);
    CHECK(f.rt->add_session_grant(f.wid, "fs:read", "fs", clip, false) != 0);
    CHECK(contains(f.call_op("echo.path", path_args(clip)), R"("ok":true)"));
    CHECK(contains(f.call_op("echo.pathStrict", path_args(clip), 0, 2), "E_PERMISSION_DENIED"));
  }
  // Deny rules on the plugin scope also win over accepted fs grants.
  {
    FixtureOptions o;
    o.grants = true;
    o.plugin_deny = true;
    Fixture f(o);
    CHECK(f.rt->add_session_grant(f.wid, "fs:read", "fs", secret, false) != 0);
    CHECK(contains(f.call_op("echo.path", path_args(secret)), "E_PERMISSION_DENIED"));
  }
  // Persisted grants apply only to their manifest window label and revoke.
  {
    TempDir dir;
    FixtureOptions o;
    o.grants = true;
    o.configure_grants = true;
    o.manifest_window = true;
    o.app_data = dir.path + "/data";
    Fixture f(o);
    uint64_t grant = f.rt->add_persisted_grant(f.wid, "fs:read", clip, false);
    CHECK(grant != 0);
    CHECK(contains(f.call_op("echo.path", path_args(clip), 0, 1), R"("ok":true)"));
    WindowOptions wo;
    wo.label = "other";
    wo.from_manifest = true;
    CHECK(f.rt->open_window(wo).has_value());
    tureen_window *w2 = fake::window(1);
    CHECK(contains(f.call_on(w2, "echo.path", path_args(clip), 2), "E_PERMISSION_DENIED"));
    auto rev = f.rt->revoke_grant(f.wid, grant);
    CHECK(rev.found);
    CHECK(contains(f.call_op("echo.path", path_args(clip), 0, 3), "E_PERMISSION_DENIED"));
  }
  // Runtime-private paths stay denied even with an accepted grant.
  {
    TempDir dir;
    FixtureOptions o;
    o.grants = true;
    o.configure_grants = true;
    o.app_data = dir.path + "/data";
    Fixture f(o);
    std::string private_file = slash_path(o.app_data + "/.tureen/grants.json");
    CHECK(f.rt->add_session_grant(f.wid, "fs:read", "fs", private_file, false) != 0);
    auto r = f.call_op("echo.path", "{\"path\":\"" + private_file + "\"}");
    CHECK(contains(r, "E_PERMISSION_DENIED") && contains(r, "reserved-path"));
  }
#if !defined(_WIN32)
  // A symlink inside a granted tree cannot escape to another file.
  {
    TempDir dir;
    std::string allowed = slash_path(dir.path + "/allowed");
    std::string secret_dir = slash_path(dir.path + "/secret");
    std::error_code ec;
    std::filesystem::create_directories(allowed, ec);
    std::filesystem::create_directories(secret_dir, ec);
    {
      std::ofstream f1(allowed + "/ok.txt");
      f1 << "ok";
      std::ofstream f2(secret_dir + "/secret.txt");
      f2 << "secret";
    }
    std::filesystem::create_symlink(secret_dir + "/secret.txt", allowed + "/escape.txt", ec);
    CHECK(!ec);
    Fixture f(true);
    CHECK(f.rt->add_session_grant(f.wid, "fs:read", "fs", allowed, true) != 0);
    CHECK(contains(f.call_op("echo.path", "{\"path\":\"" + allowed + "/ok.txt\"}", 0, 1), R"("ok":true)"));
    CHECK(contains(f.call_op("echo.path", "{\"path\":\"" + allowed + "/escape.txt\"}", 0, 2),
                   "E_PERMISSION_DENIED"));
  }
#endif
}


TEST(edge_protocol_violations) {
  {
    Fixture f;
    int t = fake::request(f.w, "POST",
                          call_url(R"({"k":"call","id":1,"op":"echo.bodylen","args":{"bad":true}})"), "body");
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }, 5000));
    auto r = fake::response(t);
    CHECK(r && contains(r->body, "E_PROTOCOL"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
  }
  {
    Fixture f;
    auto r = f.call_op("echo.call", R"({"text":"x","action":"welcome"})");
    CHECK(contains(r, "E_PROTOCOL"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("quarantined"));
  }
}

TEST(sidecar_spawn_closes_sibling_fds) {
#if !defined(_WIN32)
  int fd = ::open("/dev/null", O_RDONLY);
  CHECK(fd >= 0);
  Fixture f;
  std::string args = "{\"text\":\"" + std::to_string(fd) + "\",\"action\":\"fd\"}";
  auto r = f.call_op("echo.call", args);
  CHECK(contains(r, R"("value":{"text":"closed"})"));
  if (fd >= 0) ::close(fd);
#endif
}

TEST(sidecar_helper_cancellation_and_tombstone_cap) {
  {
    DirectSupervisor d(kHelperOps, "helper", TUREEN_TEST_HELPER_SIDECAR);
    const auto *ping = d.compiled.find("helper.ping");
    const auto *body = d.compiled.find("helper.body");
    CHECK(ping && body);
    if (!ping || !body) return;
    uint64_t id = 0;
    sidecar::StreamSetup setup;
    sidecar::CallError err;
    CHECK(d.sup->start_call(*ping, json::parse(R"({"text":"hi"})").value, "", id, setup, err));
    CHECK(d.wait_results(1));
    d.sup->close_call(id);
    for (int i = 0; i < 120; i++) {
      uint64_t cid = 0;
      sidecar::StreamSetup s;
      sidecar::CallError e;
      CHECK(d.sup->start_call(*body, json::Value::object(), "cancelled-body", cid, s, e));
      d.sup->cancel_call(cid);
      d.sup->close_call(cid);
    }
    bool drained = false;
    for (int i = 0; i < 6000; i++) {
      if (d.sup->call_count() == 0) {
        drained = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(drained);
    uint64_t cid = 0;
    sidecar::StreamSetup s;
    sidecar::CallError e;
    CHECK(d.sup->start_call(*ping, json::parse(R"({"text":"after"})").value, "", cid, s, e));
    CHECK(d.wait_results(2));
    d.sup->close_call(cid);
    CHECK_EQ(d.sup->state_name(), std::string("ready"));
    d.sup.reset();
  }
  {
    std::string echo_ops = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/ops/echo.json");
    DirectSupervisor d(echo_ops, "echo", TUREEN_TEST_SIDECAR,
                       [](sidecar::SupervisorConfig &cfg) { cfg.max_call_tombstones = 8; });
    const auto *call = d.compiled.find("echo.call");
    CHECK(call != nullptr);
    if (!call) return;
    d.sup->start_eager();
    for (int i = 0; i < 6000 && d.sup->state_name() != "ready"; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_EQ(d.sup->state_name(), std::string("ready"));
    json::Value args = json::parse(R"({"action":"ignoreCancel"})").value;
    for (int i = 0; i < 8; i++) {
      uint64_t cid = 0;
      sidecar::StreamSetup s;
      sidecar::CallError e;
      CHECK(d.sup->start_call(*call, args, "", cid, s, e));
      d.sup->cancel_call(cid);
      d.sup->close_call(cid);
    }
    uint64_t cid = 0;
    sidecar::StreamSetup s;
    sidecar::CallError e;
    CHECK(!d.sup->start_call(*call, args, "", cid, s, e));
    CHECK_EQ(e.code, std::string("E_PROTOCOL"));
    CHECK_EQ(d.sup->state_name(), std::string("quarantined"));
    d.sup.reset();
  }
}

TEST(sidecar_handshake_timeout_is_start_failure) {
  TempDir dir;
  std::string binary = make_binary_variant(dir, "nohello");
  std::string echo_ops = read_text(std::string(TUREEN_TEST_SOURCE_DIR) + "/tests/sidecar/ops/echo.json");
  DirectSupervisor d(echo_ops, "echo", binary,
                     [](sidecar::SupervisorConfig &cfg) { cfg.handshake_timeout_ms = 80; });
  const auto *call = d.compiled.find("echo.call");
  CHECK(call != nullptr);
  if (!call) return;
  uint64_t cid = 0;
  sidecar::StreamSetup s;
  sidecar::CallError e;
  CHECK(d.sup->start_call(*call, json::parse(R"({"text":"x"})").value, "", cid, s, e));
  CHECK(d.wait_results(1, 30000));
  auto results = d.snapshot();
  CHECK(results.size() == 1 && !results[0].ok && results[0].code == "E_TIMEOUT");
  CHECK_EQ(d.sup->state_name(), std::string("quarantined"));
  d.sup.reset();
}


TEST(input_stream_upload_binary_and_credits) {
  Fixture f;
  std::vector<std::string> chunks;
  std::string all;
  for (int i = 0; i < 6; i++) {
    std::string c(65536, '\0');
    for (size_t j = 0; j < c.size(); j++)
      c[j] = static_cast<char>((i * 13 + j * 7 + (j % 5 == 0 ? 0x1a : 0)) & 255);
    // Force CR, LF, NUL and DOS EOF bytes into every chunk.
    if (c.size() >= 4) {
      c[0] = '\r';
      c[1] = '\n';
      c[2] = '\0';
      c[3] = '\x1a';
    }
    all += c;
    chunks.push_back(std::move(c));
  }
  chunks.push_back("tail\x00\x1a\r\n");
  all += chunks.back();
  int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"sink"})"));
  UploadPump pump(f, 1, chunks);
  CHECK(pump.wait_reply(t, 8000));
  std::string r = fake::reply(t).value_or("");
  CHECK(contains(r, "\"ok\":true"));
  CHECK(contains(r, "\"bytes\":" + std::to_string(all.size())));
  CHECK(contains(r, "\"checksum\":" + std::to_string(upload_checksum(all))));
  CHECK(pump.pulls >= 7);  // window 2 forces credit-driven pulls across 7 pieces
  CHECK(pump.eof_sent);
  CHECK(pump.aborts.empty());
  CHECK(f.rt->plugin_state("echo") == "ready");
}

TEST(input_stream_backpressure_cancel_and_partial) {
  // Slow sidecar withholds credit after its initial window; the runtime stops
  // pulling from the page and cancel aborts the upload with one outcome.
  {
    Fixture f;
    std::vector<std::string> chunks(8, std::string(65536, 'x'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"stall"})"));
    UploadPump pump(f, 1, chunks);
    pump.wait_for([&] { return pump.pulls >= 2; }, 3000);
    CHECK_EQ(pump.pulls, size_t(2));
    CHECK_EQ(pump.posts, size_t(2));
    CHECK(!fake::reply(t).has_value());
    pump.step();
    pump.step();
    CHECK_EQ(pump.pulls, size_t(2));  // no pull without credit
    CHECK_EQ(pump.seq, uint64_t(2));
    fake::send(f.w, R"({"k":"cancel","id":1})");
    CHECK(pump.wait_reply(t, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
    CHECK(pump.wait_for([&] { return !pump.aborts.empty(); }, 2000));
    CHECK(!pump.aborts.empty() && pump.aborts[0] == "E_CANCELLED");
    // Tombstone cleared by the sidecar's E_CANCELLED result; a later call works.
    fake::settle([] { return false; }, 30);
    CHECK(f.rt->plugin_state("echo") == "ready");
    CHECK(contains(f.call_op("echo.call", R"({"text":"after"})", 0, 2), R"("value":{"text":"after"})"));
  }
  // Sidecar error aborts the upload and rejects the page call once.
  {
    Fixture f;
    std::vector<std::string> chunks(4, std::string(4096, 'e'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"error"})"));
    UploadPump pump(f, 1, chunks);
    CHECK(pump.wait_reply(t, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "E_IO"));
    pump.wait_for([&] { return !pump.aborts.empty(); }, 2000);
    CHECK(!pump.aborts.empty() && pump.aborts[0] == "E_IO");
    size_t pulls = pump.pulls;
    pump.step();
    CHECK_EQ(pump.pulls, pulls);
  }
  // Partial consume: the sidecar closes the input stream early and still
  // resolves the call; the page upload is aborted with the stream code.
  {
    Fixture f;
    std::vector<std::string> chunks(4, std::string(512, 'p'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"partial","partialBytes":1000})"));
    UploadPump pump(f, 1, chunks);
    CHECK(pump.wait_reply(t, 3000));
    std::string r = fake::reply(t).value_or("");
    CHECK(contains(r, "\"ok\":true"));
    CHECK(contains(r, "\"closedEarly\":true"));
    CHECK(contains(r, "\"bytes\":1024"));
    pump.wait_for([&] { return !pump.aborts.empty(); }, 2000);
    CHECK(!pump.aborts.empty() && pump.aborts[0] == "E_CANCELLED");
    // The sidecar's successful result already arrived; no protocol violation.
    fake::settle([] { return false; }, 30);
    CHECK(f.rt->plugin_state("echo") == "ready");
    CHECK(contains(f.call_op("echo.call", R"({"text":"ok"})", 0, 2), R"("value":{"text":"ok"})"));
  }
}

TEST(input_stream_early_result_and_page_error) {
  // A successful result may resolve the page promise while the input stream
  // is still open; the context stays Streaming until the upload finishes.
  {
    Fixture f;
    std::vector<std::string> chunks(5, std::string(4096, 'q'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"earlyResult"})"));
    UploadPump pump(f, 1, chunks);
    bool early = false;
    int waited = 0;
    while (waited < 5000 && !pump.eof_sent) {
      pump.step();
      waited += 5;
      if (fake::reply(t).has_value() && !pump.eof_sent) early = true;
      if (pump.posts >= chunks.size() + 1) break;
    }
    CHECK(early);
    CHECK(pump.wait_for([&] { return pump.eof_sent && pump.posts >= chunks.size() + 1; }, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "\"ok\":true"));
    CHECK(pump.aborts.empty());
    pump.wait_for([&] { return false; }, 40);  // drain final callbacks
    CHECK(f.rt->plugin_state("echo") == "ready");
    CHECK(contains(f.call_op("echo.call", R"({"text":"after"})", 0, 2), R"("value":{"text":"after"})"));
  }
  // A page source error closes the input stream and releases credits.
  {
    Fixture f;
    std::vector<std::string> chunks(4, std::string(4096, 'z'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"sink"})"));
    UploadPump pump(f, 1, chunks);
    pump.auto_drive = true;
    pump.wait_for([&] { return pump.pulls >= 1; }, 3000);
    int te = fake::send(f.w, R"({"k":"upload-error","id":1,"port":"data","code":"E_IO","message":"source failed"})");
    fake::settle([&] { return fake::reply(te).has_value(); }, 1000);
    CHECK(pump.wait_reply(t, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
    size_t pulls = pump.pulls;
    pump.step();
    CHECK_EQ(pump.pulls, pulls);
    CHECK_EQ(f.rt->stats().calls_alive, 0u);
  }
}

TEST(input_stream_validation_idle_and_navigation) {
  // Missing/unknown stream ports and bad upload sequence numbers are rejected.
  {
    Fixture f;
    int t = fake::send(f.w, R"({"k":"call","id":1,"op":"echo.upload","args":{}})");
    fake::settle([&] { return fake::reply(t).has_value(); }, 1000);
    CHECK(contains(fake::reply(t).value_or(""), "E_INVALID_ARGUMENT"));
    int t2 = fake::send(f.w, upload_call_msg(2, "{}", R"(["data","extra"])"));
    fake::settle([&] { return fake::reply(t2).has_value(); }, 1000);
    CHECK(contains(fake::reply(t2).value_or(""), "E_INVALID_ARGUMENT"));
    int t3 = fake::send(f.w, R"({"k":"call","id":3,"op":"echo.call","args":{},"streams":["data"]})");
    fake::settle([&] { return fake::reply(t3).has_value(); }, 1000);
    CHECK(contains(fake::reply(t3).value_or(""), "E_INVALID_ARGUMENT"));
    // Wrong sequence fails the POST but leaves the pull outstanding for retry.
    std::vector<std::string> chunks(2, std::string(1024, 's'));
    int tc = fake::send(f.w, upload_call_msg(4, R"({"mode":"stall"})"));
    UploadPump pump(f, 4, chunks);
    pump.auto_drive = false;
    pump.wait_for([&] { return pump.pulls >= 1; }, 2000);
    int bad = fake::request(f.w, "POST",
                            "tureen://app/__tureen/upload?call=4&port=data&seq=1&last=0", std::string(1024, 's'));
    auto bad_res = fake::response(bad);
    CHECK(bad_res && bad_res->status == 409);
    pump.auto_drive = true;
    pump.step();  // retry seq 0 through normal pull processing (manual post)
    fake::send(f.w, R"({"k":"cancel","id":4})");
    CHECK(pump.wait_reply(tc, 3000));
  }
  // Input idle timeout aborts only the stream with E_TIMEOUT.
  {
    Fixture f;
    std::vector<std::string> chunks(4, std::string(4096, 'i'));
    int t = fake::send(f.w, "{\"k\":\"call\",\"id\":1,\"op\":\"echo.upload\",\"args\":{\"mode\":\"stall\"},\"streams\":[\"data\"],\"timeoutMs\":120000}");
    UploadPump pump(f, 1, chunks);
    pump.wait_for([&] { return pump.pulls >= 2; }, 3000);
    fake::advance(60001);
    pump.wait_for([&] { return !pump.aborts.empty(); }, 2000);
    CHECK(!pump.aborts.empty() && pump.aborts[0] == "E_TIMEOUT");
    CHECK(pump.wait_reply(t, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
    CHECK(f.rt->plugin_state("echo") == "ready");
  }
  // Window navigation cancels an active upload and stops further pulls.
  {
    Fixture f;
    std::vector<std::string> chunks(4, std::string(4096, 'n'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"stall"})"));
    UploadPump pump(f, 1, chunks);
    pump.wait_for([&] { return pump.pulls >= 2; }, 3000);
    fake::new_document(f.w);
    CHECK(pump.wait_for([&] { return fake::reply(t).has_value() || !pump.aborts.empty(); }, 2000));
    fake::settle([] { return false; }, 30);
    CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
    CHECK(!pump.aborts.empty() && pump.aborts[0] == "E_CANCELLED");
    CHECK_EQ(f.rt->stats().calls_alive, 0u);
  }
}


TEST(input_stream_cancel_and_navigation_credit_race) {
  for (bool navigate : {false, true}) {
    Fixture f;
    // Start the sidecar first so the upload call dispatches immediately and
    // the delayed credit really races the cancel/navigation.
    CHECK(contains(f.call_op("echo.call", R"({"text":"warm"})", 0, 9), R"("value":{"text":"warm"})"));
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
    std::vector<std::string> chunks(4, std::string(4096, 'r'));
    int t = fake::send(f.w, upload_call_msg(1, R"({"mode":"lateCredit"})"));
    UploadPump pump(f, 1, chunks);
    pump.wait_for([&] { return pump.pulls >= 1; }, 2000);
    // Cancel the call/window before the sidecar's delayed stream-credit is
    // sent; the credit then arrives after the stream was closed/removed.
    if (navigate)
      fake::new_document(f.w);
    else
      fake::send(f.w, R"({"k":"cancel","id":1})");
    CHECK(pump.wait_reply(t, 3000));
    CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
    fake::settle([&] { return f.rt->plugin_state("echo") == "ready"; }, 3000);
    CHECK_EQ(f.rt->plugin_state("echo"), std::string("ready"));
    CHECK(contains(f.call_op("echo.call", R"({"text":"after-race"})", 0, 2),
                   R"("value":{"text":"after-race"})"));
  }
}


TEST(sidecar_helper_deferred_sync_result) {
  DirectSupervisor d(kHelperOps, "helper", TUREEN_TEST_HELPER_SIDECAR);
  const auto *okop = d.compiled.find("helper.deferOk");
  const auto *failop = d.compiled.find("helper.deferFail");
  CHECK(okop && failop);
  if (!okop || !failop) return;
  uint64_t id = 0;
  sidecar::StreamSetup setup;
  sidecar::CallError err;
  CHECK(d.sup->start_call(*okop, json::Value::object(), "", id, setup, err));
  CHECK(d.wait_results(1));
  auto results = d.snapshot();
  CHECK(results.size() == 1 && results[0].ok);
  d.sup->close_call(id);
  CHECK(d.sup->start_call(*failop, json::Value::object(), "", id, setup, err));
  CHECK(d.wait_results(2));
  results = d.snapshot();
  CHECK(results.size() == 2 && !results[1].ok && results[1].code == "E_BUSY");
  d.sup->close_call(id);
  CHECK_EQ(d.sup->state_name(), std::string("ready"));
  d.sup.reset();
}

TEST_MAIN
