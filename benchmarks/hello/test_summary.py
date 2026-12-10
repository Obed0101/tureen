import json
import tempfile
import unittest
from pathlib import Path

from summary import interval, report, summarize


class SummaryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.raw = Path(tmp.name)

    def write(self, name, rows):
        (self.raw / (name + ".jsonl")).write_text("".join(json.dumps(r) + "\n" for r in rows))

    def test_p95_and_difference_direction(self):
        self.assertEqual(summarize(list(range(1, 31))),
                         dict(n=30, median=15.5, p95=29, min=1, max=30))
        self.assertEqual(interval([1]*30, [3]*30), [-2, -2])

    def test_size_and_ten_projects_have_separate_inclusive_gates(self):
        for p, pkg, ten in (("tureen", 110, 10), ("default", 100, 50), ("optimized", 99, 49)):
            self.write(p, [
                dict(metric="size", package=pkg, installed=dict(apparent=55, allocated=60), binary=53),
                dict(metric="storage", projects=1, total=dict(apparent=1, allocated=1)),
                dict(metric="storage", projects=10, total=dict(apparent=ten, allocated=ten+20))])
        data = report(self.raw)
        self.assertEqual(data["package-bytes"]["maxRatio"], 1.1)
        for metric in ("package-bytes", "storage-10-apparent-bytes"):
            row = data[metric]
            self.assertEqual(row["comparisons"]["default"]["medianRatio"], row["maxRatio"])
            self.assertEqual(row["comparisons"]["default"]["status"], "met")
            self.assertEqual(row["comparisons"]["optimized"]["status"], "not met")
            self.assertIsNone(row["comparisons"]["default"]["differenceCi95"])
        self.assertEqual(data["storage-10-allocated-bytes"]["comparisons"]["default"]["status"], "not met")
        self.assertEqual(data["deb-bytes"]["comparisons"]["default"]["status"], "insufficient data")
        for k, v in (("installed-apparent-bytes", 55), ("installed-allocated-bytes", 60), ("binary-bytes", 53)):
            self.assertEqual(data[k]["tureen"]["median"], v)

    def test_load_is_not_paint_and_partial_memory_cannot_pass(self):
        rows = [dict(LOAD=20, Pss=110, category="warm", sample=i) for i in range(1, 31)]
        self.write("tureen-launch", rows)
        self.write("default-launch", [dict(r, Pss=100) for r in rows])
        self.write("optimized-launch", rows[:-1])
        data = report(self.raw)
        self.assertEqual(data["warm-fcp-ms"]["tureen"], {"n": 0, "missing": 30})
        self.assertEqual(data["Pss-KiB"]["optimized"]["missing"], 1)
        self.assertEqual(data["Pss-KiB"]["comparisons"]["default"], {
            "medianRatio": 1.1, "status": "met", "differenceCi95": [10, 10]})
        self.assertEqual(data["Pss-KiB"]["comparisons"]["optimized"]["status"], "insufficient data")
        self.assertIsNone(data["Rss-KiB"]["comparisons"]["default"]["medianRatio"])

    def test_missing_tenth_project_and_first_build_not_pooled(self):
        self.write("default", [dict(metric="first-build-ms", project=0, value=100),
                               dict(metric="first-build-ms", project=1, value=2),
                               dict(metric="storage", projects=9, total=dict(apparent=90, allocated=99))])
        data = report(self.raw)
        self.assertEqual(data["first-build-ms"]["default"]["median"], 100)
        self.assertEqual(data["storage-10-apparent-bytes"]["default"], {"n": 0, "missing": 1})

    def test_incomplete_launch_pair_does_not_hide_unfavorable_measurements(self):
        for p, value in (("tureen", 120), ("optimized", 100)):
            self.write(p + "-launch", [
                dict(category="warm", sample=i, Pss=value, FCP=value if i != 1 else None)
                for i in range(1, 31)])
        data = report(self.raw)
        self.assertEqual(data["Pss-KiB"]["comparisons"]["optimized"]["status"], "not met")
        row = data["warm-fcp-ms"]
        self.assertEqual(row["tureen"]["missing"], 1)
        self.assertEqual(row["comparisons"]["optimized"], {
            "medianRatio": 1.2, "status": "insufficient data", "differenceCi95": None})

    def test_zero_denominator_and_matched_installer(self):
        self.write("default", [dict(metric="size", binary=0, package=100)])
        self.write("tureen", [dict(metric="size", binary=1, package=50, deb=120)])
        data = report(self.raw)
        self.assertEqual(data["binary-bytes"]["comparisons"]["default"]["status"], "zero denominator")
        self.assertEqual(data["deb-bytes"]["comparisons"]["default"]["status"], "not met")

    def test_reject_duplicate_singletons_series_and_invalid_values(self):
        for record in (dict(metric="size", package=3), dict(metric="storage", projects=10),
                       dict(metric="incremental-ms", sample=1, value=9)):
            with self.subTest(record=record):
                self.write("tureen", [record, record])
                with self.assertRaisesRegex(ValueError, "duplicate"):
                    report(self.raw)
        for record in (dict(metric="size", binary=-1), dict(metric="size", package=float("nan")),
                       dict(metric="incremental-ms", sample=31, value=4)):
            self.write("tureen", [record])
            with self.assertRaises(ValueError):
                report(self.raw)


if __name__ == "__main__":
    unittest.main()
