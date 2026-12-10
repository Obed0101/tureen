"""Export release check records, never build logs, paths, keys or tool diagnostics."""
from pathlib import Path
import re
import sys


# Match the records emitted by dist_check, CTest, the unit harness and Wine.
# In particular, do not copy the arbitrary stderr following a failed check.
FORMATS = {
    "dist.txt": r"  ((?:ok   |FAIL )[-\w +().,<]{1,100})(?::.*)?|"
                r"(dist: \d+/\d+ checks passed)",
    "tests-release.txt": r"\s*(\d+/\d+ Test\s+#\d+: [\w-]+\s+\.+\s+"
                         r"(?:Passed|\*+Failed|\*+Timeout|\*+Exception:\s+SegFault)\s+[\d.]+ sec)\s*|"
                         r"(\d+% tests passed, \d+ tests failed out of \d+)",
    "tests-modules.txt": r"((?:ok  |FAIL) \w+|\d+ cases, \d+ failed checks)",
    "supply.txt": r"(supply: (?:PASS|STARTED|FAIL \(exit \d+\))|"
                  r"(?:workflow action pins|tag verification key rejects fixture|"
                  r"supply regression tests|release output checks): PASS|"
                  r"tag verification key: NOT RUN \(untagged\))",
    "tests-wine-msvc.txt": r"((?:test_\w+|tureen(?: permissions explain| create, info| dev| build)|"
                           r"tureen-runtime --version): (?:passed|FAILED|E_UNSUPPORTED as documented \(passed\)))"
                           r"(?: \(.*\))?",
}


def export(platform, source, dest):
    files = {"linux": ("dist.txt", "supply.txt", "tests-release.txt", "tests-modules.txt"),
             "windows": ("tests-wine-msvc.txt",)}[platform]
    dest.mkdir(parents=True, exist_ok=False)
    missing = []
    for name in files:
        path = source / name
        rows = []
        if path.is_file():
            for line in path.read_text(errors="replace").splitlines():
                match = re.fullmatch(FORMATS[name], line, re.ASCII)
                if match:
                    rows.append(next(group for group in match.groups() if group is not None))
        if not rows:
            rows.append("NOT RECORDED")
            missing.append(name)
        (dest / name).write_text("\n".join(rows) + "\n")
    if missing:
        sys.exit("missing release check records: " + ", ".join(missing))


if __name__ == "__main__":
    export(sys.argv[1], Path(sys.argv[2]), Path(sys.argv[3]))
