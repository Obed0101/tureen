#!/usr/bin/env python3
"""E6 summary (Markdown): medians across runs."""
import json
import os
import statistics
import sys

R = sys.argv[1]
runs = [json.loads(l) for l in open(os.path.join(R, "runs.ndjson")) if l.strip()]
bad = [r for r in runs if "page" not in r or "error" in r.get("page", {})]
if bad:
    print("Runs with errors:", json.dumps(bad)[:2000])
runs = [r for r in runs if r not in bad]
med = lambda xs: statistics.median(xs) if xs else None
fmt = lambda x, d=1: "n/a" if x is None else f"{x:.{d}f}"
keys = [(x["payload"], x["format"]) for x in runs[0]["page"]["results"]]


def native(p, f, t):
    ns = [n for r in runs for n in r["native"] if n["phase"] == f"{p}/{f}/{t}"]
    return (med([n["mean_decode_us"] for n in ns]), sum(n["failed"] for n in ns), sum(n["calls"] for n in ns),
            ns[0]["kind"] if ns else "none")


out = ["# E6 results", "", f"Runs: {len(runs)}. Base64 built in: {runs[0]['page']['base64_builtin']}.", "",
       "Times in µs, medians across runs. \"Native\" is the C-side decode time; failures are calls whose bytes did "
       "not decode (out of all calls in all runs).", "",
       "| Payload | Format | Wire bytes | JS encode | JS decode | Message round trip | Message arrives as | Native (message) | Fetch round trip | Native (fetch) | Failures msg / fetch |",
       "|---|---|---:|---:|---:|---:|---|---:|---:|---:|---|"]
errors = set()
for p, f in keys:
    rs = [next(x for x in r["page"]["results"] if x["payload"] == p and x["format"] == f) for r in runs]
    errors |= {x["fetch_error"] for x in rs if "fetch_error" in x}
    nm, fm, cm, km = native(p, f, "message")
    nf, ff, cf, _ = native(p, f, "fetch")
    fr = med([x["fetch_roundtrip_us"] for x in rs if "fetch_roundtrip_us" in x])
    out.append(f"| {p} | {f} | {rs[0]['bytes']} | {fmt(med([x['encode_us'] for x in rs]))} | {fmt(med([x['decode_us'] for x in rs]))} | "
               f"{fmt(med([x['roundtrip_us'] for x in rs]))} | {km} | {fmt(nm, 2)} | {fmt(fr)} | {fmt(nf, 2)} | {fm}/{cm} · {ff}/{cf} |")
if errors:
    out += ["", "Fetch errors: " + "; ".join(sorted(errors))]
js = json.load(open(os.path.join(R, "js_decoder_size.json")))
nat = json.load(open(os.path.join(R, "native_decoder_size.json")))
out += ["", "## Decoder size", "", "| Decoder | Size |", "|---|---|",
        f"| cbor-x {js['cbor-x']} decode only (JS) | {js['decode_only']['min']} B min, {js['decode_only']['br']} B brotli |",
        f"| cbor-x encode + decode (JS) | {js['encode_decode']['min']} B min, {js['encode_decode']['br']} B brotli |",
        "| JSON (JS) | 0 (built in) |",
        f"| yyjson {nat['yyjson']['version']} reader (C, -Os) | {nat['yyjson']['text']} B text |",
        f"| tinycbor {nat['tinycbor']['version']} parser + validation (C, -Os) | {nat['tinycbor']['text']} B text |", ""]
print("\n".join(out))
