// Local-file asset protocol (Phase P2): GET, HEAD, Range, MIME, large-file
// streaming, fs:read scopes, symlinks and revoked grants.
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "check.h"
#include "fake_pal.h"
#include "runtime.h"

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

std::string file_url(const std::string &path) { return "tureen://app/__tureen/file?path=" + encode(path); }

struct Fixture {
  TempDir dir{"tureen-asset-"};
  std::unique_ptr<Runtime> rt;
  tureen_window *w = nullptr;
  uint64_t wid = 0;

  explicit Fixture(bool grant = true) {
    fake::reset();
    rt = std::make_unique<Runtime>();
    CHECK(rt->init() == TUREEN_OK);
    auto id = rt->open_window({});
    CHECK(id.has_value());
    wid = id.value_or(0);
    w = fake::window(0);
    if (grant) {
      policy::Policy p;
      policy::Capability c;
      c.id = "asset-test";
      c.windows = {"main"};
      c.permissions = {"fs:read"};
      std::string root = dir.path.u8string();
      std::replace(root.begin(), root.end(), '\\', '/');
      c.scopes["fs"].allow = {root + "/**"};
      p.capabilities.push_back(std::move(c));
      rt->set_policy(std::move(p));
    }
  }
  ~Fixture() {
    fake::settle([&] { return rt->stats().tasks_alive == 0; }, 5000);
    for (int i = 0; i < 3; i++) fake::drain_once(1);
    rt.reset();
    fake::reset();
  }

  fake::Response request(const std::string &path, const char *method = "GET", const std::string &headers = {}) {
    int t = fake::request(w, method, file_url(path), {}, true, headers);
    auto r = fake::response(t);
    CHECK(r.has_value());
    return r.value_or(fake::Response{});
  }
};

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

fake::Response raw(const Fixture &f, const std::string &url, const char *method = "GET", const std::string &headers = {}) {
  int t = fake::request(f.w, method, url, {}, true, headers);
  auto r = fake::response(t);
  CHECK(r.has_value());
  return r.value_or(fake::Response{});
}

}  // namespace

TEST(asset_file_get_and_head) {
  Fixture f;
  const std::string txt = (f.dir.path / "small.txt").u8string();
  write_file(txt, "hello world");
  write_file((f.dir.path / "clip.mp4").u8string(), "0123456789");
  write_file((f.dir.path / "unknown.bin").u8string(), "bin");
  write_file((f.dir.path / "with space.txt").u8string(), "spaced");
  fs::create_directories(f.dir.path / "sub");

  auto r = f.request(txt);
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.mime, std::string("text/plain"));
  CHECK_EQ(r.body, std::string("hello world"));
  CHECK(contains(r.headers, "Accept-Ranges: bytes"));
  CHECK(contains(r.headers, "Content-Length: 11"));
  CHECK(!contains(r.headers, "Content-Range"));

  r = f.request(txt, "HEAD");
  CHECK_EQ(r.status, 200);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Length: 11"));

  r = f.request((f.dir.path / "clip.mp4").u8string());
  CHECK_EQ(r.mime, std::string("video/mp4"));
  r = f.request((f.dir.path / "unknown.bin").u8string());
  CHECK_EQ(r.mime, std::string("application/octet-stream"));
  r = f.request((f.dir.path / "with space.txt").u8string());
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("spaced"));

  CHECK_EQ(f.request((f.dir.path / "missing.txt").u8string()).status, 404);
  CHECK_EQ(f.request((f.dir.path / "sub").u8string()).status, 404);
#if !defined(_WIN32)
  CHECK_EQ(::mkfifo((f.dir.path / "pipe").c_str(), 0600), 0);
  CHECK_EQ(f.request((f.dir.path / "pipe").u8string()).status, 404);
