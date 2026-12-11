// Runtime core against the fake PAL: envelope validation, cancellation,
// timeouts, limits, byte channel, assets, events, streams and lifecycle.
#include <chrono>
#include <random>
#include <thread>

#include "check.h"
#include "fake_pal.h"
#include "runtime.h"
#include "../apps/devruntime/history.h"
#include "../../cli/src/source_map.h"

using namespace tureen;

namespace {

struct Fixture {
  std::unique_ptr<Runtime> rt;
  tureen_window *w = nullptr;
  uint64_t wid = 0;
  std::vector<Responder> parked;  // calls left unanswered on purpose
  std::string last_event;

  explicit Fixture(Limits lim = {}) {
    fake::reset();
    rt = std::make_unique<Runtime>(lim);
    rt->register_op("t.echo", {}, [](Request &r) { r.responder.respond(Result::ok(r.args)); });
    rt->register_op("t.park", {}, [this](Request &r) { parked.push_back(r.responder); });
    rt->register_op("t.bytes", {}, [](Request &r) {
      std::string b(r.body.rbegin(), r.body.rend());
      r.responder.respond(Result::binary(b));
    });
    rt->register_op("t.fail", {}, [](Request &r) { r.responder.respond(Result::error(code::kNotFound, "nope")); });
    OpOptions blocking;
    blocking.blocking = true;
    rt->register_op("t.work", blocking, [](Request &r) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      json::Value v = json::Value::object();
      v.set("cancelled", json::Value::boolean(r.cancel.cancelled()));
      r.responder.respond(Result::ok(v));
    });
    rt->register_op("t.twice", {}, [](Request &r) {
      r.responder.respond(Result::ok(json::Value::number(1)));
      r.responder.respond(Result::ok(json::Value::number(2)));
    });
    rt->set_assets([](std::string_view path) -> std::optional<AssetFile> {
      if (path == "/index.html") return AssetFile{"<!doctype html>", {}};
      return std::nullopt;
    });
    rt->on_event("ping", [this](uint64_t, const json::Value &p) { last_event = json::write(p); });
    CHECK(rt->init() == TUREEN_OK);
    auto id = rt->open_window({});
    CHECK(id.has_value());
    wid = id.value_or(0);
    w = fake::window(0);
  }
  ~Fixture() {
    // Let pool tasks finish and their posted results run before teardown.
    fake::settle([&] { return rt->stats().tasks_alive == 0; }, 5000);
    for (int i = 0; i < 3; i++) fake::drain_once(1);
    rt.reset();
    fake::reset();
  }
  std::string call(const std::string &msg) {
    int t = fake::send(w, msg);
    fake::settle([&] { return fake::reply(t).has_value(); });
    return fake::reply(t).value_or("<none>");
  }
};

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

}  // namespace

TEST(call_and_reply) {
  Fixture f;
  CHECK_EQ(f.call(R"({"k":"call","id":1,"op":"t.echo","args":{"a":[1,"x"]}})"),
           std::string(R"({"k":"result","id":1,"ok":true,"value":{"a":[1,"x"]}})"));
  CHECK_EQ(f.call(R"({"k":"call","id":2,"op":"t.echo"})"),
           std::string(R"({"k":"result","id":2,"ok":true,"value":{}})"));
  CHECK(contains(f.call(R"({"k":"call","id":3,"op":"t.fail"})"), R"("code":"E_NOT_FOUND")"));
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
}

TEST(native_cancel_callback_runs_once) {
  Fixture f;
  int cancelled = 0;
  f.rt->register_op("t.native", {}, [&](Request &r) { r.responder.on_cancel([&] { ++cancelled; }); });
  int ticket = fake::send(f.w, R"({"k":"call","id":12,"op":"t.native"})");
  fake::new_document(f.w);
  CHECK(fake::reply(ticket) && contains(*fake::reply(ticket), "E_CANCELLED"));
  CHECK_EQ(cancelled, 1);
  fake::new_document(f.w);
  CHECK_EQ(cancelled, 1);
}

