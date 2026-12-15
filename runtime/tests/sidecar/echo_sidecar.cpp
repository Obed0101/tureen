// Reference test sidecar for the protocol, lifecycle and stream tests.
// Speaks Tureen Sidecar Protocol 1 over stdin/stdout (no text translation).
// Actions are selected by echo.call args.action: ok (default), hang, crash,
// badresult, protocol, event, eventAfter.
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <deque>
#include <map>
#include <thread>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "json.h"
#include "sidecar_protocol.h"

using namespace tureen;
using namespace tureen::sidecar;

namespace {

#if defined(_WIN32)
int g_in = 0, g_out = 1;
#else
int g_in = 0, g_out = 1;
#endif

bool read_all(void *buf, size_t n) {
  auto *p = static_cast<char *>(buf);
  while (n) {
#if defined(_WIN32)
    DWORD got = 0;
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), p, static_cast<DWORD>(n), &got, nullptr) || got == 0) return false;
#else
    ssize_t r = ::read(g_in, p, n);
    if (r <= 0) {
      if (r < 0 && errno == EINTR) continue;
      return false;
    }
    size_t got = static_cast<size_t>(r);
#endif
    p += got;
    n -= got;
  }
  return true;
}

bool write_all(const std::string &s) {
  size_t off = 0;
  while (off < s.size()) {
#if defined(_WIN32)
    DWORD wrote = 0;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s.data() + off, static_cast<DWORD>(s.size() - off), &wrote, nullptr) ||
        !wrote)
      return false;
#else
    ssize_t w = ::write(g_out, s.data() + off, s.size() - off);
    if (w <= 0) {
      if (w < 0 && errno == EINTR) continue;
      return false;
    }
    size_t wrote = static_cast<size_t>(w);
#endif
    off += wrote;
  }
  return true;
}

bool send_control(const json::Value &v) {
  return write_all(encode_frame(kKindControl, 0, 0, 0, json::write(v)));
}

bool send_binary(uint32_t stream, uint32_t seq, const std::string &data, bool last) {
  return write_all(encode_frame(kKindBinary, last ? kFlagLast : 0, stream, seq, data));
}

struct OutputStream {
  uint32_t id = 0;
  uint32_t seq = 0;
  uint32_t credit = 0;
  uint32_t window = 4;
  uint32_t chunk = 65536;
  int remaining = 0;
  int size = 0;
  int index = 0;
  std::string bytes_pending;
  size_t bytes_offset = 0;
  uint64_t result_call = 0;  // if non-zero: send result null after LAST
  uint64_t call_id = 0;      // owner call for events during streaming
  bool emit_events = false;
  bool event_after = false;
  int event_no = 1;
  bool closed = false;
};

struct Sidecar {
  std::map<uint32_t, OutputStream> outputs;
  std::map<uint32_t, std::string> inputs;
  std::map<uint32_t, uint32_t> input_last_seq;
  std::map<uint32_t, uint32_t> input_expected;
  std::map<uint64_t, std::string> hanging;
  std::map<uint64_t, std::string> hanging_ignore;
  json::Value welcome_msg;
  std::string hello_runtime;
  std::map<uint64_t, std::string> body_ops;  // call_id -> "reverse"/"bodylen"
  struct UploadState {
    uint64_t call_id = 0;
    uint32_t stream = 0;
    std::string mode = "sink";
    int64_t bytes = 0;
    int64_t chunks = 0;
    uint32_t checksum = 0;
    int64_t partial_bytes = 4096;
    bool result_sent = false;
    bool sent_stream_close = false;
    bool ack_received = false;
    bool delayed_credit = false;
  };
  std::map<uint64_t, UploadState> uploads;
  std::map<uint32_t, uint64_t> upload_stream_to_call;

