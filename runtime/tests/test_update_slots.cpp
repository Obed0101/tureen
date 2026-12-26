// Update slots and the packaged launcher (src/modules/update_slots.h) on
// every desktop platform: publish, first-start trial, commit, rollback and
// pointer checks, with real processes. argv[1] is the update_standin
// executable, which runs the same launcher code as tureen-runtime.
#if defined(_WIN32)
#include "update_slots.h"
#else
#include <spawn.h>
#include <sys/wait.h>

#include "update_slots.h"
extern char **environ;
#endif

#include <array>
#include <fstream>
#include <random>
#include <sstream>

#include "check.h"

namespace update = tureen::update;
namespace fs = std::filesystem;

namespace {

fs::path g_standin;

#if defined(_WIN32)
const char *kExe = "demo.exe";
#else
const char *kExe = "demo";
#endif

fs::path temp_dir() {
  std::random_device rd;
  for (int i = 0; i < 100; ++i) {
    auto t = fs::temp_directory_path() / ("tureen-slots-" + std::to_string(rd()));
    std::error_code ec;
    if (fs::create_directory(t, ec)) {
      fs::permissions(t, fs::perms::owner_all);
      return fs::canonical(t);
    }
  }
  return {};
}

void write_file(const fs::path &p, const std::string &text) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << text;
}

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string last_line(const fs::path &p) {
  std::istringstream in(read_file(p));
  std::string line, last;
  while (std::getline(in, line))
    if (!line.empty()) last = line;
  return last;
}

// A package directory: the stand-in and its behavior.
void install(const fs::path &dir, const std::string &behavior) {
  fs::create_directories(dir);
  fs::copy_file(g_standin, dir / kExe, fs::copy_options::overwrite_existing);
  write_file(dir / "behavior.txt", behavior);
}

int run(const fs::path &exe, const std::vector<std::string> &args) {
#if defined(_WIN32)
  std::wstring line = update::quote_arg(exe.wstring());
  for (const auto &a : args) line += L" " + update::quote_arg(fs::u8path(a).wstring());
  STARTUPINFOW si{};
  si.cb = sizeof si;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return -1;
  CloseHandle(pi.hThread);
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  return static_cast<int>(code);
#else
  std::string path = exe.string();
  std::vector<std::string> all{path};
  all.insert(all.end(), args.begin(), args.end());
  std::vector<char *> av;
  for (auto &s : all) av.push_back(s.data());
  av.push_back(nullptr);
  pid_t pid = 0;
  if (posix_spawn(&pid, path.c_str(), nullptr, nullptr, av.data(), environ) != 0) return -1;
  return update::wait_for_exit(pid);
#endif
}

fs::path stage(const fs::path &base, const std::string &behavior) {
  auto s = base / ".tureen-update-test";
  fs::remove_all(s);
  install(s, behavior);
  return s;
}

}  // namespace

TEST(trial_commit_rollback) {
  const fs::path base = temp_dir();
  install(base, "ready 7");
  const fs::path exe = base / kExe, log = base / "run.log";
  // No update: the base package runs.
  CHECK_EQ(run(exe, {}), 7);
  CHECK_EQ(last_line(log), base.filename().string());

  // A published update is a trial; --version does not consume it.
  update::publish(base, stage(base, "ready 42"), "demo", "2.0.0");
  CHECK_EQ(update::pointer(base, ".tureen-trial"), fs::path(".tureen-slot-a"));
  CHECK_EQ(read_file(base / ".tureen-slot-a" / ".tureen-identity"), std::string("demo\n2.0.0\n"));
  CHECK_EQ(run(exe, {"--version"}), 7);
  CHECK_EQ(update::pointer(base, ".tureen-trial"), fs::path(".tureen-slot-a"));

  // The first start of a ready trial commits it; arguments are forwarded.
  CHECK_EQ(run(exe, {"a b", "c\"d"}), 42);
  CHECK_EQ(last_line(log), std::string(".tureen-slot-a trial a b c\"d"));
  CHECK(update::pointer(base, ".tureen-trial").empty());
  CHECK_EQ(update::pointer(base, ".tureen-current"), fs::path(".tureen-slot-a"));
  CHECK_EQ(run(exe, {"again"}), 42);
  CHECK_EQ(last_line(log), std::string(".tureen-slot-a again"));

  // Only the running version can publish, and only one trial at a time.
  bool refused = false;
  try {
    update::publish(base, stage(base, "ready 1"), "demo", "3.0.0");
  } catch (const std::exception &) {
    refused = true;
  }
  CHECK(refused);

  // A trial that never reports its first page rolls back to slot A; the
  // files of slot A are not touched.
  const fs::path first = base / ".tureen-slot-a";
  auto s = stage(base, "fail 5");
  write_file(s / "trial-only.txt", "trial");
  update::publish(first, s, "demo", "3.0.0");
  CHECK_EQ(update::pointer(base, ".tureen-trial"), fs::path(".tureen-slot-b"));
  CHECK_EQ(run(exe, {}), 42);
  CHECK(update::pointer(base, ".tureen-trial").empty());
  CHECK_EQ(update::pointer(base, ".tureen-current"), fs::path(".tureen-slot-a"));
  CHECK(!fs::exists(first / "trial-only.txt"));
  CHECK(read_file(log).find(".tureen-slot-b trial") != std::string::npos);
  CHECK_EQ(run(exe, {}), 42);

  // A trial that cannot start at all rolls back too.
  s = stage(base, "ready 9");
  write_file(s / kExe, "not a program");
  update::publish(first, s, "demo", "3.0.1");
  CHECK_EQ(run(exe, {}), 42);
  CHECK_EQ(update::pointer(base, ".tureen-current"), fs::path(".tureen-slot-a"));

  // A good trial from slot A replaces slot B.
  update::publish(first, stage(base, "ready 43"), "demo", "3.0.2");
  CHECK_EQ(run(exe, {}), 43);
  CHECK_EQ(update::pointer(base, ".tureen-current"), fs::path(".tureen-slot-b"));

  // Pointers name a slot and nothing else.
#if defined(_WIN32)
  write_file(base / ".tureen-current", "..\\elsewhere");
#else
  fs::remove(base / ".tureen-current");
  fs::create_symlink("..", base / ".tureen-current");
#endif
  CHECK_EQ(run(exe, {}), 2);
  fs::remove_all(base);
}