TEST(inspector_maps_generated_locations) {
  const char *map = R"({"version":3,"sources":["src/example.ts"],"mappings":"AAAA;AACA,G"})";
  CHECK_EQ(cli::mapped_location(map, 1, 1).value_or(""), "example.ts:1:1");
  CHECK_EQ(cli::mapped_location(map, 2, 2).value_or(""), "example.ts:2:1");
  CHECK(!cli::mapped_location(map, 2, 4));
  CHECK(!cli::mapped_location("{}", 1, 1));
  CHECK(!cli::mapped_location(R"({"version":3,"sources":[],"mappings":"ggggggggA"})", 1, 1));
}

TEST(dev_trace_is_opt_in_and_redacted) {
  Fixture f;
  dev::History history(2, 8192);
  unsigned count = 0;
  f.rt->set_dev_trace([&](json::Value v) { count++; history.add(std::move(v)); });
  const char *msg = R"({"k":"call","id":1,"op":"t.echo","args":{"path":"private-input"}})";
  f.rt->set_dev_mode(false);
  f.call(msg);
  CHECK_EQ(count, 0u);
  f.rt->set_dev_mode(true);
  f.call(msg);
  f.call(msg);
  f.call(R"({"k":"event","name":"ping","payload":"private-input"})");
  auto page = history.query("ipc", "", 1, 1);
  CHECK_EQ(*page.get("dropped")->as_int(), 1);
  CHECK_EQ(page.get("entries")->items().size(), 1u);
  CHECK(!contains(json::write(page), "private-input"));
  CHECK(contains(json::write(page), "durationUs"));
  auto events = history.query("events", "main", 1, 1);
  CHECK(contains(json::write(events), "ping"));
  CHECK(!contains(json::write(events), "private-input"));
  CHECK(history.query("events", "other", 1, 1).get("entries")->items().empty());
}

TEST(rejects_bad_envelopes) {
  Fixture f;
  const char *bad[] = {
      "not json",
      "[]",
      R"({"k":"call","id":1})",
      R"({"k":"call","id":-1,"op":"t.echo"})",
      R"({"k":"call","id":1.5,"op":"t.echo"})",
      R"({"k":"call","id":"1","op":"t.echo"})",
      R"({"k":"call","id":1,"op":"bad"})",
      R"({"k":"call","id":1,"op":"t.echo","args":[]})",
      R"({"k":"call","id":1,"op":"t.echo","extra":1})",
      R"({"k":"call","id":1,"op":"t.echo","timeoutMs":0})",
      R"({"k":"call","id":1,"id":2,"op":"t.echo"})",
      R"({"k":"nope"})",
      R"({"k":"event","name":""})",
  };
  for (const char *b : bad) {
    std::string r = f.call(b);
    if (!contains(r, "E_INVALID_ARGUMENT")) std::fprintf(stderr, "for %s got %s\n", b, r.c_str());
    CHECK(contains(r, "E_INVALID_ARGUMENT"));
  }
  CHECK(contains(f.call(R"({"k":"call","id":9,"op":"t.missing"})"), "E_UNSUPPORTED"));
  std::string deep = R"({"k":"call","id":1,"op":"t.echo","args":{"a":)" + std::string(70, '[') +
                     std::string(70, ']') + "}}";
  CHECK(contains(f.call(deep), "E_LIMIT"));
}

TEST(origin_check) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"t.echo"})", "https://evil.example");
  CHECK(contains(fake::reply(t).value_or(""), "E_PERMISSION_DENIED"));
  t = fake::send(f.w, R"({"k":"call","id":1,"op":"t.echo"})", "tureen://app.evil");
  CHECK(contains(fake::reply(t).value_or(""), "E_PERMISSION_DENIED"));
}

TEST(message_size_limit) {
  Limits lim;
  lim.message_bytes = 64;
  Fixture f(lim);
  std::string big = R"({"k":"call","id":1,"op":"t.echo","args":{"s":")" + std::string(100, 'x') + "\"}}";
  CHECK(contains(f.call(big), "E_LIMIT"));
}

TEST(authorizer) {
  Fixture f;
  f.rt->set_authorizer([](uint64_t, std::string_view op) { return op != "t.echo"; });
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"t.echo"})"), "E_PERMISSION_DENIED"));
  CHECK(contains(f.call(R"({"k":"call","id":2,"op":"t.fail"})"), "E_NOT_FOUND"));
}

