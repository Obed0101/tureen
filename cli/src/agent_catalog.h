#pragma once

#include "json.h"

namespace tureen::cli::catalog {
using json::Value;

inline Value schema(std::initializer_list<std::pair<const char *, const char *>> props,
                    std::initializer_list<const char *> required = {}, bool extensible = false) {
  Value s = Value::object();
  s.set("type", Value::string("object"));
  Value p = Value::object();
  for (const auto &x : props) {
    // "name:type:description"
    std::string type = x.second;
    std::string desc;
    size_t c = type.find(':');
    if (c != std::string::npos) {
      desc = type.substr(c + 1);
      type = type.substr(0, c);
    }
    Value d = Value::object();
    if (type == "level") {
      d.set("type", Value::string("string"));
      Value e = Value::array();
      for (const char *l : {"error", "warn", "info", "debug"}) e.push(Value::string(l));
      d.set("enum", std::move(e));
    } else if (type == "action") {
      d.set("type", Value::string("string"));
      Value e = Value::array();
      for (const char *l : {"click", "type", "select", "press", "hover", "focus", "scroll", "drag"}) e.push(Value::string(l));
      d.set("enum", std::move(e));
    } else {
      d.set("type", Value::string(type));
    }
    if (!desc.empty()) d.set("description", Value::string(desc));
    p.set(x.first, std::move(d));
  }
  s.set("properties", std::move(p));
  if (required.size()) {
    Value r = Value::array();
    for (const char *k : required) r.push(Value::string(k));
    s.set("required", std::move(r));
  }
  s.set("additionalProperties", Value::boolean(extensible));
  return s;
}

#define SESSION_PROPS                                                              \
  {"session", "string:Session id (default: the only session of the project)"},    \
      {"project", "string:Project directory (default: the server's directory)"}

struct Tool {
  const char *name;
  const char *title;
  const char *description;
  bool read_only;
  Value input;
};

inline std::vector<Tool> tools() {
  std::vector<Tool> t;
  t.push_back({"tureen_inspector_query", "Read inspector panel",
               "Read local sessions, elements, console, ipc, permissions, updates, events, plugins, storage or performance.", true,
               schema({SESSION_PROPS, {"panel", "string"}, {"window", "string"}, {"level", "level"},
                       {"since", "integer"}, {"limit", "integer"}}, {"panel"})});
  t.push_back({"tureen_project_info", "Project info",
               "The project's tureen.json summary, the dev runtime and the running sessions.", true,
               schema({{"project", "string:Project directory"}})});
  t.push_back({"tureen_project_doctor", "Check environment",
               "Checks the project, the frontend tooling, the dev runtime and the display.", true,
               schema({{"project", "string:Project directory"}})});
  t.push_back({"tureen_dev_start", "Start dev session",
               "Starts `tureen dev --detach` for the project and returns the session.", false,
               schema({{"project", "string:Project directory"},
                       {"noVite", "boolean:Serve frontend.root from disk even if Vite is installed"}})});
  t.push_back({"tureen_dev_stop", "Stop dev session", "Stops a dev session and its processes.", false,
               schema({SESSION_PROPS})});
  t.push_back({"tureen_session_list", "List sessions", "Lists running dev sessions.", true, schema({})});
  t.push_back({"tureen_ui_snapshot", "UI snapshot",
               "Accessibility tree of a window with element refs for tureen_ui_act.", true,
               schema({SESSION_PROPS, {"window", "string:Window label"},
                       {"find", "string:Only elements whose name or text contains this"},
                       {"scope", "string"}, {"gen", "integer"}, {"depth", "integer:Maximum depth"},
                       {"mode","string:ax, dom or ax+dom"}, {"boxes","boolean:Include CSS pixel boxes"}})});
  t.push_back({"tureen_ui_act", "UI action",
               "Clicks, types, selects, presses a key, hovers, focuses or scrolls. Returns warnings and errors "
               "logged during the action.",
               false,
               schema({SESSION_PROPS, {"window", "string:Window label"}, {"action", "action"},
                       {"ref", "string:Element ref from the snapshot, such as e5"},
                       {"gen", "integer:Generation of the snapshot the ref comes from"},
                       {"text", "string:Text for type"}, {"value", "string:Option value for select"},
                       {"key", "string:Key for press, such as Enter"}, {"dx", "integer:Scroll x"},
                       {"dy", "integer:Scroll y"}, {"to", "string:Destination ref for drag"}},
                      {"action"})});
  t.push_back({"tureen_ui_screenshot", "Screenshot", "PNG screenshot of a window.", true,
               schema({SESSION_PROPS, {"window", "string:Window label"}})});
  t.push_back({"tureen_logs_query", "Query logs",
               "Console, runtime and dev server logs after a cursor. Pass the returned cursor next time.", true,
               schema({SESSION_PROPS, {"since", "integer:Cursor from the previous call"}, {"level", "level"},
                       {"source", "string:console, runtime or vite"}, {"limit", "integer:Maximum entries"}})});
  t.push_back({"tureen_dev_updates", "Live updates",
               "Applied updates (level 1 style or HMR, 2 reload, 3 manifest) with their latency and errors.", true,
               schema({SESSION_PROPS, {"since", "integer:Only updates with this sequence number or later"}})});
  t.push_back({"tureen_dev_reload", "Reload", "Reloads the pages (level 2) or the manifest and windows (level 3).",
               false, schema({SESSION_PROPS, {"level", "integer:2 or 3"}})});
  t.push_back({"tureen_dev_eval", "Evaluate JavaScript",
               "Evaluates an expression in a window (dev sessions only) and returns its JSON value.", false,
               schema({SESSION_PROPS, {"window", "string:Window label"}, {"js", "string:Expression"}}, {"js"})});
  t.push_back({"tureen_call", "Call operation",
               "Run a dev operation by name, or call a native registry operation under the window's capabilities.", false,
               schema({SESSION_PROPS, {"window", "string:Window label"}, {"operation", "string:Operation name"},
                       {"args", "object:Operation arguments"}},
                      {"operation"})});
  t.push_back({"tureen_permissions_explain", "Explain permission",
               "Whether a window may call an operation under tureen.json, and why.", true,
               schema({{"project", "string:Project directory"}, {"operation", "string:Operation name"},
                       {"window", "string:Window label (default main)"}, {"args", "object:Call arguments"}},
                      {"operation"})});
  t.push_back({"tureen_project_create", "Create project", "Create a vanilla starter.", false,
               schema({{"project","string"}},{"project"})});
  t.push_back({"tureen_session_lock", "Acquire lock", "Acquire or renew the session interaction lock.", false, schema({SESSION_PROPS})});
  t.push_back({"tureen_session_unlock", "Release lock", "Release this client's session lock.", false, schema({SESSION_PROPS})});
  t.push_back({"tureen_ui_find", "Find", "Return matching accessibility lines.", true,
               schema({SESSION_PROPS,{"window","string"},{"find","string"}},{"find"})});
  t.push_back({"tureen_ui_waitFor", "Wait for text", "Wait for matching accessibility lines.", true,
               schema({SESSION_PROPS,{"window","string"},{"find","string"},{"timeoutMs","integer"}},{"find"})});
  for (auto name : {"tureen_test_run","tureen_test_list"})
    t.push_back({name, "Project tests", "Run or enumerate tests in isolated sessions.", false,
                 schema({{"project","string"},{"file","string"},{"name","string"}})});
  t.push_back({"tureen_evidence_get","Evidence","Read the summary of a test bundle.",true,
               schema({{"project","string"},{"id","string"}},{"id"})});
  t.push_back({"tureen_session_events","Session events","Session log events after a cursor.",true,
               schema({SESSION_PROPS,{"since","integer"},{"limit","integer"}})});
  t.push_back({"tureen_audit_query","Audit","Session interaction lock decisions; no arguments recorded.",true,
               schema({SESSION_PROPS,{"since","integer"}})});
  t.push_back({"tureen_app_windows","Windows","List windows in a dev session.",true,schema({SESSION_PROPS,{"app","string"}})});
  // The rest are available through schema ops and tureen_call, so an MCP
  // client does not need every operation schema in its initial context.
  t.push_back({"tureen_dev_edit","Edit module","Replace a unique literal in a static frontend JS module.",false,
               schema({SESSION_PROPS,{"module","string"},{"before","string"},{"after","string"}},{"module","before","after"})});
  t.push_back({"tureen_state_checkpoint","Checkpoint","Save a frontend module for rollback.",false,
               schema({SESSION_PROPS,{"module","string"}},{"module"})});
  t.push_back({"tureen_state_restore","Restore","Restore a checkpoint in its original session.",false,
               schema({SESSION_PROPS,{"checkpoint","string"}},{"checkpoint"})});
  t.push_back({"tureen_state_list","Checkpoints","List session module checkpoints.",true,schema({SESSION_PROPS})});
  t.push_back({"tureen_devices_list","Devices","List the local desktop and known paired targets.",true,schema({{"project","string"}})});
  t.push_back({"tureen_devices_install","Install","Install static frontend assets and manifest on the local dev target.",false,
               schema({{"project","string"},{"device","string"}},{"device"})});
  t.push_back({"tureen_project_build","Build","Build the current project.",false,schema({{"project","string"}})});
  t.push_back({"tureen_project_migrateReport","Migration report","Inspect a project for migration.",true,
               schema({{"project","string"},{"from","string"}},{"project","from"})});
  t.push_back({"tureen_app_launch","Launch","Launch on the local desktop.",false,schema({{"project","string"},{"device","string"}})});
  t.push_back({"tureen_app_stop","Stop app","Stop a local dev app.",false,schema({SESSION_PROPS,{"app","string"}})});
  t.push_back({"tureen_session_info","Session info","Get a running session and its app instance.",true,schema({SESSION_PROPS})});
  t.push_back({"tureen_evidence_collect","Collect evidence","Capture evidence from a running session.",false,schema({SESSION_PROPS})});
  return t;
}

inline std::string operation(const std::string &tool) {
  if (tool == "tureen_call") return "dev.call";
  if (tool == "tureen_dev_start") return "session.start";
  if (tool == "tureen_dev_stop") return "session.stop";
  auto op = tool.substr(7);
  op.replace(op.find('_'), 1, ".");
  return op;
}

inline Value output_schema(const std::string &op) {
  if (op == "ui.snapshot" || op == "ui.find" || op == "ui.waitFor")
    return schema({{"tree","string"},{"gen","integer"},{"refs","integer"}},{"tree","gen","refs"},true);
  if (op == "ui.act")
    return schema({{"ok","boolean"},{"gen","integer"},{"events","array"},{"logCursor","integer"}},
                  {"ok","gen","events","logCursor"},true);
  if (op == "logs.query" || op == "session.events" || op == "audit.query")
    return schema({{"entries","array"},{"cursor","integer"},{"dropped","integer"}},{"entries","cursor","dropped"},true);
  if (op == "dev.updates") return schema({{"updates","array"},{"cursor","integer"}},{"updates","cursor"},true);
  if (op == "session.lock" || op == "session.unlock")
    return schema({{"locked","boolean"},{"holder","string"}},{"locked","holder"},true);
  if (op == "session.start" || op == "session.stop")
    return schema({{"session","string"},{"project","string"},{"app","string"}},{"session","project","app"},true);
  if (op == "session.list" || op == "project.info") return schema({{"sessions","array"}},{"sessions"},true);
  if (op == "app.windows") return schema({{"windows","array"}},{"windows"},true);
  if (op == "project.doctor") return schema({{"checks","array"},{"healthy","boolean"}},{"checks","healthy"},true);
  if (op == "project.create") return schema({{"path","string"},{"files","array"}},{"path","files"},true);
  if (op == "test.run" || op == "test.list")
    return schema({{"tests","array"},{"failed","integer"}},{"tests","failed"},true);
  if (op == "permissions.explain") return schema({{"decision","object"}},{"decision"},true);
  return schema({}, {}, true);
}

inline bool curated(const std::string &tool) {
  auto op = operation(tool);
  return op != "dev.edit" && op != "session.info" &&
         op.rfind("state.",0) != 0 && op.rfind("devices.",0) != 0 &&
         op != "project.build" && op != "project.migrateReport" && op != "app.launch" && op != "app.stop";
}

inline std::string invalid(const Value &args, const Value &schema) {
  if (!args.is_object()) return "expected object";
  if (auto required = schema.get("required"))
    for (const auto &k : required->items()) if (!args.get(k.text())) return "missing " + k.text();
  for (const auto &field : args.fields()) {
    auto p = schema.get("properties")->get(field.first);
    if (!p) return "unknown argument " + field.first;
    const auto &v = field.second;
    auto type = p->get("type")->text();
    if ((type == "string" && (!v.is_string() || v.text().find(char(0)) != v.text().npos)) ||
        (type == "integer" && !v.as_int()) || (type == "boolean" && !v.is_bool()) ||
        (type == "object" && !v.is_object())) return "invalid " + field.first;
    if (auto e = p->get("enum")) {
      bool found = false;
      for (const auto &x : e->items()) found |= x.text() == v.text();
      if (!found) return "invalid " + field.first;
    }
  }
  return {};
}

#undef SESSION_PROPS
}  // namespace tureen::cli::catalog