TEST(lock_is_exclusive) {
  const fs::path base = temp_dir();
  {
    update::Lock a(base);
    CHECK(a.held());
    update::Lock b(base);
    CHECK(!b.held());
  }
  update::Lock c(base);
  CHECK(c.held());
  c.release();
#if !defined(_WIN32)
  // Not in a directory that others can write to.
  fs::permissions(base, fs::perms::owner_all | fs::perms::others_write);
  update::Lock d(base);
  CHECK(!d.held());
  fs::permissions(base, fs::perms::owner_all);
#endif
  fs::remove_all(base);
}

TEST(macos_bundle_layout) {
  // X.app/Contents/{MacOS/demo, Resources/demo.tpak, Info.plist}: the slot
  // holds the files flat, next to the executable.
  const fs::path root = temp_dir(), contents = root / "X.app" / "Contents", app = contents / "MacOS";
  install(app, "ready 0");
  fs::create_directories(contents / "Resources");
  write_file(contents / "Resources" / "demo.tpak", "pack");
  write_file(contents / "Info.plist", "plist");
  auto s = app / ".tureen-update-test";
  fs::create_directories(s);
  write_file(s / "demo.tpak", "new pack");
  update::publish(app, s, "demo", "2.0.0");
  const fs::path slot = app / ".tureen-slot-a";
  CHECK_EQ(read_file(slot / "demo.tpak"), std::string("new pack"));
  CHECK_EQ(read_file(slot / "Info.plist"), std::string("plist"));
  CHECK(fs::exists(slot / kExe) && fs::exists(slot / "behavior.txt"));
  CHECK_EQ(read_file(contents / "Resources" / "demo.tpak"), std::string("pack"));
  // Nested resources (for example localizations) are not a flat package.
  fs::create_directories(contents / "Resources" / "en.lproj");
  bool refused = false;
  try {
    update::package_files(app);
  } catch (const std::exception &) {
    refused = true;
  }
  CHECK(refused);
  fs::remove_all(root);
}

#if defined(_WIN32)
TEST(webview2_data_is_not_package) {
  // WebView2 keeps its default user data next to the executable; an update
  // neither copies it into the slot nor refuses the package because of it.
  const fs::path base = temp_dir();
  install(base, "ready 0");
  fs::create_directories(base / (kExe + std::string(".WebView2")) / "EBWebView");
  write_file(base / (kExe + std::string(".WebView2")) / "EBWebView" / "Local State", "{}");
  update::publish(base, stage(base, "ready 5"), "demo", "2.0.0");
  CHECK(fs::exists(base / ".tureen-slot-a" / kExe));
  CHECK(!fs::exists(base / ".tureen-slot-a" / (kExe + std::string(".WebView2"))));
  fs::remove_all(base);
}
#endif

// ---- size and offset checks on untrusted launcher input ----

TEST(parse_decimal_rejects_malformed_and_overflowing_input) {
  CHECK_EQ(update::parse_decimal<int>("0"), std::optional<int>(0));
  CHECK_EQ(update::parse_decimal<int>("42"), std::optional<int>(42));
  CHECK_EQ(update::parse_decimal<int>("0007"), std::optional<int>(7));
  CHECK_EQ(update::parse_decimal<int>("2147483647"), std::optional<int>(2147483647));
  CHECK_EQ(update::parse_decimal<uint32_t>("4294967295"), std::optional<uint32_t>(4294967295u));
  CHECK_EQ(update::parse_decimal<uint64_t>("18446744073709551615"),
           std::optional<uint64_t>(18446744073709551615ull));
  // One past the largest value, and far past it.
  CHECK(!update::parse_decimal<int>("2147483648"));
  CHECK(!update::parse_decimal<uint32_t>("4294967296"));
  CHECK(!update::parse_decimal<uint64_t>("18446744073709551616"));
  CHECK(!update::parse_decimal<int>("99999999999999999999999999999999"));
  // Not a plain decimal number.
  for (const char *bad : {"", "-1", "+1", " 1", "1 ", "1x", "x1", "0x10", "1.0", "1e3"})
    CHECK(!update::parse_decimal<int>(bad));
  CHECK(!update::parse_decimal<int>(std::string_view("1\0", 2)));
}

