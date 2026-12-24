// Runtime core against the fake PAL: envelope validation, cancellation,
// timeouts, limits, byte channel, assets, events, streams and lifecycle.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string_view>
#include <thread>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#include "check.h"
#include "fake_pal.h"
#include "grant_store.h"
#include "window_state.h"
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

TEST(dev_http_pending_requests_answered_when_window_closes) {
  Fixture f;
  bool call_done = false, stream_done = false;
  int call_status = 0, stream_status = 0;
  std::string call_body, stream_body;
  std::string env = R"({"k":"call","id":1,"op":"t.park"})";
  f.rt->handle_dev_http(f.wid, "POST", call_url(env), "", "",
                        [&](int status, const std::string &, const std::string &body) {
                          call_status = status;
                          call_body = body;
                          call_done = true;
                        });
  CHECK(!call_done);
  // A stream pull waiting for the producer is also a pending dev response.
  auto gate = std::make_shared<std::atomic<bool>>(false);
  auto sid = f.rt->open_stream(f.wid, [gate](std::string &out, size_t, bool &last, const CancelToken &c) {
    while (!gate->load() && !c.cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    out = "z";
    last = true;
    return true;
  });
  CHECK(sid.has_value());
  f.rt->handle_dev_http(f.wid, "GET", stream_url(*sid, 0, 0), "", "",
                        [&](int status, const std::string &, const std::string &body) {
                          stream_status = status;
                          stream_body = body;
                          stream_done = true;
                        });
  CHECK(!stream_done);
  f.rt->close_window(f.wid);
  CHECK(call_done && call_status == 410 && contains(call_body, "window closed"));
  CHECK(stream_done && stream_status == 410 && contains(stream_body, "window closed"));
  for (auto &p : f.parked) p.respond(Result::ok());
  CHECK_EQ(f.rt->stats().late_dropped, 1u);
  CHECK_EQ(f.rt->stats().windows_alive, 0u);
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

TEST(private_paths_deny_scopes) {
  Fixture f;
  f.rt->set_policy(policy_from(R"([{"id":"fs","windows":["*"],"permissions":["fs:read","fs:write"],
                                    "scopes":{"fs":{"allow":["/data/**"]}}}])"));
  f.rt->add_private_path("/data/private");
  auto check = [&](const char *p) { return f.rt->check_scope(f.wid, "fs:read", "fs", "path", p); };
  auto d = check("/data/private/state.json");
  CHECK(!d.allowed);
  CHECK_EQ(d.reason, std::string(policy::reason::kReservedPath));
  CHECK(!check("/data/private").allowed);
  CHECK(!check("/data/private/nested/dir").allowed);
  CHECK(check("/data/private-other/state.json").allowed);  // not below the private path
  CHECK(check("/data/public/state.json").allowed);
  // A recursive write on an ancestor would remove the private tree.
  CHECK(!f.rt->check_scope(f.wid, "fs:write", "fs", "path", "/data", true).allowed);
  CHECK(f.rt->check_scope(f.wid, "fs:write", "fs", "path", "/data/public", true).allowed);
  // Other scope kinds and values are not affected.
  CHECK(f.rt->check_scope(f.wid, "fs:read", "fs", "value", "/data/private").allowed);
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

TEST(discarded_main_task_releases_captures_without_running) {
  fake::reset();
  auto value = std::make_shared<int>(0);
  std::weak_ptr<int> weak = value;
  bool ran = false;
  CHECK(!Runtime::post_main({}));
  CHECK(Runtime::post_main([value, &ran] { ++*value; ran = true; }));
  value.reset();
  CHECK(!weak.expired());
  fake::reset();
  CHECK(weak.expired());
  fake::drain_once(0);
  CHECK(!ran);
}

TEST(snapshot_rejects_replayed_completions) {
  Fixture f;
  int delivered = 0;
  auto done = [&](bool ok, std::string) { if (ok) ++delivered; };
  CHECK(f.rt->snapshot_window(f.wid, done));
  auto old = fake::last_snapshot_completion();
  CHECK(old);
  CHECK(f.rt->snapshot_window(f.wid, done));
  old();
  fake::last_snapshot_completion()();
  CHECK_EQ(delivered, 2);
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

namespace {

namespace fsys = std::filesystem;

struct TempDir {
  fsys::path path;
  TempDir() {
#if defined(_WIN32)
    std::random_device rd;
    for (int i = 0; i < 100; i++) {
      fsys::path t = fsys::temp_directory_path() / ("tureen-asset-" + std::to_string(rd()));
      std::error_code ec;
      if (fsys::create_directory(t, ec)) {
        auto real = fsys::canonical(t, ec);
        path = ec ? t : real;
        return;
      }
    }
#else
    std::string name = (fsys::temp_directory_path() / "tureen-asset-XXXXXX").string();
    char *made = mkdtemp(name.data());
    if (made) {
      // Resolve /var -> /private/var on macOS: the scope engine checks the
      // resolved path, and the test must grant that same path.
      std::error_code ec;
      auto real = fsys::canonical(made, ec);
      path = ec ? fsys::path(made) : real;
    }
#endif
  }
  ~TempDir() {
    std::error_code ec;
    fsys::remove_all(path, ec);
  }
  std::string str() const { return path.generic_u8string(); }
  std::string file(const char *name) const { return (path / name).u8string(); }
};

void write_text(const fsys::path &p, const std::string &data) {
  fsys::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

// encodeURIComponent, as sdk/api/src/core.ts assetUrl() formats the path.
std::string pct(std::string_view s) {
  static const char *hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                c == '.' || c == '!' || c == '~' || c == '*' || c == '\'' || c == '(' || c == ')';
    if (keep) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 15]);
    }
  }
  return out;
}

// The URL that convertFileSrc(path) returns under the Tauri shim:
// assetUrl(path) is tureen://app/__tureen/file?path=<encodeURIComponent(path)>.
std::string asset_url(const std::string &path) {
  return "tureen://app/__tureen/file?path=" + pct(path);
}

policy::Policy fs_read_tree(const std::string &root) {
  policy::Policy p;
  policy::Capability c;
  c.id = "asset-test";
  c.windows = {"*"};
  c.permissions = {"fs:read"};
  c.scopes["fs"].allow.push_back(root + "/**");
  p.capabilities.push_back(std::move(c));
  return p;
}

fake::Response asset_request(Fixture &f, const std::string &path, const std::string &range = {},
                             const char *method = "GET") {
  int t = fake::request(f.w, method, asset_url(path), "", true, range.empty() ? "" : "Range: " + range + "\n");
  auto r = fake::response(t);
  return r ? *r : fake::Response{};
}

bool header_is(const std::string &headers, const std::string &line) { return headers.find(line) != std::string::npos; }

}  // namespace

