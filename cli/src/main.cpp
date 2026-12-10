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
#if defined(TUREEN_DIST)
#include "build.h"
#include "test_runner.h"
#include "store.h"
#include "worker.h"
#endif

#ifdef TUREEN_PAIRING
namespace tureen::cli { int pair_main(const std::string &,const std::vector<std::string> &); }
#endif
namespace {

void usage(std::FILE *f) {
  std::fprintf(f,
               "Usage: tureen <command> [options]\n\n"
               "Project:\n"
               "  migrate --from <kind> <dir>   Preview migration from tauri or electron (--write to apply)\n"
               "  create <dir>          Create a project (--template vanilla|vite)\n"
               "  info                  Project, dev runtime and sessions\n"
               "  doctor                Check the environment and the project\n"
               "  permissions list      Permissions, operations and capabilities\n"
               "  permissions explain   Whether a window may call an operation, and why\n\n"
               "Dev loop:\n"
               "  dev                   Run the app with live reload (--detach for background)\n"
#ifdef TUREEN_PAIRING
               "  pair                  Show a two-minute pairing QR (--usb for adb reverse)\n"
               "  devices | unpair      List devices or revoke a project grant\n"
               "  dev --devices <list>  Preview static assets on paired IP:port endpoints\n"
#endif
               "  session list|stop     Running dev sessions (alias: daemon status|stop)\n"
               "  logs                  Console and runtime logs (--follow, --since <cursor>)\n"
               "  updates               Applied live updates and their latency\n"
               "  reload                Reload pages (--level 2) or the manifest (--level 3)\n\n"
               "Agents:\n"
               "  test [--list]         Run WebView tests and collect failure evidence\n"
               "  record | replay       Capture or replay a test session\n"
               "  evidence get|collect  Inspect or collect a diagnostic bundle\n"
               "  inspect [panel]       Local inspector URL or read-only panel data\n"
               "  snapshot              Accessibility tree with element refs\n"
               "  act <action> [ref]    click, type, select, press, hover, focus, scroll\n"
               "  screenshot            PNG of a window (--out <file>)\n"
               "  eval <expression>     Evaluate JavaScript in a window (dev only)\n"
               "  call <operation>      Call an operation under the window's capabilities\n"
               "  mcp serve --stdio     Model Context Protocol server\n"
               "  agent OP [JSON]       Run a dev operation (--session or --project)\n"
               "  schema ops            Print the dev operation input schemas\n\n"
               "Build and store:\n"
               "  worker serve          Serve paired remote builds\n"
               "  build                 Package the app with a verified prebuilt runtime\n"
               "  runtime list|fetch    Verified runtimes in the store\n"
               "  cache status|gc|verify|import|budget   The global store (alias: store)\n"
               "  clean                 Remove the project's .tureen/ directory\n\n"
               "  version               Print the version\n\n"
               "Every command accepts --help, and --json for machine output.\n");
}

}  // namespace

int main(int argc, char **argv) {
#if defined(SIGPIPE)
  std::signal(SIGPIPE, SIG_IGN);
#endif
  using namespace tureen::cli;
  std::vector<std::string> args(argv + 1, argv + argc);
  if (args.empty() || args[0] == "help" || args[0] == "--help" || args[0] == "-h") {
    usage(args.empty() ? stderr : stdout);
    return args.empty() ? kUsage : 0;
  }
  const std::string cmd = args[0];
  if (cmd == "test" || cmd == "record" || cmd == "replay") start_lock_client("test");
  std::vector<std::string> rest(args.begin() + 1, args.end());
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
#if defined(TUREEN_DIST)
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
  if (cmd == "worker" || cmd == "build" || cmd == "runtime" || cmd == "cache" || cmd == "store" || cmd == "clean") {
#if defined(TUREEN_DIST)
    if (cmd == "worker") return worker_main(rest);
    if (cmd == "build") return build_main(rest);
    if (cmd == "runtime") return store::runtime_main(rest);
    if (cmd == "clean") return store::clean_main(rest);
    return store::cache_main(rest);
#else
    bool json_out = false;
    for (const auto &x : rest) json_out = json_out || x == "--json";
    return report({"E_UNSUPPORTED", "`tureen " + cmd + "` is not available in this build of tureen",
                   "the store and `tureen build` need OpenSSL and zlib; they are built on Linux for now",
                   kEnvironment},
                  json_out);
#endif
  }
  std::fprintf(stderr, "tureen: unknown command \"%s\"\n\n", cmd.c_str());
  usage(stderr);
  return kUsage;
}
