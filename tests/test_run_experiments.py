"""Integrity tests create all inputs and outputs in temporary directories."""

import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest


MODULE_PATH = Path(__file__).resolve().parents[1] / "scripts" / "run_experiments.py"
SPEC = importlib.util.spec_from_file_location("run_experiments", MODULE_PATH)
runner = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(runner)

DENSE = """m=2 n=3 knapsack size=3

The weight of 2 items
2 2

The profit of 3 elements
5 4 6

Relation matix
1 1 0
0 1 1
"""
SPARSE = """2 3 4 3
1 1
1 2
2 2
2 3
2 2
5 4 6
"""


class IntegrityTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.dense = self.root / "dense.txt"
        self.sparse = self.root / "sparse.txt"
        self.dense.write_text(DENSE, encoding="utf-8")
        self.sparse.write_text(SPARSE, encoding="utf-8")

    def test_independent_certificate_formats(self):
        for file, kind in ((self.dense, 1), (self.sparse, 2)):
            self.assertEqual(runner.certificate_values(file, kind, [1]), (2, 9, 3))
            self.assertEqual(runner.certificate_values(file, kind, [2]), (2, 10, 3))
            self.assertEqual(runner.certificate_values(file, kind, []), (0, 0, 3))
            with self.assertRaisesRegex(ValueError, "Duplicate"):
                runner.certificate_values(file, kind, [1, 1])
            with self.assertRaisesRegex(ValueError, "Out-of-range"):
                runner.certificate_values(file, kind, [3])
        self.dense.write_text(DENSE.replace(" items\n", " items_next\n")
                              .replace(" elements\n", " elements_next\n"), encoding="utf-8")
        self.assertEqual(runner.certificate_values(self.dense, 1, [1]), (2, 9, 3))

    def test_corrupt_inputs_fail(self):
        self.sparse.write_text(SPARSE + "99\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Trailing"):
            runner.certificate_values(self.sparse, 2, [1])
        self.dense.write_text(DENSE.replace("1 1 0", "1 2 0"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "matrix"):
            runner.certificate_values(self.dense, 1, [1])

    def test_seed_sets_and_best_comparison(self):
        plan = {"instances": [{"index": 0, "group": "g", "label": "one"}],
                "modes": ["mixed", "greedy"], "reference": "mixed", "seeds": [1, 2]}
        records = []
        for mode, profits in (("mixed", [9, 10]), ("greedy", [9, 9])):
            for seed, profit in zip([1, 2], profits):
                records.append({"index": 0, "mode": mode, "seed": seed,
                                "profit": profit, "time_best_s": seed / 10})
        summary, wtl = runner.aggregate(plan, records)
        self.assertEqual(summary[0]["best"], 10)
        self.assertEqual(summary[0]["mean"], 9.5)
        self.assertAlmostEqual(summary[0]["mean_time_to_run_best_s"], 0.15)
        self.assertAlmostEqual(summary[0]["mean_time_to_instance_best_s"], 0.2)
        self.assertEqual(wtl[0]["wins"], 1)
        with self.assertRaisesRegex(ValueError, "coverage"):
            runner.aggregate(plan, records[:-1])
        with self.assertRaisesRegex(ValueError, "coverage"):
            runner.aggregate(plan, records + [records[0]])
        records[-1]["seed"] = 3
        with self.assertRaisesRegex(ValueError, "coverage"):
            runner.aggregate(plan, records)
        self.assertEqual(runner.seeds_from("1:3"), [1, 2, 3])
        with self.assertRaisesRegex(ValueError, "unique"):
            runner.seeds_from("1,1")

    def test_discovery_groups_and_manifest_integrity(self):
        manifest = self.root / "inputs.csv"
        args = SimpleNamespace(data_root=str(self.root), manifest=str(manifest),
                               instance=None, input_type=None, groups=None)
        manifest.write_text("path,input_type,group\ndense.txt,1,ALL\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "reserved"):
            runner.discover_instances(args)
        manifest.write_text("path,input_type,group\ndense.txt,1,g\ndense.txt,1,g\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            runner.discover_instances(args)
        manifest.write_text("path,input_type,sha256\ndense.txt,1," + "0" * 64 + "\n", encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
            runner.discover_instances(args)
        args.manifest, args.groups = None, ["massive"]
        with self.assertRaisesRegex(ValueError, "Missing requested"):
            runner.discover_instances(args)

    def write_output(self, text):
        path = self.root / "stdout.txt"
        path.write_text(text, encoding="utf-8")
        return path

    @staticmethod
    def valid_output(mode="greedy", seed=1):
        return ("TRACE time_s=0.000000 profit=0\n"
                "TRACE time_s=0.250000 profit=9\n"
                "RESULT mode=%s seed=%d profit=9 cost=2 budget=3 feasible=1 "
                "time_best_s=0.250000 elapsed_s=1.001000 rounds=1 moves=2 resets=0 "
                "additions=1 removals=1 main_checks=2 blocked=0 greedy_adds=1 "
                "ucb_adds=0 random_adds=0 explore_checks=0 explore_nongreedy=0\n" % (mode, seed))

    def test_trace_cutoff_identity_and_mixed_configuration(self):
        output = self.valid_output()
        values = runner.parse_result(self.write_output(output), "greedy", 1, 1, {})
        self.assertEqual(values["profit"], 9)
        for invalid in (output.replace("seed=1", "seed=2"),
                        output.replace("time_s=0.250000", "time_s=1.250000"),
                        output.replace("profit=9 cost", "profit=10 cost"),
                        output.replace("additions=1", "additions=2"),
                        output.replace("elapsed_s=1.001000", "elapsed_s=nan")):
            with self.assertRaises((ValueError, KeyError)):
                runner.parse_result(self.write_output(invalid), "greedy", 1, 1, {})
        mixed = self.valid_output("mixed").rstrip() + " greedy_pct=50 ucb_pct=25 random_pct=25\n"
        weights = {"greedy_pct": 50, "ucb_pct": 25, "random_pct": 25}
        runner.parse_result(self.write_output(mixed), "mixed", 1, 1, weights)
        with self.assertRaisesRegex(ValueError, "configuration"):
            runner.parse_result(self.write_output(mixed.replace("ucb_pct=25", "ucb_pct=30")),
                                "mixed", 1, 1, weights)

    @unittest.skipUnless(os.name == "posix", "Subprocess integration uses a temporary POSIX launcher")
    def test_new_batch_no_overwrite_and_certificate_tampering(self):
        # This fake executable tests orchestration/verification, not solver quality.
        executable = self.root / "solver"
        program = ("#!" + sys.executable + "\n"
                   "import sys\nfrom pathlib import Path\n"
                   "a=dict(zip(sys.argv[1::2],sys.argv[2::2]))\n"
                   "Path(a['--certificate']).write_text('1\\n')\n"
                   "sys.stdout.write(" + repr(self.valid_output()) +
                   ".replace('mode=greedy seed=1', 'mode='+a['--mode']+' seed='+a['--seed']))\n")
        executable.write_text(program, encoding="utf-8")
        executable.chmod(0o755)
        output = self.root / "batch"
        options = ["run", "--suite", "addition", "--solver", str(executable),
                   "--instance", str(self.dense), "--input-type", "1", "--data-root", str(self.root),
                   "--output", str(output), "--modes", "greedy", "--reference", "greedy",
                   "--seeds", "1:2", "--time-limit", "1"]
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(runner.main(options + ["--dry-run"]), 0)
            self.assertFalse(output.exists())
            self.assertEqual(runner.main(options), 0)
            self.assertEqual(runner.main(options), 1)
        self.assertEqual(json.loads((output / "status.json").read_text())["validated_runs"], 2)
        certificate = next((output / "runs").rglob("selected.txt"))
        certificate.write_text("2\n", encoding="utf-8")  # Feasible, but its profit is 10 rather than 9.
        with self.assertRaisesRegex(ValueError, "Certificate"):
            runner.summarize(output)


if __name__ == "__main__":
    unittest.main()