TEST(asset_file_get_head_and_mime) {
  TempDir dir;
  write_text(dir.path / "clip.txt", "0123456789");
  write_text(dir.path / "blob.unknown", "xyz");
  Fixture f;
  f.rt->set_policy(fs_read_tree(dir.str()));

  auto r = asset_request(f, dir.file("clip.txt"));
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.mime, std::string("text/plain"));
  CHECK_EQ(r.body, std::string("0123456789"));
  CHECK(header_is(r.headers, "Accept-Ranges: bytes"));
  CHECK(header_is(r.headers, "Content-Length: 10"));
  CHECK(header_is(r.headers, "X-Content-Type-Options: nosniff"));

  // An unknown extension is application/octet-stream.
  r = asset_request(f, dir.file("blob.unknown"));
  CHECK(r.status == 200 && r.mime == "application/octet-stream" && r.body == "xyz");

  // HEAD has the representation headers and no body.
  r = asset_request(f, dir.file("clip.txt"), {}, "HEAD");
  CHECK(r.status == 200 && r.body.empty());
  CHECK(header_is(r.headers, "Content-Length: 10"));
  CHECK(header_is(r.headers, "Accept-Ranges: bytes"));

  // The default CSP keeps the same-origin media and image sources.
  std::string csp = Runtime::default_csp();
  CHECK(contains(csp, "media-src 'self'"));
  CHECK(contains(csp, "img-src 'self'"));
}

