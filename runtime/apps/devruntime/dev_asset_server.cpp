// Dev-only loopback asset server (P2b). See dev_asset_server.h.
#include "dev_asset_server.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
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
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "asset_file.h"
#include "runtime.h"

namespace tureen::dev {

namespace {

#if defined(_WIN32)
using NativeSocket = SOCKET;
constexpr NativeSocket kNoSocket = INVALID_SOCKET;
void close_socket(NativeSocket s) { closesocket(s); }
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
    case 206: return "Partial Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 416: return "Range Not Satisfiable";
    default: return "Internal Server Error";
  }
}

bool send_all(NativeSocket s, const char *data, size_t size) {
  size_t off = 0;
  while (off < size) {
    int flags = 0;
#if defined(MSG_NOSIGNAL)
    flags = MSG_NOSIGNAL;
#endif
    long n = static_cast<long>(::send(s, data + off, static_cast<int>(size - off), flags));
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

bool send_all(NativeSocket s, const std::string &data) { return send_all(s, data.data(), data.size()); }

void configure_client(NativeSocket s) {
#if defined(_WIN32)
  DWORD timeout = 5000;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof timeout);
  setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof timeout);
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
  static const char *hex = "0123456789abcdef";
  std::string out;
  out.reserve(32);
  for (int i = 0; i < 16; i++) {
    unsigned char byte = static_cast<unsigned char>(rd() & 0xff);
    out.push_back(hex[byte >> 4]);
    out.push_back(hex[byte & 15]);
  }
  return out;
}

AssetServer::AssetServer(std::string token, std::string allow_origin, Authorizer authorize)
    : token_(std::move(token)), allow_origin_(std::move(allow_origin)), authorize_(std::move(authorize)) {}

AssetServer::~AssetServer() { stop(); }

std::string AssetServer::origin() const { return "http://127.0.0.1:" + std::to_string(port_); }

std::string AssetServer::common_headers() const {
  std::string h = "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                  "Cross-Origin-Resource-Policy: cross-origin\r\nAccess-Control-Allow-Origin: ";
  h += allow_origin_;
  h += "\r\nAccess-Control-Allow-Methods: GET, HEAD\r\n"
       "Access-Control-Expose-Headers: Content-Length, Content-Range, Accept-Ranges\r\n";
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
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one), sizeof one);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  if (::bind(s, reinterpret_cast<sockaddr *>(&addr), static_cast<int>(sizeof addr)) != 0 || ::listen(s, 16) != 0) {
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
  if (getsockname(s, reinterpret_cast<sockaddr *>(&addr), &len) != 0) {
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
  port_ = 0;
#if defined(_WIN32)
  WSACleanup();
#endif
}

void AssetServer::loop() {
  NativeSocket listener = static_cast<NativeSocket>(listener_);
  while (!stop_.load()) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(listener, &set);
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 200000;
#if defined(_WIN32)
    int ready = ::select(0, &set, nullptr, nullptr, &tv);
#else
    int ready = ::select(listener + 1, &set, nullptr, nullptr, &tv);
#endif
    if (ready <= 0) continue;
    NativeSocket client = ::accept(listener, nullptr, nullptr);
    if (client == kNoSocket) continue;
    serve(static_cast<std::intptr_t>(client));
    close_socket(client);
  }
}

void AssetServer::serve(std::intptr_t raw) {
  NativeSocket client = static_cast<NativeSocket>(raw);
  configure_client(client);

  std::string request;
  char buf[4096];
  while (request.size() < kMaxRequest) {
    long n = static_cast<long>(::recv(client, buf, static_cast<int>(sizeof buf), 0));
    if (n <= 0) return;
    request.append(buf, static_cast<size_t>(n));
    if (request.find("\r\n\r\n") != std::string::npos) break;
    if (request.find("\n\n") != std::string::npos) break;
  }
  if (request.size() >= kMaxRequest) return;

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

  std::string range;
  size_t pos = line_end + 1;
  while (pos < request.size()) {
    size_t end = request.find('\n', pos);
    if (end == std::string::npos) break;
    std::string_view header(request.data() + pos, end - pos);
    if (!header.empty() && header.back() == '\r') header.remove_suffix(1);
    size_t colon = header.find(':');
    if (colon != std::string_view::npos && equals_ci(trim(header.substr(0, colon)), "range"))
      range.assign(trim(header.substr(colon + 1)));
    pos = end + 1;
  }

  Prepared p = prepare(method, target, range);
  std::string out = "HTTP/1.1 " + std::to_string(p.status) + " " + reason_phrase(p.status) + "\r\n" + p.headers +
                    "Connection: close\r\n\r\n";
  if (!send_all(client, out)) return;
  if (method == "HEAD") return;
  if (!p.file) {
    send_all(client, p.body);
    return;
  }
  // Large bodies are written in fixed chunks so one request never holds the
  // whole file in memory. A closed client socket ends the loop.
  uint8_t chunk[65536];
  uint64_t off = 0;
  while (off < p.length) {
    size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof chunk, p.length - off));
    if (!p.file->read_into(p.offset + off, chunk, want)) return;
    if (!send_all(client, reinterpret_cast<const char *>(chunk), want)) return;
    off += want;
  }
}

}  // namespace tureen::dev