TEST(blocking_ops_run_off_main_thread) {
  Fixture f;
  std::vector<int> tickets;
  for (int i = 0; i < 50; i++)
    tickets.push_back(fake::send(f.w, R"({"k":"call","id":)" + std::to_string(i) + R"(,"op":"t.work"})"));
  CHECK(fake::settle([&] {
    for (int t : tickets)
      if (!fake::reply(t)) return false;
    return true;
  }));
  for (int t : tickets) CHECK(contains(fake::reply(t).value_or(""), R"("cancelled":false)"));
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
}

TEST(timeout_then_late_reply) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"t.park","timeoutMs":50})");
  CHECK(!fake::reply(t));
  fake::advance(49);
  CHECK(!fake::reply(t));
  fake::advance(1);
  CHECK(contains(fake::reply(t).value_or(""), "E_TIMEOUT"));
  CHECK(f.parked.size() == 1 && f.parked[0].cancelled());
  f.parked[0].respond(Result::ok());
  CHECK_EQ(f.rt->stats().late_dropped, 1u);
  CHECK_EQ(fake::timers_pending(), 0u);
}

TEST(default_timeout_applies) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"t.park"})");
  fake::advance(29999);
  CHECK(!fake::reply(t));
  fake::advance(1);
  CHECK(contains(fake::reply(t).value_or(""), "E_TIMEOUT"));
}

TEST(cancel) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":7,"op":"t.park"})");
  CHECK_EQ(f.call(R"({"k":"cancel","id":7})"), std::string("null"));
  CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
  CHECK(f.parked[0].cancelled());
  // Cancelling something unknown or finished is harmless.
  CHECK_EQ(f.call(R"({"k":"cancel","id":7})"), std::string("null"));
  CHECK_EQ(f.call(R"({"k":"cancel","id":12345})"), std::string("null"));
  CHECK_EQ(fake::timers_pending(), 0u);
}

TEST(duplicate_id_does_not_disturb_first_call) {
  Fixture f;
  int t1 = fake::send(f.w, R"({"k":"call","id":5,"op":"t.park"})");
  CHECK(contains(f.call(R"({"k":"call","id":5,"op":"t.echo"})"), "E_INVALID_ARGUMENT"));
  CHECK(!fake::reply(t1));
  f.parked[0].respond(Result::ok(json::Value::string("first")));
  CHECK(contains(fake::reply(t1).value_or(""), R"("value":"first")"));
}

TEST(inflight_limit) {
  Limits lim;
  lim.inflight_calls = 3;
  Fixture f(lim);
  for (int i = 0; i < 3; i++) fake::send(f.w, R"({"k":"call","id":)" + std::to_string(i) + R"(,"op":"t.park"})");
  CHECK(contains(f.call(R"({"k":"call","id":10,"op":"t.echo"})"), "E_LIMIT"));
  f.parked[0].respond(Result::ok());
  CHECK(contains(f.call(R"({"k":"call","id":11,"op":"t.echo"})"), R"("ok":true)"));
}

TEST(double_respond_is_dropped) {
  Fixture f;
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"t.twice"})"), R"("value":1)"));
  CHECK_EQ(f.rt->stats().late_dropped, 1u);
}

TEST(bytes_need_byte_channel) {
  Fixture f;
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"t.bytes"})"), "E_UNSUPPORTED"));
}

static std::string call_url(const std::string &env) {
  std::string q;
  for (unsigned char c : env) {
    if (isalnum(c)) {
      q.push_back(static_cast<char>(c));
    } else {
      char b[4];
      std::snprintf(b, sizeof b, "%%%02X", c);
      q += b;
    }
  }
  return "tureen://app/__tureen/call?env=" + q;
}