TEST(asset_file_ranges) {
  TempDir dir;
  write_text(dir.path / "clip.txt", "0123456789");
  Fixture f;
  f.rt->set_policy(fs_read_tree(dir.str()));

  auto r = asset_request(f, dir.file("clip.txt"), "bytes=2-5");
  CHECK(r.status == 206 && r.body == "2345");
  CHECK(header_is(r.headers, "Content-Range: bytes 2-5/10"));
  CHECK(header_is(r.headers, "Content-Length: 4"));
  CHECK(header_is(r.headers, "Accept-Ranges: bytes"));

  r = asset_request(f, dir.file("clip.txt"), "bytes=7-");
  CHECK(r.status == 206 && r.body == "789");
  CHECK(header_is(r.headers, "Content-Range: bytes 7-9/10"));

  r = asset_request(f, dir.file("clip.txt"), "bytes=-3");
  CHECK(r.status == 206 && r.body == "789");
  CHECK(header_is(r.headers, "Content-Range: bytes 7-9/10"));

  // An end past EOF is clamped.
  r = asset_request(f, dir.file("clip.txt"), "bytes=8-100");
  CHECK(r.status == 206 && r.body == "89");
  CHECK(header_is(r.headers, "Content-Range: bytes 8-9/10"));

  // A range unit is case-insensitive.
  r = asset_request(f, dir.file("clip.txt"), "Bytes=0-0");
  CHECK(r.status == 206 && r.body == "0");

  // Unsatisfiable ranges, including a zero-length suffix.
  for (const char *range : {"bytes=20-", "bytes=-0", "bytes=10-12"}) {
    r = asset_request(f, dir.file("clip.txt"), range);
    if (r.status != 416) std::fprintf(stderr, "range %s: got %d\n", range, r.status);
    CHECK(r.status == 416);
    CHECK(header_is(r.headers, "Content-Range: bytes */10"));
  }

  // Multiple ranges are ignored; the client gets the whole file.
  r = asset_request(f, dir.file("clip.txt"), "bytes=0-1,3-4");
  CHECK(r.status == 200 && r.body == "0123456789");

  // HEAD with a range carries the range headers and no body.
  r = asset_request(f, dir.file("clip.txt"), "bytes=2-5", "HEAD");
  CHECK(r.status == 206 && r.body.empty());
  CHECK(header_is(r.headers, "Content-Range: bytes 2-5/10"));
  CHECK(header_is(r.headers, "Content-Length: 4"));
}

TEST(asset_file_large_file_streams) {
  TempDir dir;
  const uint64_t size = (16ull << 20) + 64;
  std::string data(static_cast<size_t>(size), 'x');
  data.replace(data.size() - 4, 4, "TAIL");
  write_text(dir.path / "large.bin", data);
  Fixture f;
  f.rt->set_policy(fs_read_tree(dir.str()));

  // A rangeless response above 16 MiB is a 200 streamed from the file.
  auto r = asset_request(f, dir.file("large.bin"));
  CHECK_EQ(r.status, 200);
  CHECK(r.streamed);
  CHECK_EQ(r.body.size(), size_t(size));
  CHECK(r.body.compare(r.body.size() - 4, 4, "TAIL") == 0);
  CHECK(header_is(r.headers, "Content-Length: " + std::to_string(size)));
  CHECK(header_is(r.headers, "Accept-Ranges: bytes"));
  CHECK(!header_is(r.headers, "Content-Range"));

  // A seek at the end reads exactly the requested bytes.
  r = asset_request(f, dir.file("large.bin"),
                    "bytes=" + std::to_string(size - 4) + "-" + std::to_string(size - 1));
  CHECK(r.status == 206 && r.body == "TAIL");
  CHECK(header_is(r.headers,
                  "Content-Range: bytes " + std::to_string(size - 4) + "-" + std::to_string(size - 1) + "/" +
                      std::to_string(size)));

  // An open-ended range is streamed whole, not shortened to 16 MiB.
  r = asset_request(f, dir.file("large.bin"), "bytes=0-");
  CHECK_EQ(r.status, 206);
  CHECK(r.streamed);
  CHECK_EQ(r.body.size(), size_t(size));
  CHECK(header_is(r.headers, "Content-Range: bytes 0-" + std::to_string(size - 1) + "/" + std::to_string(size)));
  CHECK(header_is(r.headers, "Content-Length: " + std::to_string(size)));

  // HEAD reports the full representation and sends no body.
  r = asset_request(f, dir.file("large.bin"), {}, "HEAD");
  CHECK(r.status == 200 && r.body.empty());
  CHECK(header_is(r.headers, "Content-Length: " + std::to_string(size)));
}

