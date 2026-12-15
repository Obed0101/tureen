"""Text contracts for workflow pins, fuzz artifacts and release transcripts."""
import contextlib
import io
from pathlib import Path
import runpy
import subprocess
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import dist_check
import fuzz_campaign as campaign
import release_transcripts as transcripts

ROOT = Path(__file__).resolve().parents[2]
check_pins = runpy.run_path(str(ROOT / "scripts/check-action-pins.py"))["main"]


class CiPolicy(unittest.TestCase):
    def test_workflow_references(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "workflow.yaml"
            for ref, valid in [("./local", True), ("actions/example@" + "a" * 40, True),
                               ("actions/example@v4", False), ("actions/example@0123456", False)]:
                for job in [f"uses: '{ref}'", f"steps: [{{uses: '{ref}'}}]"]:
                    path.write_text("jobs:\n  sample:\n    " + job)
                    with self.subTest(job=job), contextlib.redirect_stderr(io.StringIO()):
                        self.assertEqual(check_pins(path.parent), not valid)

    def test_delta_contains_only_merge_additions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            seeds = root / "corpus" / "test"
            seeds.mkdir(parents=True)
            (seeds / "seed").write_bytes(b"base")

            def driver(args, **kwargs):
                if "-merge=1" in args:
                    dest, new = args[-2:]
                    self.assertTrue((dest / "seed").is_file())
                    (dest / "selected").write_bytes((new / "candidate").read_bytes())
                else:
                    dest, source = args[-2:]
                    self.assertEqual(source, seeds)
                    (dest / "candidate").write_bytes(b"new")
                    (dest / "redundant").write_bytes(b"base")
                    kwargs["stdout"].write("#200 DONE cov: 12\nstat::number_of_executed_units: 200\n")
                return subprocess.CompletedProcess(args, 0)

            with patch.object(campaign, "HARNESS", root), patch.object(subprocess, "run", driver):
                status = campaign.run_target(root / "fuzz_test", root / "scratch", root, 1, True)
            self.assertIn("PASS seconds=1 executions=200 cov=12 discoveries=2 delta=1", status)
            with tarfile.open(root / "fuzz-deltas/test.tar.gz") as archive:
                self.assertEqual(archive.getnames(), ["selected"])
                self.assertEqual(archive.extractfile("selected").read(), b"new")
            self.assertEqual(list(seeds.iterdir()), [seeds / "seed"])

    def test_failed_target_does_not_cancel_shard(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ["a", "b", "c"]:
                (root / f"fuzz_{name}.cpp").touch()
            with patch.object(campaign, "HARNESS", root), patch.object(subprocess, "run") as build, \
                    patch.dict("os.environ", FUZZ_SHARD="0", FUZZ_SHARDS="2"), \
                    patch.object(campaign, "run_target", side_effect=["FAIL campaign exit=1", "PASS counters"]):
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertTrue(campaign.main(root, root, 1))
            self.assertEqual(build.call_args.args[0][-2:], ["fuzz_a", "fuzz_c"])
            self.assertEqual((root / "fuzz.txt").read_text().splitlines(),
                             ["fuzz_a: FAIL campaign exit=1", "fuzz_c: PASS counters"])

    def test_plugin_archive_layout(self):
        layout = dist_check.plugin_archive_layout("hello-app")
        self.assertEqual(layout, {
            "exe": "hello-app/hello-app",
            "tpak": "hello-app/hello-app.tpak",
            "sidecar": "hello-app/sidecars/hello/hello-sidecar",
            "main_sign": "hello-app/SIGNED-linux-x64",
            "sidecar_sign": "hello-app/sidecars/hello/SIGNED-linux-x64",
        })
        # The sidecar sits beside the executable's directory, not inside the
        # executable path `<slug>/<slug>`.
        exe_dir = layout["exe"].rsplit("/", 1)[0]
        self.assertEqual(exe_dir, "hello-app")
        self.assertEqual(layout["sidecar"], f"{exe_dir}/sidecars/hello/hello-sidecar")

    def test_export_keeps_outcomes_not_diagnostics(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tests-wine-msvc.txt").write_text(
                "test_plugin_abi: FAILED\nprivate diagnostic\ntest_json: passed (private detail)\n")
            transcripts.export("windows", root, root / "win")
            self.assertEqual((root / "win/tests-wine-msvc.txt").read_text(),
                             "test_plugin_abi: FAILED\ntest_json: passed\n")
            (root / "dist.txt").write_text("  ok   archive layout: private detail\n")
            with self.assertRaises(SystemExit):
                transcripts.export("linux", root, root / "linux")
            self.assertEqual((root / "linux/dist.txt").read_text(), "ok   archive layout\n")
            self.assertEqual((root / "linux/supply.txt").read_text(), "NOT RECORDED\n")


if __name__ == "__main__":
    unittest.main()