  void pump(OutputStream &o) {
    while (!o.closed && o.credit > 0) {
      if (!o.bytes_pending.empty()) {
        bool done = o.bytes_offset >= o.bytes_pending.size();
        if (done) break;
        size_t n = std::min<size_t>(o.chunk, o.bytes_pending.size() - o.bytes_offset);
        bool last = o.bytes_offset + n >= o.bytes_pending.size();
        if (o.emit_events) send_stream_event(o.call_id, o.event_no++);
        if (!send_binary(o.id, o.seq++, o.bytes_pending.substr(o.bytes_offset, n), last)) std::exit(1);
        o.bytes_offset += n;
        o.credit--;
        if (last) {
          o.closed = true;
          uint64_t call = o.result_call;
          if (call) {
            json::Value r = json::Value::object();
            r.set("k", json::Value::string("result"));
            r.set("id", json::Value::number(static_cast<int64_t>(call)));
            r.set("ok", json::Value::boolean(true));
            r.set("value", json::Value());
            send_control(r);
          }
          return;
        }
      } else if (o.remaining > 0) {
        int n = o.size > 0 ? o.size : 8;
        std::string data(static_cast<size_t>(n), static_cast<char>('a' + (o.index % 26)));
        bool last = o.remaining == 1;
        if (o.emit_events) send_stream_event(o.call_id, o.event_no++);
        if (!send_binary(o.id, o.seq++, data, last)) std::exit(1);
        if (last && o.event_after) send_stream_event(o.call_id, 99);
        o.remaining--;
        o.index++;
        o.credit--;
        if (last) {
          o.closed = true;
          return;
        }
      } else {
        return;
      }
    }
  }

  void finish_body(uint64_t call_id) {
    const std::string &op = body_ops[call_id];
    std::string body = inputs[call_id];
    if (op == "bodylen") {
      json::Value val = json::Value::object();
      val.set("len", json::Value::number(static_cast<int64_t>(body.size())));
      json::Value r = json::Value::object();
      r.set("k", json::Value::string("result"));
      r.set("id", json::Value::number(static_cast<int64_t>(call_id)));
      r.set("ok", json::Value::boolean(true));
      r.set("value", std::move(val));
      send_control(r);
    } else {
      auto it = bytes_stream_for_call.find(call_id);
      if (it == bytes_stream_for_call.end()) return;
      std::string order = "ok";
      auto ait = call_args.find(call_id);
      if (ait != call_args.end() && ait->second.get("order") && ait->second.get("order")->is_string())
        order = ait->second.get("order")->text();
      if (order == "error") {
        send_error(call_id, "E_IO", "reverse failed");
        bytes_stream_for_call.erase(call_id);
        return;
      }
      if (order == "resultFirst") {
        send_ok(call_id, json::Value());
        bytes_stream_for_call.erase(call_id);
        return;
      }
      auto &o = outputs[it->second];
      o.bytes_pending.assign(body.rbegin(), body.rend());
      o.result_call = call_id;
      pump(o);
      bytes_stream_for_call.erase(call_id);
    }
  }

  std::map<uint64_t, uint32_t> bytes_stream_for_call;
  std::map<uint32_t, uint64_t> call_for_stream;
  std::map<uint64_t, json::Value> call_args;

  void send_error(uint64_t id, const char *code, const std::string &msg) {
    json::Value err = json::Value::object();
    err.set("code", json::Value::string(code));
    err.set("message", json::Value::string(msg));
    json::Value r = json::Value::object();
    r.set("k", json::Value::string("result"));
    r.set("id", json::Value::number(static_cast<int64_t>(id)));
    r.set("ok", json::Value::boolean(false));
    r.set("error", std::move(err));
    send_control(r);
  }

  void send_ok(uint64_t id, json::Value value) {
    json::Value r = json::Value::object();
    r.set("k", json::Value::string("result"));
    r.set("id", json::Value::number(static_cast<int64_t>(id)));
    r.set("ok", json::Value::boolean(true));
    if (!value.is_null()) r.set("value", std::move(value));
    send_control(r);
  }