TEST(asset_file_denials) {
  TempDir dir;
  write_text(dir.path / "clip.txt", "data");
  Fixture f;
  f.rt->set_policy(fs_read_tree(dir.str()));

  // Outside the granted tree.
  auto r = asset_request(f, (dir.path.parent_path() / "outside.txt").u8string());
  CHECK_EQ(r.status, 403);

  // A directory inside the granted tree is rejected as non-regular.
  std::error_code ec;
  fsys::create_directories(dir.path / "folder", ec);
  r = asset_request(f, dir.file("folder"));
  CHECK_EQ(r.status, 404);

  // Missing inside the tree.
  r = asset_request(f, dir.file("missing.txt"));
  CHECK_EQ(r.status, 404);

  // Relative paths and ".." never reach the file system.
  CHECK_EQ(asset_request(f, "relative.txt").status, 403);
  CHECK_EQ(asset_request(f, dir.path.u8string() + "/../outside.txt").status, 403);

  // Missing parameter, empty parameter and a non-GET/HEAD method.
  CHECK_EQ(fake::response(fake::request(f.w, "GET", "tureen://app/__tureen/file"))->status, 400);
  CHECK_EQ(fake::response(fake::request(f.w, "GET", asset_url("")))->status, 400);
  CHECK_EQ(asset_request(f, dir.file("clip.txt"), {}, "POST").status, 405);

#if !defined(_WIN32)
  // A backslash is a separator for the policy but a file name byte on POSIX.
  CHECK_EQ(asset_request(f, dir.path.u8string() + "/a\\b").status, 404);
#endif
}

TEST(asset_file_grants_and_symlinks) {
  TempDir dir;
  write_text(dir.path / "picked.txt", "picked");
  write_text(dir.path / "allowed" / "real.txt", "real");
  Fixture f;
  // fs:read is granted only below allowed/, so a pick needs a session grant.
  f.rt->set_policy(fs_read_tree(dir.path.generic_u8string() + "/allowed"));

  auto r = asset_request(f, dir.file("picked.txt"));
  CHECK_EQ(r.status, 403);

  uint64_t grant = f.rt->add_session_grant(f.wid, "fs:read", "fs", dir.file("picked.txt"), false);
  CHECK(grant != 0);
  r = asset_request(f, dir.file("picked.txt"));
  CHECK(r.status == 200 && r.body == "picked");

  CHECK(f.rt->revoke_session_grant(f.wid, grant));
  CHECK_EQ(asset_request(f, dir.file("picked.txt")).status, 403);

#if !defined(_WIN32)
  fsys::create_symlink(dir.path / "allowed" / "real.txt", dir.path / "allowed" / "link-in");
  r = asset_request(f, dir.file("allowed/link-in"));
  CHECK(r.status == 200 && r.body == "real");

  // The raw path is inside the grant; the resolved target is not.
  fsys::create_symlink(dir.path / "picked.txt", dir.path / "allowed" / "link-out");
  CHECK_EQ(asset_request(f, dir.file("allowed/link-out")).status, 403);

  // A dangling link resolves inside the tree and then fails to open.
  fsys::create_symlink(dir.path / "allowed" / "gone.txt", dir.path / "allowed" / "dangling");
  CHECK_EQ(asset_request(f, dir.file("allowed/dangling")).status, 404);
#endif
  // The open itself is handle-relative with O_NOFOLLOW: a link swapped in
  // between the two policy checks makes the open fail instead of following
  // it. That race cannot be forced deterministically from this test.
}

TEST(asset_url_from_convert_file_src_is_accepted) {
  // sdk/api/src/core.ts assetUrl() returns exactly asset_url(): the shim's
  // convertFileSrc(path) hands that string to <img>, <video> or fetch.
  TempDir dir;
  write_text(dir.path / "a b#c.txt", "spaced");
  write_text(dir.path / "sub" / "clip.mp4", "mp4");
  Fixture f;
  f.rt->set_policy(fs_read_tree(dir.str()));

  std::string spaced = dir.file("a b#c.txt");
  std::string url = asset_url(spaced);
  CHECK(url.find(' ') == std::string::npos);
  CHECK(url.find('#') == std::string::npos);
  CHECK(url.find("%20") != std::string::npos);
  CHECK(url.find("%23") != std::string::npos);

  auto r = asset_request(f, spaced);
  CHECK(r.status == 200 && r.body == "spaced");
  r = asset_request(f, dir.file("sub/clip.mp4"));
  CHECK(r.status == 200 && r.mime == "video/mp4" && r.body == "mp4");
}

