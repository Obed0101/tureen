// Dev-only loopback asset server (P2b). See dev_asset_server.h.
#include "dev_asset_server.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <random>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "asset_file.h"
#include "safety/unsafe.h"
#include "runtime.h"

namespace tureen::dev {

namespace {

#if defined(_WIN32)
using NativeSocket = SOCKET;
constexpr NativeSocket kNoSocket = INVALID_SOCKET;
void close_socket(NativeSocket s) { closesocket(s); }
template <class T>
void socket_option(NativeSocket s, int option, const T &value) {
  // SAFETY: Winsock reads sizeof(value) bytes during this call. Callers
  // supply DWORD for the timeouts and int for SO_REUSEADDR.
  TUREEN_UNSAFE_BEGIN("Winsock socket option ABI");
  setsockopt(s, SOL_SOCKET, option, reinterpret_cast<const char *>(&value), sizeof value);
  TUREEN_UNSAFE_END();
}
#else
using NativeSocket = int;
constexpr NativeSocket kNoSocket = -1;
void close_socket(NativeSocket s) { ::close(s); }
#endif

constexpr size_t kMaxRequest = 64u << 10;
constexpr size_t kMaxTarget = 16u << 10;

bool equals_ci(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); i++)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}

std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
  return s;
}

// Compares the token path segment without an early exit on the first
// different byte, so a local process cannot probe it byte by byte.
bool token_equal(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (size_t i = 0; i < a.size(); i++) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

const char *reason_phrase(int status) {
  switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 413: return "Payload Too Large";
    case 416: return "Range Not Satisfiable";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
  }
}

bool send_all(NativeSocket s, std::string_view data) {
  while (!data.empty()) {
    int flags = 0;
#if defined(MSG_NOSIGNAL)
    flags = MSG_NOSIGNAL;
#endif
    long n = static_cast<long>(::send(s, data.data(), static_cast<int>(data.size()), flags));
    if (n <= 0) return false;
    data.remove_prefix(static_cast<size_t>(n));
  }
  return true;
}

void configure_client(NativeSocket s) {
#if defined(_WIN32)
  DWORD timeout = 5000;
  socket_option(s, SO_RCVTIMEO, timeout);
  socket_option(s, SO_SNDTIMEO, timeout);
#else
  timeval timeout{};
  timeout.tv_sec = 5;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
#endif
#if defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}

}  // namespace

std::string AssetServer::make_token() {
  std::random_device rd;
  constexpr std::string_view hex = "0123456789abcdef";
  std::string out;
  out.reserve(32);
  for (int i = 0; i < 16; i++) {
    unsigned char byte = static_cast<unsigned char>(rd() & 0xff);
    out.push_back(hex[byte >> 4]);
    out.push_back(hex[byte & 15]);
  }
  return out;
}

AssetServer::AssetServer(std::string token, std::string allow_origin, Authorizer authorize, BridgeHandler bridge)
    : token_(std::move(token)), allow_origin_(std::move(allow_origin)), authorize_(std::move(authorize)),
      bridge_(std::move(bridge)) {}

AssetServer::~AssetServer() { stop(); }

std::string AssetServer::origin() const { return "http://127.0.0.1:" + std::to_string(port_); }

std::string AssetServer::common_headers() const {
  std::string h = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                  "Cross-Origin-Resource-Policy: cross-origin\r\nAccess-Control-Allow-Origin: ";
  h += allow_origin_;
  h += "\r\nAccess-Control-Allow-Methods: GET, HEAD, POST, OPTIONS\r\n"
       "Access-Control-Allow-Headers: Content-Type, X-Tureen-Window-Token\r\n"
       "Access-Control-Expose-Headers: Content-Length, Content-Range, Accept-Ranges, x-tureen-ok, x-tureen-last\r\n";
  return h;
}

AssetServer::Response AssetServer::error_response(int status, const char *message) const {
  Response r;
  r.status = status;
  std::string body(message ? message : "");
  body += "\n";
  r.headers = common_headers();
  r.headers += "Content-Type: text/plain\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
  r.body = std::move(body);
  return r;
}

struct AssetServer::Prepared {
  int status = 400;
  std::string headers, body;
  std::unique_ptr<asset::LocalFile> file;  // set when the body is streamed
  uint64_t offset = 0, length = 0;
};

