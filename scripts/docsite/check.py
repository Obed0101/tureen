"""Validate final HTML navigation, assets, fragments and search destinations."""
import json
import sys
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import urlsplit


class Document(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids, self.links = set(), []

    def handle_starttag(self, tag, attrs):
        for name, value in attrs:
            if name == "id":
                if value in self.ids:
                    raise ValueError(f"duplicate id {value}")
                self.ids.add(value)
            if name in {"src", "href"}:
                self.links.append(value)


def check(root):
    root = root.resolve()
    pages = {}
    for path in sorted(root.rglob("*.html")):
        doc = Document()
        doc.feed(path.read_text())
        doc.close()
        pages[path] = doc
    home = root / "index.html"
    index = json.loads((root / "search.json").read_text())
    if {row["url"] for row in index} != {p.relative_to(root).as_posix() for p in pages if p != home}:
        raise ValueError("search destinations do not match the rendered pages")
    count = 0
    for page, doc in pages.items():
        for link in doc.links:
            url = urlsplit(link)
            if url.scheme in {"https", "http", "mailto"}:
                continue
            target = (page.parent / url.path).resolve() if url.path else page
            if url.netloc or url.scheme or not target.is_relative_to(root) or not target.is_file():
                raise ValueError(f"{page.name}: broken destination: {link}")
            if url.fragment and target in pages and url.fragment not in pages[target].ids:
                raise ValueError(f"{page.name}: broken fragment: {link}")
            count += 1
    print(f"Checked {len(pages)} HTML pages, {count} local links and {len(index)} search destinations")


if __name__ == "__main__":
    check(Path(sys.argv[1]))
