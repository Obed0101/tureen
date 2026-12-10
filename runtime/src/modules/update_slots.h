// Linux packaged updates keep the original entry point intact. The only
// commit point is a rename of a symlink inside the installation directory.
#pragma once

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tureen::update {
namespace fs = std::filesystem;
constexpr int kHealthy = 78;
inline constexpr char kTrialFlag[] = "--tureen-trial-start";

inline bool slot(const fs::path &name) { return name == ".tureen-slot-a" || name == ".tureen-slot-b"; }
inline fs::path root(const fs::path &app) { return slot(app.filename()) ? app.parent_path() : app; }

class Lock {
 public:
  explicit Lock(const fs::path &base, bool wait = false) {
    fd_ = open(base.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    // A trial pointer in a shared writable directory is not an authorization
    // to execute another user's program.
    struct stat st{};
    if (fd_ >= 0 && (fstat(fd_, &st) != 0 || (st.st_uid != geteuid() && st.st_uid != 0) ||
                      (st.st_mode & (S_IWGRP | S_IWOTH)) || flock(fd_, LOCK_EX | (wait ? 0 : LOCK_NB)) != 0)) {
      close(fd_);
      fd_ = -1;
    }
  }
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;
  void release() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
  }
  ~Lock() { release(); }
  bool held() const { return fd_ >= 0; }

 private:
  int fd_;
};

inline fs::path pointer(const fs::path &base, const char *name) {
  std::error_code ec;
  fs::path result = fs::read_symlink(base / name, ec);
  if (ec == std::errc::no_such_file_or_directory) return {};
  if (ec || !slot(result) || !fs::is_directory(fs::symlink_status(base / result)))
    throw fs::filesystem_error("invalid update slot", base / name, std::make_error_code(std::errc::invalid_argument));
  return result;
}

// Called under the installation lock after every download has been verified.
// A new file does not appear in the previous version, even after a crash.
inline void publish(const fs::path &app, const fs::path &staged, const std::string &id, const std::string &version) {
  const auto base = root(app);
  auto current = pointer(base, ".tureen-current");
  if ((!current.empty() ? base / current : base) != app || !pointer(base, ".tureen-trial").empty())
    throw std::runtime_error("restart before installing another update");
  const fs::path next = current == ".tureen-slot-a" ? ".tureen-slot-b" : ".tureen-slot-a";
  for (auto &item : fs::directory_iterator(app)) {
    auto name = item.path().filename();
    if (name.string().front() == '.') continue;
    if (!fs::is_regular_file(item.symlink_status()))
      throw std::runtime_error("updates require a flat package of regular files");
    if (fs::exists(staged / name))
      fs::permissions(staged / name, item.status().permissions() &
                        (fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all));
    else
      fs::copy_file(item.path(), staged / name);
  }
  std::ofstream identity(staged / ".tureen-identity");
  identity << id << '\n' << version << '\n';
  identity.close();
  if (!identity) throw std::runtime_error("cannot save update identity");
  fs::remove_all(base / next);
  fs::rename(staged, base / next);
  fs::create_symlink(next, base / ".tureen-trial");
}

inline int wait_for_exit(pid_t child) {
  int status;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) return 2;
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

// Start the actual app once. Neither a successful preflight nor exit(0)
// commits a slot: only the window's initial-load callback writes this byte.
inline pid_t start_trial(const fs::path &exe, char **argv) {
  int pipefd[2];
  if (pipe2(pipefd, O_CLOEXEC) != 0) return -1;
  // GUI launchers need not provide stdio. Never mistake stdout/stderr
  // from the app for a readiness notification.
  if (pipefd[1] <= STDERR_FILENO) {
    int writer = fcntl(pipefd[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    close(pipefd[1]);
    if (writer < 0) {
      close(pipefd[0]);
      return -1;
    }
    pipefd[1] = writer;
  }
  std::string flag(kTrialFlag), fd_arg = std::to_string(pipefd[1]);
  std::vector<char *> args{argv[0], flag.data(), fd_arg.data()};
  for (auto p = argv + 1; *p; ++p) args.push_back(*p);
  args.push_back(nullptr);
  const pid_t parent = getpid(), child = fork();
  if (child == 0) {
    close(pipefd[0]);
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent || fcntl(pipefd[1], F_SETFD, 0) < 0) _exit(2);
    execv(exe.c_str(), args.data());
    _exit(2);
  }
  close(pipefd[1]);
  bool ready = false;
  if (child > 0) {
    using namespace std::chrono;
    const auto deadline = steady_clock::now() + seconds(15);
    pollfd fd{pipefd[0], POLLIN, 0};
    for (;;) {
      auto ms = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
      if (ms <= 0) break;
      if (poll(&fd, 1, static_cast<int>(ms)) < 0 && errno == EINTR) continue;
      char byte;
      ready = (fd.revents & POLLIN) && read(fd.fd, &byte, 1) == 1 && byte == 'R';
      break;
    }
    if (!ready) {
      kill(child, SIGKILL);
      wait_for_exit(child);
    }
  }
  close(pipefd[0]);
  return ready ? child : -1;
}

// -1 means continue in the base executable. Consume the trial before
// launching it so supervisor death before readiness keeps the previous slot.
inline int launch(const fs::path &exe, char **argv, bool try_update = true) {
  auto base = exe.parent_path();
  if (slot(base.filename())) return -1;
  // While the first trial is starting both pointers can be absent. Its
  // slot directory is still present; a second launcher must take the lock.
  if (!fs::exists(base / ".tureen-slot-a") && !fs::is_symlink(base / ".tureen-current") &&
      !fs::is_symlink(base / ".tureen-trial")) return -1;
  Lock lock(base, true);
  if (!lock.held()) throw std::runtime_error("cannot lock update slots");
  auto current = pointer(base, ".tureen-current"), trial = pointer(base, ".tureen-trial");
  if (try_update && !trial.empty()) {
    fs::remove(base / ".tureen-trial");
    pid_t child = start_trial(base / trial / exe.filename(), argv);
    if (child > 0) {
      auto tmp = base / ".tureen-commit";
      fs::remove(tmp);
      fs::create_symlink(trial, tmp);
      fs::rename(tmp, base / ".tureen-current");
      lock.release();
      return wait_for_exit(child);
    }
    std::fprintf(stderr, "tureen: update health check failed; starting the previous version\n");
  }
  if (!current.empty()) {
    execv((base / current / exe.filename()).c_str(), argv);
    std::perror("tureen: cannot execute selected update; using base package");
  }
  return -1;
}
}  // namespace tureen::update
