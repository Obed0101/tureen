// process module: runs only the commands declared in
// modules.process.commands of tureen.json. There is no shell. Each
// template item is a literal, a typed value the page fills in (enum, regex
// or path in the fs scope, checked after resolving symlinks), a repeated
// group or a zero-or-one block. The environment holds only the declared
// variables, the names listed in inheritEnv, and a small base environment.
//
// POSIX desktops only (Linux and macOS). On Windows and Android the operations return
// E_UNSUPPORTED (not implemented: CreateProcess with an explicit
// environment block and argument quoting).
#include <regex>

#include "std_modules.h"

#if !defined(_WIN32) && !defined(__ANDROID__)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <thread>

#include "safety/owner_link.h"
#include "safety/sync.h"

extern char **environ;
#endif

namespace tureen::mod {

#if defined(_WIN32) || defined(__ANDROID__)

void register_process(Runtime &rt, StdContext &) {
  for (const char *op : {"process.run", "process.spawn", "process.write", "process.kill", "process.setProgramOverride",
                        "process.clearProgramOverride"})
    rt.register_op(op, {}, [](Request &r) {
#if defined(__ANDROID__)
      r.responder.respond(Result::error(code::kUnsupported, "process is not implemented on Android"));
#else
      r.responder.respond(Result::error(code::kUnsupported, "process is not implemented on Windows"));
#endif
    });
}

#else

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxOutput = 16u << 20;
constexpr size_t kMaxSpawnedPerWindow = 32;
// Caller-supplied arguments: total argv entries (including argv[0]), one
// argument, and the total bytes of all arguments.
constexpr size_t kMaxArgv = 1024;
constexpr size_t kMaxArgBytes = 8192;

// libstdc++ matches with a depth-first executor that recurses once per input
// character, so an 8 KiB argument can exhaust the stack (seen under ASan).
// Its __polynomial mode uses the breadth-first executor, whose recursion is
// bounded by the size of the pattern. Patterns with back-references are
// rejected in that mode; they fall back to the default executor.
bool regex_match_bounded(const std::string &v, const std::string &pattern) {
#if defined(__GLIBCXX__)
  try {
    return std::regex_match(v, std::regex(pattern, std::regex::ECMAScript | std::regex_constants::__polynomial));
  } catch (const std::regex_error &e) {
    if (e.code() != std::regex_constants::error_complexity) throw;
  }
#endif
  return std::regex_match(v, std::regex(pattern, std::regex::ECMAScript));
}
constexpr size_t kMaxArgvBytes = 1u << 20;
constexpr size_t kMaxGroupRows = 128;  // also the default and the manifest maximum
// Program overrides: the runtime-private file holds at most 256 commands and
// 1 MiB. The directory is 0700, the file 0600.
constexpr size_t kMaxOverrideEntries = 256;
constexpr size_t kMaxOverrideBytes = 1u << 20;

struct Prepared {
  std::string program;
  std::vector<std::string> argv, envp;
  std::string cwd;
  std::string stdout_file;  // empty: capture stdout
};

// The app-global program overrides (process.setProgramOverride). The store
// lives outside every page-writing scope: $APPDATA/.tureen is registered as
// a private path, so fs and the asset routes deny it even when the page has
// $APPDATA/** in its scope.
struct ProgramOverrideStore {
  // Main thread only. Workers receive a resolved Prepared, never this map.
  std::string dir;   // runtime-private directory, mode 0700
  std::string file;  // JSON file in `dir`, mode 0600
  std::map<std::string, std::string> overrides;  // command -> canonical path
  bool usable = false;  // the platform reported an app data directory
};

bool command_name_ok(std::string_view s) {
  if (s.empty() || s.size() > 64) return false;
  for (char c : s)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
          c == '.'))
      return false;
  return true;
}

