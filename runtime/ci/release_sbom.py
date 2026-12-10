"""Emit and schema-check two release sidecars for the exact artifact bytes."""
import argparse
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time
import urllib.request

import jsonschema

HERE = Path(__file__).resolve().parent
SCHEMAS = {
    "cdx": ("https://raw.githubusercontent.com/CycloneDX/specification/1.6/schema/bom-1.6.schema.json",
            "3e92dddbc30cf7f6a02b80f0942b1a4cfd4fb1c26f1dfc4310afa9d613cafb93"),
    "spdx": ("https://raw.githubusercontent.com/spdx/spdx-spec/v2.3/schemas/spdx-schema.json",
             "239208b7ac287b3cf5d9a9af23f9d69863971102a5e1587a27a398b43490b89b"),
}


def validate(doc, fmt, cache):
    url, expected = SCHEMAS[fmt]
    cache.mkdir(parents=True, exist_ok=True)
    path = cache / url.rsplit("/", 1)[1]
    data = path.read_bytes() if path.exists() else urllib.request.urlopen(url, timeout=60).read()
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError("official schema digest mismatch: " + fmt)
    path.write_bytes(data)
    # jsonschema 3.2 (Ubuntu 22.04) has only the module-level draft 7 checker.
    checker = getattr(jsonschema.Draft7Validator, "FORMAT_CHECKER", None) or jsonschema.draft7_format_checker
    jsonschema.Draft7Validator(json.loads(data), format_checker=checker).validate(doc)


def generate(artifact, kind, platform, profile, version, binary):
    digest = hashlib.sha256(artifact.read_bytes()).hexdigest()
    selectors = {kind, f"{platform}-{kind}"}
    if kind != "cli":
        selectors.add(f"{platform}-{profile}")
    deps = {}
    for name, spec in json.loads((HERE / "release-deps.json").read_text()).items():
        if not selectors.intersection(spec["for"]):
            continue
        v = spec.get("version")
        if "pkgConfig" in spec:
            v = subprocess.check_output(["pkg-config", "--modversion", spec["pkgConfig"]], text=True).strip()
        elif "versionEnv" in spec:
            v = os.environ[spec["versionEnv"]]
        if not v:
            raise ValueError("missing dependency version: " + name)
        deps[name] = (v, spec.get("license"))
    # Include compiler/OS imports, not just libraries explicitly named by CMake.
    imports = subprocess.check_output(["objdump", "-p", binary], text=True)
    for name in re.findall(r"^\s*(?:NEEDED|DLL Name:)\s+(\S+)", imports, re.M):
        deps.setdefault(name, (None, None))
    if not re.search(r"(file format elf|file format pei-)", imports):
        raise ValueError("expected ELF or PE artifact runtime")
    modules = []
    if kind != "cli":
        tiers = {"minimal": ["core"], "standard": ["core", "std"], "full": ["core", "std", "opt"]}[profile]
        for file in sorted((HERE.parent / "ops").glob("*.json")):
            op = json.loads(file.read_text())
            if op["tier"] in tiers:
                modules.append(op["module"])
    root = {"type": "application", "bom-ref": "artifact", "name": artifact.name, "version": version,
            "hashes": [{"alg": "SHA-256", "content": digest}],
            "properties": [{"name": "tureen:module", "value": m} for m in modules]}
    sp = {"SPDXID": "SPDXRef-Artifact", "name": artifact.name, "versionInfo": version,
          "downloadLocation": "NOASSERTION", "filesAnalyzed": False,
          "checksums": [{"algorithm": "SHA256", "checksumValue": digest}]}
    if modules:
        sp["comment"] = "Runtime modules: " + ", ".join(modules)
    packs, components, relations = [sp], [], []
    for i, (name, (v, license_id)) in enumerate(sorted(deps.items())):
        ref = f"SPDXRef-Dependency-{i}"
        c = {"type": "library", "name": name, "bom-ref": ref}
        p = {"name": name, "SPDXID": ref, "downloadLocation": "NOASSERTION", "filesAnalyzed": False}
        if v:
            c["version"] = p["versionInfo"] = v
        if license_id:
            c["licenses"] = [{"expression": license_id}]
            p["licenseDeclared"] = license_id
        components.append(c)
        packs.append(p)
        relations.append({"spdxElementId": sp["SPDXID"], "relationshipType": "DEPENDS_ON", "relatedSpdxElement": ref})
    now = datetime.datetime.fromtimestamp(int(os.environ.get("SOURCE_DATE_EPOCH", time.time())), datetime.timezone.utc)
    stamp = now.strftime("%Y-%m-%dT%H:%M:%SZ")
    return {
        "cdx": {"bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1, "components": components,
                "metadata": {"timestamp": stamp, "component": root},
                "dependencies": [{"ref": "artifact", "dependsOn": [c["bom-ref"] for c in components]}]},
        "spdx": {"spdxVersion": "SPDX-2.3", "dataLicense": "CC0-1.0", "SPDXID": "SPDXRef-DOCUMENT",
                 "name": artifact.name, "documentNamespace": "https://tureen.dev/spdx/" + digest,
                 "creationInfo": {"created": stamp, "creators": ["Tool: tureen-release-sbom"]},
                 "packages": packs, "documentDescribes": [sp["SPDXID"]], "relationships": relations},
    }


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("artifact", type=Path)
    p.add_argument("--kind", choices=["app", "runtime", "cli"], required=True)
    p.add_argument("--platform", choices=["linux", "windows"], required=True)
    p.add_argument("--version", required=True)
    p.add_argument("--profile", choices=["minimal", "standard", "full"], default="minimal")
    p.add_argument("--binary", type=Path, help="extracted executable for an archive")
    p.add_argument("--schemas", required=True, type=Path)
    a = p.parse_args()
    docs = generate(a.artifact, a.kind, a.platform, a.profile, a.version, a.binary or a.artifact)
    for fmt, doc in docs.items():
        validate(doc, fmt, a.schemas)
    for fmt, doc in docs.items():
        Path(f"{a.artifact}.{fmt}.json").write_text(json.dumps(doc, indent=2) + "\n")
