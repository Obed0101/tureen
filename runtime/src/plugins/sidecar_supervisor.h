// Sidecar process supervisor and framed protocol (PLUGIN_SYSTEM.md).
// Public methods run on the runtime main thread; reader/writer/stderr
// threads post callbacks back through `post_main`.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "json.h"
#include "plugin_model.h"
#include "sidecar_protocol.h"

namespace tureen::sidecar {

struct SupervisorConfig {
  std::string plugin, version;
  int abi = 1;
  std::string binary_path;  // canonical, verified before spawn
  uint64_t binary_size = 0;
  std::string binary_blake3;  // 64 lowercase hex
  std::string runtime_version;
  std::string target;  // linux-x64, windows-x64, macos-arm64, ...
  std::string app_id, app_version;
  std::string app_data, resources;
  bool eager = false;
  uint32_t backoff_base_ms = 250;
  uint32_t shutdown_grace_ms = 2000;
  uint32_t handshake_timeout_ms = kHandshakeTimeoutMs;
  size_t max_call_tombstones = 4096;
  const plugin::CompiledOps *compiled = nullptr;
  std::function<bool(std::function<void()>)> post_main;
  std::function<void(const std::string &level, const std::string &message)> log;
};

struct CallResult {
  bool ok = false;
  json::Value value;
  std::string bytes;
  std::string code, message;
  json::Value details;
};

struct CallError {
  std::string code, message;
  json::Value details;
};

struct StreamSetup {
  std::map<std::string, uint32_t> output_streams;  // port -> stream id
  uint32_t bytes_stream = 0;                        // reserved $bytes output
  std::map<std::string, uint32_t> input_streams;   // named input ports and reserved $body
};

struct Callbacks {
  std::function<void(uint64_t call_id, const CallResult &)> on_result;
  std::function<void(uint64_t call_id, const std::string &name, const json::Value &payload)> on_event;
  std::function<void(uint64_t call_id, uint32_t stream_id, std::string data, bool last)> on_chunk;
  std::function<void(uint64_t call_id, uint32_t stream_id, const std::string &code)> on_stream_error;
  // Input streams are host-pulled: on_input_ready means the sidecar has
  // credit and the stream can accept one chunk via write_input_chunk.
  // on_input_closed reports normal completion (empty code) or abort/close.
  std::function<void(uint64_t call_id, uint32_t stream_id)> on_input_ready;
  std::function<void(uint64_t call_id, uint32_t stream_id, const std::string &code)> on_input_closed;
};

class Supervisor {
 public:
  Supervisor(SupervisorConfig cfg, Callbacks cb);
  ~Supervisor();
  Supervisor(const Supervisor &) = delete;
  Supervisor &operator=(const Supervisor &) = delete;

  // Starts a call or queues it until the sidecar is ready. Allocates the
  // host call id and stream ids on success.
  bool start_call(const plugin::CompiledOps::Entry &entry, const json::Value &args, const std::string &body,
                  uint64_t &call_id, StreamSetup &setup, CallError &err);
  void cancel_call(uint64_t call_id);
  void close_call(uint64_t call_id);
  void grant_output_credit(uint64_t call_id, uint32_t stream_id, uint32_t n = 1);
  void close_output_stream(uint64_t call_id, uint32_t stream_id, const std::string &code);
  // Supplies one chunk for a named (or $body) input stream after on_input_ready.
  // The last flag marks the final chunk; a zero-length last chunk is valid.
  bool write_input_chunk(uint64_t call_id, uint32_t stream_id, std::string data, bool last, CallError &err);
  // Aborts a host-driven input stream (page cancel/error or per-stream timeout).
  void close_input_stream(uint64_t call_id, uint32_t stream_id, const std::string &code);

  void start_eager();
  void shutdown();

  std::string state_name() const;
  uint64_t generation() const;
  size_t call_count() const;

 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

}  // namespace tureen::sidecar
