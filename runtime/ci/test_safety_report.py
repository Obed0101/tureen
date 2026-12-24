"""Regression checks for diagnostic filtering and CI exit status."""
import contextlib
import io
import tempfile
import unittest
from pathlib import Path

import safety_report


class SafetyReportTest(unittest.TestCase):
    def test_blocking_diagnostics_are_unique_and_relative(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            log = root / "diagnostics.log"
            warning = ":9:2: warning: example [-Wunsafe-buffer-usage]\n"
            log.write_text("".join(str(root / source) + warning for source in (
                "runtime/src/core/runtime.cpp", "runtime/src/core/runtime.cpp",
                "runtime/src/plugins/sidecar_supervisor.cpp", "runtime/src/generated/ops.cpp",
                "third_party/parser.cpp")))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(safety_report.report(root, [log]), 1)
            text = output.getvalue()
            self.assertIn("unique locations): 2", text)
            self.assertNotIn(str(root), text)
            self.assertNotIn("generated", text)

    def test_empty_diagnostics(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(safety_report.report(Path.cwd(), []), 0)


if __name__ == "__main__":
    unittest.main()
