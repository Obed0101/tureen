// `tureen mcp serve --stdio`: a Model Context Protocol server over stdio
// (specs/agents/AGENT_PROTOCOL.md#mcp-server). JSON-RPC 2.0, one message per
// line. It exposes the same operations as the CLI: tools that need a session
// talk to its control socket; project tools run this executable with --json.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>

#include "../../runtime/src/safety/byte_view.h"
#include "commands.h"
#include "agent_test_commands.h"
#include "agent_catalog.h"
#include "common.h"
#include "mcp_frame.h"
#include "session.h"
#include "ui.h"
#if defined(TUREEN_DIST)
#include "plugin.h"
#endif

namespace tureen::cli {

using json::Value;

namespace {
using namespace catalog;

extern "C" const unsigned char tureen_agent_registry[];
extern "C" const size_t tureen_agent_registry_len;

const Value &registry() {
  static const auto data = json::parse(safety::pal_bytes(&tureen_agent_registry[0], tureen_agent_registry_len));
  return *data.value.get("operations");
}

// Newest first. The server answers with the client's version when it is in
// this list and with the newest one otherwise, as the specification asks.
constexpr std::array kVersions = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

const char *kInstructions =
    "Tureen dev tools. Start a session with tureen_dev_start, then read the UI with tureen_ui_snapshot "
    "(element refs e1, e2, ... valid for the returned generation) and act with tureen_ui_act. "
    "Use tureen_logs_query with the returned cursor to read only new console output, and "
    "tureen_dev_updates to see whether an edit was applied. Stop the session with tureen_dev_stop.";

void send(const Value &msg) {
  std::string s = json::write(msg);
  s += '\n';
  std::fwrite(s.data(), 1, s.size(), stdout);
  std::fflush(stdout);
}

void reply(const Value &id, Value result) {
  Value m = Value::object();
  m.set("jsonrpc", Value::string("2.0"));
  m.set("id", id);
  m.set("result", std::move(result));
  send(m);
}

void reply_error(const Value &id, int code, const std::string &message, Value data = Value()) {
  Value m = Value::object();
  m.set("jsonrpc", Value::string("2.0"));
  m.set("id", id);
  Value e = Value::object();
  e.set("code", Value::number(code));
  e.set("message", Value::string(message));
  if (!data.is_null()) e.set("data", std::move(data));
  m.set("error", std::move(e));
  send(m);
}

Value text_content(const std::string &text) {
  Value c = Value::object();
  c.set("type", Value::string("text"));
  c.set("text", Value::string(text));
  return c;
}

Value tool_result(const Value &structured, bool is_error) {
  Value r = Value::object();
  Value content = Value::array();
  content.push(text_content(json::write(structured)));
  r.set("content", std::move(content));
  if (structured.is_object()) r.set("structuredContent", structured);
  r.set("isError", Value::boolean(is_error));
  return r;
}

Value error_result(const Error &e) {
  Value v = Value::object();
  v.set("code", Value::string(e.code));
  v.set("message", Value::string(e.message));
  if (!e.fix.empty()) v.set("fix", Value::string(e.fix));
  if (!e.fix.empty()) v.set("hint", Value::string(e.fix));
  v.set("docs", Value::string(ui::docs_url(e.code)));
  Value w = Value::object();
  w.set("ok",Value::boolean(false));
  w.set("error", std::move(v));
  auto result = tool_result(w,true);
  Value meta = Value::object();
  meta.set("tureen.dev/exitCode",Value::number(e.exit));
  result.set("_meta",std::move(meta));
  return result;
}

std::string str(const Value &args, const char *k) {
  const Value *v = args.get(k);
  return v && v->is_string() ? v->text() : std::string();
}

// Runs this executable with --json and returns its JSON output.
Value run_self(std::vector<std::string> argv, int timeout_ms = 120000) {
  argv.insert(argv.begin(), self_exe());
  argv.push_back("--json");
  std::string out;
  int code = run_capture(argv, out, timeout_ms);
  size_t nl = out.find('\n');
  auto pr = json::parse(out.substr(0, nl == std::string::npos ? out.size() : nl));
  if (!pr.ok() || !pr.value.is_object()) {
    if (code == kUsage && (argv[1] == "test" || argv[1] == "evidence" || argv[1] == "migrate"))
      return error_result({"E_UNSUPPORTED","this CLI has no " + argv[1] + " backend","",kEnvironment});
    Error e{"E_INTERNAL", code < 0 ? "the command did not finish" : "the command printed no JSON", "", kFailure};
    return error_result(e);
  }
  const Value *ok = pr.value.get("ok");
  bool decision = argv[1] == "permissions" && code == 1 && pr.value.get("decision");
  bool failed = (!decision && code != 0) || (ok && ok->is_bool() && !ok->as_bool());
  auto result = tool_result(pr.value,failed);
  if (failed && code > 0) {
    Value meta = Value::object();
    meta.set("tureen.dev/exitCode",Value::number(code));
    result.set("_meta",std::move(meta));
  }
  return result;
}

Value session_tool(const Value &args, const std::string &op, Value op_args, int timeout_ms = 30000) {
  Args a;
  if (auto s = str(args, "session"); !s.empty()) a.options.emplace_back("--session", s);
  if (auto p = str(args, "project"); !p.empty()) a.options.emplace_back("--project", p);
  Error err;
  auto s = pick_session(a, err);
  if (!s) return error_result(err);
  auto v = session_call(*s, op, op_args, err, timeout_ms);
  if (!v) return error_result(err);
  return tool_result(*v, false);
}

Value copy(const Value &args, std::initializer_list<const char *> keys) {
  Value v = Value::object();
  for (const char *k : keys)
    if (const Value *x = args.get(k)) v.set(k, *x);
  return v;
}

Value call_tool(const std::string &name, const Value &args, bool generic = true) {
  if (name == "tureen_inspector_query")
    return session_tool(args, "inspector.query", copy(args, {"panel", "window", "level", "since", "limit"}));
  std::string project = str(args, "project");
  auto with_project = [&](std::vector<std::string> v) {
    if (!project.empty()) {
      v.push_back("--project");
      v.push_back(project);
    }
    return v;
  };
  if (name == "tureen_project_info") return run_self(with_project({"info"}));
  auto op = operation(name);
  if (op == "project.create") {
    if (project.empty() || project.front() == '-') return error_result({"E_INVALID_ARGUMENT","expected project directory","",kUsage});
    return run_self({"create", project});
  }
  if (op == "project.build") return run_self(with_project({"build","--offline"}));
  if (op == "project.migrateReport") {
    if (project.empty() || project.front() == '-') return error_result({"E_INVALID_ARGUMENT","expected project directory","",kUsage});
    return run_self({"migrate","--from",str(args,"from"),project});
  }
  if (op == "test.run" || op == "test.list" || op == "evidence.get" || op == "evidence.collect")
    return run_self(with_project(test_command(op,args)), 600000);
  if (op == "devices.list") {
    Value list = Value::array(), device = Value::object(), out = Value::object();
    device.set("id",Value::string("dev_local"));
    device.set("transport",Value::string("local"));
    device.set("state",Value::string("online"));
    list.push(std::move(device));
#if defined(TUREEN_PAIRING)
    auto peers = run_self(with_project({"devices"}));  // No --discover: do not probe the network.
    if (peers.get("isError")->as_bool()) return peers;
    auto devices = peers.get("structuredContent")->get("devices");
    if (devices && devices->is_array())
      for (const auto &peer : devices->items()) list.push(peer);
#endif
    out.set("devices",std::move(list));
    return tool_result(out,false);
  }
  if (op == "devices.install") {
    if (str(args,"device") != "dev_local") return error_result({"E_UNSUPPORTED","remote installation requires a paired install backend","",kUnavailable});
    Error err;
    auto installed = install_local(project,err);
    return installed ? tool_result(*installed,false) : error_result(err);
  }
  if (op == "app.launch") {
    if (args.get("device") && str(args,"device") != "dev_local")
      return error_result({"E_DEVICE_OFFLINE","unknown device","",kUnavailable});
    return run_self(with_project({"dev","--detach"}));
  }
  if (op == "app.stop" || op == "app.windows") {
    auto target = copy(args,{"session","project"});
    if (auto app = args.get("app")) {
      if (args.get("session") || app->text().rfind("app_",0) != 0)
        return error_result({"E_INVALID_ARGUMENT","pass a session or an app instance ID","",kUsage});
      target.set("session",Value::string("s_" + app->text().substr(4)));
    }
    return session_tool(target,op == "app.stop" ? "session.stop" : op,Value::object());
  }
  if (name == "tureen_project_doctor") return run_self(with_project({"doctor"}));
  if (name == "tureen_dev_start") {
    std::vector<std::string> v = with_project({"dev", "--detach"});
    const Value *nv = args.get("noVite");
    if (nv && nv->is_bool() && nv->as_bool()) v.push_back("--no-vite");
    return run_self(v);
  }
  if (name == "tureen_session_list") return run_self({"session", "list"});
  if (name == "tureen_dev_stop") {
    Args a;
    if (auto s = str(args, "session"); !s.empty()) a.options.emplace_back("--session", s);
    if (!project.empty()) a.options.emplace_back("--project", project);
    Error err;
    auto s = pick_session(a, err);
    if (!s) return error_result(err);
    if (!session_call(*s, "session.stop", Value::object(), err, 10000)) return error_result(err);
    return tool_result(session_json(*s), false);
  }
  if (name == "tureen_ui_snapshot") return session_tool(args, "ui.snapshot", copy(args, {"window","find","depth","scope","gen","mode","boxes"}));
  if (name == "tureen_ui_act")
    return session_tool(args, "ui.act",
                        copy(args, {"window", "action", "ref", "gen", "text", "value", "key", "dx", "dy","to"}));
  if (name == "tureen_ui_screenshot") {
    Args a;
    if (auto s = str(args, "session"); !s.empty()) a.options.emplace_back("--session", s);
    if (!project.empty()) a.options.emplace_back("--project", project);
    Error err;
    auto s = pick_session(a, err);
    if (!s) return error_result(err);
    auto v = session_call(*s, "ui.screenshot", copy(args, {"window"}), err);
    if (!v) return error_result(err);
    Value img = Value::object();
    img.set("type", Value::string("image"));
    img.set("data", Value::string(v->get("base64") && v->get("base64")->is_string() ? v->get("base64")->text() : ""));
    img.set("mimeType", Value::string("image/png"));
    Value r = Value::object();
    Value content = Value::array();
    content.push(std::move(img));
    r.set("content", std::move(content));
    r.set("structuredContent",copy(*v,{"bytes","mime"}));
    r.set("isError", Value::boolean(false));
    return r;
  }
  if (name == "tureen_logs_query")
    return session_tool(args, "logs.query", copy(args, {"since", "level", "source", "limit"}));
  if (name == "tureen_dev_updates") return session_tool(args, "dev.updates", copy(args, {"since"}));
  if (name == "tureen_dev_reload") return session_tool(args, "dev.reload", copy(args, {"level"}));
  if (name == "tureen_dev_eval") return session_tool(args, "dev.eval", copy(args, {"window", "js"}), 15000);
  if (name == "tureen_call") {
    if (generic) for (const auto &t : tools()) {
      if (operation(t.name) != str(args,"operation")) continue;
      Value nested = args.get("args") ? *args.get("args") : Value::object();
      for (auto key : {"project","session","window"})
        if (auto v = args.get(key); v && t.input.get("properties")->get(key) && !nested.get(key)) nested.set(key,*v);
      auto problem = invalid(nested,t.input);
      if (!problem.empty()) return error_result({"E_INVALID_ARGUMENT",problem,"",kUsage});
      return call_tool(t.name,nested,false);
    }
    return session_tool(args, "dev.call", copy(args, {"window", "operation", "args"}));
  }
  if (name == "tureen_permissions_explain") {
    std::string dir = project.empty() ? "." : project;
    auto root = find_project(dir);
    if (!root) return error_result({"E_NO_PROJECT", "no tureen.json at or above " + dir, "", kConfig});
    std::vector<std::string> v = {"permissions", "explain", str(args, "operation"), "--config",
                                  join_path(*root, "tureen.json")};
    if (auto w = str(args, "window"); !w.empty()) {
      v.push_back("--window");
      v.push_back(w);
    }
    if (const Value *x = args.get("args"); x && x->is_object()) {
      v.push_back("--args");
      v.push_back(json::write(*x));
    }
    return run_self(v);
  }
  return session_tool(args,op,args);
}

void handle(const Value &msg, bool &legacy) {
  const Value *idp = msg.get("id");
  const Value *mp = msg.get("method");
  bool is_request = idp && (idp->is_string() || idp->as_int().has_value());
  if (!mp && (msg.get("result") || msg.get("error"))) return;
  if (str(msg, "jsonrpc") != "2.0" || !mp || !mp->is_string() || (idp && !is_request))
    return reply_error(is_request ? *idp : Value(), -32600, "invalid request");
  const std::string &method = mp->text();
  if (!is_request) return;  // notifications (initialized, cancelled) need no answer
  const Value &id = *idp;
  static const Value kEmpty = Value::object();
  const Value *pp = msg.get("params");
  if (pp && !pp->is_object()) return reply_error(id, -32602, "params must be an object");
  const Value &params = pp && pp->is_object() ? *pp : kEmpty;
  const Value *meta = params.get("_meta");
  const auto key = "io.modelcontextprotocol/protocolVersion";
  bool modern = (meta && meta->get(key)) || method == "server/discover" || (!legacy && method != "initialize");
  Value versions = Value::array();
  versions.push(Value::string("2026-07-28"));
  for (auto v : kVersions) versions.push(Value::string(v));
  if (modern) {
    if (!meta || !meta->is_object() || !meta->get(key) || !meta->get(key)->is_string())
      return reply_error(id,-32602,"missing request protocolVersion");
    if (str(*meta,key) != "2026-07-28") {
      Value details = Value::object();
      details.set("requested",*meta->get(key));
      details.set("supported",versions);
      return reply_error(id,-32022,"E_PROTOCOL_VERSION: unsupported protocol version",std::move(details));
    }
    auto info = meta->get("io.modelcontextprotocol/clientInfo");
    auto caps = meta->get("io.modelcontextprotocol/clientCapabilities");
    if (!info || str(*info,"name").empty() || str(*info,"version").empty() || !caps || !caps->is_object())
      return reply_error(id,-32602,"expected clientInfo and clientCapabilities");
  }
  auto complete = [&](Value result) {
    if (modern) result.set("resultType",Value::string("complete"));
    reply(id,std::move(result));
  };
  if (method == "initialize" || method == "server/discover") {
    std::string want = str(params, "protocolVersion");
    std::string chosen = kVersions[0];
    for (const char *v : kVersions)
      if (want == v) chosen = v;
    Value r = Value::object();
    if (method == "initialize") {
      legacy = true;
      r.set("protocolVersion", Value::string(chosen));
    } else r.set("supportedVersions",versions);
    Value caps = Value::object();
    Value tc = Value::object();
    tc.set("listChanged", Value::boolean(false));
    caps.set("tools", std::move(tc));
    caps.set("resources", Value::object());
    r.set("capabilities", std::move(caps));
    Value si = Value::object();
    si.set("name", Value::string("tureen"));
    si.set("title", Value::string("Tureen"));
    si.set("version", Value::string(version()));
    if (modern) {
      Value metadata = Value::object();
      metadata.set("io.modelcontextprotocol/serverInfo",std::move(si));
      r.set("_meta",std::move(metadata));
    } else r.set("serverInfo", std::move(si));
    r.set("instructions", Value::string(kInstructions));
    complete(std::move(r));
  } else if (method == "ping") {
    complete(Value::object());
  } else if (method == "resources/list" || method == "resources/templates/list") {
    Value list = Value::array(), out = Value::object();
    bool templates = method == "resources/templates/list";
    auto add = [&](const char *uri, const char *name) {
      Value item = Value::object();
      item.set(templates ? "uriTemplate" : "uri", Value::string(uri));
      item.set("name",Value::string(name));
      list.push(std::move(item));
    };
    if (templates) {
      add("tureen://schema/{op}","Operation input schema");
      add("tureen://session/{id}/events","Session events");
    } else add("tureen://docs/agents","Agent commands");
    out.set(templates ? "resourceTemplates" : "resources", std::move(list));
    complete(std::move(out));
  } else if (method == "resources/read") {
    auto uri = str(params,"uri");
    std::string body, mime = "application/json";
    if (uri == "tureen://docs/agents") { body = kInstructions; mime = "text/plain"; }
    for (const auto &t : tools())
      if (uri == "tureen://schema/" + operation(t.name)) body = json::write(t.input);
    if (body.empty() && uri.rfind("tureen://schema/",0) == 0)
      for (const auto &item : registry().items())
        if (uri == "tureen://schema/" + str(item,"op")) body = json::write(item);
    const std::string prefix = "tureen://session/", suffix = "/events";
    if (uri.rfind(prefix,0) == 0 && uri.size() > prefix.size()+suffix.size() &&
        uri.compare(uri.size()-suffix.size(),suffix.size(),suffix) == 0) {
      Value args = Value::object();
      args.set("session", Value::string(uri.substr(prefix.size(),uri.size()-prefix.size()-suffix.size())));
      auto result = session_tool(args,"session.events",Value::object());
      if (!result.get("isError")->as_bool()) body = json::write(*result.get("structuredContent"));
    }
    if (body.empty()) return reply_error(id,-32002,"resource not found");
    Value item = Value::object(), contents = Value::array(), out = Value::object();
    item.set("uri", Value::string(uri));
    item.set("mimeType",Value::string(mime));
    item.set("text",Value::string(body));
    contents.push(std::move(item));
    out.set("contents",std::move(contents));
    complete(std::move(out));
  } else if (method == "tools/list") {
    Value list = Value::array();
    for (auto &t : tools()) {
      if (!curated(t.name)) continue;
      Value v = Value::object();
      v.set("name", Value::string(t.name));
      v.set("title", Value::string(t.title));
      v.set("description", Value::string(t.description));
      v.set("inputSchema", t.input);
      v.set("outputSchema",output_schema(operation(t.name)));
      Value ann = Value::object();
      ann.set("readOnlyHint", Value::boolean(t.read_only));
      ann.set("openWorldHint", Value::boolean(false));
      v.set("annotations", std::move(ann));
      list.push(std::move(v));
    }
    Value r = Value::object();
    r.set("tools", std::move(list));
    complete(std::move(r));
  } else if (method == "tools/call") {
    std::string name = str(params, "name");
    const Value *ap = params.get("arguments");
    if (ap && !ap->is_object()) return reply_error(id, -32602, "arguments must be an object");
    for (auto &t : tools()) if (name == t.name && curated(name)) {
      auto problem = invalid(ap ? *ap : kEmpty,t.input);
      if (!problem.empty()) return reply_error(id,-32602,problem);
      return complete(call_tool(name, ap ? *ap : kEmpty));
    }
    reply_error(id, -32602, "unknown tool: " + name);
  } else {
    reply_error(id, -32601, "method not found: " + method);
  }
}

}  // namespace

int agent_main(const std::vector<std::string> &argv, bool list_schema) {
  using namespace catalog;
  std::string error;
  auto a = parse_args(argv,{"--json"},{"--session","--project","--window"},error);
  if (!a || a->positional.empty() || a->positional.size() > 2)
    return report({"E_USAGE","expected agent <operation> [json-object] or schema ops","",kUsage},true);
  if (list_schema && a->positional == std::vector<std::string>{"ops"}) {
    Value result = Value::object();
    for (const auto &t : tools()) {
      Value sc = t.input;
      sc.set("origin", Value::string("core"));
      result.set(operation(t.name), std::move(sc));
    }
    for (const auto &item : registry().items()) {
      auto name = str(item,"op");
      if (!result.get(name)) {
        Value sc = *item.get("params");
        sc.set("origin", Value::string("core"));
        result.set(name, std::move(sc));
      }
    }
#if defined(TUREEN_DIST)
    if (auto dir = find_project(a->get("--project").value_or("."))) {
      auto text = read_file(join_path(*dir, "tureen.json"));
      std::string merr;
      auto m = text ? parse_manifest(*text, merr) : std::nullopt;
      if (m && !m->plugins.empty()) {
        PluginCatalog cat;
        Error perr;
        if (load_plugin_catalog(*dir, *m, cat, perr, false)) {
          for (const auto &rp : cat.resolved)
            for (const auto &op : rp.ops.ops) {
              Value sc = plugin::schema_to_json(*op.params);
              sc.set("origin", Value::string("plugin:" + rp.manifest.name));
              sc.set("permission", Value::string(op.permission));
              result.set(op.op, std::move(sc));
            }
        }
      }
    }
#endif
    print_ok(result);
    return 0;
  }
  auto parsed = json::parse(a->positional.size() == 2 ? a->positional[1] : "{}");
  if (!list_schema && parsed.ok() && parsed.value.is_object()) for (const auto &t : tools()) {
    if (operation(t.name) != a->positional.front()) continue;
    for (const auto &kv : a->options) if (kv.first != "--json") {
      if (parsed.value.get(kv.first.substr(2))) return report({"E_USAGE","duplicate option","",kUsage},true);
      parsed.value.set(kv.first.substr(2),Value::string(kv.second));
    }
    auto problem = invalid(parsed.value,t.input);
    if (!problem.empty()) return report({"E_INVALID_ARGUMENT",problem,"",kUsage},true);
    auto r = call_tool(t.name,parsed.value,false);
    auto v = r.get("structuredContent");
    if (r.get("isError")->as_bool()) {
      std::puts(json::write(v ? *v : r).c_str());
      if (auto meta = r.get("_meta"))
        if (auto rc = meta->get("tureen.dev/exitCode")) return static_cast<int>(rc->as_int().value_or(kFailure));
      return kFailure;
    }
    print_ok(v ? *v : r);
    return kOk;
  }
  return report({"E_USAGE","unknown operation or invalid arguments","see tureen schema ops",kUsage},true);
}

int mcp_main(const std::vector<std::string> &argv) {
  if (argv.empty() || argv[0] != "serve") {
    std::fputs("Usage: tureen mcp serve --stdio\n\nRuns a Model Context Protocol server on stdin/stdout.\n",
               argv.size() == 1 && argv[0] == "--help" ? stdout : stderr);
    return argv.size() == 1 && argv[0] == "--help" ? 0 : kUsage;
  }
  for (size_t i = 1; i < argv.size(); i++)
    if (argv[i] != "--stdio") return report({"E_USAGE", "unknown option " + argv[i], "", kUsage}, false);
  std::string line;
  start_lock_client("mcp");
  json::Limits lim;
  bool legacy = false;
  lim.max_bytes = 4u << 20;
  std::cin.tie(nullptr);
  for (;;) {
    auto frame = read_mcp_frame(std::cin, line, lim.max_bytes);
    if (frame == Frame::End) break;
    if (frame == Frame::TooLarge) {
      reply_error(Value(), -32700, "message too large");
      continue;
    }
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    auto pr = json::parse(line, lim);
    if (!pr.ok()) {
      reply_error(Value(), -32700, "parse error");
      continue;
    }
    if (pr.value.is_array()) {
      reply_error(Value(), -32600, "batches are not supported");
      continue;
    }
    if (!pr.value.is_object()) {
      reply_error(Value(), -32600, "invalid request");
      continue;
    }
    handle(pr.value, legacy);
  }
  return 0;
}

}  // namespace tureen::cli