TEST(grants_file_parse) {
  const std::string app = "dev.tureen.test";
  auto quote = [](const std::string &s) { return json::write(json::Value::string(s)); };
  auto file = [&](const std::string &windows) {
    return R"({"version":1,"app":)" + quote(app) + R"(,"windows":)" + windows + "}";
  };
  auto parse = [&](const std::string &text, std::vector<grants::Entry> &out) {
    std::string why;
    bool ok = grants::parse(text, app, out, why);
    return std::make_pair(ok, why);
  };
  std::vector<grants::Entry> out;

  // A valid file maps access to the fs permission and normalizes the path.
  CHECK(parse(file(R"({"main":[{"id":1,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":5},
                             {"id":2,"path":"/tmp/b","access":"fs:write","recursive":true,"addedAt":6}]})"),
              out)
            .first);
  CHECK_EQ(out.size(), 2u);
  if (out.size() == 2) {
    CHECK_EQ(out[0].label, std::string("main"));
    CHECK_EQ(out[0].permission, std::string("fs:read"));
    CHECK_EQ(out[0].value, std::string("/tmp/a"));
    CHECK(!out[0].tree);
    CHECK_EQ(out[0].added_at, 5);
    CHECK_EQ(out[1].permission, std::string("fs:write"));
    CHECK(out[1].tree);
  }
  // The serializer's output parses back.
  std::string written = grants::serialize(out, app);
  std::vector<grants::Entry> again;
  CHECK(parse(written, again).first);
  CHECK_EQ(again.size(), 2u);
  CHECK(grants::serialize(again, app) == written);

  // Wrong app id, version, shape and unknown keys fail the whole file.
  CHECK(!parse(R"({"version":1,"app":"other","windows":{}})", out).first);
  CHECK(!parse(R"({"version":2,"app":)" + quote(app) + R"(,"windows":{}})", out).first);
  CHECK(!parse(R"({"version":1,"app":)" + quote(app) + R"(,"windows":{},"extra":1})", out).first);
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":1,"x":1}]})"),
               out)
             .first);
  // Values outside the shape.
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"relative","access":"fs:read","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"/tmp/../etc","access":"fs:read","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"/tmp/a","access":"execute","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"main":[{"id":0,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":-1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"bad label!":[{"id":1,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  // Duplicate ids and duplicate grants are refused, not merged.
  CHECK(!parse(file(R"({"main":[{"id":7,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":1},
                                {"id":7,"path":"/tmp/b","access":"fs:read","recursive":false,"addedAt":1}]})"),
               out)
             .first);
  CHECK(!parse(file(R"({"main":[{"id":1,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":1},
                                {"id":2,"path":"/tmp/a","access":"fs:read","recursive":false,"addedAt":2}]})"),
               out)
             .first);
  // The cap and the 1 MiB cap.
  std::string many;
  for (int i = 0; i < 1025; i++)
    many += std::string(i ? "," : "") + R"({"id":)" + std::to_string(i + 1) + R"(,"path":"/tmp/f)" +
            std::to_string(i) + R"(","access":"fs:read","recursive":false,"addedAt":1})";
  CHECK(!parse(file("{\"main\":[" + many + "]}"), out).first);
  CHECK(!parse(std::string((1u << 20) + 1, 'x'), out).first);
  CHECK(!parse("not json", out).first);
  CHECK(out.empty());
}