AssetServer::Prepared AssetServer::prepare(const std::string &method, const std::string &target,
                                           const std::string &range) const {
  auto fail = [&](int status, const char *message) {
    Response r = error_response(status, message);
    Prepared p;
    p.status = r.status;
    p.headers = std::move(r.headers);
    p.body = std::move(r.body);
    return p;
  };
  if (method != "GET" && method != "HEAD") return fail(405, "method not allowed");
  if (target.empty() || target.size() > kMaxTarget || target[0] != '/') return fail(400, "bad request");

  std::string_view tv(target);
  std::string_view path = tv, query;
  size_t q = tv.find('?');
  if (q != std::string_view::npos) {
    path = tv.substr(0, q);
    query = tv.substr(q + 1);
  }

  // "/<token>/__tureen/file": the token is a path segment, checked before
  // anything touches the file system.
  if (path.size() < 3 || path[0] != '/') return fail(403, "forbidden");
  size_t slash = path.find('/', 1);
  if (slash == std::string_view::npos) return fail(403, "forbidden");
  std::string_view got = path.substr(1, slash - 1);
  if (!token_equal(got, token_)) return fail(403, "forbidden");
  std::string_view route = path.substr(slash);
  if (route != "/__tureen/file") return fail(404, "not found");

  auto raw = query_param(query, "path");
  if (!raw || raw->empty() || raw->find('\0') != std::string::npos) return fail(400, "missing or invalid path");
  if (!authorize_ || !authorize_(*raw)) return fail(403, "forbidden");
  auto canonical = asset::canonical_path(*raw);
  if (!canonical) return fail(404, "not found");
  if (*canonical != *raw && !authorize_(*canonical)) return fail(403, "forbidden");

  auto file = std::make_unique<asset::LocalFile>();
  int err = file->open(*canonical);
  if (err) {
    int status = asset::open_status(err);
    return fail(status, status == 403 ? "forbidden" : "not found");
  }

  const uint64_t size = file->size();
  const asset::Plan plan = asset::plan(size, range);
  Prepared p;
  p.status = plan.status;
  p.headers = common_headers();
  p.headers += "Accept-Ranges: bytes\r\nContent-Type: ";
  p.headers += mime_for_path(*canonical);
  p.headers += "\r\n";
  p.headers += asset::slice_headers(plan, size, "\r\n");
  if (plan.status == 416 || method == "HEAD") return p;
  if (plan.length > asset::kMaxBody) {
    p.file = std::move(file);
    p.offset = plan.start;
    p.length = plan.length;
    return p;
  }
  if (!file->read(plan.start, static_cast<size_t>(plan.length), p.body)) return fail(500, "read failed");
  return p;
}

AssetServer::Response AssetServer::handle(const std::string &method, const std::string &target,
                                          const std::string &range) const {
  Prepared p = prepare(method, target, range);
  Response r;
  r.status = p.status;
  r.headers = std::move(p.headers);
  if (p.file) {
    if (p.length > std::numeric_limits<size_t>::max() ||
        !p.file->read(p.offset, static_cast<size_t>(p.length), r.body))
      return error_response(500, "read failed");
  } else {
    r.body = std::move(p.body);
  }
  return r;
}

bool AssetServer::start(std::string &error) {
  if (listener_ != -1) return true;
  if (token_.size() < 32 || allow_origin_.empty()) {
    error = "invalid asset server configuration";
    return false;
  }
#if defined(_WIN32)
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    error = "cannot start the loopback asset server";
    return false;
  }
#endif
  NativeSocket s = ::socket(AF_INET, SOCK_STREAM, 0);
  if (s == kNoSocket) {
    error = "cannot start the loopback asset server";
#if defined(_WIN32)
    WSACleanup();
#endif
    return false;
  }
  int one = 1;
#if defined(_WIN32)
  socket_option(s, SO_REUSEADDR, one);
#else
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  // SAFETY: bind and getsockname borrow this live IPv4 address and both
  // receive its actual size. Only getsockname writes to the address.
  TUREEN_UNSAFE_BEGIN("IPv4 socket address ABI");
  auto *address = reinterpret_cast<sockaddr *>(&addr);
  TUREEN_UNSAFE_END();
  if (::bind(s, address, static_cast<int>(sizeof addr)) != 0 || ::listen(s, 16) != 0) {
    close_socket(s);
    error = "cannot bind the loopback asset server";
#if defined(_WIN32)
    WSACleanup();
#endif
    return false;
  }
#if defined(_WIN32)
  int len = sizeof addr;
#else
  socklen_t len = sizeof addr;
#endif
  if (getsockname(s, address, &len) != 0) {
    close_socket(s);
    error = "cannot read the loopback asset server port";
#if defined(_WIN32)
    WSACleanup();
#endif
    return false;
  }
  listener_ = static_cast<std::intptr_t>(s);
  port_ = ntohs(addr.sin_port);
  stop_.store(false);
  try {
    thread_ = std::thread([this] { loop(); });
  } catch (...) {
    close_socket(s);
    listener_ = -1;
    port_ = 0;
    error = "cannot start the loopback asset server thread";
#if defined(_WIN32)
    WSACleanup();
#endif
    return false;
  }
  return true;
}