namespace {
// A mutable argument vector, as main receives it.
using Args = std::vector<std::string>;
struct Argv {
  std::vector<std::string> text;
  std::vector<char *> ptrs;
  explicit Argv(const Args &args) : text(args) {
    for (auto &a : text) ptrs.push_back(a.data());
    ptrs.push_back(nullptr);
  }
  Argv(const Argv &) = delete;
  Argv &operator=(const Argv &) = delete;
  char **get() { return ptrs.data(); }
  int argc() const { return static_cast<int>(text.size()); }
};

const fs::path kSlotExe = fs::path("base") / ".tureen-slot-a" / kExe;
}  // namespace

TEST(argv_span_counts_to_the_terminator) {
  Argv a(Args{"demo", "one", "two"});
  auto s = update::argv_span(a.get());
  CHECK_EQ(s.size(), size_t{4});
  CHECK(tureen::safety::at(s, 3) == nullptr);
  Argv empty(Args{});
  CHECK_EQ(update::argv_span(empty.get()).size(), size_t{1});
}

TEST(take_trial_args_rejects_malformed_input) {
  const std::string flag = update::kTrialFlag;
  for (const char *bad : {"", "abc", "-5", "+5", "5 ", "99999999999999999999", "18446744073709551616", "0"}) {
    Argv a(Args{"demo", flag, bad, "--keep"});
    int argc = a.argc();
    update::Ready ready;
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, a.get(), ready), -1);
    CHECK_EQ(argc, 4);
    CHECK_EQ(std::string(a.ptrs.at(1)), flag);
  }
#if !defined(_WIN32)
  // The standard streams are never a readiness pipe.
  for (const char *std_fd : {"1", "2"}) {
    Argv a(Args{"demo", flag, std_fd});
    int argc = a.argc();
    update::Ready ready;
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, a.get(), ready), -1);
  }
#endif
  // argc that does not match the vector.
  {
    Argv a(Args{"demo", flag, "7"});
    int argc = 5;
    update::Ready ready;
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, a.get(), ready), -1);
    CHECK_EQ(argc, 5);
    a.ptrs.insert(a.ptrs.end() - 1, a.text.front().data());
    argc = a.argc();
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, a.get(), ready), -1);
    CHECK_EQ(argc, 3);
    CHECK(a.ptrs.at(1) == a.text.at(1).data());
  }
  // Not a trial: outside a slot, another first argument, too few arguments.
  {
    Argv a(Args{"demo", flag, "abc"});
    int argc = a.argc();
    update::Ready ready;
    CHECK_EQ(update::take_trial_args(fs::path("base") / kExe, argc, a.get(), ready), 0);
    Argv b(Args{"demo", "--other", "abc"});
    argc = b.argc();
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, b.get(), ready), 0);
    Argv c(Args{"demo", flag});
    argc = c.argc();
    CHECK_EQ(update::take_trial_args(kSlotExe, argc, c.get(), ready), 0);
  }
}

#if defined(__linux__)
TEST(take_trial_args_consumes_a_valid_pipe) {
  std::array<int, 2> fds{-1, -1};
  CHECK(pipe(fds.data()) == 0);
  Argv a(Args{"demo", update::kTrialFlag, std::to_string(fds[1]), "--keep", "last"});
  int argc = a.argc();
  update::Ready ready;
  CHECK_EQ(update::take_trial_args(kSlotExe, argc, a.get(), ready), 1);
  CHECK_EQ(argc, 3);
  CHECK_EQ(std::string(a.ptrs.at(1)), std::string("--keep"));
  CHECK_EQ(std::string(a.ptrs.at(2)), std::string("last"));
  CHECK(a.ptrs.at(3) == nullptr);
  CHECK_EQ(ready.fd, fds[1]);
  // The read end is not a write-only pipe.
  Argv b(Args{"demo", update::kTrialFlag, std::to_string(fds[0])});
  argc = b.argc();
  update::Ready other;
  CHECK_EQ(update::take_trial_args(kSlotExe, argc, b.get(), other), -1);
  CHECK(update::signal_ready(ready));
  char byte = 0;
  CHECK(read(fds[0], &byte, 1) == 1 && byte == 'R');
  close(fds[0]);
}
#endif

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: test_update_slots <update_standin>\n");
    return 2;
  }
  g_standin = fs::absolute(argv[1]);
  return check::run_all();
}
