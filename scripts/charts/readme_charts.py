#!/usr/bin/env python3
"""Draw the README benchmark charts from the recorded Linux results.

Reads the two machine-readable summaries of the Tureen versus Tauri v2
Linux `hello` comparison and writes one light and one dark SVG per chart
into assets/readme/. Only the Python standard library is used, and the
output depends only on the input files, so a rerun gives identical bytes.

  python3 scripts/charts/readme_charts.py          # write the SVG files
  python3 scripts/charts/readme_charts.py --check  # fail if they are stale

Report: benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md
"""
import argparse
import json
import sys
from html import escape
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RESULTS = ROOT / "benchmarks" / "results"
TIMING = RESULTS / "2026-12-10-hello-linux.json"
FOOTPRINT = RESULTS / "2026-12-10-hello-footprint-linux.json"
OUT = ROOT / "assets" / "readme"
REPORT = "benchmarks/results/2026-12-10-tureen-vs-tauri-linux.md"

PROFILES = (("tureen", "Tureen"), ("default", "Tauri default"),
            ("optimized", "Tauri optimized"))

# Series colors derive from the brand palette (Glaze, Ember) plus a blue
# for the second Tauri profile; surfaces are Porcelain and Cast iron
# (specs/BRANDING.md). Each set passes a categorical color-vision check
# against its own surface. Every bar also carries a text label, so color
# is never the only cue.
THEMES = {
    "light": {"surface": "#F6F3EE", "ink": "#1B1F23", "muted": "#4D545C",
              "rule": "#C9C4BB", "series": ("#0E8A70", "#C8622A", "#5B6FB0")},
    "dark": {"surface": "#121518", "ink": "#ECE8E1", "muted": "#A9AFB6",
             "rule": "#3A4046", "series": ("#33B396", "#DD7435", "#7F93D6")},
}

WIDTH, LABEL_W, VALUE_W, PAD = 760, 150, 190, 24
BAR_H, BAR_GAP, GROUP_GAP = 22, 8, 18
FONT = "system-ui, -apple-system, 'Segoe UI', Roboto, Helvetica, Arial, sans-serif"


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def medians(summary, metric):
    row = summary[metric]
    values = {}
    for key, _ in PROFILES:
        cell = row[key]
        if not cell.get("n"):
            raise ValueError(f"{metric}: no observation for {key}")
        values[key] = cell
    return values


def thousands(value):
    return f"{value:,.0f}"


def size(value):
    for unit, scale in (("GB", 1e9), ("MB", 1e6), ("kB", 1e3)):
        if value >= scale:
            return f"{value / scale:.2f} {unit}"
    return f"{value:.0f} B"


def duration(ms):
    return f"{ms / 1000:.1f} s" if ms >= 1000 else f"{ms:.1f} ms"


def charts():
    timing, footprint = load(TIMING), load(FOOTPRINT)

    def single(summary, metric, fmt):
        cells = medians(summary, metric)
        return [(label, cells[key]["median"], fmt(cells[key]))
                for key, label in PROFILES]

    def timed(metric):
        cells = medians(timing, metric)
        return [(label, cells[key]["median"],
                 f"{cells[key]['median']:.0f} ms (p95 {cells[key]['p95']:.0f})")
                for key, label in PROFILES]

    return [
        {"name": "installer-size",
         "title": "Installer size, hello app (.deb)",
         "note": "Lower is better. Single build per profile, footprint run.",
         "groups": [("", single(footprint, "deb-bytes",
                                lambda c: f"{size(c['median'])} ({thousands(c['median'])} B)"))]},
        {"name": "idle-memory",
         "title": "Idle memory, whole process tree (PSS)",
         "note": "Lower is better. Median of 30 launches, timing run. The three are within 4% of each other.",
         "groups": [("", single(timing, "Pss-KiB",
                                lambda c: f"{thousands(c['median'])} KiB"))]},
        {"name": "first-paint",
         "title": "Launch to first contentful paint",
         "note": "Lower is better. Median of 30 launches, p95 in brackets. Tureen was slower.",
         "groups": [("Warm launch", timed("warm-fcp-ms")),
                    ("First launch, caches not dropped", timed("first-uncontrolled-fcp-ms"))]},
        {"name": "edit-to-package",
         "title": "Frontend edit to a new installable package",
         "note": "Lower is better. Median of 30 edits, timing run. Includes repackaging.",
         "groups": [("", single(timing, "incremental-ms",
                                lambda c: duration(c["median"])))]},
        {"name": "dev-storage",
         "title": "Disk used by ten projects, tools included",
         "note": "Lower is better. Allocated bytes, footprint run. Rust and Cargo homes count for Tauri.",
         "groups": [("", single(footprint, "storage-10-allocated-bytes",
                                lambda c: size(c["median"])))]},
    ]


