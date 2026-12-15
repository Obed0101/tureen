// tureen: command-line entry point (specs/product/DEVELOPER_EXPERIENCE.md#cli). Phase 3 added
// `permissions`; Phase 4 adds the dev loop, the agent commands and MCP.
#include <algorithm>
#include <csignal>
#include <cstdio>
#include <string>
#include <vector>

#include "commands.h"
#include "common.h"
#include "dev.h"
#include "migrate.h"
#include "session.h"
#include "permissions.h"
#include "help.h"
#include "ui.h"
#if defined(TUREEN_DIST)
#include "build.h"
#include "plugin.h"
#include "publish.h"
#include "store.h"
#if !defined(_WIN32)
#include "test_runner.h"
#include "worker.h"
#endif
#endif

#ifdef TUREEN_PAIRING
namespace tureen::cli { int pair_main(const std::string &,const std::vector<std::string> &); }
#endif
namespace {

using namespace tureen::cli;

int dispatch(const std::string &cmd, std::vector<std::string> rest);

// Global flags: --color is handled here and removed; --json switches the
// output layer to machine mode (no colors, progress lines or live view).
bool global_flags(std::vector<std::string> &args, bool &json_out, int &code) {
  ui::ColorMode color = ui::ColorMode::Auto;
  std::vector<std::string> kept;
  bool rest = false;
  for (size_t i = 0; i < args.size(); i++) {
    const std::string &a = args[i];
    if (rest) {
      kept.push_back(a);
      continue;
    }
    if (a == "--") rest = true;
    if (a == "--color" || a.rfind("--color=", 0) == 0) {
      std::string v = a == "--color" ? (i + 1 < args.size() ? args[++i] : "") : a.substr(8);
      if (!ui::parse_color(v, color)) {
        bool j = std::find(args.begin(), args.end(), "--json") != args.end();
        code = report({"E_USAGE", "--color expects auto, always or never", "for example --color never", kUsage}, j);
        return false;
      }
      continue;
    }
    if (a == "--no-color") {
      color = ui::ColorMode::Never;
      continue;
    }
    if (a == "--json") json_out = true;
    kept.push_back(a);
  }
  args = std::move(kept);
  ui::configure(color, json_out);
  return true;
}

int unknown_command(const std::string &cmd, bool json_out) {
  std::string close_match = ui::suggest(cmd, help::names());
  return report({"E_USAGE", "unknown command \"" + cmd + "\"",
                 close_match.empty() ? "run `tureen --help` for the list of commands" : "did you mean `tureen " + close_match + "`?",
                 kUsage},
                json_out);
}

int help_main(const std::vector<std::string> &rest, bool json_out) {
  std::vector<std::string> topics;
  for (const auto &a : rest)
    if (a.empty() || a[0] != '-') topics.push_back(a);
  if (json_out) {
    print_ok(help::catalog());
    return 0;
  }
  if (topics.empty()) {
    help::print_usage(stdout);
    return 0;
  }
  if (!help::find(topics[0]) || topics[0] == "help") return unknown_command(topics[0], false);
  set_command(topics[0]);
  int rc = dispatch(topics[0], {"--help"});
  if (rc == 0) help::print_examples(topics[0]);
  return rc;
}

}  // namespace

int main(int argc, char **argv) {
#if defined(SIGPIPE)
  std::signal(SIGPIPE, SIG_IGN);
#endif
  std::vector<std::string> args(argv + 1, argv + argc);
  bool json_out = false;
  int code = 0;
  if (!global_flags(args, json_out, code)) return code;
  if (args.empty()) {
    help::print_usage(stderr);
    return kUsage;
  }
  const std::string cmd = args[0];
  std::vector<std::string> rest(args.begin() + 1, args.end());
  if (cmd == "help" || cmd == "--help" || cmd == "-h") return help_main(rest, json_out);
  if (cmd != "--version" && !help::find(cmd)) return unknown_command(cmd, json_out);
  set_command(cmd);
  bool wants_help = false;
  for (const auto &a : rest) {
    if (a == "--") break;
    wants_help = wants_help || a == "--help" || a == "-h";
  }
  int rc = dispatch(cmd, rest);
  if (wants_help && rc == 0 && !json_out) help::print_examples(cmd);
  return rc;
}