TEST(byte_channel) {
  Fixture f;
  std::string body = std::string("\x00\x01\x02\xff", 4) + "abc";
  int t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":1,"op":"t.bytes"})"), body);
  auto r = fake::response(t);
  CHECK(r && r->status == 200);
  CHECK(r && contains(r->headers, "x-tureen-ok: 1"));
  CHECK(r && r->body == std::string(body.rbegin(), body.rend()));
  // JSON results come back as an envelope.
  t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":2,"op":"t.echo","args":{"x":1}})"), "zz");
  r = fake::response(t);
  CHECK(r && r->mime == "application/json" && contains(r->body, R"("value":{"x":1})"));
  // Wrong method, missing envelope, engine without bodies.
  t = fake::request(f.w, "GET", call_url(R"({"k":"call","id":3,"op":"t.echo"})"));
  CHECK(fake::response(t)->status == 405);
  t = fake::request(f.w, "POST", "tureen://app/__tureen/call", "x");
  CHECK(contains(fake::response(t)->body, "E_INVALID_ARGUMENT"));
  t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":4,"op":"t.bytes"})"), "x", false);
  CHECK(contains(fake::response(t)->body, "E_UNSUPPORTED"));
  t = fake::request(f.w, "POST", call_url(R"({"k":"cancel","id":4})"), "x");
  CHECK(contains(fake::response(t)->body, "E_INVALID_ARGUMENT"));
}

TEST(byte_channel_limit) {
  Limits lim;
  lim.binary_bytes = 8;
  Fixture f(lim);
  int t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":1,"op":"t.bytes"})"), std::string(9, 'x'));
  CHECK(contains(fake::response(t)->body, "E_LIMIT"));
}

TEST(byte_channel_cancel_and_timeout) {
  Fixture f;
  int t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":1,"op":"t.park","timeoutMs":10})"), "");
  CHECK(!fake::response(t));
  fake::advance(10);
  CHECK(contains(fake::response(t).value_or(fake::Response{}).body, "E_TIMEOUT"));
  t = fake::request(f.w, "POST", call_url(R"({"k":"call","id":2,"op":"t.park"})"), "");
  f.call(R"({"k":"cancel","id":2})");
  CHECK(contains(fake::response(t).value_or(fake::Response{}).body, "E_CANCELLED"));
}

TEST(assets) {
  Fixture f;
  int t = fake::request(f.w, "GET", "tureen://app/");
  auto r = fake::response(t);
  CHECK(r && r->status == 200 && r->mime == "text/html");
  CHECK(r && contains(r->headers, "Content-Security-Policy: default-src 'self'"));
  CHECK(r && contains(r->headers, "X-Content-Type-Options: nosniff"));
  CHECK(r && contains(r->headers, "Cross-Origin-Opener-Policy: same-origin"));
  CHECK(r && contains(r->headers, "Cross-Origin-Embedder-Policy: require-corp"));
  CHECK(fake::response(fake::request(f.w, "GET", "tureen://app/index.html?x=1#y"))->status == 200);
  CHECK(fake::response(fake::request(f.w, "GET", "tureen://app/missing.js"))->status == 404);
  CHECK(fake::response(fake::request(f.w, "GET", "tureen://app/%2e%2e/index.html"))->status == 404);
  CHECK(fake::response(fake::request(f.w, "GET", "tureen://other/index.html"))->status == 404);
  CHECK(fake::response(fake::request(f.w, "POST", "tureen://app/index.html"))->status == 405);
  CHECK(fake::response(fake::request(f.w, "GET", "tureen://app/__tureen/other"))->status == 404);
}

TEST(navigation_policy) {
  Fixture f;
  CHECK(fake::navigate_allowed(f.w, "tureen://app/page.html"));
  CHECK(fake::navigate_allowed(f.w, "about:blank"));
  CHECK(!fake::navigate_allowed(f.w, "https://example.com/"));
  CHECK(!fake::navigate_allowed(f.w, "tureen://app.evil/"));
  CHECK(!fake::navigate_allowed(f.w, "file:///etc/passwd"));
  CHECK(!fake::navigate_allowed(f.w, "javascript:alert(1)"));
}

TEST(events_both_ways) {
  Fixture f;
  CHECK_EQ(f.call(R"({"k":"event","name":"ping","payload":{"n":1}})"), std::string("null"));
  CHECK_EQ(f.last_event, std::string(R"({"n":1})"));
  f.rt->emit(f.wid, "pong", json::Value::number(3));
  auto ev = fake::evaluated(f.w);
  CHECK(ev.size() == 1 && ev[0] == R"({"k":"event","name":"pong","payload":3})");
}