// An existing, executable regular file. Symlinks are followed by stat().
bool executable_file(const std::string &path) {
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

// Expands only the three variables a program candidate may use. The other
// scope variables ($HOME, $DOCUMENT, ...) do not name programs.
std::optional<std::string> expand_program(const std::string &raw,
                                          const std::map<std::string, std::string> &vars) {
  for (const char *name : {"$EXEDIR", "$RESOURCE", "$APPDATA"}) {
    auto it = vars.find(name);
    if (it == vars.end() || it->second.empty()) continue;
    size_t n = std::strlen(name);
    if (raw == name) return it->second;
    if (raw.size() > n && raw.compare(0, n, name) == 0 && raw[n] == '/') return it->second + raw.substr(n);
  }
  return std::nullopt;
}

std::optional<std::string> find_in_path(const std::string &name) {
  std::string path = env_utf8("PATH");
  for (size_t start = 0; start <= path.size();) {
    size_t end = path.find(':', start);
    if (end == std::string::npos) end = path.size();
    std::string dir = path.substr(start, end - start);
    start = end + 1;
    if (dir.empty() || dir[0] != '/') continue;  // relative PATH entries are ignored
    std::string candidate = dir + "/" + name;
    if (executable_file(candidate)) return candidate;
  }
  return std::nullopt;
}

std::optional<std::string> resolve_candidate(const std::string &raw,
                                             const std::map<std::string, std::string> &vars) {
  if (fs::u8path(raw).is_absolute())
    return executable_file(raw) ? std::optional<std::string>(raw) : std::nullopt;
  if (auto expanded = expand_program(raw, vars))
    return executable_file(*expanded) ? expanded : std::nullopt;
  if (raw.find('/') != std::string::npos || raw.find('\\') != std::string::npos) return std::nullopt;
  return find_in_path(raw);
}

int write_all(int fd, std::string_view data) {
  while (!data.empty()) {
    ssize_t n = ::write(fd, data.data(), data.size());
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return n == 0 ? EIO : errno;
    data.remove_prefix(static_cast<size_t>(n));
  }
  return 0;
}

// Parses the override file. A malformed, oversized, duplicate-key or
// unknown-shape file is refused as a whole; the caller logs the reason.
bool parse_overrides(const std::string &text, std::map<std::string, std::string> &out, std::string &why) {
  json::Limits limits;
  limits.max_bytes = kMaxOverrideBytes;
  limits.max_depth = 8;
  auto parsed = json::parse(text, limits);
  if (!parsed.ok()) {
    why = "not valid JSON (damaged or duplicate keys)";
    return false;
  }
  const json::Value &root = parsed.value;
  if (!root.is_object()) {
    why = "the top level is not an object";
    return false;
  }
  if (root.fields().size() != 2 || !root.get("version") || !root.get("overrides")) {
    why = "expected exactly a version and an overrides object";
    return false;
  }
  const json::Value *version = root.get("version");
  if (!version->is_number() || version->as_int() != 1) {
    why = "unsupported version";
    return false;
  }
  const json::Value *overrides = root.get("overrides");
  if (!overrides->is_object()) {
    why = "overrides is not an object";
    return false;
  }
  if (overrides->fields().size() > kMaxOverrideEntries) {
    why = "more than " + std::to_string(kMaxOverrideEntries) + " entries";
    return false;
  }
  for (const auto &kv : overrides->fields()) {
    if (!command_name_ok(kv.first) || !kv.second.is_string()) {
      why = "an entry has an invalid command name or path";
      return false;
    }
    const std::string &path = kv.second.text();
    if (path.empty() || path.size() > 4096 || path.find('\0') != std::string::npos ||
        !fs::u8path(path).is_absolute()) {
      why = "an entry path is not absolute";
      return false;
    }
    out.emplace(kv.first, path);
  }
  return true;
}

// Loads the store once, before any command runs. Failures are logged and
// leave an empty store; they never stop the runtime.
void load_overrides(Runtime &rt, const StdContext &ctx, ProgramOverrideStore &store) {
  if (ctx.dirs.app_data.empty()) {
    app_log(ctx, "warn", "program overrides disabled: the platform reports no app data directory");
    return;
  }
  fs::path dir = fs::u8path(ctx.dirs.app_data) / ".tureen";
  std::string lexical = dir.u8string();
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    app_log(ctx, "warn", "program overrides disabled: cannot create the private directory");
    return;
  }
  struct stat ds {};
  if (::lstat(lexical.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) {
    app_log(ctx, "warn", "program overrides disabled: the private path is not a directory");
    return;
  }
  if (::chmod(lexical.c_str(), 0700) != 0)
    app_log(ctx, "warn", "program overrides: cannot set the private directory to mode 0700");
  auto canonical = resolve_path(lexical);
  store.dir = canonical ? *canonical : lexical;
  rt.add_private_path(store.dir);
  store.file = (fs::u8path(store.dir) / "program-overrides.json").u8string();
  store.usable = true;

  int fd = ::open(store.file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    if (errno != ENOENT) app_log(ctx, "warn", "program overrides: cannot open the override file");
    return;
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    app_log(ctx, "warn", "program overrides: the override file is not a regular file; ignoring it");
    return;
  }
  if (st.st_size > static_cast<off_t>(kMaxOverrideBytes)) {
    ::close(fd);
    app_log(ctx, "warn", "program overrides: the override file is larger than 1 MiB; ignoring it");
    return;
  }
  if ((st.st_mode & 0777) != 0600 && ::fchmod(fd, 0600) != 0)
    app_log(ctx, "warn", "program overrides: cannot tighten the override file to mode 0600");
  std::string text;
  std::array<char, 65536> buf;
  for (;;) {
    ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) {
      ::close(fd);
      app_log(ctx, "warn", "program overrides: cannot read the override file; ignoring it");
      return;
    }
    if (n == 0) break;
    text.append(buf.data(), static_cast<size_t>(n));
    if (text.size() > kMaxOverrideBytes) {
      ::close(fd);
      app_log(ctx, "warn", "program overrides: the override file is larger than 1 MiB; ignoring it");
      return;
    }
  }
  ::close(fd);
  std::map<std::string, std::string> parsed;
  std::string why;
  if (!parse_overrides(text, parsed, why)) {
    app_log(ctx, "warn", "program overrides: ignoring the override file: " + why);
    return;
  }
  store.overrides = std::move(parsed);
}

// Writes the store atomically: a 0600 temporary file in the 0700 directory,
// fsync, then rename. Returns 0 or an errno.
int save_overrides(const ProgramOverrideStore &store, const std::map<std::string, std::string> &overrides) {
  json::Value map = json::Value::object();
  for (const auto &kv : overrides) map.set(kv.first, json::Value::string(kv.second));
  json::Value root = json::Value::object();
  root.set("version", json::Value::number(1));
  root.set("overrides", std::move(map));
  std::string text = json::write(root);
  if (text.size() > kMaxOverrideBytes) return EFBIG;
  std::error_code ec;
  fs::create_directories(fs::u8path(store.dir), ec);
  if (ec) return EIO;
  struct stat ds {};
  if (::lstat(store.dir.c_str(), &ds) != 0 || !S_ISDIR(ds.st_mode)) return ENOTDIR;
  if (::chmod(store.dir.c_str(), 0700) != 0) return errno;
  std::string tmpl = (fs::u8path(store.dir) / ".program-overrides.XXXXXX").u8string();
  std::vector<char> name(tmpl.begin(), tmpl.end());
  name.push_back('\0');
  int fd = ::mkstemp(name.data());
  if (fd < 0) return errno;
  int error = 0;
  if (::fchmod(fd, 0600) != 0) error = errno;
  if (!error) error = write_all(fd, text);
  if (!error && ::fsync(fd) != 0) error = errno;
  if (::close(fd) != 0 && !error) error = errno;
  if (!error && ::rename(name.data(), store.file.c_str()) != 0) error = errno;
  if (error) ::unlink(name.data());
  if (error) return error;
  int dirfd = ::open(store.dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dirfd >= 0) {
    ::fsync(dirfd);
    ::close(dirfd);
  }
  return 0;
}

