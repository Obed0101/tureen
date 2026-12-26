// Standard and optional modules of Phase 6 (runtime/ops/*.json, generated
// reference in docs/reference/). Like the core modules, handlers trust that
// the runtime already checked the permission, validated the arguments and
// checked the scope of the scope parameter. Values the runtime cannot see
// (resolved symlinks, second paths, picked files, process arguments,
// redirect targets) are checked here with Runtime::check_scope.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../safety/sync.h"
#include "app_dirs.h"
#include "json.h"
#include "manifest.h"
#include "runtime.h"

namespace tureen {

// "modules" in tureen.json: settings of the modules that need them.
struct ModuleConfig {
  struct Arg {
    enum class Kind { Literal, Enum, Regex, Path, Group, Block } kind = Kind::Literal;
    std::string value;                // literal text, or the regex
    std::vector<std::string> values;  // enum
    bool write = false;               // path: needs fs:write instead of fs:read
    // Group and Block: the caller supplies rows of values for the variable
    // items of `item`; literals come from the template.
    std::string name;
    std::vector<Arg> item;
    size_t max = 128;       // group: rows allowed
    size_t min = 0;         // group: rows required
    bool required = false;  // block
  };
  struct Command {
    // Candidates in order: an absolute path, a path under $EXEDIR, $RESOURCE
    // or $APPDATA, or a bare name looked up in PATH. The first existing,
    // executable regular file wins.
    std::vector<std::string> programs;
    bool allow_override = false;  // process.setProgramOverride may replace the program
    std::vector<Arg> args;
    std::map<std::string, std::string> env;
    std::vector<std::string> inherit_env;  // names copied from the runtime's environment
    std::string cwd;                       // empty: the app data directory
    // Block names of which a call provides at most one (for example
    // "crf" and "bitrate").
    std::vector<std::string> exclusive;
  };
  std::map<std::string, Command> commands;  // modules.process.commands
  std::vector<std::string> deeplink_schemes;
  bool single_instance = false;  // modules.deeplink.singleInstance
  std::string updater_endpoint;  // modules.updater.endpoint
  std::vector<std::string> updater_pubkeys;
};

// Parses manifest.modules (may be null). Unknown keys are errors.
std::optional<ModuleConfig> parse_module_config(const json::Value &modules, std::string &error);

// Which tiers a runtime carries: "minimal" (core only), "standard" (+std),
// "full" (+opt). Unknown names are treated as "minimal".
enum class Profile { Minimal, Standard, Full };
Profile parse_profile(std::string_view name);

struct StdContext {
  AppInfo app;
  AppDirs dirs;
  ModuleConfig config;
  std::vector<std::string> deeplinks;  // URLs from the command line
  std::string app_dir;                 // directory of the running app (updater); empty: no updates
};

// Registers the modules of `profile`. The context must outlive the runtime.
void register_std_modules(Runtime &rt, StdContext &ctx, Profile profile);

// Deep links from the command line: arguments that are URLs with one of the
// declared schemes.
std::vector<std::string> deeplinks_from_args(int argc, char **argv, const ModuleConfig &c);

// Delivers a deep-link URL to the running app (deeplink.open event) if it
// has a declared scheme.
void deliver_deeplink(Runtime &rt, StdContext &ctx, const std::string &url);

// modules.deeplink.singleInstance: claims the app id. Returns true if
// another instance is running and received this launch's deep links; the
// caller then exits. Otherwise URLs from later launches reach
// deliver_deeplink.
bool claim_single_instance(Runtime &rt, StdContext &ctx);

// ---- helpers shared by the module files ----
namespace mod {
// Borrowed only for the duration of the PAL callback or argument scan.
std::optional<std::string_view> abi_bytes(const uint8_t *p TUREEN_LIFETIMEBOUND, size_t n);
std::optional<safety::Span<const char *const>> abi_strings(const char *const *p TUREEN_LIFETIMEBOUND, size_t n);
// Serialize rotation and append across log.write workers and internal audit records.
safety::Mutex &log_mutex();
std::string log_timestamp();

bool valid_utf8_bytes(std::string_view s);
bool bounded_tray_png(std::string_view bytes);

// Resolves a path argument: absolute, symlinks resolved as far as the path
// exists. Returns nullopt for relative paths.
std::optional<std::string> resolve_path(const std::string &p);
// Checks a resolved path against the fs scope. Responds and returns false
// if denied.
bool allow_path(Runtime &rt, Request &r, const char *permission, const std::string &resolved);
Result io_error(const std::string &what, int err);

// Appends one JSON record to the app log (the file log.write uses) and to
// stderr. Runtime-internal audit lines; `fields` must not contain secrets.
void app_log(const StdContext &ctx, const char *level, const std::string &message, json::Value fields = json::Value());

void register_fs(Runtime &rt, StdContext &ctx);
void register_store(Runtime &rt, StdContext &ctx);
void register_log(Runtime &rt, StdContext &ctx);
void register_process(Runtime &rt, StdContext &ctx);
void register_desktop(Runtime &rt, StdContext &ctx, Profile profile);
void register_http(Runtime &rt, StdContext &ctx);
void register_updater(Runtime &rt, StdContext &ctx);
#ifdef TUREEN_HAVE_UPDATER
bool valid_update_manifest(const std::string &text, const StdContext &ctx);
#endif

}  // namespace mod
}  // namespace tureen