  void send_stream_event(uint64_t id, int n) {
    json::Value p = json::Value::object();
    p.set("n", json::Value::number(n));
    json::Value e = json::Value::object();
    e.set("k", json::Value::string("event"));
    e.set("call", json::Value::number(static_cast<int64_t>(id)));
    e.set("name", json::Value::string("echo.progress"));
    e.set("payload", std::move(p));
    send_control(e);
  }

  void send_event_name(uint64_t id, const char *name, json::Value payload) {
    json::Value e = json::Value::object();
    e.set("k", json::Value::string("event"));
    e.set("call", json::Value::number(static_cast<int64_t>(id)));
    e.set("name", json::Value::string(name));
    e.set("payload", std::move(payload));
    send_control(e);
  }

  void send_event(uint64_t id, int n) {
    json::Value p = json::Value::object();
    p.set("n", json::Value::number(n));
    json::Value e = json::Value::object();
    e.set("k", json::Value::string("event"));
    e.set("call", json::Value::number(static_cast<int64_t>(id)));
    e.set("name", json::Value::string("echo.progress"));
    e.set("payload", std::move(p));
    send_control(e);
  }

  void send_upload_result(UploadState &u, bool closed_early = false) {
    if (u.result_sent) return;
    u.result_sent = true;
    json::Value v = json::Value::object();
    v.set("bytes", json::Value::number(u.bytes));
    v.set("chunks", json::Value::number(u.chunks));
    v.set("checksum", json::Value::number(static_cast<int64_t>(u.checksum)));
    v.set("mode", json::Value::string(u.mode));
    if (closed_early) v.set("closedEarly", json::Value::boolean(true));
    send_ok(u.call_id, std::move(v));
  }