// Builds argv and the environment of a declared command, or responds with
// an error and returns nullopt.
std::optional<Prepared> prepare(Runtime &rt, Request &r, const StdContext &ctx, const ProgramOverrideStore &overrides) {
  const std::string &name = r.args.get("command")->text();
  auto it = ctx.config.commands.find(name);
  if (it == ctx.config.commands.end()) {
    r.responder.respond(Result::error(code::kNotFound, "no command \"" + name + "\" in modules.process.commands"));
    return std::nullopt;
  }
  const ModuleConfig::Command &c = it->second;
  std::vector<std::string> given;
  if (const json::Value *a = r.args.get("args"))
    for (const auto &x : a->items()) given.push_back(x.text());

  // Scalar arguments fill the top-level typed items in template order; group
  // and block rows fill their own item templates.
  size_t vars = 0;
  std::map<std::string, const ModuleConfig::Arg *> groups, blocks;
  for (const auto &a : c.args) {
    if (a.kind == ModuleConfig::Arg::Kind::Group) groups[a.name] = &a;
    else if (a.kind == ModuleConfig::Arg::Kind::Block) blocks[a.name] = &a;
    else if (a.kind != ModuleConfig::Arg::Kind::Literal) vars++;
  }
  if (given.size() != vars) {
    r.responder.respond(Result::error(code::kInvalidArgument,
                                      "command \"" + name + "\" takes " + std::to_string(vars) +
                                          " scalar arguments and named groups and blocks"));
    return std::nullopt;
  }

  std::map<std::string, const json::Value *> rows, block_rows;
  if (const json::Value *g = r.args.get("groups")) {
    if (!g->is_object()) {
      r.responder.respond(Result::error(code::kInvalidArgument, "groups: expected an object"));
      return std::nullopt;
    }
    for (const auto &kv : g->fields()) {
      if (!groups.count(kv.first)) {
        r.responder.respond(Result::error(code::kInvalidArgument, "groups." + kv.first + ": unknown group"));
        return std::nullopt;
      }
      if (!kv.second.is_array()) {
        r.responder.respond(Result::error(code::kInvalidArgument, "groups." + kv.first + ": expected an array of rows"));
        return std::nullopt;
      }
      rows[kv.first] = &kv.second;
    }
  }
  if (const json::Value *b = r.args.get("blocks")) {
    if (!b->is_object()) {
      r.responder.respond(Result::error(code::kInvalidArgument, "blocks: expected an object"));
      return std::nullopt;
    }
    for (const auto &kv : b->fields()) {
      if (!blocks.count(kv.first)) {
        r.responder.respond(Result::error(code::kInvalidArgument, "blocks." + kv.first + ": unknown block"));
        return std::nullopt;
      }
      if (!kv.second.is_array()) {
        r.responder.respond(Result::error(code::kInvalidArgument, "blocks." + kv.first + ": expected one row of values"));
        return std::nullopt;
      }
      block_rows[kv.first] = &kv.second;
    }
  }
  for (const auto &g : groups) {
    size_t count = rows.count(g.first) ? rows[g.first]->items().size() : 0;
    if (count < g.second->min || count > g.second->max || count > kMaxGroupRows) {
      r.responder.respond(Result::error(code::kInvalidArgument,
                                        "groups." + g.first + ": expected " + std::to_string(g.second->min) + " to " +
                                            std::to_string(g.second->max) + " rows"));
      return std::nullopt;
    }
  }
  for (const auto &b : blocks) {
    if (b.second->required && !block_rows.count(b.first)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "blocks." + b.first + ": required"));
      return std::nullopt;
    }
  }
  size_t exclusive = 0;
  for (const auto &n : c.exclusive) exclusive += block_rows.count(n) ? 1 : 0;
  if (exclusive > 1) {
    std::string list;
    for (const auto &n : c.exclusive) list += (list.empty() ? "" : ", ") + n;
    r.responder.respond(Result::error(code::kInvalidArgument, "provide at most one of the blocks: " + list));
    return std::nullopt;
  }

  Prepared p;
  const std::map<std::string, std::string> variables = scope_variables(ctx.dirs);
  // A valid override wins. An invalid one is ignored and logged; the
  // manifest candidates remain the fallback.
  if (c.allow_override) {
    auto oi = overrides.overrides.find(name);
    if (oi != overrides.overrides.end()) {
      auto resolved = resolve_path(oi->second);
      if (resolved && executable_file(*resolved)) {
        p.program = *resolved;
      } else {
        json::Value f = json::Value::object();
        f.set("command", json::Value::string(name));
        f.set("path", json::Value::string(oi->second));
        app_log(ctx, "warn", "ignoring a missing or non-executable program override", std::move(f));
      }
    }
  }
  if (p.program.empty()) {
    for (const auto &candidate : c.programs) {
      auto resolved = resolve_candidate(candidate, variables);
      if (resolved) {
        p.program = *resolved;
        break;
      }
      json::Value f = json::Value::object();
      f.set("command", json::Value::string(name));
      f.set("candidate", json::Value::string(candidate));
      app_log(ctx, "info", "program candidate is missing or not executable; trying the next one", std::move(f));
    }
  }
  if (p.program.empty()) {
    json::Value f = json::Value::object();
    f.set("command", json::Value::string(name));
    app_log(ctx, "warn", "no program candidate is executable", std::move(f));
    r.responder.respond(Result::error(code::kNotFound,
                                      "no program candidate for command \"" + name + "\" exists and is executable"));
    return std::nullopt;
  }

  p.argv.push_back(p.program);
  size_t argc = 1, argv_bytes = p.program.size();
  auto add_arg = [&](const std::string &v, const std::string &where) -> bool {
    if (v.size() > kMaxArgBytes) {
      r.responder.respond(Result::error(code::kLimit, where + ": longer than " + std::to_string(kMaxArgBytes) + " bytes"));
      return false;
    }
    if (argc + 1 > kMaxArgv) {
      r.responder.respond(Result::error(code::kLimit, "the command takes more than " + std::to_string(kMaxArgv) +
                                                          " arguments"));
      return false;
    }
    if (argv_bytes + v.size() > kMaxArgvBytes) {
      r.responder.respond(Result::error(code::kLimit, "the arguments total more than 1 MiB"));
      return false;
    }
    p.argv.push_back(v);
    argc++;
    argv_bytes += v.size();
    return true;
  };
  // Validates one caller value against the template item. Path values return
  // the resolved path.
  auto value = [&](const ModuleConfig::Arg &a, const std::string &v,
                   const std::string &where) -> std::optional<std::string> {
    if (v.find('\0') != std::string::npos) {
      r.responder.respond(Result::error(code::kInvalidArgument, where + ": NUL byte"));
      return std::nullopt;
    }
    if (v.size() > kMaxArgBytes) {
      r.responder.respond(Result::error(code::kLimit, where + ": longer than " + std::to_string(kMaxArgBytes) + " bytes"));
      return std::nullopt;
    }
    if (a.kind == ModuleConfig::Arg::Kind::Enum) {
      bool ok = false;
      for (const auto &e : a.values) ok = ok || e == v;
      if (!ok) {
        r.responder.respond(Result::error(code::kInvalidArgument, where + ": not one of the declared values"));
        return std::nullopt;
      }
      return v;
    }
    if (a.kind == ModuleConfig::Arg::Kind::Regex) {
      bool ok = false;
      try {
        ok = regex_match_bounded(v, a.value);
      } catch (const std::exception &) {
        ok = false;
      }
      if (!ok) {
        r.responder.respond(Result::error(code::kInvalidArgument, where + ": does not match " + a.value));
        return std::nullopt;
      }
      return v;
    }
    auto res = resolve_path(v);
    if (!res) {
      r.responder.respond(Result::error(code::kInvalidArgument, where + ": expected an absolute path"));
      return std::nullopt;
    }
    if (!allow_path(rt, r, a.write ? "fs:write" : "fs:read", *res)) return std::nullopt;
    return res;
  };
  // Splices one row of a group or block at its template position.
  auto splice = [&](const ModuleConfig::Arg &container, size_t index, const json::Value &row) -> bool {
    std::string base = (container.kind == ModuleConfig::Arg::Kind::Group ? "groups." : "blocks.") + container.name;
    if (container.kind == ModuleConfig::Arg::Kind::Group) base += "[" + std::to_string(index) + "]";
    size_t width = 0;
    for (const auto &item : container.item) width += item.kind != ModuleConfig::Arg::Kind::Literal;
    if (!row.is_array() || row.items().size() != width) {
      r.responder.respond(Result::error(code::kInvalidArgument,
                                        base + ": expected " + std::to_string(width) + " values per row"));
      return false;
    }
    size_t vi = 0;
    for (const auto &item : container.item) {
      if (item.kind == ModuleConfig::Arg::Kind::Literal) {
        if (!add_arg(item.value, base)) return false;
        continue;
      }
      const json::Value &x = row.items()[vi];
      std::string where = base + "[" + std::to_string(vi) + "]";
      if (!x.is_string()) {
        r.responder.respond(Result::error(code::kInvalidArgument, where + ": expected a string"));
        return false;
      }
      auto v = value(item, x.text(), where);
      if (!v) return false;
      if (!add_arg(*v, where)) return false;
      vi++;
    }
    return true;
  };

  size_t gi = 0;
  for (const auto &a : c.args) {
    if (a.kind == ModuleConfig::Arg::Kind::Literal) {
      if (!add_arg(a.value, "template")) return std::nullopt;
      continue;
    }
    if (a.kind == ModuleConfig::Arg::Kind::Group) {
      auto ri = rows.find(a.name);
      if (ri == rows.end()) continue;
      for (size_t k = 0; k < ri->second->items().size(); k++)
        if (!splice(a, k, ri->second->items()[k])) return std::nullopt;
      continue;
    }
    if (a.kind == ModuleConfig::Arg::Kind::Block) {
      auto bi = block_rows.find(a.name);
      if (bi == block_rows.end()) continue;
      if (!splice(a, 0, *bi->second)) return std::nullopt;
      continue;
    }
    std::string where = "args[" + std::to_string(gi) + "]";
    auto v = value(a, given[gi], where);
    gi++;
    if (!v) return std::nullopt;
    if (!add_arg(*v, where)) return std::nullopt;
  }
  if (const json::Value *of = r.args.get("stdoutFile")) {
    const std::string &raw = of->text();
    auto res = resolve_path(raw);
    if (!res) {
      r.responder.respond(Result::error(code::kInvalidArgument, "stdoutFile: expected an absolute path"));
      return std::nullopt;
    }
    if (!allow_path(rt, r, "fs:write", *res)) return std::nullopt;
    p.stdout_file = *res;
  }

  // One entry per name: declared env wins over inherited names, and a small
  // base environment covers the usual system variables. PATH is not added.
  std::map<std::string, std::string> env;
  for (const auto &n : c.inherit_env)
    if (!c.env.count(n))
      if (const char *v = std::getenv(n.c_str())) env[n] = v;
  for (const auto &kv : c.env) env[kv.first] = kv.second;
  for (const char *n : {"HOME", "TMPDIR", "LANG", "LC_ALL"})
    if (!env.count(n))
      if (const char *v = std::getenv(n)) env[n] = v;
  for (const auto &kv : env) p.envp.push_back(kv.first + "=" + kv.second);
  p.cwd = c.cwd.empty() ? ctx.dirs.app_data : c.cwd;
  if (c.cwd.empty()) {
    std::error_code ec;  // the app data directory may not exist yet
    fs::create_directories(fs::u8path(p.cwd), ec);
  }
  return p;
}

