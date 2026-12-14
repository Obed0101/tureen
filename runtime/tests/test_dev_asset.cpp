// Dev-only loopback asset fallback (Phase P2b): wrong token, GET/HEAD,
// Range, 416, denied path, MIME and streaming above 16 MiB over a real socket.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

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
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "check.h"
#include "dev_asset_server.h"

using namespace tureen;

namespace {

namespace fs = std::filesystem;

struct TempDir {
  fs::path path;
  explicit TempDir(const char *tag) {
    static int counter = 0;
    std::error_code ec;
    path = fs::weakly_canonical(fs::temp_directory_path(ec), ec) / (std::string(tag) + std::to_string(++counter));
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_file(const fs::path &p, const std::string &data) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string encode(const std::string &s) {
  std::string out;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/') {
      out.push_back(static_cast<char>(c));
    } else {
      char b[4];
      std::snprintf(b, sizeof b, "%%%02X", c);
      out += b;
    }
  }
  return out;
}

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

struct Reply {
  int status = 0;
  std::string headers, body;
};

#if defined(_WIN32)
using TestSocket = SOCKET;
constexpr TestSocket kBadSocket = INVALID_SOCKET;
void close_test_socket(TestSocket s) { closesocket(s); }
#else
using TestSocket = int;
constexpr TestSocket kBadSocket = -1;
void close_test_socket(TestSocket s) { ::close(s); }
#endif

Reply http(const dev::AssetServer &server, const std::string &method, const std::string &target,
           const std::string &range = {}) {
  TestSocket fd = ::socket(AF_INET, SOCK_STREAM, 0);
  CHECK(fd != kBadSocket);
  if (fd == kBadSocket) return {};
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<unsigned short>(server.port()));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&addr), static_cast<int>(sizeof addr)) == 0);

  std::string req = method + " " + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
  if (!range.empty()) req += "Range: " + range + "\r\n";
  req += "Connection: close\r\n\r\n";
  size_t off = 0;
  while (off < req.size()) {
    long n = static_cast<long>(::send(fd, req.data() + off, static_cast<int>(req.size() - off), 0));
    CHECK(n > 0);
    if (n <= 0) break;
    off += static_cast<size_t>(n);
  }
  std::string all;
  char buf[65536];
  for (;;) {
    long n = static_cast<long>(::recv(fd, buf, sizeof buf, 0));
    if (n <= 0) break;
    all.append(buf, static_cast<size_t>(n));
  }
  close_test_socket(fd);

  size_t sep = all.find("\r\n\r\n");
  CHECK(sep != std::string::npos);
  if (sep == std::string::npos) return {};
  Reply r;
  r.headers = all.substr(0, sep);
  r.body = all.substr(sep + 4);
  size_t space = r.headers.find(' ');
  CHECK(space != std::string::npos);
  if (space != std::string::npos) r.status = std::atoi(r.headers.c_str() + space + 1);
  return r;
}

struct Fixture {
  TempDir dir{"tureen-dev-asset-"};
  std::unique_ptr<dev::AssetServer> server;

  Fixture() {
#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    std::string root = dir.path.u8string();
    std::replace(root.begin(), root.end(), '\\', '/');
    server = std::make_unique<dev::AssetServer>(
        dev::AssetServer::make_token(), "http://127.0.0.1:5173",
        [root](const std::string &path) {
          // The real authorizer asks the policy engine, which normalizes
          // separators; this stand-in does the same so native Windows paths
          // match the forward-slash root below.
          std::string p = path;
          std::replace(p.begin(), p.end(), '\\', '/');
          return p == root || (p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == '/');
        });
    std::string error;
    CHECK(server->start(error));
  }
  ~Fixture() {
    server.reset();
#if defined(_WIN32)
    WSACleanup();
#endif
  }

  std::string url(const std::string &path, const std::string &token = {}) const {
    const std::string &t = token.empty() ? server->token() : token;
    return "/" + t + "/__tureen/file?path=" + encode(path);
  }
};

}  // namespace