  void handle_upload_binary(UploadState &u, const Header &h, const std::string &payload) {
    if (u.ack_received && !u.result_sent) return;
    bool last = (h.flags & kFlagLast) != 0;
    if (u.mode == "partial" && u.sent_stream_close) return;  // late frames after our close
    u.bytes += static_cast<int64_t>(payload.size());
    u.chunks++;
    for (unsigned char c : payload) u.checksum = u.checksum * 31u + c;
    if (u.mode == "lateCredit" && !u.delayed_credit) {
      u.delayed_credit = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
    if (u.mode == "lateCredit" && !last) {
      json::Value cr = json::Value::object();
      cr.set("k", json::Value::string("stream-credit"));
      cr.set("stream", json::Value::number(static_cast<int64_t>(h.stream)));
      cr.set("n", json::Value::number(1));
      send_control(cr);
      return;
    }
    if (u.mode == "error" && !u.result_sent) {
      u.result_sent = true;
      send_error(u.call_id, "E_IO", "upload failed");
      return;
    }
    if (u.mode == "partial" && !u.result_sent && u.bytes >= u.partial_bytes) {
      json::Value sc = json::Value::object();
      sc.set("k", json::Value::string("stream-close"));
      sc.set("stream", json::Value::number(static_cast<int64_t>(u.stream)));
      sc.set("code", json::Value::string("E_CANCELLED"));
      sc.set("message", json::Value::string("partial consume"));
      send_control(sc);
      u.sent_stream_close = true;
      send_upload_result(u, true);
      return;
    }
    if (u.mode == "earlyResult" && !u.result_sent) {
      send_upload_result(u, false);
      if (last) {
        call_input_stream.erase(u.call_id);
        upload_stream_to_call.erase(u.stream);
        return;
      }
      json::Value cr = json::Value::object();
      cr.set("k", json::Value::string("stream-credit"));
      cr.set("stream", json::Value::number(static_cast<int64_t>(h.stream)));
      cr.set("n", json::Value::number(1));
      send_control(cr);
      return;
    }
    if (last) {
      send_upload_result(u, false);
      call_input_stream.erase(u.call_id);
      upload_stream_to_call.erase(u.stream);
      return;
    }
    if (u.mode != "stall") {
      json::Value cr = json::Value::object();
      cr.set("k", json::Value::string("stream-credit"));
      cr.set("stream", json::Value::number(static_cast<int64_t>(h.stream)));
      cr.set("n", json::Value::number(1));
      send_control(cr);
    }
  }

  bool handle_call(const json::Value &msg) {
    uint64_t id = static_cast<uint64_t>(msg.get("id")->as_int().value_or(0));
    std::string op = msg.get("op")->text();
    const json::Value *args = msg.get("args");
    const json::Value *streams = msg.get("streams");
    auto stream_for = [&](const char *port) -> uint32_t {
      if (!streams || !streams->is_object()) return 0;
      const json::Value *d = streams->get(port);
      if (!d) return 0;
      uint32_t sid = static_cast<uint32_t>(d->get("id")->as_int().value_or(0));
      if (d->get("chunkBytes")) output_chunk[sid] = static_cast<uint32_t>(d->get("chunkBytes")->as_int().value_or(65536));
      if (d->get("window")) output_window[sid] = static_cast<uint32_t>(d->get("window")->as_int().value_or(4));
      return sid;
    };
    call_args[id] = args ? *args : json::Value::object();
    if (op == "echo.path" || op == "echo.pathStrict") {
      json::Value v = json::Value::object();
      v.set("ok", json::Value::boolean(true));
      send_ok(id, std::move(v));
      return true;
    }
    if (op == "echo.call") {
      std::string action = args && args->get("action") ? args->get("action")->text() : "ok";
      std::string text = args && args->get("text") ? args->get("text")->text() : "";
      if (action == "crash") {
        std::_Exit(7);
      } else if (action == "protocol") {
        // Header with a reserved bit set.
        const char bad[16] = {1, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        write_all(std::string(bad, sizeof bad));
        return true;
      } else if (action == "badresult") {
        json::Value v = json::Value::object();
        v.set("text", json::Value::number(5));
        send_ok(id, std::move(v));
      } else if (action == "event") {
        send_event(id, 1);
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        send_ok(id, std::move(v));
      } else if (action == "eventAfter") {
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        send_ok(id, std::move(v));
        send_event(id, 2);
      } else if (action == "hang") {
        hanging[id] = "call";
      } else if (action == "ignoreCancel") {
        hanging_ignore[id] = "call";
      } else if (action == "runtime") {
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(hello_runtime));
        send_ok(id, std::move(v));
      } else if (action == "welcome") {
        send_control(welcome_msg);
      } else if (action == "fd") {
        std::string result = "closed";
#if !defined(_WIN32)
        int fd = std::atoi(text.c_str());
        if (fd >= 0 && ::fcntl(fd, F_GETFD) != -1) result = "open";
#endif
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(result));
        send_ok(id, std::move(v));
      } else if (action == "unknownEvent") {
        json::Value p = json::Value::object();
        send_event_name(id, "echo.unknown", std::move(p));
      } else if (action == "badEvent") {
        json::Value p = json::Value::object();
        p.set("n", json::Value::string("x"));
        send_event_name(id, "echo.progress", std::move(p));
      } else if (action == "duplicateResult") {
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        send_ok(id, v);
        send_ok(id, v);
      } else if (action == "badJson") {
        write_all(encode_frame(kKindControl, 0, 0, 0, "{"));
      } else if (action == "extraResult") {
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        v.set("extra", json::Value::number(1));
        send_ok(id, std::move(v));
      } else if (action == "badError") {
        send_error(id, "E_NOT_A_REAL_CODE", "bad");
      } else if (action == "noise") {
        std::string line(4000, 'n');
        line.push_back('\n');
        for (int i = 0; i < 200; i++) std::fwrite(line.data(), 1, line.size(), stderr);
        std::fflush(stderr);
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        send_ok(id, std::move(v));
      } else {
        json::Value v = json::Value::object();
        v.set("text", json::Value::string(text));
        send_ok(id, std::move(v));
      }
      return true;
    }
    auto arg_bool = [&](const char *name) {
      return args && args->get(name) && args->get(name)->is_bool() && args->get(name)->as_bool();
    };
    if (op == "echo.stream") {
      uint32_t sid = stream_for("data");
      int chunks = args && args->get("chunks") ? static_cast<int>(args->get("chunks")->as_int().value_or(1)) : 1;
      int size = args && args->get("size") ? static_cast<int>(args->get("size")->as_int().value_or(8)) : 8;
      OutputStream &o = outputs[sid];
      o.id = sid;
      o.window = output_window.count(sid) ? output_window[sid] : 4;
      o.chunk = output_chunk.count(sid) ? output_chunk[sid] : 65536;
      o.credit = o.window;
      o.remaining = arg_bool("stall") ? 0 : chunks;
      o.size = size;
      o.call_id = id;
      o.emit_events = arg_bool("events");
      o.event_after = arg_bool("eventAfter");
      call_for_stream[sid] = id;
      if (arg_bool("fail")) {
        send_error(id, "E_IO", "stream failed");
        return true;
      }
      json::Value val = json::Value::object();
      val.set("count", json::Value::number(chunks));
      send_ok(id, std::move(val));
      if (arg_bool("crash")) {
#if defined(_WIN32)
        Sleep(50);
#else
        ::usleep(50000);
#endif
        std::_Exit(7);
      }
      pump(o);
      return true;
    }
    if (op == "echo.twoStreams") {
      uint32_t a = stream_for("a");
      uint32_t b = stream_for("b");
      int chunks = args && args->get("chunks") ? static_cast<int>(args->get("chunks")->as_int().value_or(1)) : 1;
      for (auto [sid, rem] : {std::pair<uint32_t, int>{a, chunks}, std::pair<uint32_t, int>{b, 0}}) {
        OutputStream &o = outputs[sid];
        o.id = sid;
        o.window = output_window.count(sid) ? output_window[sid] : 4;
        o.chunk = output_chunk.count(sid) ? output_chunk[sid] : 65536;
        o.credit = o.window;
        o.remaining = rem;
        o.size = 16;
        o.call_id = id;
        call_for_stream[sid] = id;
      }
      json::Value val = json::Value::object();
      val.set("count", json::Value::number(chunks));
      send_ok(id, std::move(val));
      pump(outputs[a]);
      return true;
    }
    if (op == "echo.upload") {
      uint32_t in = stream_for("data");
      UploadState u;
      u.call_id = id;
      u.stream = in;
      if (args && args->get("mode") && args->get("mode")->is_string()) u.mode = args->get("mode")->text();
      if (args && args->get("partialBytes") && args->get("partialBytes")->as_int())
        u.partial_bytes = *args->get("partialBytes")->as_int();
      uploads[id] = u;
      upload_stream_to_call[in] = id;
      call_input_stream[id] = in;
      return true;
    }
    if (op == "echo.bodylen" || op == "echo.reverse") {
      uint32_t in = stream_for("$body");
      if (op == "echo.bodylen" && args && args->get("bad") && args->get("bad")->is_bool() &&
          args->get("bad")->as_bool()) {
        if (in) send_binary(in, 0, "wrong", false);
        return true;
      }
      body_ops[id] = op == "echo.bodylen" ? "bodylen" : "reverse";
      inputs[id] = "";
      if (op == "echo.reverse") {
        auto it = streams ? streams->get("$bytes") : nullptr;
        if (it) {
          uint32_t sid = static_cast<uint32_t>(it->get("id")->as_int().value_or(0));
          if (it->get("chunkBytes")) output_chunk[sid] = static_cast<uint32_t>(it->get("chunkBytes")->as_int().value_or(65536));
          if (it->get("window")) output_window[sid] = static_cast<uint32_t>(it->get("window")->as_int().value_or(4));
          OutputStream &o = outputs[sid];
          o.id = sid;
          o.window = output_window.count(sid) ? output_window[sid] : 4;
          o.chunk = output_chunk.count(sid) ? output_chunk[sid] : 65536;
          o.credit = o.window;
          bytes_stream_for_call[id] = sid;
        }
      }
      call_input_stream[id] = in;
      return true;
    }
    send_error(id, "E_UNSUPPORTED", "unknown op " + op);
    return true;
  }

