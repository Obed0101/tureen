#!/usr/bin/env python3
"""Scripted agent task for the Phase 8 exit criterion: an agent creates an
app, runs it, inspects it, acts on it, sees an injected bug in the logs and
confirms the fix, using only `tureen` commands (--via cli) or only the MCP
server (--via mcp). Run under a display (Xvfb in CI).

Usage: agent_task.py <tureen> <workdir> <results dir> --via cli|mcp

The script plays the agent with fixed steps; it measures whether the
interface gives an agent everything it needs, not how a model would plan.
"""
import argparse
import json
import os
from pathlib import Path
import re
import tempfile
import subprocess
import sys
import time


CASE = "increments the counter"
SUITE = "counter.test.js"
GOOD = "count += 1;"
FAULT = "missingHelper();"


def break_fixture(project):
    # The harness owns fault injection, not diagnosis or repair.
    module = Path(project, "web", "main.js")
    source = module.read_text()
    assert source.count(GOOD) == 1 and FAULT not in source, "unexpected counter fixture"
    module.write_text(source.replace(GOOD, FAULT))


class Cli:
    def __init__(self, tureen, project):
        self.tureen, self.project, self.calls = tureen, project, 0
        self.session = None

    def _run(self, *args, project=True, timeout=120, expected_exit=0):
        self.calls += 1
        cmd = [self.tureen, *args, "--json"] + (["--project", self.project] if project else [])
        if self.session and (args[0] in ("snapshot", "act", "logs", "updates", "session")
                             or args[0] == "agent" and args[1] != "evidence.get"):
            cmd += ["--session", self.session]
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        out = json.loads(p.stdout.splitlines()[0]) if p.stdout.strip() else {}
        if p.returncode != expected_exit or (expected_exit == 0 and out.get("ok") is False):
            raise RuntimeError(f"{' '.join(args)}: exit {p.returncode}: {p.stdout[-1500:]} {p.stderr[-1500:]}")
        return out

    def create(self):
        return self._run("create", self.project, project=False)

    def start(self):
        result = self._run("dev", "--detach")
        self.session = result["session"]
        return result

    def operation(self, op, **args):
        return self._run("agent", op, json.dumps(args))

    def test(self, broken):
        return self._run("test", "--file", SUITE, "--name", CASE, expected_exit=10 if broken else 0)

    def snapshot(self):
        return self._run("snapshot")

    def act(self, action, ref, gen):
        return self._run("act", action, ref, "--gen", str(gen))

    def logs(self, since, level=None):
        args = ["logs", "--since", str(since)] + (["--level", level] if level else [])
        return self._run(*args)

    def updates(self, since):
        return self._run("updates", "--since", str(since))

    def stop(self):
        return self._run("session", "stop")

    def close(self):
        pass


class Mcp:
    def __init__(self, tureen, project, *, env=None):
        self.tureen, self.project, self.calls, self.next_id = tureen, project, 0, 1
        self.session = None
        parent = os.path.dirname(project)
        os.makedirs(parent, exist_ok=True)
        self.p = subprocess.Popen([tureen, "mcp", "serve", "--stdio"], cwd=parent, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, text=True, bufsize=1, env=env)
        init = self._rpc("server/discover", {})
        assert init["resultType"] == "complete" and "2026-07-28" in init["supportedVersions"], init
        listing = self._rpc("tools/list", {})
        self.schema_bytes = len(json.dumps(listing, separators=(",", ":")).encode())
        assert (self.schema_bytes + 3) // 4 < 8000, self.schema_bytes
        names = {t["name"] for t in listing["tools"]}
        assert len(names) == len(listing["tools"]) == 27
        assert {"tureen_dev_start", "tureen_ui_snapshot", "tureen_ui_act", "tureen_logs_query"} <= names, names

    def _rpc(self, method, params):
        params = {**params, "_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                                      "io.modelcontextprotocol/clientInfo": {"name": "agent-task", "version": "3"},
                                      "io.modelcontextprotocol/clientCapabilities": {}}}
        rid = self.next_id
        self.next_id += 1
        self.p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": rid, "method": method, "params": params}) + "\n")
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        msg = json.loads(line)
        assert msg.get("id") == rid, msg
        if "error" in msg:
            raise RuntimeError(f"{method}: {msg['error']}")
        return msg["result"]

    def tool(self, tool_name, *, expect_error=False, **args):
        self.calls += 1
        r = self._rpc("tools/call", {"name": tool_name, "arguments": args})
        if bool(r.get("isError")) != expect_error:
            raise RuntimeError(f"{tool_name}: {r['content'][0]['text'][:1500]}")
        return r.get("structuredContent") or json.loads(r["content"][0]["text"])

    def create(self):
        return self.tool("tureen_project_create", project=self.project)

    def operation(self, op, **args):
        target = {"session": self.session} if self.session and op != "evidence.get" else {"project": self.project}
        return self.tool("tureen_call", **target, operation=op, args=args)

    def test(self, broken):
        return self.tool("tureen_test_run", project=self.project, file=SUITE, name=CASE, expect_error=broken)

    def start(self):
        result = self.tool("tureen_dev_start", project=self.project)
        self.session = result["session"]
        return result

    def snapshot(self):
        return self.tool("tureen_ui_snapshot", session=self.session)

    def act(self, action, ref, gen):
        return self.tool("tureen_ui_act", session=self.session, action=action, ref=ref, gen=gen)

    def logs(self, since, level=None):
        args = {"session": self.session, "since": since}
        if level:
            args["level"] = level
        return self.tool("tureen_logs_query", **args)

    def updates(self, since):
        return self.tool("tureen_dev_updates", session=self.session, since=since)

    def stop(self):
        return self.tool("tureen_dev_stop", session=self.session)

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=10)