#endif
  CHECK_EQ(f.request(txt, "POST").status, 405);
  CHECK_EQ(raw(f, "tureen://app/__tureen/file").status, 400);
  CHECK_EQ(raw(f, "tureen://app/__tureen/file?path=").status, 400);
  // The file route never falls through to a packed asset.
  CHECK_EQ(raw(f, "tureen://app/__tureen/file?path=%2Fetc%2Fpasswd").status, 403);
}

TEST(asset_file_ranges) {
  Fixture f;
  const std::string txt = (f.dir.path / "small.txt").u8string();
  write_file(txt, "hello world");

  auto r = f.request(txt, "GET", "Range: bytes=0-4\n");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("hello"));
  CHECK(contains(r.headers, "Content-Range: bytes 0-4/11"));
  CHECK(contains(r.headers, "Content-Length: 5"));
  CHECK(contains(r.headers, "Accept-Ranges: bytes"));

  r = f.request(txt, "GET", "Range: bytes=6-\n");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("world"));
  CHECK(contains(r.headers, "Content-Range: bytes 6-10/11"));

  r = f.request(txt, "GET", "Range: bytes=-5\n");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("world"));
  CHECK(contains(r.headers, "Content-Range: bytes 6-10/11"));

  r = f.request(txt, "GET", "Range: bytes=6-9999\n");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("world"));
  CHECK(contains(r.headers, "Content-Range: bytes 6-10/11"));

  // Case-insensitive header lookup, as the engine may normalize names.
  r = f.request(txt, "GET", "range: bytes=1-2\n");
  CHECK_EQ(r.status, 206);
  CHECK_EQ(r.body, std::string("el"));

  r = f.request(txt, "GET", "Range: bytes=11-\n");
  CHECK_EQ(r.status, 416);
  CHECK(contains(r.headers, "Content-Range: bytes */11"));
  r = f.request(txt, "GET", "Range: bytes=-0\n");
  CHECK_EQ(r.status, 416);
  // Malformed or multi-range requests are ignored: the whole file is served.
  r = f.request(txt, "GET", "Range: bytes=abc\n");
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("hello world"));
  r = f.request(txt, "GET", "Range: bytes=0-1,3-4\n");
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("hello world"));

  r = f.request(txt, "HEAD", "Range: bytes=0-4\n");
  CHECK_EQ(r.status, 206);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Range: bytes 0-4/11"));
  CHECK(contains(r.headers, "Content-Length: 5"));

  write_file((f.dir.path / "empty.txt").u8string(), "");
  r = f.request((f.dir.path / "empty.txt").u8string(), "GET", "Range: bytes=0-\n");
  CHECK_EQ(r.status, 416);
  CHECK(contains(r.headers, "Content-Range: bytes */0"));
  r = f.request((f.dir.path / "empty.txt").u8string());
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string());
}

TEST(asset_file_scope_and_symlinks) {
  Fixture f;
  TempDir outside{"tureen-asset-outside-"};
  const std::string txt = (f.dir.path / "small.txt").u8string();
  const std::string secret = (outside.path / "secret.txt").u8string();
  write_file(txt, "hello world");
  write_file(secret, "secret");

  // Outside the fs scope.
  CHECK_EQ(f.request(secret).status, 403);
  // A symlink inside the scope is resolved and the target is checked too.
  std::error_code ec;
  fs::create_symlink(secret, f.dir.path / "leak.txt", ec);
#if !defined(_WIN32)
  CHECK(!ec);
  CHECK_EQ(f.request((f.dir.path / "leak.txt").u8string()).status, 403);
  fs::create_symlink("small.txt", f.dir.path / "ok.txt", ec);
  CHECK(!ec);
  auto r = f.request((f.dir.path / "ok.txt").u8string());
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("hello world"));
  // A symlink that dangles cannot be opened.
  fs::create_symlink("missing.txt", f.dir.path / "dangling.txt", ec);
  CHECK(!ec);
  CHECK_EQ(f.request((f.dir.path / "dangling.txt").u8string()).status, 404);
  // A file outside the scope is allowed only by a session grant, until it is
  // revoked.
  uint64_t grant = f.rt->add_session_grant(f.wid, "fs:read", "fs", secret, false);
  CHECK(grant != 0);
  r = f.request(secret);
  CHECK_EQ(r.status, 200);
  CHECK_EQ(r.body, std::string("secret"));
  CHECK(f.rt->revoke_session_grant(f.wid, grant));
  CHECK_EQ(f.request(secret).status, 403);
