"""Extract command synopses from the CLI usage strings."""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LITERAL = r'"(?:[^"\\]|\\.)*"'
USAGE = re.compile(r'"Usage:(?:[^"\\]|\\.)*"(?:\s*' + LITERAL + r')*')


def reference():
    sections = {}
    for path in sorted((ROOT / "cli/src").glob("*.cpp")):
        if path.name in {"main.cpp", "release_tool.cpp"}:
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
    intro = """# CLI reference

Generated from command usage strings in `cli/src/`. Run `tureen --help` for
the command groups and `tureen <command> --help` for options and defaults.
Use `tureen version --json` to identify your CLI. Build and store commands
need a distribution-enabled CLI. `store` aliases `cache`; `daemon status`
and `daemon stop` alias the corresponding session commands.
"""
    return intro + "".join(f"\n## {cmd}\n\n```text\n{usage}\n```\n"
                           for cmd, usage in sorted(sections.items()))


if __name__ == "__main__":
    print(reference(), end="")