struct Child {
  pid_t pid = -1;
  int in = -1, out = -1, err = -1;
};

using Pipe = std::array<int, 2>;

int pipe_cloexec(Pipe &fds) {
#if defined(__linux__)
  return ::pipe2(fds.data(), O_CLOEXEC);
#else
  if (::pipe(fds.data()) != 0) return -1;
  ::fcntl(fds[0], F_SETFD, FD_CLOEXEC);
  ::fcntl(fds[1], F_SETFD, FD_CLOEXEC);
  return 0;
#endif
}

// EPIPE is an ordinary child exit, not a reason to terminate the host.
ssize_t write_pipe(int fd, std::string_view data) {
#if defined(F_SETNOSIGPIPE)
  // macOS: the write may raise SIGPIPE on the process, not on this thread.
  ::fcntl(fd, F_SETNOSIGPIPE, 1);
#endif
  sigset_t mask, old, pending;
  sigemptyset(&mask);
  sigaddset(&mask, SIGPIPE);
  int e = pthread_sigmask(SIG_BLOCK, &mask, &old);
  if (e) { errno = e; return -1; }
  sigpending(&pending);
  bool already_pending = sigismember(&pending, SIGPIPE);
  ssize_t n = ::write(fd, data.data(), data.size());
  e = errno;
  if (n < 0 && e == EPIPE && !already_pending) {
    sigpending(&pending);
    if (sigismember(&pending, SIGPIPE)) {
      int sig;
      sigwait(&mask, &sig);
    }
  }
  pthread_sigmask(SIG_SETMASK, &old, nullptr);
  errno = e;
  return n;
}