#endif
}

TEST(asset_file_requires_read) {
  Fixture f(false);
  const std::string txt = (f.dir.path / "small.txt").u8string();
  write_file(txt, "hello world");
  auto r = f.request(txt);
  CHECK_EQ(r.status, 403);
  CHECK_EQ(f.rt->stats().denied, 1u);
}

TEST(asset_file_dev_corp) {
  Fixture f;
  const std::string txt = (f.dir.path / "small.txt").u8string();
  write_file(txt, "hello world");
  CHECK(f.rt->set_dev_origin("http://127.0.0.1:5173"));
  f.rt->set_dev_mode(true);
  auto r = f.request(txt);
  CHECK_EQ(r.status, 200);
  CHECK(contains(r.headers, "Cross-Origin-Resource-Policy: cross-origin"));
  f.rt->set_dev_mode(false);
  r = f.request(txt);
  CHECK(contains(r.headers, "Cross-Origin-Resource-Policy: same-origin"));
}

TEST(asset_file_large_streams) {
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
  const std::string total = "16777217";

  // A rangeless request is a normal 200 for any size, streamed above 16 MiB.
  auto r = f.request(large);
  CHECK_EQ(r.status, 200);
  CHECK(r.streamed);
  CHECK_EQ(r.body.size(), 16777217u);
  CHECK(contains(r.headers, "Content-Length: " + total));
  CHECK(contains(r.headers, "Accept-Ranges: bytes"));
  CHECK(!contains(r.headers, "Content-Range"));

  r = f.request(large, "HEAD");
  CHECK_EQ(r.status, 200);
  CHECK(!r.streamed);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Length: " + total));
  CHECK(!contains(r.headers, "Content-Range"));

  r = f.request(large, "GET", "Range: bytes=100-199\n");
  CHECK_EQ(r.status, 206);
  CHECK(!r.streamed);
  CHECK_EQ(r.body.size(), 100u);
  CHECK_EQ(r.body, std::string(100, 'A'));
  CHECK(contains(r.headers, "Content-Range: bytes 100-199/16777217"));
  CHECK(contains(r.headers, "Content-Length: 100"));

  // An open-ended range is streamed whole. WebKitGTK derives the total size
  // from Content-Length, so a shortened 206 slice would truncate it.
  r = f.request(large, "GET", "Range: bytes=0-\n");
  CHECK_EQ(r.status, 206);
  CHECK(r.streamed);
  CHECK_EQ(r.body.size(), 16777217u);
  CHECK(contains(r.headers, "Content-Range: bytes 0-16777216/16777217"));
  CHECK(contains(r.headers, "Content-Length: " + total));

  // A range of exactly 16 MiB is still buffered, not streamed.
  r = f.request(large, "GET", "Range: bytes=1-\n");
  CHECK_EQ(r.status, 206);
  CHECK(!r.streamed);
  CHECK_EQ(r.body.size(), 16777216u);
  CHECK(contains(r.headers, "Content-Range: bytes 1-16777216/16777217"));
  CHECK(contains(r.headers, "Content-Length: 16777216"));

  r = f.request(large, "HEAD", "Range: bytes=0-\n");
  CHECK_EQ(r.status, 206);
  CHECK(r.body.empty());
  CHECK(contains(r.headers, "Content-Range: bytes 0-16777216/16777217"));
  CHECK(contains(r.headers, "Content-Length: " + total));
}

TEST_MAIN
