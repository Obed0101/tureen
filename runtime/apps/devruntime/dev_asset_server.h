// Dev-only loopback asset server (P2b): a fallback for WebViews that will not
// route <video>/<audio> requests across schemes from a Vite origin. The class
// is compiled only into tureen-dev-runtime (and its test), never into the
// release runtime or the CLI.
//
// URL: http://127.0.0.1:<port>/<session-token>/__tureen/file?path=<encoded>
// The token is a random per-session bearer value in the path; the fs:read
// check still runs for every path. Authorization is the caller's callback.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace tureen::dev {

class AssetServer {
 public:
  // Returns true if the absolute path may be read. The server calls it for the
  // requested path and again for the resolved path.
  using Authorizer = std::function<bool(const std::string &path)>;
  // Handles a token-protected /__tureen/* byte-channel route on a worker
  // thread; calls done with status, header lines and body.
  using BridgeDone = std::function<void(int status, std::string headers, std::string body)>;
  using BridgeHandler = std::function<void(const std::string &method, const std::string &target,
                                           const std::string &headers, const std::string &body, BridgeDone done)>;

  struct Response {
    int status = 400;
    std::string headers;  // header lines, each ending in "\r\n"
    std::string body;     // ignored for HEAD by the writer
  };

  AssetServer(std::string token, std::string allow_origin, Authorizer authorize, BridgeHandler bridge = {});
  ~AssetServer();
  AssetServer(const AssetServer &) = delete;
  AssetServer &operator=(const AssetServer &) = delete;

  // 32 lowercase hex characters from the system random source.
  static std::string make_token();

  // Binds 127.0.0.1:0 and starts the accept thread. Errors never contain the
  // token.
  bool start(std::string &error);
  void stop();
  bool started() const { return listener_ != -1; }
  int port() const { return port_; }
  std::string origin() const;  // "http://127.0.0.1:<port>"
  const std::string &token() const { return token_; }

  // Handles one request without a socket. Exposed for tests.
  Response handle(const std::string &method, const std::string &target, const std::string &range) const;

 private:
  struct Prepared;
  void loop();
  void serve(std::intptr_t client);
  Prepared prepare(const std::string &method, const std::string &target, const std::string &range) const;
  Response error_response(int status, const char *message) const;
  std::string common_headers() const;

  std::string token_;
  std::string allow_origin_;
  Authorizer authorize_;
  BridgeHandler bridge_;
  std::mutex workers_mu_;
  std::condition_variable workers_cv_;
  int active_workers_ = 0;
  std::intptr_t listener_ = -1;
  int port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

}  // namespace tureen::dev
