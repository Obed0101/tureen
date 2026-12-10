#!/usr/bin/env python3
"""E7: compress every file of a built frontend with each codec setting.

Usage: prepare.py <dist_dir> <out_dir>
Writes <out_dir>/<config>/<n>.bin plus <out_dir>/<config>/manifest.txt
("<codec> <original_size> <path>" per file) and prints a JSON summary.
Files in already-compressed formats, and files a codec does not shrink, are
stored as-is ("raw"), as planned in RUNTIME_DISTRIBUTION.
"""
import gzip
import io
import json
import os
import subprocess
import sys
import tarfile
import time

STORED = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".avif", ".woff2", ".mp4", ".webm", ".zip", ".gz", ".br", ".zst"}
CONFIGS = {
    "none": None,
    "gzip-9": ("gzip", lambda b: gzip.compress(b, 9, mtime=0)),
    "br-5": ("br", lambda b: cli(["brotli", "-q", "5", "-c"], b)),
    "br-11": ("br", lambda b: cli(["brotli", "-q", "11", "-c"], b)),
    "zstd-3": ("zstd", lambda b: cli(["zstd", "-3", "-q", "-c", "--no-check"], b)),
    "zstd-19": ("zstd", lambda b: cli(["zstd", "-19", "-q", "-c", "--no-check"], b)),
}


def cli(cmd, data):
    return subprocess.run(cmd, input=data, capture_output=True, check=True).stdout


def files(root):
    out = []
    for d, _, fs in os.walk(root):
        for f in fs:
            out.append(os.path.join(d, f))
    return sorted(out)


def main():
    dist, out = sys.argv[1], sys.argv[2]
    fl = files(dist)
    blobs = [(os.path.relpath(p, dist), open(p, "rb").read()) for p in fl]
    total = sum(len(b) for _, b in blobs)
    res = {"files": len(blobs), "bytes": total,
           "stored_formats_bytes": sum(len(b) for n, b in blobs if os.path.splitext(n)[1].lower() in STORED),
           "largest_file_bytes": max(len(b) for _, b in blobs), "configs": {}}
    for name, spec in CONFIGS.items():
        cdir = os.path.join(out, name)
        os.makedirs(cdir, exist_ok=True)
        size, t0, lines = 0, time.monotonic(), []
        for i, (rel, data) in enumerate(blobs):
            codec, body = "raw", data
            if spec and os.path.splitext(rel)[1].lower() not in STORED:
                c = spec[1](data)
                if len(c) < len(data):
                    codec, body = spec[0], c
            p = os.path.join(cdir, f"{i}.bin")
            open(p, "wb").write(body)
            lines.append(f"{codec} {len(data)} {p}")
            size += len(body)
        open(os.path.join(cdir, "manifest.txt"), "w").write("\n".join(lines) + "\n")
        res["configs"][name] = {"bytes": size, "ratio": round(size / total, 4),
                                "compress_s": round(time.monotonic() - t0, 2)}
    # Reference only: one solid archive (loses per-file random access).
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as t:
        for rel, data in blobs:
            ti = tarfile.TarInfo(rel); ti.size = len(data); ti.mtime = 0
            t.addfile(ti, io.BytesIO(data))
    solid = cli(["zstd", "-19", "-q", "-c"], buf.getvalue())
    res["solid_tar_zstd19_bytes"] = len(solid)
    print(json.dumps(res))


if __name__ == "__main__":
    main()