TEST(event_coalescing) {
  Limits lim;
  lim.event_rate = 2;
  Fixture f(lim);
  for (int i = 0; i < 5; i++) f.rt->emit(f.wid, "tick", json::Value::number(i));
  CHECK_EQ(fake::evaluated(f.w).size(), 2u);
  fake::advance(1001);
  auto ev = fake::evaluated(f.w);
  CHECK_EQ(ev.size(), 3u);
  CHECK(!ev.empty() && contains(ev.back(), R"("payload":4)"));
  CHECK_EQ(f.rt->stats().events_coalesced, 2u);
  // Lossless events bypass coalescing.
  for (int i = 0; i < 5; i++) f.rt->emit(f.wid, "log", json::Value::number(i), true);
  CHECK_EQ(fake::evaluated(f.w).size(), 8u);
}

static StreamProducer counting_producer(int chunks, size_t size) {
  auto n = std::make_shared<int>(0);
  return [n, chunks, size](std::string &out, size_t max, bool &last, const CancelToken &) {
    out.assign(std::min(size, max), static_cast<char>('a' + *n % 26));
    last = ++*n == chunks;
    return true;
  };
}

static std::string stream_url(uint64_t sid, uint64_t seq, uint64_t ack) {
  return "tureen://app/__tureen/stream/" + std::to_string(sid) + "/" + std::to_string(seq) +
         "?ack=" + std::to_string(ack);
}

TEST(stream_in_order) {
  Fixture f;
  auto sid = f.rt->open_stream(f.wid, counting_producer(10, 100));
  CHECK(sid.has_value());
  for (uint64_t seq = 0; seq < 10; seq++) {
    int t = fake::request(f.w, "GET", stream_url(*sid, seq, seq));
    CHECK(fake::settle([&] { return fake::response(t).has_value(); }));
    auto r = fake::response(t);
    CHECK(r && r->status == 200 && r->body.size() == 100);
    CHECK(r && r->body[0] == static_cast<char>('a' + seq));
    CHECK(r && contains(r->headers, seq == 9 ? "x-tureen-last: 1" : "x-tureen-last: 0"));
  }
  CHECK_EQ(f.rt->stats().streams_alive, 0u);
  CHECK_EQ(fake::requests_pending(), 0u);
  CHECK_EQ(fake::timers_pending(), 0u);
}

TEST(stream_credit) {
  Fixture f;
  auto produced = std::make_shared<std::atomic<int>>(0);
  auto sid = f.rt->open_stream(f.wid, [produced](std::string &out, size_t, bool &last, const CancelToken &) {
    out = "x";
    last = false;
    ++*produced;
    return true;
  });
  fake::settle([&] { return produced->load() >= 4; }, 500);
  fake::settle([] { return false; }, 50);
  CHECK_EQ(produced->load(), 4);  // the window bounds read-ahead
  int t = fake::request(f.w, "GET", stream_url(*sid, 4, 0));
  CHECK(fake::response(t) && fake::response(t)->status == 429);
  t = fake::request(f.w, "GET", stream_url(*sid, 1, 2));
  CHECK(fake::response(t) && fake::response(t)->status == 429);
  t = fake::request(f.w, "GET", stream_url(*sid, 5, 5));
  CHECK(fake::response(t) && fake::response(t)->status == 429);
  CHECK_EQ(f.rt->stats().credit_violations, 3u);
  t = fake::request(f.w, "GET", stream_url(*sid, 0, 0));
  CHECK(fake::response(t) && fake::response(t)->status == 200);
  t = fake::request(f.w, "GET", stream_url(*sid, 0, 0));
  CHECK(fake::response(t) && fake::response(t)->status == 409);  // served once
  t = fake::request(f.w, "GET", stream_url(*sid, 1, 1));
  CHECK(fake::response(t) && fake::response(t)->status == 200);
  fake::settle([&] { return produced->load() >= 5; }, 500);
  CHECK_EQ(produced->load(), 5);
}

TEST(stream_close_and_idle) {
  Fixture f;
  auto sid = f.rt->open_stream(f.wid, counting_producer(100, 10));
  int t = fake::request(f.w, "GET", "tureen://app/__tureen/stream/" + std::to_string(*sid) + "/close");
  CHECK(fake::response(t) && fake::response(t)->status == 204);
  CHECK(fake::response(fake::request(f.w, "GET", stream_url(*sid, 0, 0)))->status == 404);
  auto sid2 = f.rt->open_stream(f.wid, counting_producer(100, 10));
  fake::settle([] { return false; }, 20);
  fake::advance(60000);
  CHECK(fake::response(fake::request(f.w, "GET", stream_url(*sid2, 0, 0)))->status == 404);
  CHECK_EQ(f.rt->stats().streams_alive, 0u);
}

