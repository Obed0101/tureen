#include "help.h"

#include <cstring>

#include "common.h"
#include "ui.h"

namespace tureen::cli::help {

using json::Value;

namespace {

// Order is the order of `tureen --help`. scripts/docsite/cli_reference.py
// reads the examples from this table for docs/guides/cli.md.
const std::vector<Command> kCommands = {
    {"create", "Project", "Create a project (--template vanilla|vite)",
     "tureen create my-app\n"
     "tureen create my-app --template vite --id com.example.myapp"},
    {"migrate", "Project", "Preview migration from tauri or electron (--write, --report, --stubs, --check)",
     "tureen migrate --from electron ../old-app\n"
     "tureen migrate --from tauri ../old-app --report --json\n"
     "tureen migrate --from tauri ../old-app --write\n"
     "tureen migrate --from tauri ../old-app --check"},
    {"info", "Project", "Project, dev runtime and sessions", "tureen info --json"},
    {"doctor", "Project", "Check toolchain, WebView, store, devices and project",
     "tureen doctor\n"
     "tureen doctor --json"},
    {"permissions", "Project", "list | explain: permissions, operations and capabilities",
     "tureen permissions list\n"
     "tureen permissions explain window.setTitle --window main --args '{\"title\":\"x\"}'"},
    {"dev", "Dev loop", "Run the app with live reload (--detach for background)",
     "tureen dev\n"
     "tureen dev --detach --json"},
#ifdef TUREEN_PAIRING
    {"pair", "Dev loop", "Show a two-minute pairing QR (--usb for adb reverse)", "tureen pair --usb"},
    {"devices", "Dev loop", "List paired devices", "tureen devices --json"},
    {"unpair", "Dev loop", "Revoke a device's project grant", "tureen unpair <dev_id>"},
#endif
    {"session", "Dev loop", "list | stop | info | lock | unlock: running dev sessions",
     "tureen session list --json\n"
     "tureen session stop"},
    {"logs", "Dev loop", "Console and runtime logs (--follow, --since <cursor>)",
     "tureen logs --level error --json\n"
     "tureen logs --follow"},
    {"updates", "Dev loop", "Applied live updates and their latency", "tureen updates --json"},
    {"reload", "Dev loop", "Reload pages (--level 2) or the manifest (--level 3)", "tureen reload --level 3"},
    {"test", "Agents", "Run WebView tests and collect failure evidence",
     "tureen test --list\n"
     "tureen test --json"},
    {"record", "Agents", "Capture a test session", "tureen record --name signup"},
    {"replay", "Agents", "Replay a recorded test session", "tureen replay <rec_id> --live"},
    {"evidence", "Agents", "collect | get: diagnostic bundles", "tureen evidence collect --json"},
    {"inspect", "Agents", "Local inspector URL or read-only panel data", "tureen inspect console --level error --json"},
    {"snapshot", "Agents", "Accessibility tree with element refs", "tureen snapshot --find Save --json"},
    {"act", "Agents", "click, type, select, press, hover, focus, scroll, drag",
     "tureen act click e5 --json\n"
     "tureen act type e3 \"Ada\""},
    {"screenshot", "Agents", "PNG of a window (--out <file>)", "tureen screenshot --out shot.png"},
    {"eval", "Agents", "Evaluate JavaScript in a window (dev only)", "tureen eval \"document.title\" --json"},
    {"call", "Agents", "Call an operation under the window's capabilities",
     "tureen call window.setTitle '{\"title\":\"x\"}' --json"},
    {"mcp", "Agents", "Model Context Protocol server", "tureen mcp serve --stdio"},
    {"agent", "Agents", "Run a dev operation (--session or --project)",
     "tureen agent ui.waitFor '{\"find\":\"Saved\",\"timeoutMs\":3000}' --json"},
    {"schema", "Agents", "Print the dev operation input schemas", "tureen schema ops --json"},
    {"worker", "Build and store", "Serve paired remote builds", ""},
    {"build", "Build and store", "Package the app with a verified prebuilt runtime",
     "tureen build\n"
     "tureen build --format deb --json\n"
     "tureen build --target macos-arm64 --format dmg --codesign \"Developer ID Application: Example\""},
    {"plugin", "Build and store", "lock | verify | list | generate: local sidecar plugin packages",
     "tureen plugin lock\n"
     "tureen plugin verify --json\n"
     "tureen plugin generate media"},
    {"publish", "Build and store", "Sign an update from a build artifact for modules.updater",
     "tureen publish release/my-app-1.1.0-linux-x64.tar.gz --key updates.key\n"
     "tureen publish release/my-app-1.1.0-windows-x64.zip --key updates.key --out site --json"},
    {"runtime", "Build and store", "list | fetch | verify: runtimes in the store", "tureen runtime fetch --flavor dev"},
    {"cache", "Build and store", "status | gc | verify | import | budget: the global store",
     "tureen cache status --json\n"
     "tureen cache gc --dry-run"},
    {"clean", "Build and store", "Remove the project's .tureen/ directory", "tureen clean"},
    {"version", "Other", "Print the version", "tureen version --json"},
    {"help", "Other", "This help; `tureen help <command>`; --json for the catalog", "tureen help --json"},
};

struct Alias {
  const char *name, *target;
};
const Alias kAliases[] = {{"store", "cache"}, {"daemon", "session"}};

struct Flag {
  const char *flag, *meaning;
};
const Flag kFlags[] = {
    {"--json", "Machine output: one JSON object (NDJSON events for `dev`) on stdout"},
    {"--project <dir>", "Project root (default: nearest tureen.json)"},
    {"--session <id>", "Attach to a dev session (see `tureen session list`)"},
    {"--color auto|always|never", "Colors in human output (default auto; NO_COLOR and TERM=dumb turn them off)"},
    {"--help, -h", "Help for a command, with examples"},
};

struct ExitCode {
  int code;
  const char *name, *meaning;
};
const ExitCode kExits[] = {
    {kOk, "ok", "Success"},
    {kFailure, "failure", "Generic failure (see the error code)"},
    {kUsage, "usage", "Invalid flags or arguments"},
    {kConfig, "config", "Configuration error (tureen.json, tureen.lock)"},
    {kEnvironment, "environment", "Missing system dependency or unsupported OS"},
    {kNetwork, "network", "Network or download failure"},
    {kVerification, "verification", "Signature or hash verification failure"},
    {kPermission, "permission", "Permission denied (role or capability)"},
    {kConfirmation, "confirmation", "Confirmation required in non-interactive mode"},
    {kUnavailable, "unavailable", "Device, session, worker or artifact unavailable"},
    {kTests, "tests", "Test failures"},
    {130, "interrupted", "Interrupted (SIGINT)"},
};

}  // namespace

const std::vector<Command> &commands() { return kCommands; }

std::vector<std::string> names() {
  std::vector<std::string> out;
  for (const auto &c : kCommands) out.push_back(c.name);
  for (const auto &a : kAliases) out.push_back(a.name);
  return out;
}

const Command *find(const std::string &name) {
  std::string n = name;
  for (const auto &a : kAliases)
    if (n == a.name) n = a.target;
  for (const auto &c : kCommands)
    if (n == c.name) return &c;
  return nullptr;
}

void print_usage(std::FILE *f) {
  std::string out = ui::paint(f, ui::Style::Bold, "Usage: tureen <command> [options]") + "\n";
  const char *group = "";
  for (const auto &c : kCommands) {
    if (std::strcmp(group, c.group) != 0) {
      group = c.group;
      out += "\n" + ui::paint(f, ui::Style::Bold, std::string(group) + ":") + "\n";
    }
    std::string name = c.name;
    name.resize(13, ' ');
    out += "  " + ui::paint(f, ui::Style::Cyan, name) + c.summary + "\n";
  }
  out += "\n" + ui::paint(f, ui::Style::Bold, "Global flags:") + "\n";
  for (const auto &g : kFlags) {
    std::string flag = g.flag;
    flag.resize(28, ' ');
    out += "  " + flag + g.meaning + "\n";
  }
  out += "\n" + ui::paint(f, ui::Style::Bold, "Examples:") + "\n";
  out += "  tureen create my-app && cd my-app && tureen dev\n";
  out += "  tureen doctor\n";
  out += "  tureen snapshot --json && tureen act click e5 --json\n";
  out += "\nAliases: store = cache, daemon = session.\n";
  out += "Exit codes: 0 ok, 1 failure, 2 usage, 3 config, 4 environment, 5 network,\n"
         "  6 verification, 7 permission, 8 confirmation, 9 unavailable, 10 tests, 130 interrupted.\n";
  out += "Run `tureen <command> --help` for options. Agents: `tureen help --json`.\n";
  out += std::string("Guide: ") + ui::guide_url() + "\n";
  std::fputs(out.c_str(), f);
}

void print_examples(const std::string &name) {
  const Command *c = find(name);
  if (!c) return;
  std::string out;
  if (*c->examples) {
    out += "\n" + ui::paint(stdout, ui::Style::Bold, "Examples:") + "\n";
    const char *p = c->examples;
    while (*p) {
      const char *nl = std::strchr(p, '\n');
      std::string line = nl ? std::string(p, nl) : std::string(p);
      out += "  " + line + "\n";
      p = nl ? nl + 1 : p + std::strlen(p);
    }
  }
  out += std::string("\nAdd --json for machine output. Exit codes and error codes: ") + ui::guide_url() + "\n";
  std::fflush(stdout);
  std::fputs(out.c_str(), stdout);
  std::fflush(stdout);
}

Value catalog() {
  Value out = Value::object();
  out.set("version", Value::string(version()));
  Value cmds = Value::array();
  for (const auto &c : kCommands) {
    Value v = Value::object();
    v.set("name", Value::string(c.name));
    v.set("group", Value::string(c.group));
    v.set("summary", Value::string(c.summary));
    Value aliases = Value::array();
    for (const auto &a : kAliases)
      if (std::strcmp(a.target, c.name) == 0) aliases.push(Value::string(a.name));
    v.set("aliases", std::move(aliases));
    Value ex = Value::array();
    const char *p = c.examples;
    while (*p) {
      const char *nl = std::strchr(p, '\n');
      ex.push(Value::string(nl ? std::string(p, nl) : std::string(p)));
      p = nl ? nl + 1 : p + std::strlen(p);
    }
    v.set("examples", std::move(ex));
    cmds.push(std::move(v));
  }
  out.set("commands", std::move(cmds));
  Value flags = Value::array();
  for (const auto &g : kFlags) {
    Value v = Value::object();
    v.set("flag", Value::string(g.flag));
    v.set("meaning", Value::string(g.meaning));
    flags.push(std::move(v));
  }
  out.set("globalFlags", std::move(flags));
  Value exits = Value::array();
  for (const auto &e : kExits) {
    Value v = Value::object();
    v.set("code", Value::number(e.code));
    v.set("name", Value::string(e.name));
    v.set("meaning", Value::string(e.meaning));
    exits.push(std::move(v));
  }
  out.set("exitCodes", std::move(exits));
  Value errors = Value::object();
  errors.set("format", Value::string("{\"ok\":false,\"error\":{\"code\",\"message\",\"fix\",\"hint\",\"docs\",\"exit\"}}"));
  errors.set("docs", Value::string(ui::docs_url("").substr(0, ui::docs_url("").size() - 1)));
  out.set("errors", std::move(errors));
  return out;
}

}  // namespace tureen::cli::help