def bar(x, y, w, h, color):
    """A bar anchored at the baseline with a 4 px rounded data end."""
    r = min(4.0, w / 2, h / 2)
    if w <= 0:
        return ""
    return (f'<path d="M{x:.1f} {y:.1f}H{x + w - r:.1f}'
            f'Q{x + w:.1f} {y:.1f} {x + w:.1f} {y + r:.1f}'
            f'V{y + h - r:.1f}Q{x + w:.1f} {y + h:.1f} {x + w - r:.1f} {y + h:.1f}'
            f'H{x:.1f}Z" fill="{color}"/>')


def render(chart, theme):
    t = THEMES[theme]
    groups = chart["groups"]
    top = PAD + 46
    rows_h = sum(len(rows) * (BAR_H + BAR_GAP) - BAR_GAP + (20 if label else 0)
                 for label, rows in groups) + GROUP_GAP * (len(groups) - 1)
    height = top + rows_h + 52
    x0 = PAD + LABEL_W
    span = WIDTH - x0 - VALUE_W - PAD
    peak = max(value for _, rows in groups for _, value, _ in rows)
    desc = "; ".join(f"{(g + ': ') if g else ''}{name} {text}"
                     for g, rows in groups for name, _, text in rows)
    out = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}" '
           f'viewBox="0 0 {WIDTH} {height}" role="img" aria-labelledby="t d" '
           f'font-family="{FONT}">',
           f'<title id="t">{escape(chart["title"])}</title>',
           f'<desc id="d">{escape(desc)}. {escape(chart["note"])} Source: {REPORT}</desc>',
           f'<rect width="{WIDTH}" height="{height}" rx="8" fill="{t["surface"]}"/>',
           f'<text x="{PAD}" y="{PAD + 16}" font-size="17" font-weight="600" '
           f'fill="{t["ink"]}">{escape(chart["title"])}</text>',
           f'<text x="{PAD}" y="{PAD + 36}" font-size="12.5" fill="{t["muted"]}">'
           f'{escape(chart["note"])}</text>']
    y = top
    for index, (label, rows) in enumerate(groups):
        if index:
            y += GROUP_GAP
        if label:
            out.append(f'<text x="{PAD}" y="{y + 12}" font-size="12.5" font-weight="600" '
                       f'fill="{t["muted"]}">{escape(label)}</text>')
            y += 20
        start = y
        for (name, value, text), color in zip(rows, t["series"]):
            w = max(2.0, span * value / peak)
            mid = y + BAR_H / 2 + 4.5
            weight = ' font-weight="600"' if name == "Tureen" else ""
            out.append(f'<text x="{x0 - 10}" y="{mid:.1f}" font-size="13.5" '
                       f'text-anchor="end" fill="{t["ink"]}"{weight}>{escape(name)}</text>')
            out.append(bar(x0, y, w, BAR_H, color))
            out.append(f'<text x="{x0 + w + 8:.1f}" y="{mid:.1f}" font-size="13" '
                       f'fill="{t["ink"]}">{escape(text)}</text>')
            y += BAR_H + BAR_GAP
        y -= BAR_GAP
        out.append(f'<line x1="{x0}" y1="{start - 4}" x2="{x0}" y2="{y + 4}" '
                   f'stroke="{t["rule"]}" stroke-width="1"/>')
    out.append(f'<text x="{PAD}" y="{height - PAD + 4}" font-size="11.5" fill="{t["muted"]}">'
               'Tureen 0.6.0 vs Tauri 2.13.0 on one Debian 13 x86-64 VM (WebKitGTK 2.54.3), '
               '2026-12-10. Linux only.</text>')
    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail if the files are stale")
    args = parser.parse_args()
    stale = []
    for chart in charts():
        for theme in THEMES:
            path = OUT / f"{chart['name']}-{theme}.svg"
            text = render(chart, theme)
            if args.check:
                if not path.exists() or path.read_text(encoding="utf-8") != text:
                    stale.append(path.relative_to(ROOT))
            else:
                OUT.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8")
    if stale:
        print("stale charts, run scripts/charts/readme_charts.py:", *stale, sep="\n  ")
        return 1
    print("charts up to date" if args.check else f"wrote {len(charts()) * len(THEMES)} files to assets/readme/")
    return 0


if __name__ == "__main__":
    sys.exit(main())