// posix_spawn with pipes and a new process group. Returns errno or 0.
// With p.stdout_file set, stdout goes to that file and c.out stays -1.
int start(Prepared &p, Child &c, bool want_stdin) {
  const bool to_file = !p.stdout_file.empty();
  Pipe pin{-1, -1}, pout{-1, -1}, perr{-1, -1};
  auto close_all = [&] {
    for (const auto &pipe : {pin, pout, perr})
      for (int fd : pipe)
        if (fd >= 0) ::close(fd);
  };
  if (!to_file && pipe_cloexec(pout) != 0) return errno;
  if (pipe_cloexec(perr) != 0) {
    int e = errno;
    close_all();
    return e;
  }
  if (want_stdin && pipe_cloexec(pin) != 0) {
    int e = errno;
    close_all();
    return e;
  }
  int outfd = -1;
  bool existed = false;
  if (to_file) {
    // The scope check resolved the path; O_NOFOLLOW rejects a symlink swapped
    // in after it. stdout may hold binary or private output, so the file is
    // 0600 and an existing file is tightened to that as well.
    struct stat st {};
    existed = ::stat(p.stdout_file.c_str(), &st) == 0;
    outfd = ::open(p.stdout_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (outfd >= 0 && ::fchmod(outfd, 0600) != 0) {
      int e = errno;
      ::close(outfd);
      close_all();
      return e;
    }
    if (outfd < 0) {
      int e = errno;
      close_all();
      return e;
    }
  }
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  if (want_stdin) posix_spawn_file_actions_adddup2(&fa, pin[0], 0);
  else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&fa, to_file ? outfd : pout[1], 1);
  posix_spawn_file_actions_adddup2(&fa, perr[1], 2);
  posix_spawnattr_t at;
  posix_spawnattr_init(&at);
  posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  posix_spawnattr_setpgroup(&at, 0);
  sigset_t none, all;
  sigemptyset(&none);
  sigfillset(&all);
  posix_spawnattr_setsigmask(&at, &none);
  posix_spawnattr_setsigdefault(&at, &all);
  std::vector<char *> argv, envp;
  for (auto &a : p.argv) argv.push_back(a.data());
  argv.push_back(nullptr);
  for (auto &e : p.envp) envp.push_back(e.data());
  envp.push_back(nullptr);
  // The working directory needs posix_spawn_file_actions_addchdir_np (macOS,
  // and glibc 2.29 or newer). Elsewhere the child starts in the runtime's
  // working directory. macOS 26 renamed the call, but older SDKs only have the
  // _np spelling, so it stays.
#if defined(__APPLE__) || (defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29)))
  if (!p.cwd.empty()) {
#if defined(__APPLE__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
    posix_spawn_file_actions_addchdir_np(&fa, p.cwd.c_str());
#if defined(__APPLE__)
#pragma clang diagnostic pop
#endif
  }
#endif
  pid_t pid = -1;
  int rc = posix_spawn(&pid, p.program.c_str(), &fa, &at, argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&fa);
  posix_spawnattr_destroy(&at);
  if (!to_file) ::close(pout[1]);
  ::close(perr[1]);
  if (want_stdin) ::close(pin[0]);
  if (outfd >= 0) ::close(outfd);
  if (rc != 0) {
    if (!to_file) ::close(pout[0]);
    ::close(perr[0]);
    if (want_stdin) ::close(pin[1]);
    // The file was created or truncated above; a failed spawn must not leave
    // a new empty file behind. An existing file is left in place: deleting a
    // path the caller already had would be worse than the truncation.
    if (to_file && !existed) ::unlink(p.stdout_file.c_str());
    return rc;
  }
  c.pid = pid;
  c.out = to_file ? -1 : pout[0];
  c.err = perr[0];
  c.in = want_stdin ? pin[1] : -1;
  return 0;
}

