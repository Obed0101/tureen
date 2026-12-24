"""Regression checks for diagnostic filtering and CI exit status."""
import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

import check_hardening
import safety_report


class SafetyReportTest(unittest.TestCase):
    def test_last_macro_option_controls_hardening(self):
        macro = "_FORTIFY_SOURCE=3"
        for prefix in ("-", "/"):
            define, undef = prefix + "D", prefix + "U"
            level_two = define + "_FORTIFY_SOURCE=2"
            self.assertFalse(check_hardening.has_define([define + macro, level_two], macro))
            self.assertFalse(check_hardening.has_define([define, macro, undef, "_FORTIFY_SOURCE"], macro))
            self.assertTrue(check_hardening.has_define([level_two, undef + "_FORTIFY_SOURCE", define, macro], macro))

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

    def test_cli_and_app_warnings_fail_independently(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            log = root / "diagnostics.log"
            for source, check in (("cli/src/main.cpp", "-Wunsafe-buffer-usage"),
                                  ("runtime/apps/runtime/main.cpp", "clang-diagnostic-unsafe-buffer-usage")):
                with self.subTest(source=source), contextlib.redirect_stdout(io.StringIO()):
                    log.write_text(f"{root / source}:3:1: warning: example [{check}]\n")
                    self.assertEqual(safety_report.report(root, [log]), 1)

    def test_marker_does_not_exempt_adjacent_lines_or_bugs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            source = root / "runtime/src/example.cpp"
            source.parent.mkdir(parents=True)
            source.write_text('void f() {\n// SAFETY: borrowed ABI\nTUREEN_UNSAFE_BEGIN("ABI");\n'
                              'borrow();\nTUREEN_UNSAFE_END();\nother();\n}\n')
            log = root / "diagnostics.log"
            abi = "cppcoreguidelines-pro-type-reinterpret-cast"
            for line, check, result in ((4, abi, 0), (6, abi, 1), (4, "bugprone-unused-return-value", 1),
                                        (4, "cppcoreguidelines-pro-bounds-pointer-arithmetic", 1),
                                        (4, "-Wthread-safety", 1)):
                with self.subTest(line=line, check=check), contextlib.redirect_stdout(io.StringIO()):
                    log.write_text(f"{source}:{line}:1: warning: example [{check}]\n")
                    self.assertEqual(safety_report.report(root, [log]), result)

    def test_checked_span_arithmetic_requires_a_marked_line(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            source = root / "runtime/src/safety/checked.h"
            source.parent.mkdir(parents=True)
            source.write_text('// SAFETY: checked offset\nTUREEN_UNSAFE_BEGIN("offset");\n'
                              'return p + i;\nTUREEN_UNSAFE_END();\nreturn p + j;\n')
            log = root / "diagnostics.log"
            for line, expected in ((3, 0), (5, 1)):
                with self.subTest(line=line), contextlib.redirect_stdout(io.StringIO()):
                    log.write_text(f"{source}:{line}:1: warning: example [cppcoreguidelines-pro-bounds-pointer-arithmetic]\n")
                    self.assertEqual(safety_report.report(root, [log]), expected)

    def test_tidy_files_resolve_each_build_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            files = [{"directory": str(root / d), "file": f} for d, f in (
                ("runtime/src/pal/macos", "host file.mm"),
                ("runtime/src/pal/ios", "host file.mm"),
                ("runtime/src", "pal/ios/host file.mm"),
                ("runtime/src/generated", "ops.cpp"), ("third_party", "other.cc"))]
            (root / "compile_commands.json").write_text(json.dumps(files))
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(safety_report.tidy_files(root, root), 0)
            self.assertEqual(output.getvalue().splitlines(), [
                str(root / "runtime/src/pal" / host / "host file.mm") for host in ("ios", "macos")])

    def test_empty_log_is_valid_but_missing_log_fails(self):
        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            root = Path(directory)
            log = root / "build.log"
            log.touch()
            self.assertEqual(safety_report.report(root, [log]), 0)
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(safety_report.report(root, []), 2)
                self.assertEqual(safety_report.report(root, [log, root / "tidy.log"]), 2)


if __name__ == "__main__":
    unittest.main()