// P5a: the window state file is page-writable, so every field is validated
// and a malformed entry is dropped instead of trusted.
TEST(window_state_file_parse) {
  std::map<std::string, winstate::Entry> out;
  std::vector<std::string> ignored;
  std::string why;
  auto parse = [&](const std::string &text) { return winstate::parse(text, out, ignored, why); };
  auto file = [](const std::string &windows) { return "{\"version\":1,\"windows\":" + windows + "}"; };

  std::string full =
      R"({"main":{"x":10,"y":20,"width":800,"height":600,"maximized":false,)"
      R"("visible":true,"fullscreen":false,"decorations":true}})";
  CHECK(parse(file(full)));
  CHECK(ignored.empty() && why.empty());
  CHECK_EQ(out.size(), size_t(1));
  if (out.count("main")) {
    CHECK(out["main"].geometry);
    CHECK_EQ(out["main"].x, 10);
    CHECK_EQ(out["main"].y, 20);
    CHECK_EQ(out["main"].width, 800);
    CHECK_EQ(out["main"].height, 600);
    CHECK(!out["main"].maximized);
    CHECK(out["main"].visible == std::optional<bool>(true));
    CHECK(out["main"].fullscreen == std::optional<bool>(false));
    CHECK(out["main"].decorations == std::optional<bool>(true));
  }
  // Optional platform fields may be absent.
  std::string minimal = R"({"main":{"x":0,"y":0,"width":100,"height":100}})";
  CHECK(parse(file(minimal)));
  CHECK(ignored.empty());
  CHECK(out.count("main") && !out["main"].visible && !out["main"].fullscreen && !out["main"].decorations);
  // The serializer round-trips and keeps the optional fields it has.
  std::string written = winstate::serialize(out);
  CHECK(parse(written));
  CHECK(winstate::serialize(out) == written);

  // Malformed entries are dropped one by one, not the file.
  std::string mixed =
      R"({"main":{"x":0,"y":0,"width":100,"height":100},)"
      R"("bad":{"x":0,"y":0,"width":50,"height":100},)"
      R"("other":{"x":0,"y":0,"width":100,"height":100,"extra":1},)"
      R"("third":{"x":0,"y":0,"width":100,"height":100,"maximized":"yes"},)"
      R"("fourth":{"x":0,"y":0,"width":100},)"
      R"("fifth":{"x":0,"y":0,"width":20000,"height":100},)"
      R"("sixth":{"x":-2000000,"y":0,"width":100,"height":100},)"
      R"("bad label!":{"x":0,"y":0,"width":100,"height":100},)"
      R"("seventh":{}})";
  CHECK(parse(file(mixed)));
  CHECK_EQ(ignored.size(), size_t(8));
  CHECK_EQ(out.size(), size_t(1));
  CHECK(out.count("main"));

  // A damaged top level or another version ignores the whole file.
  CHECK(!parse(R"({"version":2,"windows":{}})"));
  CHECK(!parse(R"({"version":1,"windows":{},"extra":1})"));
  CHECK(!parse(R"({"version":1})"));
  CHECK(!parse("not json"));
  CHECK(!parse(std::string((1u << 20) + 1, 'x')));
  CHECK(out.empty());

  // The flat keys of the format are stable for a page that reads it.
  std::map<std::string, winstate::Entry> one;
  winstate::Entry e;
  e.geometry = true;
  e.x = -5;
  e.y = 7;
  e.width = 1024;
  e.height = 768;
  e.maximized = true;
  e.visible = false;
  one["main"] = e;
  std::string text = winstate::serialize(one);
  CHECK(text.find(R"("version":1)") != std::string::npos);
  CHECK(text.find(R"("main":{"x":-5,"y":7,"width":1024,"height":768)") != std::string::npos);
  CHECK(text.find(R"("maximized":true)") != std::string::npos);
  CHECK(text.find(R"("visible":false)") != std::string::npos);
}

TEST(late_response_after_runtime_is_gone) {
  fake::reset();
  Responder reply;
  auto rt = std::make_unique<Runtime>();
  rt->register_op("t.park", {}, [&reply](Request &r) { reply = r.responder; });
  CHECK(rt->init() == TUREEN_OK);
  CHECK(rt->open_window({}).has_value());
  auto retained = rt->lifetime().lock();
  CHECK(retained != nullptr);
  int ticket = fake::send(fake::window(0), R"({"k":"call","id":1,"op":"t.park"})");
  CHECK(reply.valid());
  CHECK(!reply.cancelled());
  std::thread([reply] { reply.respond(Result::ok()); }).join();
  rt.reset();
  CHECK(reply.cancelled());
  reply.respond(Result::ok());
  std::thread([reply] { reply.respond(Result::ok()); }).join();
  fake::drain_once(1);
  CHECK(!fake::reply(ticket));
  fake::reset();
}

TEST(late_response_from_thread_after_window_closed) {
  Fixture f;
  fake::send(f.w, R"({"k":"call","id":1,"op":"t.park"})");
  CHECK_EQ(f.parked.size(), 1u);
  if (f.parked.empty()) return;
  fake::close(f.w);
  CHECK(f.parked.front().cancelled());
  std::thread([reply = f.parked.front()] { reply.respond(Result::ok()); }).join();
  CHECK(fake::settle([&] { return f.rt->stats().late_dropped == 1; }, 1000));
  CHECK_EQ(f.rt->stats().calls_alive, 0u);
}

TEST_MAIN
