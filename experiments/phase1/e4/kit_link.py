#!/usr/bin/env python3
"""Relink the Rust core with an exact module set, without rustc (link kit).

Input: the linker command rustc printed for the `kit` profile build with all
modules (`--print link-args`, objects kept with `-C save-temps`). For a module
set, the script:
  - drops rustc's synthetic symbols.o (it references every module statically),
  - drops every module rlib,
  - adds the object files of the selected module crates (extracted from their
    rlibs) as plain inputs, so their `tureen_mods` entries are always linked,
  - keeps every other rlib; the linker pulls only the members it needs.
Usage: kit_link.py LINK_TXT OBJ_DIR OUT_BIN RESULT_JSON [module ...]
"""
import json
import os
import re
import shlex
import subprocess
import sys
import time

link_txt, obj_dir, out_bin, result_json, *mods = sys.argv[1:]
line = [l for l in open(link_txt).read().splitlines() if '"cc"' in l or l.lstrip().startswith(("cc ", '"cc'))]
if not line:
    sys.exit("no link line found")
toks = shlex.split(line[-1])
while toks and re.match(r"^[A-Z_]+=", toks[0]):  # leading env assignments
    toks.pop(0)

mod_re = re.compile(r"libtureen_mod_([a-z]+)-[0-9a-f]+\.rlib$")
rlib_of = {}
args = []
skip_next = False
for i, t in enumerate(toks):
    if skip_next:
        skip_next = False
        continue
    if t == "-o":
        skip_next = True
        continue
    if t.endswith("/symbols.o"):
        continue
    m = mod_re.search(t)
    if m:
        rlib_of[m.group(1)] = t
        continue
    args.append(t)

missing = [m for m in mods if m not in rlib_of]
if missing:
    sys.exit(f"module rlibs not found in link line: {missing}")

extra = []
for m in mods:
    d = os.path.join(obj_dir, m)
    os.makedirs(d, exist_ok=True)
    members = subprocess.run(["ar", "t", rlib_of[m]], capture_output=True, text=True, check=True).stdout.split()
    objs = [x for x in members if x.endswith(".o")]
    subprocess.run(["ar", "x", os.path.abspath(rlib_of[m]), *objs], cwd=d, check=True)
    extra += [os.path.join(d, x) for x in objs]

# Insert module objects right after the core crate's own objects.
# Object names differ between rustc versions, so take the last plain object
# file of the link line (the core crate's codegen units come first).
objs_idx = [i for i, t in enumerate(args) if t.endswith(".o")]
if not objs_idx:
    sys.exit("no object files in link line: " + " ".join(os.path.basename(t) for t in args[:40]))
core_idx = max(objs_idx)
cmd = args[: core_idx + 1] + extra + args[core_idx + 1:] + ["-o", out_bin]
t0 = time.monotonic()
r = subprocess.run(cmd, capture_output=True, text=True)
dt = round(time.monotonic() - t0, 3)
if r.returncode != 0:
    print(r.stderr[-4000:], file=sys.stderr)
    sys.exit(f"link failed for {mods}")
json.dump({"modules": mods, "link_s": dt, "module_objects": len(extra), "linker": args[0]},
          open(result_json, "w"), indent=2)
print(f"kit link {mods or ['(core only)']}: {dt}s")