TEST(stream_limit_and_failure) {
  Limits lim;
  lim.open_streams = 2;
  Fixture f(lim);
  CHECK(f.rt->open_stream(f.wid, counting_producer(1, 1)));
  auto bad = f.rt->open_stream(f.wid, [](std::string &, size_t, bool &, const CancelToken &) { return false; });
  CHECK(bad.has_value());
  CHECK(!f.rt->open_stream(f.wid, counting_producer(1, 1)));
  int t = fake::request(f.w, "GET", stream_url(*bad, 0, 0));
  CHECK(fake::settle([&] { return fake::response(t).has_value(); }));
  CHECK(fake::response(t)->status == 404 || fake::response(t)->status == 500);
}

TEST(waiting_request_served_when_produced) {
  Fixture f;
  auto gate = std::make_shared<std::atomic<bool>>(false);
  auto sid = f.rt->open_stream(f.wid, [gate](std::string &out, size_t, bool &last, const CancelToken &c) {
    while (!gate->load() && !c.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    out = "z";
    last = true;
    return true;
  });
  int t = fake::request(f.w, "GET", stream_url(*sid, 0, 0));
  CHECK(!fake::response(t));
  gate->store(true);
  CHECK(fake::settle([&] { return fake::response(t).has_value(); }));
  CHECK(fake::response(t)->body == "z");
}

TEST(window_close_drops_everything) {
  Fixture f;
  fake::send(f.w, R"({"k":"call","id":1,"op":"t.park"})");
  fake::request(f.w, "POST", call_url(R"({"k":"call","id":2,"op":"t.park"})"), "");
  auto sid = f.rt->open_stream(f.wid, counting_producer(100, 10));
  CHECK(sid.has_value());
  fake::close(f.w);  // the fake aborts if the core touches a dropped handle
  for (auto &p : f.parked) p.respond(Result::ok());
  CHECK_EQ(f.rt->stats().late_dropped, 2u);
  CHECK_EQ(f.rt->stats().windows_alive, 0u);
  CHECK_EQ(fake::quit_code(), 0);
  fake::settle([] { return false; }, 20);
  CHECK_EQ(fake::timers_pending(), 0u);
}

TEST(new_document_cancels) {
  Fixture f;
  int t = fake::send(f.w, R"({"k":"call","id":1,"op":"t.park"})");
  auto sid = f.rt->open_stream(f.wid, counting_producer(100, 10));
  fake::new_document(f.w);
  CHECK(contains(fake::reply(t).value_or(""), "E_CANCELLED"));
  CHECK(fake::response(fake::request(f.w, "GET", stream_url(*sid, 0, 0)))->status == 404);
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
  // The window keeps working after the reload.
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"t.echo"})"), R"("ok":true)"));
}

// Property: under random interleavings every call is answered exactly once
// (the fake PAL aborts on double answers) and nothing leaks.
TEST(random_interleavings) {
  for (unsigned seed = 1; seed <= 30; seed++) {
    Limits lim;
    lim.inflight_calls = 16;
    Fixture f(lim);
    std::mt19937 rng(seed);
    std::vector<int> tickets;
    int next_id = 0;
    for (int step = 0; step < 300; step++) {
      switch (rng() % 7) {
        case 0:
        case 1: {
          static const char *ops[] = {"t.echo", "t.park", "t.work", "t.fail", "t.twice", "t.missing"};
          std::string op = ops[rng() % 6];
          int id = next_id++ % 40;  // reuse ids to hit duplicates
          std::string extra = rng() % 3 == 0 ? ",\"timeoutMs\":" + std::to_string(1 + rng() % 100) : "";
          tickets.push_back(fake::send(f.w, "{\"k\":\"call\",\"id\":" + std::to_string(id) + ",\"op\":\"" + op +
                                                "\"" + extra + "}"));
          break;
        }
        case 2:
          fake::send(f.w, "{\"k\":\"cancel\",\"id\":" + std::to_string(rng() % 40) + "}");
          break;
        case 3:
          if (!f.parked.empty()) {
            size_t i = rng() % f.parked.size();
            f.parked[i].respond(Result::ok());
          }
          break;
        case 4:
          fake::advance(rng() % 50);
          break;
        case 5:
          fake::drain_once(0);
          break;
        case 6:
          if (rng() % 20 == 0) fake::new_document(f.w);
          break;
      }
    }
    fake::advance(60000);
    CHECK(fake::settle([&] {
      for (int t : tickets)
        if (!fake::reply(t)) return false;
      return true;
    }));
    CHECK_EQ(f.rt->stats().calls_alive, 0u);
    CHECK_EQ(fake::timers_pending(), 0u);
    CHECK_EQ(fake::replies_pending(), 0u);
  }
}