  std::map<uint32_t, uint32_t> output_chunk, output_window;
  std::map<uint64_t, uint32_t> call_input_stream;

  void handle_control(const json::Value &msg) {
    const std::string &k = msg.get("k")->text();
    if (k == "call") {
      handle_call(msg);
    } else if (k == "cancel") {
      uint64_t id = static_cast<uint64_t>(msg.get("id")->as_int().value_or(0));
      if (hanging_ignore.count(id)) {
        // Deliberately unresponsive sidecar mode for tombstone-cap tests.
      } else if (hanging.erase(id)) {
        send_error(id, "E_CANCELLED", "cancelled");
      }
      // If a call has an open output stream, stop it. If no result was sent
      // yet, reply E_CANCELLED.
      for (auto it = call_for_stream.begin(); it != call_for_stream.end();) {
        if (it->second == id) {
          auto oit = outputs.find(it->first);
          if (oit != outputs.end()) oit->second.closed = true;
          it = call_for_stream.erase(it);
        } else {
          ++it;
        }
      }
      auto op = body_ops.find(id);
      if (op != body_ops.end()) {
        send_error(id, "E_CANCELLED", "cancelled");
        body_ops.erase(op);
      }
      auto uit = uploads.find(id);
      if (uit != uploads.end()) {
        if (!uit->second.result_sent) {
          uit->second.result_sent = true;
          send_error(id, "E_CANCELLED", "cancelled");
        }
        call_input_stream.erase(id);
        upload_stream_to_call.erase(uit->second.stream);
      }
    } else if (k == "stream-credit") {
      uint32_t sid = static_cast<uint32_t>(msg.get("stream")->as_int().value_or(0));
      uint32_t n = static_cast<uint32_t>(msg.get("n")->as_int().value_or(0));
      auto it = outputs.find(sid);
      if (it != outputs.end()) {
        it->second.credit += n;
        pump(it->second);
      }
    } else if (k == "stream-close") {
      uint32_t sid = static_cast<uint32_t>(msg.get("stream")->as_int().value_or(0));
      auto uit = upload_stream_to_call.find(sid);
      if (uit != upload_stream_to_call.end()) {
        auto &u = uploads[uit->second];
        if (u.sent_stream_close) {
          u.ack_received = true;
          return;
        }
        json::Value ack = json::Value::object();
        ack.set("k", json::Value::string("stream-close"));
        ack.set("stream", json::Value::number(static_cast<int64_t>(sid)));
        ack.set("code", json::Value::string(msg.get("code") && msg.get("code")->is_string() ? msg.get("code")->text() : "E_CANCELLED"));
        send_control(ack);
        if (!u.result_sent) {
          u.result_sent = true;
          send_error(u.call_id, "E_CANCELLED", "input stream closed");
        }
        call_input_stream.erase(u.call_id);
        upload_stream_to_call.erase(uit);
        return;
      }
      auto it = outputs.find(sid);
      if (it != outputs.end()) it->second.closed = true;
      json::Value ack = json::Value::object();
      ack.set("k", json::Value::string("stream-close"));
      ack.set("stream", json::Value::number(static_cast<int64_t>(sid)));
      ack.set("code", json::Value::string(msg.get("code") && msg.get("code")->is_string() ? msg.get("code")->text() : "E_CANCELLED"));
      send_control(ack);
    } else if (k == "shutdown") {
      std::exit(0);
    }
  }

