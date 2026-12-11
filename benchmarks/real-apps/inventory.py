"""Count lines, commands and plugins of one pinned upstream checkout.

Usage: inventory.py <checkout> <frontend dir> [...]. Lines are non-blank
lines; generated or vendored directories are skipped.
"""
import json
import re
import sys
from pathlib import Path

SKIP = {"node_modules", "target", "gen", "dist", "build", ".svelte-kit", "paraglide", ".git"}
FRONTEND = {".ts", ".tsx", ".js", ".jsx", ".svelte", ".vue", ".css", ".scss", ".html"}


def lines(root, suffixes):
    total = files = 0
    for path in root.rglob("*"):
        if path.suffix in suffixes and path.is_file() and not SKIP & set(path.relative_to(root).parts):
            total += sum(1 for line in path.read_text(errors="replace").splitlines() if line.strip())
            files += 1
    return {"files": files, "lines": total}


def main(checkout, *frontend):
    root = Path(checkout)
    tauri = root / "src-tauri"
    handler = []
    for path in (tauri / "src").rglob("*.rs"):
        text = path.read_text(errors="replace")
        for match in re.finditer(r"generate_handler!\[(.*?)\]", text, re.S):
            body = re.sub(r"//[^\n]*|#\[[^\]]*\]", "", match[1])
            handler += [item.strip() for item in body.split(",") if item.strip()]
    manifest = (tauri / "Cargo.toml").read_text()
    plugins = sorted(set(re.findall(r"^(tauri-plugin-[a-z0-9-]+)\s*=", manifest, re.M)))
    print(json.dumps({
        "rust": lines(tauri / "src", {".rs"}),
        "frontend": {d: lines(root / d, FRONTEND) for d in frontend},
        "commands": len(handler),
        "plugins": plugins,
    }, indent=2))


if __name__ == "__main__":
    main(*sys.argv[1:])
