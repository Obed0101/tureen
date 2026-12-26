#include "worker.h"
#include "worker_job.h"
#include "worker_tls.h"
#include "../../runtime/src/safety/unsafe.h"
#include "manifest.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

extern char **environ;
namespace tureen::cli {
namespace fs = std::filesystem;
using json::Value;
namespace {
using namespace worker;
struct Socket {
  int fd;
  ~Socket() { if (fd >= 0) close(fd); }
};

std::string env(const char *key) {
  auto p = std::getenv(key);
  require(p && *p, "set TUREEN_WORKER_CERT and TUREEN_WORKER_KEY for this identity");
  return p;
}

const sockaddr *socket_address(const sockaddr_in &addr) {
  // SAFETY: bind/connect read the live IPv4 object with sizeof(sockaddr_in).
  TUREEN_UNSAFE_BEGIN("POSIX socket address ABI");
  return reinterpret_cast<const sockaddr *>(&addr);
  TUREEN_UNSAFE_END();
}

sockaddr_in endpoint(const std::string &ip, const std::string &port) {
  sockaddr_in a{};
  require(!port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos &&
          std::stoi(port) > 0 && std::stoi(port) <= 65535 && inet_pton(AF_INET, ip.c_str(), &a.sin_addr) == 1,
          "invalid numeric IPv4 address or port");
  a.sin_family = AF_INET;
  a.sin_port = htons(std::stoi(port));
  return a;
}

std::string bounded_file(const std::string &path, size_t max) {
  Socket f{open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
  struct stat st{};
  require(f.fd >= 0 && fstat(f.fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size >= 0 &&
          static_cast<uint64_t>(st.st_size) <= max, "unreadable or oversize worker input");
  std::string s(static_cast<size_t>(st.st_size), '\0');
  for (size_t off = 0; off < s.size();) {
    ssize_t n = read(f.fd, &s[off], s.size() - off);
    require(n > 0, "file changed during build");
    off += n;
  }
  return s;
}

void deadline(int fd) {
  timeval tv{125, 0};
  require(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0 &&
          setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0, "cannot set socket timeout");
}

void audit(const std::string &home, const std::string &event, const std::string &id, const std::string &peer) {
  Socket f{open((home + "/worker-audit.jsonl").c_str(), O_NOFOLLOW | O_CLOEXEC | O_APPEND | O_CREAT | O_WRONLY, 0600)};
  Value v = Value::object();
  v.set("time", Value::string(iso_now()));
  v.set("event", Value::string(event));
  v.set("job", Value::string(id));
  v.set("peer", Value::string(peer));
  auto line = json::write(v) + "\n";
  require(f.fd >= 0 && write(f.fd, line.data(), line.size()) == static_cast<ssize_t>(line.size()) &&
          fsync(f.fd) == 0, "cannot record worker audit");
}

void serve_job(SSL *s, const store::Store &st, const std::string &dir, const Args &args) {
  const auto project_id = args.get("--project-id");
  const auto peer_pin = args.get("--peer");
  if (!project_id || project_id->empty() || !peer_pin || !hash(*peer_pin))
    throw std::runtime_error("serve needs --peer and --project-id");
  auto raw = receive_frame(s, MiB);
  auto j = parse_job(raw);
  bool ios = j.target == "ios-arm64";
  auto ios_builder = args.get("--ios-builder");
  if (ios) {
#ifdef __APPLE__
    require(ios_builder && fs::path(*ios_builder).is_absolute() && j.sign,
            "iOS requires a local platform builder and signature approval");
#else
    throw std::runtime_error("iOS requires a macOS worker");
#endif
  }
  auto project = dir + "/project", out = dir + "/output";
  fs::create_directory(project);
  WorkerFiles assets;
  Error err;
  {
    auto lock = st.lock(true, err);
    require(lock.has_value(), "cannot lock content store");
    uint64_t budget = st.budget(), used = st.size();
    for (auto &f : j.files) {
      bool missing = !st.has_blob(f.blake3);
      if (missing) {
        require(used <= budget && f.size <= budget - used, "worker cache budget exhausted");
        send_frame(s, "need");
        auto blob = receive_frame(s, f.size);
        require(st.put_blob(f, blob, err), "blob hash or size mismatch");
        used += f.size;
      } else send_frame(s, "have");
      auto path = f.path == "manifest" ? project + "/tureen.json" :
                  f.path == "lock" ? project + "/tureen.lock" : dir + "/input-" + std::to_string(assets.size());
      require(fs::file_size(st.blob_path(f.blake3)) == f.size && st.materialize(f, path, err), "invalid cached blob");
      if (f.path == "manifest") {
        std::string why;
        auto m = parse_manifest(bounded_file(path, MiB), why);
        require(m && m->app.id == *project_id && store::valid_version(m->app.version),
                "project not granted or unsafe version");
      } else if (f.path != "lock") assets.emplace_back(f.path.substr(2), path);
    }
  }

  std::vector<std::string> build{"--project", project, "--out", out, "--target", j.target, "--offline", "--skip-frontend"};
  if (!j.profile.empty()) build.insert(build.end(), {"--profile", j.profile});
  if (j.sign) {
    auto signer = args.get("--sign-command").value_or("");
    require(ios || !signer.empty(), "sign role not granted");
    auto id = fs::path(dir).filename().string();
    auto summary = *project_id + " / " + j.target + " / request " + store::blake3_hex(raw);
    require(write_file(dir + "/sign-request", summary, true), "cannot record signing request");
    fprintf(stderr, "Pending signature: %s. Run tureen worker approve %s on this host.\n", summary.c_str(), id.c_str());
    while (!is_file(dir + "/sign-approved")) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    audit(st.home(), "sign-approved", fs::path(dir).filename(), *peer_pin);
    if (!ios) build.insert(build.end(), {"--sign-command", signer});
  }
  if (ios) {
    // The fixed local adapter consumes data, not a project-provided build script.
    auto index = Value::array();
    for (auto &a : assets) {
      Value entry = Value::object();
      entry.set("entry", Value::string(a.first));
      entry.set("file", Value::string(fs::path(a.second).filename().string()));
      index.push(std::move(entry));
    }
    require(write_file(dir + "/assets.json", json::write(index), true), "cannot stage asset index");
    fs::create_directory(out);
    auto pid = fork();
    require(pid >= 0, "cannot launch platform builder");
    if (!pid) {
      execl(ios_builder->c_str(), ios_builder->c_str(), j.target.c_str(), j.profile.c_str(),
            static_cast<char *>(nullptr));
      _exit(127);
    }
    int status;
    pid_t done;
    do { done = waitpid(pid, &status, 0); } while (done < 0 && errno == EINTR);
    require(done == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 && is_file(out + "/app.ipa"),
            "iOS platform build failed");
  } else {
    require(build_from_worker_files(build, assets) == kOk, "worker packaging failed; inspect worker log");
  }
  fs::directory_iterator it(out);
  require(it != fs::directory_iterator(), "no build output");
  auto data = bounded_file(it->path(), max_output);
  require(++it == fs::directory_iterator(), "unexpected build outputs");
  send_frame(s, j.sign ? "signed" : "built");
  send_frame(s, store::blake3_hex(data));
  send_frame(s, data);
  send_frame(s, bounded_file(project + "/tureen.lock", MiB));
}


void limit(int resource, rlim_t bytes) {
  rlimit r{bytes, bytes};
  require(setrlimit(resource, &r) == 0, "cannot apply job limit");
}

int serve(const Args &a, const store::Store &st) {
  auto pin = a.get("--peer").value_or("");
  require(hash(pin) && !a.get("--project-id").value_or("").empty(), "serve needs --peer and --project-id");
  auto addr = endpoint(a.get("--listen").value_or("127.0.0.1"), a.get("--port").value_or("47101"));
  require((ntohl(addr.sin_addr.s_addr) >> 24) == 127 || a.has("--allow-non-loopback"),
          "non-loopback --listen requires --allow-non-loopback; prefer SSH forwarding");
  auto ctx = context(env("TUREEN_WORKER_CERT"), env("TUREEN_WORKER_KEY"));
  Socket listener{socket(AF_INET, SOCK_STREAM, 0)};
  int on = 1;
  require(listener.fd >= 0 && setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == 0 &&
          bind(listener.fd, socket_address(addr), sizeof(addr)) == 0 &&
          listen(listener.fd, 4) == 0, "cannot bind worker");
  do {
    Socket peer{accept(listener.fd, nullptr, nullptr)};
    require(peer.fd >= 0, "worker accept failed");
    require(fcntl(peer.fd, F_SETFD, FD_CLOEXEC) == 0, "cannot isolate connection");
    deadline(peer.fd);
    auto dir = st.home() + "/tmp/worker-XXXXXX";
    require(mkdtemp(dir.data()) != nullptr, "cannot create private job directory");
    auto id = fs::path(dir).filename().string();
    audit(st.home(), "start", id, pin);
    auto pid = fork();
    require(pid >= 0, "cannot start job");
    if (!pid) {
      close(listener.fd);
      try {
        require(setpgid(0, 0) == 0 && chdir(dir.c_str()) == 0, "cannot isolate job");
        umask(0077);
        static std::array<char *, 1> empty{};
        environ = empty.data();
        require(setenv("TUREEN_HOME", st.home().c_str(), 1) == 0 && setenv("HOME", dir.c_str(), 1) == 0 &&
                setenv("PATH", "/usr/bin:/bin", 1) == 0, "cannot prepare job environment");
        limit(RLIMIT_FSIZE, max_output);
#if defined(__linux__)
        limit(RLIMIT_AS, 1536ul * MiB);
#endif
        limit(RLIMIT_CPU, 90);
        alarm(120); // Remain bounded even if the supervising process exits.
        auto s = authenticate(ctx.get(), peer.fd, pin, true);
        try {
          serve_job(s.get(), st, dir, a);
        } catch (const std::runtime_error &) {
          send_frame(s.get(), "failed");
          throw;
        }
        SSL_shutdown(s.get());
        _exit(0);
      } catch (const std::exception &e) {
        fprintf(stderr, "worker job %s: %s\n", id.c_str(), e.what());
        _exit(1);
      }
    }
    setpgid(pid, pid);
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    int status = 0;
    for (;;) {
      auto r = waitpid(pid, &status, WNOHANG);
      if (r == pid) break;
      require(r == 0 || errno == EINTR, "cannot supervise job");
      if (std::chrono::steady_clock::now() >= end) {
        kill(-pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(-pid, SIGKILL); // Do not leave descendants of a signing tool running.
    fs::remove_all(dir);
    auto ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    audit(st.home(), ok ? "complete" : "failed", id, pin);
    if (a.has("--once")) return ok ? kOk : kFailure;
  } while (true);
}

void publish(const std::string &path, const std::string &bytes) {
  auto tmp = path + ".worker-" + std::to_string(getpid());
  require(write_file(tmp, bytes, true), "cannot stage worker output");
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    unlink(tmp.c_str());
    throw std::runtime_error("cannot publish worker output");
  }
}
}

int worker_build(const Args &a, const std::string &project, const std::string &manifest, const WorkerFiles &assets,
                 const std::string &output, const std::string &filename, const std::string &target) {
  using namespace worker;
  try {
    std::string id = a.get("--worker").value_or("");
    require(id.compare(0, 4, "wrk_") == 0 && hash(id.substr(4)), "expected wrk_<worker SPKI SHA-256>");
    require(filename == fs::path(filename).filename() && filename.find('\0') == std::string::npos,
            "invalid output filename");
    Error err;
    auto st = store::Store::open(err);
    if (!st) throw std::runtime_error("cannot open store");
    auto remote = json::parse(bounded_file(st->home() + "/workers/" + id + ".json", 4096));
    require(remote.ok(), "invalid worker endpoint record");
    auto addr = endpoint(field(remote.value, "address"), field(remote.value, "port"));
    auto ctx = context(env("TUREEN_WORKER_CERT"), env("TUREEN_WORKER_KEY"));
    Socket peer{socket(AF_INET, SOCK_STREAM, 0)};
    deadline(peer.fd);
    require(connect(peer.fd, socket_address(addr), sizeof(addr)) == 0, "worker unreachable");
    auto s = authenticate(ctx.get(), peer.fd, id.substr(4), false);
    Value request = Value::object(), files = Value::array();
    std::vector<std::string> blobs;
    size_t total = 0;
    auto add = [&](std::string name, std::string blob) {
      require(blob.size() <= max_input - total && blobs.size() < 4096, "job input quota exceeded");
      total += blob.size();
      Value f = Value::object();
      f.set("path", Value::string(std::move(name)));
      f.set("hash", Value::string(store::blake3_hex(blob)));
      f.set("size", Value::number(static_cast<int64_t>(blob.size())));
      files.push(std::move(f));
      blobs.push_back(std::move(blob));
    };
    add("manifest", manifest);
    auto lockpath = project + "/tureen.lock";
    std::optional<std::string> initial_lock;
    if (fs::exists(lockpath)) {
      initial_lock = bounded_file(lockpath, MiB);
      add("lock", *initial_lock);
    }
    auto root = fs::canonical(project);
    for (auto &f : assets) {
      auto rel = fs::canonical(f.second).lexically_relative(root);
      require(!rel.empty() && *rel.begin() != "..", "asset outside project");
      add("a/" + f.first, bounded_file(f.second, max_file));
    }
    request.set("protocol", Value::string("tureen-worker/1"));
    request.set("target", Value::string(target));
    request.set("profile", Value::string(a.get("--profile").value_or("")));
    request.set("sign", Value::boolean(a.has("--sign")));
    request.set("files", std::move(files));
    auto raw = json::write(request);
    parse_job(raw);
    send_frame(s.get(), raw);
    int sent = 0;
    for (auto &blob : blobs) {
      auto response = receive_frame(s.get(), 32);
      if (response == "need") { send_frame(s.get(), blob); ++sent; }
      else require(response == "have", "worker rejected build inputs");
    }
    require(receive_frame(s.get(), 32) == (a.has("--sign") ? "signed" : "built"), "worker rejected build");
    auto digest = receive_frame(s.get(), 64), data = receive_frame(s.get(), max_output);
    auto lock = receive_frame(s.get(), MiB);
    require(store::blake3_hex(data) == digest, "worker result hash mismatch");
    auto parsed = store::parse_lockfile(lock, err);
    require(parsed && std::any_of(parsed->begin(), parsed->end(), [&](const auto &entry) {
      return entry.id.name == "runtime" && entry.id.target == target && entry.id.flavor == "release";
    }), "invalid worker lockfile");
    require(initial_lock ? (fs::exists(lockpath) && bounded_file(lockpath, MiB) == *initial_lock) :
            !fs::exists(lockpath), "project lockfile changed during remote build");
    fs::create_directories(output);
    auto path = join_path(output, filename);
    publish(path, data);
    publish(lockpath, lock);
    Value v = Value::object();
    v.set("artifact", Value::string(path));
    v.set("blake3", Value::string(digest));
    v.set("uploaded", Value::number(sent));
    v.set("signed", Value::boolean(a.has("--sign")));
    if (a.has("--json")) print_ok(v); else printf("%s\n", path.c_str());
    return kOk;
  } catch (const std::exception &e) {
    return report({"E_WORKER", e.what(), "", kFailure}, a.has("--json"));
  }
}

int worker_main(const std::vector<std::string> &args) {
  std::string error;
  auto a = parse_args(args, {"--help", "--once", "--json", "--allow-non-loopback"}, {"--listen", "--port", "--peer", "--project-id",
                      "--sign-command", "--ios-builder"}, error);
  if (a && a->has("--help")) {
    puts("tureen worker approve <job-id>\ntureen worker serve --peer <host SPKI SHA-256> --project-id <app.id> [--listen <IPv4>] [--port <port>]"
         " [--allow-non-loopback] [--once] [--sign-command <local signer>] [--ios-builder <absolute executable>]\nIdentity: TUREEN_WORKER_CERT and TUREEN_WORKER_KEY.");
    return kOk;
  }
  bool approve = a && a->positional.size() == 2 && a->positional.front() == "approve";
  if (!a || (!approve && a->positional != std::vector<std::string>{"serve"}))
    return report({"E_USAGE", error.empty() ? "expected worker serve" : error, "", kUsage}, a && a->has("--json"));
  try {
    Error e;
    auto st = store::Store::open(e);
    if (!st) return report(e, a->has("--json"));
    if (approve) {
      auto id = a->positional.back();
      require(id.size() == 13 && id.substr(0, 7) == "worker-" &&
              id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", 7) ==
                  std::string::npos && isatty(STDIN_FILENO), "approval requires a job ID and a local terminal");
      auto dir = st->home() + "/tmp/" + id;
      auto summary = bounded_file(dir + "/sign-request", 512);
      fprintf(stderr, "Approve signature for %s? Type sign: ", summary.c_str());
      std::array<char, 16> line{};
      require(fgets(line.data(), static_cast<int>(line.size()), stdin) && std::string(line.data()) == "sign\n", "signature declined");
      require(write_file(dir + "/sign-approved", summary, true), "cannot approve job");
      return kOk;
    }
    return serve(*a, *st);
  } catch (const std::exception &e) { return report({"E_WORKER", e.what(), "", kFailure}, a->has("--json")); }
}
}