def ref_of(tree, role, name):
    m = re.search(rf'- {role} "{re.escape(name)}"[^\n]*\[ref=(e\d+)\]', tree)
    if not m:
        raise RuntimeError(f"no {role} {name!r} in:\n{tree}")
    return m.group(1)


def wait_snapshot(agent, predicate, timeout_s=30):
    deadline = time.monotonic() + timeout_s
    last = None
    while time.monotonic() < deadline:
        try:
            last = agent.snapshot()
            if predicate(last["tree"]):
                return last
        except RuntimeError as e:
            last = {"error": str(e)}
        time.sleep(0.2)
    raise RuntimeError(f"snapshot condition not met; last: {json.dumps(last)[:2000]}")


def wait_update(agent, since, timeout_s=20):
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        ups = agent.updates(since)
        done = [u for u in ups.get("updates", []) if u.get("level") in (2, 3)]
        if done:
            return done[-1], ups["cursor"]
        time.sleep(0.1)
    raise RuntimeError("no reload reported")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("tureen")
    ap.add_argument("workdir")
    ap.add_argument("results")
    ap.add_argument("--via", choices=["cli", "mcp"], required=True)
    a = ap.parse_args()
    tureen = os.path.abspath(a.tureen)
    os.makedirs(a.workdir, exist_ok=True)
    project = os.path.join(tempfile.mkdtemp(dir=os.path.abspath(a.workdir)), f"agent-{a.via}")
    os.makedirs(a.results, exist_ok=True)
    agent = (Cli if a.via == "cli" else Mcp)(tureen, project)
    steps = []
    t_start = time.time()

    def step(name, **info):
        steps.append({"step": name, "t_ms": round((time.time() - t_start) * 1000), **info})
        print(f"[{a.via}] {name} {json.dumps(info) if info else ''}", flush=True)

    ok = False
    started = False
    try:
        agent.create()
        step("create", client="scripted/3", schema_bytes=getattr(agent, "schema_bytes", None))
        break_fixture(project)
        step("fixture fault injected", module="main.js")
        s = agent.start()
        started = True
        step("dev started", mode=s.get("mode"))
        snap = wait_snapshot(agent, lambda t: 'button "Increment"' in t)
        step("snapshot", refs=snap.get("refs"), gen=snap["gen"])
        btn = ref_of(snap["tree"], "button", "Increment")
        cursor = agent.logs(0).get("cursor", 0)
        updates_cursor = agent.updates(0).get("cursor", 1)

        r = agent.act("click", btn, snap["gen"])
        events = [e.get("message", "") for e in r.get("events", [])]
        errors = agent.logs(cursor, "error")
        messages = [e.get("message", "") for e in errors.get("entries", [])]
        found = any("missingHelper" in m for m in messages)
        step("error log after click", found=found, diagnostic="missingHelper" if found else None)
        if not found:
            raise RuntimeError(f"the error was not reported: {messages} {events}")
        cursor = errors.get("cursor", cursor)
        failed = agent.test(True)
        case, = failed["tests"]
        assert failed["failed"] == 1 and case["ok"] is False and (case["file"], case["test"]) == (SUITE, CASE), failed
        assert "expected text: Count: 1" in case["error"], case
        ev_id = os.path.basename(case["evidence"])
        bundle = agent.operation("evidence.get", id=ev_id)
        assert (bundle["test"], bundle["verdict"]) == (CASE, "failed"), bundle
        step("regression test failed before repair", file=SUITE, test=CASE, verdict="failed", expected="Count: 1")

        agent.operation("dev.edit", module="main.js", before=FAULT, after=GOOD)
        u, updates_cursor = wait_update(agent, updates_cursor)
        step("fix reloaded", operation="dev.edit", level=u["level"], ms=u.get("ms"))
        snap = wait_snapshot(agent, lambda t: 'button "Increment"' in t and "Count: 0" in t)
        btn = ref_of(snap["tree"], "button", "Increment")
        agent.act("click", btn, snap["gen"])
        agent.act("click", btn, snap["gen"])
        wait_snapshot(agent, lambda t: "Count: 2" in t, 10)
        errors = agent.logs(cursor, "error")
        clean = not errors.get("entries")
        step("fix verified", count=2, new_errors=len(errors.get("entries", [])))
        if not clean:
            raise RuntimeError(f"errors after the fix: {errors}")
        result = agent.test(False)
        case, = result["tests"]
        assert result["failed"] == 0 and case["ok"] is True and (case["file"], case["test"]) == (SUITE, CASE), result
        step("project test passed", file=SUITE, test=CASE, verdict="passed")
        ok = True
    except Exception as e:
        step("failed", error=str(e)[:600])
    finally:
        if started:
            try:
                agent.stop()
                step("stopped")
            except RuntimeError as e:
                step("stop failed", error=str(e)[:300])
                ok = False
        agent.close()
    result = {"via": a.via, "ok": ok, "tool_calls": agent.calls, "seconds": round(time.time() - t_start, 1),
              "steps": steps}
    with open(os.path.join(a.results, f"agent-task-{a.via}.json"), "w") as f:
        json.dump(result, f, indent=2)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