  void handle_binary(const Header &h, const std::string &payload) {
    // Find the call that owns this input stream.
    uint64_t call_id = 0;
    for (const auto &kv : call_input_stream)
      if (kv.second == h.stream) call_id = kv.first;
    if (call_id) {
      auto uit = uploads.find(call_id);
      if (uit != uploads.end()) {
        handle_upload_binary(uit->second, h, payload);
        return;
      }
      inputs[call_id].append(payload);
      if (!(h.flags & kFlagLast)) {
        json::Value cr = json::Value::object();
        cr.set("k", json::Value::string("stream-credit"));
        cr.set("stream", json::Value::number(static_cast<int64_t>(h.stream)));
        cr.set("n", json::Value::number(1));
        send_control(cr);
      } else {
        finish_body(call_id);
        call_input_stream.erase(call_id);
      }
    }
  }
};

}  // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  std::string self_name = argc > 0 && argv[0] ? argv[0] : "";
  auto name_has = [&](const char *part) { return self_name.find(part) != std::string::npos; };
  Sidecar sc;
  char hb[kHeaderSize];
  if (!read_all(hb, sizeof hb)) return 1;
  Header h;
  std::string err;
  if (!decode_header(std::string_view(hb, sizeof hb), h, err) || h.kind != kKindControl) return 1;
  std::string payload(h.length, '\0');
  if (!read_all(payload.data(), payload.size())) return 1;
  json::Value hello;
  if (!parse_control(payload, hello, err)) return 1;
  sc.hello_runtime = hello.get("runtime") && hello.get("runtime")->is_string() ? hello.get("runtime")->text() : "";
  if (name_has("nohello")) {
    for (;;) {
#if defined(_WIN32)
      Sleep(1000);
#else
      ::sleep(1);
#endif
    }
  }
  json::Value welcome = json::Value::object();
  welcome.set("k", json::Value::string("welcome"));
  welcome.set("protocol", json::Value::number(hello.get("protocol") ? hello.get("protocol")->as_int().value_or(1) : 1));
  welcome.set("plugin", hello.get("plugin") ? *hello.get("plugin") : json::Value::string(""));
  welcome.set("pluginVersion", hello.get("pluginVersion") ? *hello.get("pluginVersion") : json::Value::string(""));
  json::Value ops = json::Value::array();
  if (name_has("spawnchild")) {
#if !defined(_WIN32)
    pid_t child = ::fork();
    if (child == 0) {
      ::sleep(60);
      std::_Exit(0);
    }
    if (child > 0) std::fprintf(stderr, "child %d\n", static_cast<int>(child));
    std::fflush(stderr);
#endif
  }
  std::vector<std::string> names = {"echo.bodylen", "echo.call", "echo.path", "echo.pathStrict",
                                    "echo.reverse", "echo.stream", "echo.twoStreams", "echo.upload"};
  std::string target = hello.get("target") && hello.get("target")->is_string() ? hello.get("target")->text() : "";
  if (target.rfind("macos", 0) == 0) names.push_back("echo.macOnly");
  if (name_has("missingop")) names.erase(std::remove(names.begin(), names.end(), std::string("echo.call")), names.end());
  if (name_has("extraop")) names.push_back("echo.extra");
  if (name_has("dupop")) names.push_back("echo.call");
  std::sort(names.begin(), names.end());
  for (const auto &op : names) ops.push(json::Value::string(op));
  welcome.set("ops", std::move(ops));
  sc.welcome_msg = welcome;
  if (!send_control(welcome)) return 1;
  for (;;) {
    if (!read_all(hb, sizeof hb)) return 0;
    if (!decode_header(std::string_view(hb, sizeof hb), h, err)) return 1;
    payload.assign(h.length, '\0');
    if (h.length && !read_all(payload.data(), payload.size())) return 1;
    if (h.kind == kKindControl) {
      json::Value msg;
      if (!parse_control(payload, msg, err) || !msg.get("k") || !msg.get("k")->is_string()) return 1;
      sc.handle_control(msg);
    } else {
      sc.handle_binary(h, payload);
    }
  }
}
