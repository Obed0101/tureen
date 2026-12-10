"""Release gate regression tests. Run on the disposable Linux build host."""
import copy
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

import jsonschema
import release_sbom as bom
from verify_binary import check_commands, scan


class ReleaseGate(unittest.TestCase):
    def test_pairing_and_device_graph_controls(self):
        graph = "cc apps/runtime/main.cpp\n"
        check_commands(graph)
        for src in ("runtime/src/pairing/channel.cpp", "runtime/src/pairing/protocol.cpp",
                    "apps/devruntime/device.cpp", "cli/src/pair.cpp", "cli/src/local_device.cpp",
                    "cli/src/worker.cpp", "cli/src/worker_tls.cpp"):
            with self.subTest(src=src), self.assertRaisesRegex(ValueError, "prohibited"):
                check_commands(graph + "cc " + src)

    def test_app_unix_listener_is_not_platform_ipc(self):
        with tempfile.TemporaryDirectory() as tmp:
            endpoint = str(Path(tmp) / "app.sock")
            fixture = ("import socket,sys,time; s=socket.socket(socket.AF_UNIX); "
                       "s.bind(sys.argv[1]); s.listen(); time.sleep(2)")
            p = subprocess.run([sys.executable, Path(__file__).with_name("sockets.py"), "--existing-display",
                                sys.executable, "-c", fixture, endpoint], capture_output=True, text=True, timeout=15)
            self.assertEqual(p.returncode, 1, p.stdout + p.stderr)
            self.assertIn(endpoint, p.stdout)
            self.assertIn("unexpected)", p.stdout)

    def test_compressed_asset_markers(self):
        tool = Path(os.environ["WORK"]) / "release/tureen-release"
        with tempfile.TemporaryDirectory() as tmp:
            asset, pack = Path(tmp) / "script.js", Path(tmp) / "fixture.tpak"
            for marker, expected in ((b"__tureen_app", 0), (b"__tureen_dev", 6)):
                body = (b"__tureen_app(); development();\n" * 1024) + marker + b"();\n"
                asset.write_bytes(body)
                manifest = subprocess.check_output([tool, "runtime", "--version", "1.0.0", "--target",
                                                    "linux-x64", "--out", tmp, asset], text=True).strip()
                file, = json.loads(Path(manifest).read_text())["files"]
                self.assertTrue(file["zstd"])
                frame = (Path(manifest).parent / (file["blake3"] + ".zst")).read_bytes()
                self.assertNotIn(b"__tureen_dev", frame)
                name = asset.name.encode()
                pack.write_bytes(b"TUREENPK" + struct.pack("<III", 1, 1, 2) + b"{}" +
                                 struct.pack("<H", len(name)) + name + struct.pack("<BQQQ", 1, 0, len(frame), len(body)) +
                                 bytes.fromhex(file["blake3"]) + frame)
                self.assertEqual(subprocess.run([tool, "verify-pack", pack]).returncode, expected)

    def test_pack_verifier_rejects_bridge_metadata_and_truncation(self):
        tool = Path(os.environ["WORK"]) / "release/tureen-release"
        with tempfile.TemporaryDirectory() as tmp:
            pack = Path(tmp) / "fixture.tpak"
            for manifest, rc in ((b"{}", 0), (b'{"name":"__tureen_dev"}', 6)):
                pack.write_bytes(b"TUREENPK" + struct.pack("<III", 1, 0, len(manifest)) + manifest)
                self.assertEqual(subprocess.run([tool, "verify-pack", pack]).returncode, rc)
            pack.write_bytes(b"TUREENPK")
            self.assertEqual(subprocess.run([tool, "verify-pack", pack]).returncode, 6)

    def test_rejects_dev_marker_in_pe_wide_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            pe = Path(tmp) / "fixture"
            pe.write_bytes(b"MZ" + "__tureen_dev".encode("utf-16-le"))
            with self.assertRaisesRegex(ValueError, "__tureen_dev"):
                scan(pe)

    def test_artifact_hash_and_schema_rejection(self):
        cache = Path(os.environ["WORK"]) / "schemas"
        cli = Path(os.environ["WORK"]) / "release/tureen"
        docs = bom.generate(cli, "cli", "linux", "minimal", "test", cli)
        for fmt, doc in docs.items():
            bom.validate(doc, fmt, cache)
            bad = copy.deepcopy(doc)
            del bad["specVersion" if fmt == "cdx" else "spdxVersion"]
            with self.assertRaises(jsonschema.ValidationError):
                bom.validate(bad, fmt, cache)
        self.assertIn("BLAKE3", [c["name"] for c in docs["cdx"]["components"]])
        self.assertNotIn("webkit2gtk", [c["name"] for c in docs["cdx"]["components"]])

    def test_shipped_subjects(self):
        out = Path(os.environ["RELEASE_OUT"]) / "linux"
        subjects = {p.name for p in out.iterdir() if not p.name.endswith((".json", ".txt"))}
        expected = {"tureen": []}
        for profile, folder in (("minimal", "out1"), ("full", "out-todo")):
            runtime = "tureen-runtime-" + profile
            modules = subprocess.check_output([out / runtime, "--list-modules"], text=True).splitlines()
            self.assertIn("window", modules)
            self.assertEqual("updater" in modules, profile == "full")
            archive, = (Path(os.environ["WORK"]) / "distcheck" / folder).glob("*.tar.gz")
            expected[runtime] = expected[archive.name] = modules
        self.assertEqual(subjects, set(expected))
        for name, modules in expected.items():
            with self.subTest(subject=name):
                digest = subprocess.check_output(["sha256sum", out / name], text=True).split()[0]
                cdx = json.loads((out / (name + ".cdx.json")).read_text())["metadata"]["component"]
                spdx = json.loads((out / (name + ".spdx.json")).read_text())
                pkg, = (p for p in spdx["packages"] if p["SPDXID"] in spdx["documentDescribes"])
                self.assertEqual(cdx["name"], name)
                self.assertEqual(pkg["name"], name)
                self.assertEqual(cdx["hashes"], [{"alg": "SHA-256", "content": digest}])
                self.assertEqual(pkg["checksums"], [{"algorithm": "SHA256", "checksumValue": digest}])
                self.assertCountEqual([p["value"] for p in cdx["properties"] if p["name"] == "tureen:module"], modules)
                self.assertEqual(pkg.get("comment"), "Runtime modules: " + ", ".join(modules) if modules else None)


if __name__ == "__main__":
    unittest.main()
