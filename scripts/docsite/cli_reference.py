"""Extract command synopses from the CLI usage strings."""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LITERAL = r'"(?:[^"\\]|\\.)*"'
USAGE = re.compile(r'"Usage:(?:[^"\\]|\\.)*"(?:\s*' + LITERAL + r')*')
# {"name", "group", "summary", "example\n" "example"} rows of cli/src/help.cpp
EXAMPLE_ROW = re.compile(r'\{\s*(' + LITERAL + r')\s*,\s*' + LITERAL + r'\s*,\s*' + LITERAL +
                         r'\s*,\s*((?:' + LITERAL + r'\s*)+)\}')


def examples():
    out = {}
    text = (ROOT / "cli/src/help.cpp").read_text()
    for row in EXAMPLE_ROW.finditer(text):
        lines = "".join(json.loads(s) for s in re.findall(LITERAL, row[2]))
        if lines:
            out[json.loads(row[1])] = lines.splitlines()
    return out


def reference():
    sections = {}
    for path in sorted((ROOT / "cli/src").glob("*.cpp")):
        if path.name in {"main.cpp", "release_tool.cpp", "help.cpp", "ui.cpp"}:
            continue
        for match in USAGE.finditer(path.read_text()):
            usage = "".join(json.loads(s) for s in re.findall(LITERAL, match[0]))
            cmd = re.search(r'\btureen ([a-z]+)', usage)
            if cmd:
                # Host/version printf substitutions only have a value at runtime.
                if cmd[1] == "build":
                    usage = usage.replace("%s", "<host target>")
                if cmd[1] == "runtime":
                    usage = usage.replace(" (%s)", "").replace("%s", "<host target>")
                if cmd[1] == "act":
                    usage = "\n".join(line for line in usage.splitlines()
                                      if not line.startswith("  tureen act"))
                sections[cmd[1]] = usage.rstrip()
    if not {"dev", "create", "build", "permissions", "cache", "runtime", "mcp"} <= sections.keys():
        raise ValueError("missing CLI usage strings")
    for cmd, lines in examples().items():
        if cmd in sections:
            sections[cmd] += "\n\nExamples:\n" + "".join(f"  {line}\n" for line in lines).rstrip()
    intro = """# CLI reference

Generated from command usage strings and examples in `cli/src/`. Run
`tureen --help` for the command groups and `tureen <command> --help` for
options, defaults and examples. Agents can read the same catalog with
`tureen help --json`; [CLI output and errors](cli-output.md) covers
`--json`, colors, exit codes and error codes.
Use `tureen version --json` to identify your CLI. Build and store commands
need a distribution-enabled CLI. `store` aliases `cache`; `daemon status`
and `daemon stop` alias the corresponding session commands.
"""
    return intro + "".join(f"\n## {cmd}\n\n```text\n{usage}\n```\n"
                           for cmd, usage in sorted(sections.items()))


if __name__ == "__main__":
    print(reference(), end="")