void AssetServer::stop() {
  if (listener_ == -1 && !thread_.joinable()) return;
  stop_.store(true);
  if (thread_.joinable()) thread_.join();
  if (listener_ != -1) {
    close_socket(static_cast<NativeSocket>(listener_));
    listener_ = -1;
  }
  {
    std::unique_lock<std::mutex> lk(workers_mu_);
    workers_cv_.wait(lk, [this] { return active_workers_ == 0; });
  }
  port_ = 0;
#if defined(_WIN32)
  WSACleanup();
#endif
}

void AssetServer::loop() {
  NativeSocket listener = static_cast<NativeSocket>(listener_);
  while (!stop_.load()) {
#if defined(_WIN32)
    fd_set set;
    FD_ZERO(&set);
    FD_SET(listener, &set);
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
    int ready = ::select(0, &set, nullptr, nullptr, &tv);
#else
    pollfd watch{listener, POLLIN, 0};
    int ready = ::poll(&watch, 1, 200);
    if (ready > 0 && !(watch.revents & POLLIN)) break;
#endif
    if (ready <= 0) continue;
    NativeSocket client = ::accept(listener, nullptr, nullptr);
    if (client == kNoSocket) continue;
    {
      std::lock_guard<std::mutex> lk(workers_mu_);
      if (stop_.load()) {
        close_socket(client);
        break;
      }
      active_workers_++;
    }
    try {
      std::thread([this, client] {
        serve(static_cast<std::intptr_t>(client));
        close_socket(client);
        std::lock_guard<std::mutex> lk(workers_mu_);
        if (active_workers_ > 0) active_workers_--;
        workers_cv_.notify_all();
      }).detach();
    } catch (...) {
      close_socket(client);
      std::lock_guard<std::mutex> lk(workers_mu_);
      if (active_workers_ > 0) active_workers_--;
      workers_cv_.notify_all();
    }
  }
}