int exit_code(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : -1; }

std::string utf8_lossy(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    size_t n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 99;
    bool ok = n != 99 && i + n < s.size();
    uint32_t cp = n == 0 ? c : n == 1 ? (c & 0x1f) : n == 2 ? (c & 0x0f) : (c & 0x07);
    for (size_t k = 1; ok && k <= n; k++) {
      unsigned char d = static_cast<unsigned char>(s[i + k]);
      ok = (d >> 6) == 2;
      cp = (cp << 6) | (d & 0x3f);
    }
    ok = ok && !((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10ffff)) ||
                 (cp >= 0xd800 && cp <= 0xdfff));
    if (ok) {
      out.append(s, i, n + 1);
      i += n + 1;
    } else {
      out += "\xEF\xBF\xBD";
      i++;
    }
  }
  return out;
}

struct Spawned {
  uint64_t handle = 0, window = 0;  // immutable once the reader starts
  pid_t pid = -1;  // set before the reader thread starts, then read-only
  int in = -1;     // main thread only
  safety::Mutex mu;
  bool exited TUREEN_GUARDED_BY(mu) = false;  // reaped by the reader thread
  std::atomic<unsigned> pending_output{0};  // reader reserves, main thread releases queued events
  ~Spawned() { if (in >= 0) ::close(in); }
};

// Owned by the process operations, so it dies with the Runtime that holds
// them, on the main thread. Reader threads never hold a pointer to it or to
// the Runtime: they reach both only through `link`, which the destructor
// severs first, so output or an exit that arrives later is dropped.
struct ProcRegistry {
  explicit ProcRegistry(Runtime &r) : rt(r) {}
  ProcRegistry(const ProcRegistry &) = delete;
  ProcRegistry &operator=(const ProcRegistry &) = delete;
  ~ProcRegistry() {
    link->sever();
    for (auto &kv : procs) {
      safety::MutexLock lock(kv.second->mu);
      if (!kv.second->exited) ::kill(-kv.second->pid, SIGKILL);
    }
  }

  Runtime &rt;
  std::map<uint64_t, std::shared_ptr<Spawned>> procs;  // main thread only
  uint64_t next = 1;
  const std::shared_ptr<safety::OwnerLink<ProcRegistry>> link =
      std::make_shared<safety::OwnerLink<ProcRegistry>>(*this);
};

void kill_group(Spawned &s, int sig) {
  safety::MutexLock lock(s.mu);
  if (!s.exited) ::kill(-s.pid, sig);
}

}  // namespace

