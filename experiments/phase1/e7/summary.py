#!/usr/bin/env python3
"""E7 summary tables (Markdown) from the results directory."""
import json
import os
import sys

R = sys.argv[1]
APPS = ["vanilla-ts", "react-ts", "vue-ts", "svelte-ts", "heavy"]
CFGS = ["none", "gzip-9", "br-5", "br-11", "zstd-3", "zstd-19"]
kib = lambda b: f"{b / 1024:.1f}"

out = ["# E7 results", "", "## Pack size (KiB, per-file compression)", "",
       "| App | Files | " + " | ".join(CFGS) + " | solid zstd-19 |",
       "|---|---:|" + "---:|" * (len(CFGS) + 1)]
for a in APPS:
    s = json.load(open(os.path.join(R, f"sizes-{a}.json")))
    cells = [f"{kib(s['configs'][c]['bytes'])} ({s['configs'][c]['ratio']:.2f})" for c in CFGS]
    out.append(f"| {a} | {s['files']} | " + " | ".join(cells) + f" | {kib(s['solid_tar_zstd19_bytes'])} |")

dec = [json.loads(l) for l in open(os.path.join(R, "decode.ndjson")) if l.strip()]
out += ["", "## Decode time, whole app, single core (ms, median of runs)", "",
        "| App | " + " | ".join(CFGS) + " | zstd-19 (small decoder) |",
        "|---|" + "---:|" * (len(CFGS) + 1)]
for a in APPS:
    row = {(d["config"], d["decoder"]): d["result"]["total_ms_median"] for d in dec if d["app"] == a}
    cells = [f"{row[(c, d)]:.2f}" for c, d in zip(CFGS, ["none", "gzip", "br", "br", "zstd", "zstd"])]
    out.append(f"| {a} | " + " | ".join(cells) + f" | {row[('zstd-19', 'zstd-small')]:.2f} |")

d = json.load(open(os.path.join(R, "decoders.json")))
out += ["", "## Decoder cost (stripped x86_64, -Os, decoder-only build)", "",
        "| Decoder | Added bytes (KiB) | Whole program xz (KiB) |", "|---|---:|---:|"]
for n in ["gzip", "br", "zstd", "zstd-small"]:
    out.append(f"| {n} | {kib(d[n]['decoder_bytes'])} | {kib(d[n]['binary_xz'])} |")

out += ["", "## WebKitGTK Content-Encoding on custom-scheme responses", "", "```"]
out += [l.strip() for l in open(os.path.join(R, "engine_encoding.ndjson")) if l.strip()]
out += ["```", ""]
print("\n".join(out))