void AssetServer::serve(std::intptr_t raw) {
  NativeSocket client = static_cast<NativeSocket>(raw);
  configure_client(client);

  std::string request;
  std::array<char, 4096> buf;
  size_t header_end = std::string::npos;
  while (request.size() < kMaxRequest) {
    long n = static_cast<long>(::recv(client, buf.data(), static_cast<int>(buf.size()), 0));
    if (n <= 0) return;
    request.append(buf.data(), static_cast<size_t>(n));
    size_t rn = request.find("\r\n\r\n");
    if (rn != std::string::npos) {
      header_end = rn + 4;
      break;
    }
    size_t nn = request.find("\n\n");
    if (nn != std::string::npos) {
      header_end = nn + 2;
      break;
    }
  }
  if (header_end == std::string::npos || request.size() >= kMaxRequest) return;

  size_t line_end = request.find('\n');
  if (line_end == std::string::npos) return;
  std::string line = request.substr(0, line_end);
  if (!line.empty() && line.back() == '\r') line.pop_back();
  size_t sp1 = line.find(' ');
  size_t sp2 = line.rfind(' ');
  if (sp1 == std::string::npos || sp2 == sp1) {
    Response bad = error_response(400, "bad request");
    std::string out = "HTTP/1.1 400 Bad Request\r\n" + bad.headers + "Connection: close\r\n\r\n" + bad.body;
    send_all(client, out);
    return;
  }
  std::string method = line.substr(0, sp1);
  std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);

  std::string range, headers_raw;
  size_t content_length = 0;
  size_t headers_begin = line_end + 1;
  size_t headers_end = header_end >= 4 && request.compare(header_end - 4, 4, "\r\n\r\n") == 0 ? header_end - 4
                                                                                                : header_end - 2;
  if (headers_end > headers_begin) headers_raw = request.substr(headers_begin, headers_end - headers_begin);
  size_t pos = headers_begin;
  while (pos < headers_end) {
    size_t end = request.find('\n', pos);
    if (end == std::string::npos || end > headers_end) end = headers_end;
    auto header = std::string_view(request).substr(pos, end - pos);
    if (!header.empty() && header.back() == '\r') header.remove_suffix(1);
    size_t colon = header.find(':');
    if (colon != std::string_view::npos) {
      std::string_view name = trim(header.substr(0, colon));
      std::string_view value = trim(header.substr(colon + 1));
      if (equals_ci(name, "range")) range.assign(value);
      if (equals_ci(name, "content-length")) {
        size_t n = 0;
        bool ok = !value.empty() && value.size() <= 12;
        for (char c : value) {
          if (c < '0' || c > '9') { ok = false; break; }
          n = n * 10 + static_cast<size_t>(c - '0');
        }
        if (!ok || n > (256u << 20)) {
          Response too = error_response(413, "body too large");
          std::string out = "HTTP/1.1 413 Payload Too Large\r\n" + too.headers + "Connection: close\r\n\r\n" + too.body;
          send_all(client, out);
          return;
        }
        content_length = n;
      }
    }
    pos = end + 1;
  }

  std::string body = request.substr(header_end);
  while (body.size() < content_length) {
    long n = static_cast<long>(::recv(client, buf.data(), static_cast<int>(buf.size()), 0));
    if (n <= 0) return;
    body.append(buf.data(), static_cast<size_t>(n));
  }
  if (body.size() > content_length) body.resize(content_length);

  auto send_response = [&](int status, const std::string &headers, const std::string &resp_body) {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason_phrase(status) + "\r\n" + headers +
                      "Connection: close\r\n\r\n";
    if (!send_all(client, out)) return;
    if (method != "HEAD" && !resp_body.empty()) send_all(client, resp_body);
  };

  // Parse token and route: /<token>/__tureen/...
  std::string_view tv(target);
  std::string_view path = tv, query;
  size_t q = tv.find('?');
  if (q != std::string_view::npos) {
    path = tv.substr(0, q);
    query = tv.substr(q + 1);
  }
  if (method == "OPTIONS") {
    Response r;
    r.status = 204;
    r.headers = common_headers() + "Content-Length: 0\r\n";
    send_response(204, r.headers, "");
    return;
  }

  if (path.size() < 3 || path[0] != '/') return;
  size_t slash = path.find('/', 1);
  if (slash == std::string_view::npos) return;
  std::string_view got = path.substr(1, slash - 1);
  if (!token_equal(got, token_)) {
    Response r = error_response(403, "forbidden");
    send_response(r.status, r.headers, r.body);
    return;
  }
  std::string_view route = path.substr(slash);
  constexpr std::string_view kTureenRoute = "/__tureen/";
  if (route.compare(0, kTureenRoute.size(), kTureenRoute) == 0 && route != "/__tureen/file") {
    if (!bridge_) {
      Response r = error_response(404, "not found");
      send_response(r.status, r.headers, r.body);
      return;
    }
    struct Reply {
      std::mutex mu;
      std::condition_variable cv;
      bool done = false;
      int status = 500;
      std::string headers, body;
    };
    auto reply = std::make_shared<Reply>();
    std::string route_target(route);
    if (!query.empty()) route_target += "?" + std::string(query);
    bridge_(method, route_target, headers_raw, body, [reply](int status, std::string headers, std::string resp_body) {
      std::lock_guard<std::mutex> lk(reply->mu);
      if (reply->done) return;
      reply->status = status;
      reply->headers = std::move(headers);
      reply->body = std::move(resp_body);
      reply->done = true;
      reply->cv.notify_all();
    });
    std::unique_lock<std::mutex> lk(reply->mu);
    while (!reply->done && !stop_.load())
      reply->cv.wait_for(lk, std::chrono::milliseconds(25));
    if (!reply->done) {
      lk.unlock();
      Response r = error_response(503, "dev bridge stopping");
      send_response(r.status, r.headers, r.body);
      return;
    }
    int status = reply->status;
    std::string headers = common_headers() + reply->headers;
    if (headers.find("Content-Length:") == std::string::npos)
      headers += "Content-Length: " + std::to_string(reply->body.size()) + "\r\n";
    std::string resp_body = std::move(reply->body);
    lk.unlock();
    send_response(status, headers, resp_body);
    return;
  }

  // Existing asset/file route.
  Prepared p = prepare(method, std::string(path) + (query.empty() ? "" : "?" + std::string(query)), range);
  // Drop the duplicated Content-Type/headers? prepare handles file and errors.
  {
    std::string headers = p.headers;
    if (p.status >= 400 && headers.find("Content-Type:") == std::string::npos) {
      // error_response already set it.
    }
    std::string out = "HTTP/1.1 " + std::to_string(p.status) + " " + reason_phrase(p.status) + "\r\n" + headers +
                      "Connection: close\r\n\r\n";
    if (!send_all(client, out)) return;
    if (method == "HEAD") return;
    if (!p.file) {
      send_all(client, p.body);
      return;
    }
    std::string chunk;
    uint64_t off = 0;
    while (off < p.length) {
      size_t want = static_cast<size_t>(std::min<uint64_t>(65536, p.length - off));
      if (!p.file->read(p.offset + off, want, chunk)) return;
      if (!send_all(client, chunk)) return;
      off += want;
    }
  }
}
}  // namespace tureen::dev