void register_process(Runtime &rt, StdContext &ctx) {
  auto overrides = std::make_shared<ProgramOverrideStore>();
  load_overrides(rt, ctx, *overrides);

  rt.register_op("process.run", OpOptions{false, 3610000}, [&rt, &ctx, overrides](Request &r) {
    auto p = prepare(rt, r, ctx, *overrides);
    if (!p) return;
    std::string input;
    bool has_input = false;
    if (const json::Value *s = r.args.get("stdin")) {
      input = s->text();
      has_input = true;
    }
    int64_t timeout_ms = 0;
    if (const json::Value *t = r.args.get("timeoutMs")) timeout_ms = t->as_int().value_or(0);
    Responder resp = r.responder;
    bool queued = rt.submit([p = std::move(*p), input = std::move(input), has_input, timeout_ms, resp]() mutable {
      Child c;
      if (int e = start(p, c, has_input)) return resp.respond(io_error("spawn", e));
      if (has_input) {
        // Small inputs fit the pipe buffer; larger ones are written as the
        // child reads, interleaved with draining its output below.
        ::fcntl(c.in, F_SETFL, O_NONBLOCK);
      }
      std::string out, err;
      bool timed_out = false, too_big = false;
      std::string_view remaining(input);
      auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
      int status = 0;
      bool reaped = false;
      for (;;) {
        if (c.out < 0 && c.err < 0) {
          pid_t rc = ::waitpid(c.pid, &status, WNOHANG);
          if (rc == c.pid || (rc < 0 && errno != EINTR)) { reaped = true; break; }
        }
        if (c.in >= 0 && remaining.empty()) {
          ::close(c.in);
          c.in = -1;
        }
        // POSIX poll ignores closed (-1) descriptors and clears their revents.
        std::array<pollfd, 3> fds{{{c.out, POLLIN, 0}, {c.err, POLLIN, 0}, {c.in, POLLOUT, 0}}};
        int wait = 200;
        if (timeout_ms > 0) {
          auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
          if (left.count() <= 0) {
            timed_out = true;
            break;
          }
          wait = static_cast<int>(std::min<int64_t>(left.count(), 200));
        }
        if (resp.cancelled()) break;
        int rc = ::poll(fds.data(), fds.size(), wait);
        if (rc < 0 && errno != EINTR) break;
        if (rc <= 0) continue;
        for (const auto &event : fds) {
          if (!event.revents) continue;
          if (event.fd == c.in) {
            ssize_t w = write_pipe(c.in, remaining.substr(0, 65536));
            if (w > 0) remaining.remove_prefix(static_cast<size_t>(w));
            else if (w < 0 && errno != EAGAIN) {
              ::close(c.in);
              c.in = -1;
            }
            continue;
          }
          std::array<char, 65536> buf;
          ssize_t got = ::read(event.fd, buf.data(), buf.size());
          if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            int &fd = event.fd == c.out ? c.out : c.err;
            ::close(fd);
            fd = -1;
            continue;
          }
          std::string &dst = event.fd == c.out ? out : err;
          dst.append(buf.data(), static_cast<size_t>(got));
          if (dst.size() > kMaxOutput) too_big = true;
        }
        if (too_big) break;
      }
      bool killed = !reaped;
      if (killed) ::kill(-c.pid, SIGKILL);
      for (int fd : {c.in, c.out, c.err})
        if (fd >= 0) ::close(fd);
      while (!reaped && ::waitpid(c.pid, &status, 0) < 0 && errno == EINTR) {
      }
      if (too_big) return resp.respond(Result::error(code::kLimit, "the command wrote more than 16 MiB"));
      if (resp.cancelled()) return resp.respond(Result::error(code::kCancelled, "cancelled"));
      json::Value o = json::Value::object();
      o.set("code", json::Value::number(killed ? -1 : exit_code(status)));
      o.set("stdout", json::Value::string(p.stdout_file.empty() ? utf8_lossy(out) : ""));
      if (!p.stdout_file.empty()) o.set("stdoutFile", json::Value::string(p.stdout_file));
      o.set("stderr", json::Value::string(utf8_lossy(err)));
      o.set("timedOut", json::Value::boolean(timed_out));
      resp.respond(Result::ok(std::move(o)));
    });
    if (!queued) r.responder.respond(Result::error(code::kBusy, "the task queue is full"));
  });

  auto reg = std::make_shared<ProcRegistry>(rt);
  rt.register_op("process.spawn", {}, [&rt, &ctx, reg, overrides](Request &r) {
    size_t mine = 0;
    for (const auto &kv : reg->procs) mine += kv.second->window == r.window_id;
    if (mine >= kMaxSpawnedPerWindow) {
      r.responder.respond(Result::error(code::kLimit, "at most 32 spawned processes per window"));
      return;
    }
    auto p = prepare(rt, r, ctx, *overrides);
    if (!p) return;
    Child c;
    if (int e = start(*p, c, true)) {
      r.responder.respond(io_error("spawn", e));
      return;
    }
    auto s = std::make_shared<Spawned>();
    s->handle = reg->next++;
    s->window = r.window_id;
    s->pid = c.pid;
    s->in = c.in;
    reg->procs[s->handle] = s;
    // The thread is detached: it ends when the child closes its output, which
    // the registry forces by killing the group when it is destroyed.
    std::thread([link = reg->link, s, out = c.out, err = c.err]() mutable {
      auto post = [&](const char *stream, std::string data) {
        // Backpressure a noisy child rather than queue unlimited GLib idle sources.
        while (s->pending_output.load() >= 4 && link->alive())
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!link->alive()) return;
        json::Value p = json::Value::object();
        p.set("handle", json::Value::number(static_cast<int64_t>(s->handle)));
        p.set("stream", json::Value::string(stream));
        p.set("data", json::Value::string(utf8_lossy(data)));
        ++s->pending_output;
        if (!Runtime::post_main([link, s, p = std::move(p)] {
          --s->pending_output;
          link->with([&](ProcRegistry &reg) { reg.rt.emit(s->window, "process.output", p, true); });
        })) --s->pending_output;
      };
      while (out >= 0 || err >= 0) {
        std::array<pollfd, 2> fds{{{out, POLLIN, 0}, {err, POLLIN, 0}}};
        if (::poll(fds.data(), fds.size(), -1) < 0) {
          if (errno == EINTR) continue;
          break;
        }
        for (const auto &event : fds) {
          if (!event.revents) continue;
          std::array<char, 65536> buf;
          ssize_t got = ::read(event.fd, buf.data(), buf.size());
          bool is_out = event.fd == out;
          if (got <= 0) {
            if (got < 0 && errno == EINTR) continue;
            ::close(event.fd);
            (is_out ? out : err) = -1;
            continue;
          }
          post(is_out ? "stdout" : "stderr", std::string(buf.data(), static_cast<size_t>(got)));
        }
      }
      int status = 0;
      siginfo_t info{};
      while (::waitid(P_PID, static_cast<id_t>(s->pid), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
      {
        safety::MutexLock lock(s->mu);
        while (::waitpid(s->pid, &status, 0) < 0 && errno == EINTR) {}
        s->exited = true;
      }
      safety::post_to_owner(link, Runtime::post_main, [s, code = exit_code(status)](ProcRegistry &reg) {
        reg.procs.erase(s->handle);
        if (s->in >= 0) ::close(s->in);
        s->in = -1;
        json::Value p = json::Value::object();
        p.set("handle", json::Value::number(static_cast<int64_t>(s->handle)));
        p.set("code", json::Value::number(code));
        reg.rt.emit(s->window, "process.exit", p, true);
      });
    }).detach();
    r.responder.respond(Result::ok(json::Value::number(static_cast<int64_t>(s->handle))));
  });
  rt.register_op("process.setProgramOverride", {}, [&rt, &ctx, overrides](Request &r) {
    const std::string &name = r.args.get("command")->text();
    auto it = ctx.config.commands.find(name);
    if (it == ctx.config.commands.end()) {
      r.responder.respond(Result::error(code::kNotFound, "no command \"" + name + "\" in modules.process.commands"));
      return;
    }
    if (!it->second.allow_override) {
      r.responder.respond(Result::error(code::kInvalidArgument,
                                        "command \"" + name + "\" does not allow a program override"));
      return;
    }
    if (!overrides->usable) {
      r.responder.respond(Result::error(code::kUnsupported, "the platform reports no app data directory"));
      return;
    }
    const std::string &raw = r.args.get("path")->text();
    auto resolved = resolve_path(raw);
    if (!resolved) {
      r.responder.respond(Result::error(code::kInvalidArgument, "path: expected an absolute path"));
      return;
    }
    struct stat st {};
    if (::stat(resolved->c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
      r.responder.respond(Result::error(code::kInvalidArgument, "path: expected an existing regular file"));
      return;
    }
    if (::access(resolved->c_str(), X_OK) != 0) {
      r.responder.respond(Result::error(code::kInvalidArgument, "path: not executable"));
      return;
    }
    // The user's file dialog creates the fs:read grant. Requiring it here
    // keeps a page with process:configure from pointing a command at an
    // executable the user never picked.
    if (!allow_path(rt, r, "fs:read", *resolved)) return;
    auto next = overrides->overrides;
    next[name] = *resolved;
    if (int e = save_overrides(*overrides, next)) {
      r.responder.respond(io_error("program override save", e));
      return;
    }
    overrides->overrides = std::move(next);
    json::Value f = json::Value::object();
    f.set("command", json::Value::string(name));
    f.set("path", json::Value::string(*resolved));
    app_log(ctx, "info", "program override set", std::move(f));
    r.responder.respond(Result::ok());
  });

  rt.register_op("process.clearProgramOverride", {}, [&ctx, overrides](Request &r) {
    const std::string &name = r.args.get("command")->text();
    auto it = ctx.config.commands.find(name);
    if (it == ctx.config.commands.end()) {
      r.responder.respond(Result::error(code::kNotFound, "no command \"" + name + "\" in modules.process.commands"));
      return;
    }
    if (!overrides->usable) {
      r.responder.respond(Result::error(code::kUnsupported, "the platform reports no app data directory"));
      return;
    }
    auto oi = overrides->overrides.find(name);
    if (oi == overrides->overrides.end()) {
      r.responder.respond(Result::ok());
      return;
    }
    std::string removed = oi->second;
    auto next = overrides->overrides;
    next.erase(name);
    if (int e = save_overrides(*overrides, next)) {
      r.responder.respond(io_error("program override save", e));
      return;
    }
    overrides->overrides = std::move(next);
    json::Value f = json::Value::object();
    f.set("command", json::Value::string(name));
    f.set("path", json::Value::string(removed));
    app_log(ctx, "info", "program override cleared", std::move(f));
    r.responder.respond(Result::ok());
  });

  auto find = [reg](Request &r) -> std::shared_ptr<Spawned> {
    auto it = reg->procs.find(static_cast<uint64_t>(r.args.get("handle")->as_int().value_or(0)));
    if (it == reg->procs.end() || it->second->window != r.window_id) {
      r.responder.respond(Result::error(code::kNotFound, "no such process in this window"));
      return nullptr;
    }
    return it->second;
  };
  rt.register_op("process.write", {}, [find](Request &r) {
    auto s = find(r);
    if (!s) return;
    if (s->in < 0) {
      r.responder.respond(Result::error(code::kInvalidArgument, "standard input is closed"));
      return;
    }
    if (const json::Value *d = r.args.get("data")) {
      // Blocking write on the main thread is bounded by the message size
      // limit and the pipe buffer; a child that never reads blocks it, so
      // writes use a non-blocking descriptor and report E_BUSY instead.
      ::fcntl(s->in, F_SETFL, O_NONBLOCK);
      const std::string &t = d->text();
      long atomic_size = ::fpathconf(s->in, _PC_PIPE_BUF);
      if (atomic_size <= 0 || t.size() > static_cast<size_t>(atomic_size))
        return r.responder.respond(Result::error(code::kLimit, "write stdin in chunks of at most PIPE_BUF bytes"));
      ssize_t w = t.empty() ? 0 : write_pipe(s->in, t);
      if (w < 0 && errno == EPIPE) return r.responder.respond(io_error("process stdin", EPIPE));
      if (w < 0 || static_cast<size_t>(w) != t.size()) {
        r.responder.respond(Result::error(code::kBusy, "the process is not reading its input fast enough"));
        return;
      }
    }
    const json::Value *cl = r.args.get("close");
    if (cl && cl->as_bool()) {
      ::close(s->in);
      s->in = -1;
    }
    r.responder.respond(Result::ok());
  });
  rt.register_op("process.kill", {}, [find](Request &r) {
    auto s = find(r);
    if (!s) return;
    int sig = SIGKILL;
    if (const json::Value *v = r.args.get("signal"))
      if (v->text() == "term") sig = SIGTERM;
    kill_group(*s, sig);
    r.responder.respond(Result::ok());
  });
  rt.on_window_closed([reg](uint64_t window) {
    for (auto &kv : reg->procs)
      if (kv.second->window == window) kill_group(*kv.second, SIGKILL);
  });
}

#endif

}  // namespace tureen::mod
