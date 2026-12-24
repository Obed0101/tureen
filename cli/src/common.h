// Shared helpers for the tureen CLI: machine output, errors and exit codes
// (specs/product/DEVELOPER_EXPERIENCE.md#cli), project lookup and processes.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "json.h"

namespace tureen::cli {

// Exit codes from specs/product/DEVELOPER_EXPERIENCE.md#exit-codes.
enum Exit : int {
  kOk = 0,
  kFailure = 1,
  kUsage = 2,
  kConfig = 3,
  kEnvironment = 4,
  kNetwork = 5,
  kVerification = 6,
  kPermission = 7,
  kConfirmation = 8,
  kUnavailable = 9,
  kTests = 10,
};

const char *version();
// Copy main's arguments, excluding the executable name.
std::vector<std::string> command_args(int argc, char **argv);

struct Error {
  std::string code;     // E_...
  std::string message;  // one line
  std::string fix;      // optional
  int exit = kFailure;
};

// Prints an error to stderr (human) or {"ok":false,"error":{...}} to stdout
// (--json) and returns its exit code. The JSON error has code, message,
// fix (array), hint (the fix as one string), docs (error index URL) and
// exit. A usage error without a fix points at `tureen <command> --help`.
int report(const Error &e, bool json);
// The command being run, for usage hints (set by main).
void set_command(const std::string &name);
// Prints {"ok":true,...fields of v} to stdout.
void print_ok(const json::Value &v);
std::string iso_now();
int64_t now_ms();  // wall clock, milliseconds since the epoch

// Splits options of the form --name value / --flag. Unknown options are
// an error that names the closest known option. `flags` lists options
// without a value.
struct Args {
  std::vector<std::string> positional;
  std::vector<std::pair<std::string, std::string>> options;
  bool has(const std::string &name) const;
  std::optional<std::string> get(const std::string &name) const;
};
std::optional<Args> parse_args(const std::vector<std::string> &argv, const std::vector<std::string> &flags,
                               const std::vector<std::string> &valued, std::string &error);

std::optional<std::string> read_file(const std::string &path, size_t max = 16u << 20);
bool write_file(const std::string &path, const std::string &data, bool exclusive = false);
bool is_dir(const std::string &path);
bool is_file(const std::string &path);
std::string join_path(const std::string &a, const std::string &b);
std::optional<std::string> real_path(const std::string &p);
std::string self_exe();
// Nearest directory at or above `start` holding tureen.json.
std::optional<std::string> find_project(const std::string &start);
// --project or the current directory, resolved to a project root.
std::optional<std::string> project_from(const Args &a, Error &err);
// PATH lookup.
std::optional<std::string> which(const std::string &name);

// Whether two absolute paths name the same location as text (Windows:
// case-insensitive, either separator).
bool same_path(const std::string &a, const std::string &b);
// rename() that replaces an existing `to` on every platform.
bool replace_file(const std::string &from, const std::string &to);

// Runs argv, captures stdout (and stderr when `merge`), waits up to
// `timeout_ms`. Returns the exit status or -1 when it could not run or
// timed out (the process is killed).
int run_capture(const std::vector<std::string> &argv, std::string &out, int timeout_ms, bool merge = false,
                const std::string &cwd = {});

}  // namespace tureen::cli