TEST(dev_asset_get_head_and_range) {
  Fixture f;
  const std::string txt = (f.dir.path / "small.txt").u8string();
  const std::string video = (f.dir.path / "clip.mp4").u8string();
  const std::string unknown = (f.dir.path / "unknown.bin").u8string();
  write_file(txt, "hello world");
  write_file(video, "0123456789");
  write_file(unknown, "bin");
  fs::create_directories(f.dir.path / "sub");

  auto r = http(*f.server, "GET", f.url(txt));
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("hello world"));
  CHECK(contains(r.headers, "Content-Type: text/plain"));
  CHECK(contains(r.headers, "Accept-Ranges: bytes"));
  CHECK(contains(r.headers, "Content-Length: 11"));
  CHECK(contains(r.headers, "Cross-Origin-Resource-Policy: cross-origin"));
  CHECK(contains(r.headers, "Access-Control-Allow-Origin: http://127.0.0.1:5173"));
  CHECK(contains(r.headers, "X-Content-Type-Options: nosniff"));
  CHECK(!contains(r.headers, "\r\nContent-Range: bytes"));

  r = http(*f.server, "HEAD", f.url(txt));
  CHECK_EQ(r.status, 200);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Length: 11"));

  r = http(*f.server, "GET", f.url(txt), "bytes=0-4");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("hello"));
  CHECK(contains(r.headers, "Content-Range: bytes 0-4/11"));
  CHECK(contains(r.headers, "Content-Length: 5"));

  r = http(*f.server, "GET", f.url(txt), "bytes=6-");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("world"));
  CHECK(contains(r.headers, "Content-Range: bytes 6-10/11"));

  r = http(*f.server, "GET", f.url(txt), "bytes=-5");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("world"));

  r = http(*f.server, "GET", f.url(txt), "bytes=11-");
  CHECK_EQ(r.status, 416);
  CHECK(contains(r.headers, "Content-Range: bytes */11"));
  CHECK(r.body.empty());

  r = http(*f.server, "HEAD", f.url(txt), "bytes=0-4");
  CHECK_EQ(r.status, 206);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Range: bytes 0-4/11"));

  CHECK_EQ(http(*f.server, "GET", f.url(video)).status, 200);
  CHECK(contains(http(*f.server, "GET", f.url(video)).headers, "Content-Type: video/mp4"));
  CHECK(contains(http(*f.server, "GET", f.url(unknown)).headers, "Content-Type: application/octet-stream"));

  CHECK_EQ(http(*f.server, "GET", f.url((f.dir.path / "missing.txt").u8string())).status, 404);
  CHECK_EQ(http(*f.server, "GET", f.url((f.dir.path / "sub").u8string())).status, 404);
}

TEST(dev_asset_token_scope_and_method) {
  Fixture f;
  TempDir outside{"tureen-dev-asset-outside-"};
  const std::string txt = (f.dir.path / "small.txt").u8string();
  const std::string secret = (outside.path / "secret.txt").u8string();
  write_file(txt, "hello world");
  write_file(secret, "secret");

  CHECK_EQ(f.server->token().size(), 32u);
  CHECK(dev::AssetServer::make_token() != dev::AssetServer::make_token());

  const std::string wrong(32, '0');
  CHECK_EQ(http(*f.server, "GET", f.url(txt, wrong)).status, 403);
  CHECK_EQ(http(*f.server, "GET", "/__tureen/file?path=" + encode(txt)).status, 403);
  CHECK_EQ(http(*f.server, "GET", "/" + f.server->token() + "/__tureen/other?path=" + encode(txt)).status, 404);
  CHECK_EQ(http(*f.server, "GET", f.url(secret)).status, 403);
  CHECK_EQ(http(*f.server, "POST", f.url(txt)).status, 405);
  CHECK_EQ(http(*f.server, "GET", "/" + f.server->token() + "/__tureen/file").status, 400);

#if !defined(_WIN32)
  // The resolved target is checked too: a link inside the scope to a file
  // outside it is refused.
  std::error_code ec;
  fs::create_symlink(secret, f.dir.path / "leak.txt", ec);
  CHECK(!ec);
  CHECK_EQ(http(*f.server, "GET", f.url((f.dir.path / "leak.txt").u8string())).status, 403);
  fs::create_symlink("small.txt", f.dir.path / "ok.txt", ec);
  CHECK(!ec);
  auto r = http(*f.server, "GET", f.url((f.dir.path / "ok.txt").u8string()));
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("hello world"));
#endif
}

TEST(dev_asset_large_body_streams) {
  Fixture f;
  const std::string large = (f.dir.path / "large.bin").u8string();
  {
    std::ofstream out(large, std::ios::binary | std::ios::trunc);
    std::string first(200, 'A');
    out.write(first.data(), static_cast<std::streamsize>(first.size()));
  }
  std::error_code ec;
  fs::resize_file(large, (16u << 20) + 1, ec);
  CHECK(!ec);
  const std::string total = std::to_string((16u << 20) + 1);

  // A rangeless media GET above 16 MiB is a normal 200 streamed from the
  // file (WebKitGTK's media loader starts without Range).
  auto r = http(*f.server, "GET", f.url(large));
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body.size(), 16777217u);
  CHECK_EQ(r.body.compare(0, 200, std::string(200, 'A')), 0);
  CHECK(contains(r.headers, "Content-Length: " + total));
  CHECK(contains(r.headers, "Accept-Ranges: bytes"));
  CHECK(!contains(r.headers, "\r\nContent-Range: bytes"));

  r = http(*f.server, "GET", f.url(large), "bytes=100-199");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body.size(), 100u);
  CHECK_EQ(r.body, std::string(100, 'A'));
  CHECK(contains(r.headers, "Content-Range: bytes 100-199/" + total));

  // An open-ended range is streamed whole with the requested Content-Length.
  r = http(*f.server, "GET", f.url(large), "bytes=0-");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body.size(), 16777217u);
  CHECK(contains(r.headers, "Content-Range: bytes 0-16777216/" + total));
  CHECK(contains(r.headers, "Content-Length: " + total));

  r = http(*f.server, "HEAD", f.url(large));
  CHECK_EQ(r.status, 200);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Length: " + total));

  r = http(*f.server, "HEAD", f.url(large), "bytes=0-");
  CHECK_EQ(r.status, 206);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Range: bytes 0-16777216/" + total));
  CHECK(contains(r.headers, "Content-Length: " + total));
}

TEST_MAIN
