"""Build the offline documentation tree into an empty output directory."""
import argparse
import json
import os
import re
import shutil
from html import escape
from pathlib import Path
from urllib.parse import urlsplit

import markdown
from markdown.extensions import Extension
from markdown.treeprocessors import Treeprocessor

from cli_reference import ROOT, reference

ASSETS = Path(__file__).resolve().parent
BRAND = ROOT / "assets" / "brand"
SCHEMA = Path("docs/reference/operations.json")
HOME = Path("index.html")
SPECS = ("core/API_DESIGN.md", "security/SECURITY_MODEL.md",
         "decisions/0008-operation-definitions.md", "decisions/0009-runtime-store-and-pack-formats.md",
         "decisions/0010-module-settings-and-session-grants.md")


def relative(dest, src):
    return os.path.relpath(dest, src.parent)


class Links(Extension):
    def __init__(self, src, routes):
        self.src, self.routes = src, routes
        super().__init__()

    def extendMarkdown(self, md):
        src, routes = self.src, self.routes

        class Rewrite(Treeprocessor):
            def run(self, root):
                for link in root.iter("a"):
                    url = urlsplit(link.attrib["href"])
                    if url.scheme in {"https", "http", "mailto"}:
                        continue
                    if url.scheme or url.netloc or url.path.startswith("/"):
                        raise ValueError(f"{src}: unexpected link {url.geturl()}")
                    target = ((ROOT / src.parent / url.path).resolve().relative_to(ROOT)
                              if url.path else src)
                    if not (ROOT / target).exists():
                        raise ValueError(f"{src}: missing {target}")
                    if target in routes or target == SCHEMA:
                        link.set("href", relative(routes.get(target, target), routes[src])
                                 + ("#" + url.fragment if url.fragment else ""))
                    else:
                        # The repository has no public origin. Keep source-only
                        # references identifiable without shipping private files.
                        del link.attrib["href"]
                        link.tag = "span"
                        link.tail = f" (in checkout: {target})" + (link.tail or "")

        md.treeprocessors.register(Rewrite(md), "site-links", 1)


def main(out):
    if out.exists() and any(out.iterdir()):
        raise ValueError("output directory must be empty")
    out.mkdir(parents=True, exist_ok=True)
    if (ROOT / "docs/guides/cli.md").read_text() != reference():
        raise ValueError("refresh docs/guides/cli.md with scripts/docsite/cli_reference.py")
    sources = sorted(p.relative_to(ROOT) for p in (ROOT / "docs").rglob("*.md"))
    sources += [Path("specs") / spec for spec in SPECS]
    routes = {src: src.with_suffix(".html") for src in sources}
    titles, index = {}, []
    for src in sources:
        content = (ROOT / src).read_text()
        title = re.search(r"^# (.+)$", content, re.M)[1].replace(chr(96), "")
        titles[src] = title
        body = markdown.markdown(content, extensions=["fenced_code", "tables", "sane_lists", "toc", Links(src, routes)],
                                 extension_configs={"toc": {"slugify": lambda s, sep: re.sub(
                                     r"[^\w\- ]", "", s.strip().lower()).replace(" ", "-")}})
        page(out, routes[src], title, body)
        index.append({"title": title, "url": routes[src].as_posix(), "text": content})
    body = "<h1>Tureen documentation</h1><p>Build a Linux app, inspect its permissions and package it for release.</p>"
    for heading, prefix in [("Guides", "docs/guides/"), ("API reference", "docs/reference/"), ("Specifications", "specs/")]:
        body += f"<h2>{heading}</h2><ul>"
        for src in sources:
            if str(src).startswith(prefix):
                body += f'<li><a href="{escape(str(routes[src]))}">{escape(titles[src])}</a></li>'
        body += "</ul>"
    page(out, HOME, "Tureen documentation", body)
    shutil.copyfile(ROOT / SCHEMA, out / SCHEMA)
    for image in sorted((ROOT / "docs").rglob("*.png")):  # screenshots referenced by the guides
        dest = out / image.relative_to(ROOT)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(image, dest)
    for name in ("search.js", "site.css"):
        shutil.copyfile(ASSETS / name, out / name)
    for name in ("favicon.ico", "apple-touch-icon.png"):
        shutil.copyfile(BRAND / name, out / name)
    (out / "search.json").write_text(json.dumps(index, ensure_ascii=False))
    print(f"Built {len(index)} indexed documents and a home page")


def page(out, route, title, body):
    root = relative(Path("."), route)
    nav = " · ".join(f'<a href="{root}/{path}">{label}</a>' for path, label in (
        ("index.html", "Contents"), ("docs/guides/getting-started.html", "Getting started"),
        ("docs/guides/cli.html", "CLI"), ("docs/reference/README.html", "API")))
    dest = out / route
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>{escape(title)} | Tureen</title><link rel="stylesheet" href="{root}/site.css">
<link rel="icon" href="{root}/favicon.ico" sizes="16x16 32x32 48x48"><link rel="apple-touch-icon" href="{root}/apple-touch-icon.png">
<script defer src="{root}/search.js"></script></head><body data-root="{root}/">
<header><strong>Tureen / Documentation</strong><nav aria-label="Documentation">{nav}</nav></header>
<aside><label>Search documentation <input id="search-query" type="search"></label>
<p role="status" id="search-status"></p><ul id="search-matches"></ul></aside><main>{body}</main></body></html>""")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    main(parser.parse_args().output)