TEST(window_labels) {
  Fixture f;
  auto info = f.rt->window_info(f.wid);
  CHECK(info && info->label == "main");
  WindowOptions o;
  o.label = "main";
  CHECK(!f.rt->open_window(o));  // duplicate
  o.label = "a b";
  CHECK(!f.rt->open_window(o));  // bad format
  o.label = "editor-1";
  auto id = f.rt->open_window(o);
  CHECK(id.has_value());
  CHECK(f.rt->window_by_label("editor-1") == id);
  CHECK_EQ(f.rt->windows().size(), size_t(2));
  auto auto_id = f.rt->open_window({});
  auto auto_info = auto_id ? f.rt->window_info(*auto_id) : std::nullopt;
  CHECK(auto_info && auto_info->label == "window-" + std::to_string(*auto_id));
  CHECK(f.rt->set_window_title(*id, "T"));
  CHECK(f.rt->set_window_size(*id, 300, 200));
  CHECK(f.rt->focus_window(*id));
  info = f.rt->window_info(*id);
  CHECK(info && info->title == "T" && info->width == 300 && info->height == 200 && info->visible);
  CHECK(!f.rt->set_window_title(9999, "x"));
  // Visibility: opened hidden, shown, hidden again, shown by focus.
  WindowOptions h;
  h.label = "hidden-1";
  h.visible = false;
  auto hid = f.rt->open_window(h);
  CHECK(hid.has_value());
  tureen_window *hw = fake::window(3);  // main, editor-1, the automatic label, hidden-1
  CHECK(hw && !fake::visible(hw));
  CHECK(!f.rt->window_info(*hid)->visible);
  CHECK(f.rt->set_window_visible(*hid, true));
  CHECK(fake::visible(hw) && f.rt->window_info(*hid)->visible);
  CHECK(f.rt->set_window_visible(*hid, false));
  CHECK(!fake::visible(hw) && !f.rt->window_info(*hid)->visible);
  CHECK(f.rt->focus_window(*hid));
  CHECK(fake::visible(hw) && f.rt->window_info(*hid)->visible);
  CHECK(!f.rt->set_window_visible(9999, true));
}

namespace {
policy::Policy policy_from(const char *caps) {
  std::string error;
  policy::Policy p;
  auto c = policy::parse_capabilities(json::parse(caps).value, error);
  if (!c) std::fprintf(stderr, "capabilities: %s\n", error.c_str());
  if (c) p.capabilities = *c;
  return p;
}
}  // namespace

TEST(spec_ops_need_a_policy) {
  Fixture f;
  f.rt->register_op("window.setTitle", {}, [](Request &r) { r.responder.respond(Result::ok()); });
  // No policy: denied, with only the brief details outside dev mode.
  std::string r = f.call(R"({"k":"call","id":1,"op":"window.setTitle","args":{"title":"x"}})");
  CHECK(contains(r, "E_PERMISSION_DENIED"));
  CHECK(contains(r, R"("reason":"no-capability")"));
  CHECK(!contains(r, "trace"));
  CHECK_EQ(f.rt->stats().denied, uint64_t(1));
  // App commands without a spec need no permission.
  CHECK(contains(f.call(R"({"k":"call","id":2,"op":"t.echo"})"), R"("ok":true)"));
}