namespace {

int dispatch(const std::string &cmd, std::vector<std::string> rest) {
  if (cmd == "test" || cmd == "record" || cmd == "replay") start_lock_client("test");
  if (cmd == "version" || cmd == "--version") {
    bool json_out = !rest.empty() && rest[0] == "--json";
    if (json_out)
      std::printf("{\"ok\":true,\"version\":\"%s\"}\n", version());
    else
      std::printf("tureen %s\n", version());
    return 0;
  }
  if (cmd == "migrate") return migrate_main(rest);
  if (cmd == "permissions") return permissions_main(rest);
#ifdef TUREEN_PAIRING
  if (cmd == "pair" || cmd == "devices" || cmd == "unpair") return pair_main(cmd, rest);
  if (cmd == "dev") {
    auto pair = std::find(rest.begin(), rest.end(), "--pair");
    if (pair != rest.end()) {
      rest.erase(pair);
      return pair_main("pair", rest);
    }
    if (std::any_of(rest.begin(), rest.end(), [](const auto &a) { return a == "--devices" || a.rfind("--devices=", 0) == 0; }))
      return pair_main(cmd, rest);
  }
#endif
  if (cmd == "dev") return dev_main(rest);
  if (cmd == "test" || cmd == "record" || cmd == "replay" || cmd == "evidence") {
#if defined(TUREEN_DIST) && !defined(_WIN32)
    return testing::main(cmd, rest);
#else
    return report({"E_UNSUPPORTED", "this build has no WebView test runner", "", kEnvironment},
                  std::find(rest.begin(), rest.end(), "--json") != rest.end());
#endif
  }
  if (cmd == "create") return create_main(rest);
  if (cmd == "info") return info_main(rest);
  if (cmd == "doctor") return doctor_main(rest);
  if (cmd == "snapshot") return snapshot_main(rest);
  if (cmd == "inspect") return inspect_main(rest);
  if (cmd == "act") return act_main(rest);
  if (cmd == "screenshot") return screenshot_main(rest);
  if (cmd == "logs") return logs_main(rest);
  if (cmd == "reload") return reload_main(rest);
  if (cmd == "eval") return eval_main(rest);
  if (cmd == "call") return call_main(rest);
  if (cmd == "updates") return updates_main(rest);
  if (cmd == "session") return session_main(rest);
  if (cmd == "daemon") {
    if (!rest.empty() && rest[0] == "status") rest[0] = "list";
    return session_main(rest);
  }
  if (cmd == "mcp") return mcp_main(rest);
  if (cmd == "agent" || cmd == "schema") return agent_main(rest, cmd == "schema");
  if (cmd == "worker" || cmd == "build" || cmd == "publish" || cmd == "runtime" || cmd == "cache" || cmd == "store" || cmd == "clean" || cmd == "plugin") {
#if defined(TUREEN_DIST)
    if (cmd == "plugin") return plugin_main(rest);
#if defined(_WIN32)
    if (cmd == "worker")
      return report({"E_UNSUPPORTED", "`tureen worker` is not implemented on Windows", "", kEnvironment},
                    std::find(rest.begin(), rest.end(), "--json") != rest.end());
#else
    if (cmd == "worker") return worker_main(rest);
#endif
    if (cmd == "build") return build_main(rest);
    if (cmd == "publish") return publish_main(rest);
    if (cmd == "runtime") return store::runtime_main(rest);
    if (cmd == "clean") return store::clean_main(rest);
    return store::cache_main(rest);
#else
    bool json_out = false;
    for (const auto &x : rest) json_out = json_out || x == "--json";
    return report({"E_UNSUPPORTED", "`tureen " + cmd + "` is not available in this build of tureen",
                   "the store and `tureen build` need OpenSSL 3 and zlib at build time",
                   kEnvironment},
                  json_out);
#endif
  }
  return unknown_command(cmd, std::find(rest.begin(), rest.end(), "--json") != rest.end());
}

}  // namespace