TEST(policy_enforcement_order) {
  Fixture f;
  int handled = 0;
  f.rt->register_op("window.setTitle", {}, [&](Request &r) {
    handled++;
    r.responder.respond(Result::ok());
  });
  f.rt->set_policy(policy_from(R"([{"id":"c","windows":["main"],"permissions":["window:modify"],
                                    "scopes":{"window":{"allow":["main"]}}}])"));
  f.rt->set_dev_mode(true);
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"window.setTitle","args":{"title":"x"}})"), R"("ok":true)"));
  CHECK_EQ(handled, 1);
  // Validation runs after the permission check and before the handler.
  std::string r = f.call(R"({"k":"call","id":2,"op":"window.setTitle","args":{"title":7}})");
  CHECK(contains(r, "E_INVALID_ARGUMENT") && contains(r, "params.title"));
  // Scope: another window's label is not allowed; dev mode adds the trace.
  r = f.call(R"({"k":"call","id":3,"op":"window.setTitle","args":{"title":"x","label":"other"}})");
  CHECK(contains(r, R"("reason":"scope-not-allowed")") && contains(r, "trace"));
  CHECK_EQ(handled, 1);
  // A permission denial does not reveal whether the arguments were valid.
  f.rt->set_policy(policy::Policy{});
  r = f.call(R"({"k":"call","id":4,"op":"window.setTitle","args":{"title":7}})");
  CHECK(contains(r, "E_PERMISSION_DENIED"));
}

TEST(scope_defaults_to_caller) {
  Fixture f;
  f.rt->register_op("window.focus", {}, [](Request &r) { r.responder.respond(Result::ok()); });
  // Grants window:modify only for labels "editor-*": the main window may not
  // act on itself by leaving out the label.
  f.rt->set_policy(policy_from(R"([{"id":"c","windows":["*"],"permissions":["window:modify"],
                                    "scopes":{"window":{"allow":["editor-*"]}}}])"));
  CHECK(contains(f.call(R"({"k":"call","id":1,"op":"window.focus"})"), "scope-not-allowed"));
  CHECK(contains(f.call(R"({"k":"call","id":2,"op":"window.focus","args":{"label":"editor-2"}})"), R"("ok":true)"));
}

TEST(dev_origin) {
  Fixture f;
  const char *msg = R"({"k":"call","id":1,"op":"t.echo"})";
  // Not accepted until a dev origin is set.
  CHECK(contains(fake::reply(fake::send(f.w, msg, "http://127.0.0.1:5173")).value_or(""), "E_PERMISSION_DENIED"));
  CHECK(!f.rt->set_dev_origin("http://example.com:80"));
  CHECK(!f.rt->set_dev_origin("https://127.0.0.1:5173"));
  CHECK(!f.rt->set_dev_origin("http://127.0.0.1"));
  CHECK(!f.rt->set_dev_origin("http://127.0.0.1:5173/x"));
  CHECK(!f.rt->set_dev_origin("http://127.0.0.1.evil:1"));
  CHECK(f.rt->set_dev_origin("http://127.0.0.1:5173"));
  CHECK(contains(f.call(R"({"k":"call","id":2,"op":"t.echo"})"), "\"ok\":true"));
  int t = fake::send(f.w, R"({"k":"call","id":3,"op":"t.echo"})", "http://127.0.0.1:5173");
  fake::settle([&] { return fake::reply(t).has_value(); });
  CHECK(contains(fake::reply(t).value_or(""), "\"ok\":true"));
  CHECK(contains(fake::reply(fake::send(f.w, msg, "http://127.0.0.1:5174")).value_or(""), "E_PERMISSION_DENIED"));
  CHECK(fake::navigate_allowed(f.w, "http://127.0.0.1:5173/src/main.js"));
  CHECK(!fake::navigate_allowed(f.w, "http://127.0.0.1:51730/"));
  CHECK(!fake::navigate_allowed(f.w, "http://127.0.0.1:5173.evil/"));
}

TEST(dev_eval_and_snapshot) {
  Fixture f;
  CHECK(f.rt->eval_in_window(f.wid, "1+1"));
  CHECK(!f.rt->eval_in_window(f.wid + 100, "1+1"));
  std::string png;
  CHECK(f.rt->snapshot_window(f.wid, [&](bool ok, std::string p) { png = ok ? p : "fail"; }));
  CHECK(png.substr(1, 3) == "PNG");
  CHECK(!f.rt->snapshot_window(f.wid + 100, [](bool, std::string) {}));
}

TEST_MAIN
