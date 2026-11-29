#!/usr/bin/env python3
"""Run matched local BMCP comparisons and independently verify their certificates.

Uses only the Python standard library. Every batch needs a new output directory.
No cluster login, job scheduler, network service, or bundled example is required.
"""

import argparse
import csv
import datetime
import hashlib
import io
import json
import math
import os
from pathlib import Path
import platform
import re
import statistics
import subprocess
import sys
import uuid


SUITES = {
    "addition": {"modes": ("greedy", "ucb", "random", "mixed"),
                 "reference": "mixed", "binary": "LS-BMCP"},
    "controls": {"modes": ("qnicc", "cc", "tabu"),
                 "reference": "qnicc", "binary": "LS-BMCP-controls"},
}
GROUP_DIRS = {"generated_small": ("instance_small", 1),
              "generated_large": ("instance_large", 1),
              "massive": ("instance_massive", 2)}
EPS = 1.1e-6  # C++ records its CPU times with six decimal places.


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha256(path):
    h = hashlib.sha256()
    with Path(path).open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def atomic_json(path, value):
    path = Path(path)
    temporary = path.with_name("." + path.name + "." + uuid.uuid4().hex + ".tmp")
    try:
        temporary.write_text(json.dumps(value, ensure_ascii=False, indent=2,
                                        sort_keys=True) + "\n", encoding="utf-8")
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def identity(plan):
    content = dict(plan)
    content.pop("id", None)
    return hashlib.sha256(json.dumps(content, sort_keys=True, separators=(",", ":"))
                          .encode("utf-8")).hexdigest()


def seeds_from(text):
    if ":" in text:
        pieces = text.split(":")
        require(len(pieces) == 2, "Seeds use inclusive START:END or a comma-separated list")
        start, stop = map(int, pieces)
        require(start <= stop and stop - start < 100000, "Invalid seed range")
        seeds = list(range(start, stop + 1))
    else:
        seeds = [int(x) for x in text.split(",")]
    require(seeds and len(seeds) == len(set(seeds)), "Seeds must be nonempty and unique")
    require(all(0 <= x <= 2**32 - 1 for x in seeds), "Seed outside unsigned 32-bit range")
    return sorted(seeds)


def discover_instances(args):
    root = Path(args.data_root).resolve(strict=True)
    rows = []
    if args.instance:
        require(args.input_type in (1, 2), "--instance requires --input-type 1 or 2")
        require(not args.groups, "--groups cannot filter a single --instance")
        path = Path(args.instance).resolve(strict=True)
        rows = [{"path": str(path), "input_type": args.input_type,
                 "group": "custom", "label": path.stem}]
    elif args.manifest:
        require(args.input_type is None, "--input-type is only used with --instance")
        with Path(args.manifest).open(encoding="utf-8-sig", newline="") as source:
            reader = csv.DictReader(source)
            require({"path", "input_type"}.issubset(reader.fieldnames or []),
                    "Manifest requires path,input_type columns; group,label,sha256 are optional")
            for row in reader:
                relative = Path(row["path"])
                require(not relative.is_absolute() and ".." not in relative.parts,
                        "Manifest paths must be relative to --data-root without '..'")
                path = (root / relative).resolve(strict=True)
                require(path.is_relative_to(root), "Manifest path escapes --data-root")
                item = {"path": str(path), "input_type": int(row["input_type"]),
                        "group": row.get("group") or "custom",
                        "label": row.get("label") or path.stem}
                supplied_hash = row.get("sha256", "").strip()
                if supplied_hash:
                    require(row.get("digest_format", "raw sha256") in
                            ("", "sha256", "raw sha256", "raw file bytes"),
                            "Manifest sha256 must hash raw file bytes; canonical digests are unsupported")
                    require(re.fullmatch(r"[0-9a-fA-F]{64}", supplied_hash) is not None,
                            "Malformed manifest SHA-256")
                    require(sha256(path) == supplied_hash.lower(),
                            "Manifest SHA-256 mismatch: " + str(path))
                rows.append(item)
        if args.groups:
            require(set(args.groups).issubset({r["group"] for r in rows}),
                    "A requested group is absent from the manifest")
            rows = [r for r in rows if r["group"] in args.groups]
    else:
        require(args.input_type is None, "--input-type is only used with --instance")
        for group in args.groups or GROUP_DIRS:
            directory, kind = GROUP_DIRS[group]
            folder = root / directory
            require(folder.is_dir(), "Missing requested instance directory: " + str(folder))
            files = sorted(folder.glob("*.txt"))
            require(files, "No .txt instances in " + str(folder))
            for path in files:
                rows.append({"path": str(path.resolve()), "input_type": kind,
                             "group": group, "label": path.stem})
    require(rows, "No instances selected")
    paths, labels = set(), set()
    for index, row in enumerate(rows):
        path = Path(row["path"])
        require(path.is_file(), "Instance is not a file: " + str(path))
        require(row["input_type"] in (1, 2), "Invalid manifest input_type")
        require(row["group"] != "ALL", "Manifest group 'ALL' is reserved for overall summaries")
        require(row["path"] not in paths, "Duplicate instance path: " + row["path"])
        require(row["label"] and row["label"] not in labels, "Duplicate or empty instance label")
        paths.add(row["path"])
        labels.add(row["label"])
        row["index"] = index
        row["sha256"] = sha256(path)
    return rows


def certificate_values(instance, input_type, selected):
    """Compute cost/profit from input incidence, independent of solver state."""
    selected = list(selected)
    require(len(selected) == len(set(selected)), "Duplicate subset in certificate")
    chosen = set(selected)
    with Path(instance).open("rb") as source:
        if input_type == 2:
            tokens = (token for line in source for token in line.split())

            def number():
                try:
                    return int(next(tokens))
                except (StopIteration, ValueError) as error:
                    raise ValueError("Malformed or truncated sparse input") from error

            m, n, edges, budget = [number() for _ in range(4)]
            require(m > 0 and n > 0 and 0 <= edges <= m * n and budget >= 0,
                    "Invalid sparse dimensions/budget")
            require(all(1 <= i <= m for i in chosen), "Out-of-range certificate subset")
            covered = set()
            for _ in range(edges):
                subset, element = number(), number()
                require(1 <= subset <= m and 1 <= element <= n, "Invalid sparse incidence")
                if subset in chosen:
                    covered.add(element)
            costs = [number() for _ in range(m)]
            profits = [number() for _ in range(n)]
            require(next(tokens, None) is None, "Trailing sparse tokens")
        else:
            header = next((line for line in source if line.strip()), b"")
            match = re.fullmatch(rb"\s*m\s*=\s*(\d+)\s+n\s*=\s*(\d+)\s+knapsack size\s*=\s*(\d+)\s*", header)
            require(match is not None, "Malformed dense header")
            m, n, budget = map(int, match.groups())
            require(m > 0 and n > 0, "Invalid dense dimensions")
            require(all(1 <= i <= m for i in chosen), "Out-of-range certificate subset")
            costs, profits, stage = [], [], 0
            for line in source:
                if re.fullmatch(rb"\s*The weight of \d+ items(?:_next)?\s*", line):
                    require(stage == 0, "Unexpected dense weight label")
                    stage = 1
                elif re.fullmatch(rb"\s*The profit of \d+ elements(?:_next)?\s*", line):
                    require(stage == 1, "Unexpected dense profit label")
                    stage = 2
                elif re.fullmatch(rb"\s*Relation mat(?:ix|rix)\s*", line):
                    require(stage == 2, "Unexpected dense relation label")
                    break
                elif line.strip():
                    require(stage > 0, "Unexpected dense input text")
                    (costs if stage == 1 else profits).extend(map(int, line.split()))
            else:
                raise ValueError("Missing dense incidence label")
            require(len(costs) == m and len(profits) == n, "Malformed dense costs/profits")
            matrix = source.read().translate(None, b" \t\r\n\v\f")
            require(len(matrix) == m * n and not matrix.translate(None, b"01"),
                    "Malformed dense incidence matrix")
            covered = set()
            for i in chosen:
                covered.update(j + 1 for j, value in
                               enumerate(matrix[(i - 1) * n:i * n]) if value == ord("1"))
        require(all(c > 0 for c in costs) and all(p >= 0 for p in profits),
                "Invalid costs or profits")
        return sum(costs[i - 1] for i in chosen), sum(profits[j - 1] for j in covered), budget


def fields_of(line):
    fields = {}
    for token in line.split()[1:]:
        require("=" in token, "Malformed key-value output")
        key, value = token.split("=", 1)
        require(key not in fields, "Duplicate output key: " + key)
        fields[key] = value
    return fields


def parse_result(stdout, mode, seed, limit, percentages):
    lines = [line for line in Path(stdout).read_text(encoding="utf-8").splitlines() if line.strip()]
    results = [line for line in lines if line.startswith("RESULT ")]
    require(len(results) == 1 and lines[-1] == results[0], "Expected exactly one final RESULT")
    fields = fields_of(results[0])
    require(fields.get("mode") == mode and int(fields.get("seed", -1)) == seed,
            "Result mode or seed mismatch")
    for key in ("seed", "profit", "cost", "budget", "feasible", "rounds", "moves", "resets",
                "additions", "removals", "main_checks", "blocked"):
        fields[key] = int(fields[key])
        require(fields[key] >= 0, "Negative result field: " + key)
    for key in ("time_best_s", "elapsed_s"):
        fields[key] = float(fields[key])
        require(math.isfinite(fields[key]) and fields[key] >= 0, "Invalid time: " + key)
    require(fields["feasible"] == 1 and fields["cost"] <= fields["budget"], "Infeasible result")
    require(fields["time_best_s"] <= min(limit, fields["elapsed_s"]) + EPS,
            "Best incumbent time exceeds cutoff or elapsed time")
    require(fields["elapsed_s"] >= limit - EPS, "Solver ended before its configured CPU budget")
    traces = [fields_of(line) for line in lines if line.startswith("TRACE ")]
    require(traces, "Missing improvement trace")
    previous_time, previous_profit = -EPS, -1
    for index, trace in enumerate(traces):
        t, profit = float(trace["time_s"]), int(trace["profit"])
        require(math.isfinite(t) and 0 <= t <= limit + EPS, "Trace after cutoff or invalid time")
        require(t + EPS >= previous_time and profit > previous_profit, "Nonmonotonic trace")
        if index == 0:
            require(t == 0 and profit == 0, "Trace must start with the empty incumbent")
        previous_time, previous_profit = t, profit
    require(previous_profit == fields["profit"] and
            abs(previous_time - fields["time_best_s"]) <= EPS,
            "Final trace and RESULT disagree")
    if mode in SUITES["addition"]["modes"]:
        for key in ("greedy_adds", "ucb_adds", "random_adds", "explore_checks", "explore_nongreedy"):
            fields[key] = int(fields[key])
            require(fields[key] >= 0, "Negative branch count")
        require(sum(fields[k] for k in ("greedy_adds", "ucb_adds", "random_adds"))
                == fields["additions"], "Main branch counts disagree with main additions")
        require(fields["explore_nongreedy"] <= fields["explore_checks"], "Invalid diagnostics")
        if mode == "greedy":
            require(fields["ucb_adds"] == fields["random_adds"] == 0, "Greedy branch mismatch")
        elif mode == "ucb":
            require(fields["random_adds"] == 0, "Unexpected random additions in ucb mode")
        elif mode == "random":
            require(fields["ucb_adds"] == 0, "Unexpected UCB additions in random mode")
        else:
            for key, expected in percentages.items():
                require(int(fields[key]) == expected, "Mixed-policy configuration mismatch")
    return fields


def build_command(plan, instance, mode, seed, directory):
    command = [plan["solver"], "--input_type", str(instance["input_type"]),
               "--data_file", instance["path"], "--seed", str(seed),
               "--time_limit", str(plan["time_limit"]), "--mode", mode,
               "--imax1", str(plan["parameters"]["imax1"]),
               "--imax2", str(plan["parameters"]["imax2"]),
               "--gamma", str(plan["parameters"]["gamma"]),
               "--lambda", str(plan["parameters"]["lambda"]),
               "--certificate", str(Path(directory) / "selected.txt")]
    if mode == "mixed":
        command += ["--greedy_pct", str(plan["percentages"]["greedy_pct"]),
                    "--ucb_pct", str(plan["percentages"]["ucb_pct"])]
    if plan["verify_moves"]:
        command += ["--verify_moves", "1"]
    return command


def run_directory(output, instance, mode, seed):
    return Path(output) / "runs" / ("i%04d" % instance["index"]) / mode / ("s%010d" % seed)


def validate_run(plan, instance, mode, seed, directory):
    directory = Path(directory)
    invocation = json.loads((directory / "invocation.json").read_text(encoding="utf-8"))
    require(invocation == {"plan_id": plan["id"],
                           "argv": build_command(plan, instance, mode, seed, directory),
                           "solver_sha256": plan["solver_sha256"],
                           "instance_sha256": instance["sha256"]}, "Invocation was changed")
    fields = parse_result(directory / "stdout.txt", mode, seed, plan["time_limit"], plan["percentages"])
    selected = list(map(int, (directory / "selected.txt").read_text(encoding="utf-8").split()))
    cost, profit, budget = certificate_values(instance["path"], instance["input_type"], selected)
    require((cost, profit, budget) == (fields["cost"], fields["profit"], fields["budget"])
            and cost <= budget, "Certificate objective or feasibility mismatch")
    return dict(fields, certificate_verified=True, plan_id=plan["id"],
                index=instance["index"], label=instance["label"], group=instance["group"])


def csv_file(path, rows, columns):
    buffer = io.StringIO(newline="")
    writer = csv.DictWriter(buffer, fieldnames=columns, extrasaction="ignore", lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
    destination = Path(path)
    temporary = destination.with_name("." + destination.name + ".tmp")
    temporary.write_text(buffer.getvalue(), encoding="utf-8")
    os.replace(temporary, destination)


def aggregate(plan, records):
    expected = {(i["index"], mode, seed) for i in plan["instances"]
                for mode in plan["modes"] for seed in plan["seeds"]}
    actual = [(r["index"], r["mode"], r["seed"]) for r in records]
    require(len(actual) == len(set(actual)) and set(actual) == expected,
            "Incomplete, duplicate, or mismatched instance/mode/seed coverage")
    summary = []
    best = {}
    for instance in plan["instances"]:
        for mode in plan["modes"]:
            values = [r for r in records if r["index"] == instance["index"] and r["mode"] == mode]
            optimum = max(r["profit"] for r in values)
            successful = [r for r in values if r["profit"] == optimum]
            best[instance["index"], mode] = optimum
            summary.append({"index": instance["index"], "group": instance["group"],
                            "label": instance["label"], "mode": mode, "runs": len(values),
                            "best": optimum, "mean": statistics.mean(r["profit"] for r in values),
                            "mean_time_to_run_best_s": statistics.mean(r["time_best_s"] for r in values),
                            "runs_attaining_instance_best": len(successful),
                            "mean_time_to_instance_best_s": statistics.mean(r["time_best_s"] for r in successful),
                            "best_seeds": ";".join(str(r["seed"]) for r in sorted(successful, key=lambda r: r["seed"]))})
    wtl = []
    groups = ["ALL"] + sorted({i["group"] for i in plan["instances"]})
    for group in groups:
        instances = [i for i in plan["instances"] if group == "ALL" or i["group"] == group]
        for mode in plan["modes"]:
            if mode == plan["reference"]:
                continue
            differences = [best[i["index"], plan["reference"]] - best[i["index"], mode] for i in instances]
            wtl.append({"group": group, "reference": plan["reference"], "comparator": mode,
                        "instances": len(instances), "wins": sum(x > 0 for x in differences),
                        "ties": sum(x == 0 for x in differences), "losses": sum(x < 0 for x in differences)})
    return summary, wtl


def summarize(output):
    output = Path(output).resolve(strict=True)
    plan = json.loads((output / "plan.json").read_text(encoding="utf-8"))
    require(plan.get("schema") == 1 and identity(plan) == plan.get("id"), "Invalid or modified plan")
    require(str(output) == plan["output"], "Output directory was moved; preserve the recorded run paths")
    records = []
    for instance in plan["instances"]:
        require(sha256(instance["path"]) == instance["sha256"], "Input changed since preparation")
        for mode in plan["modes"]:
            for seed in plan["seeds"]:
                directory = run_directory(output, instance, mode, seed)
                require((directory / "result.json").is_file(), "Missing validated run: " + str(directory))
                saved = json.loads((directory / "result.json").read_text(encoding="utf-8"))
                actual = validate_run(plan, instance, mode, seed, directory)
                require(saved == actual, "Saved result differs from independently verified logs/certificate")
                records.append(actual)
    rows, counts = aggregate(plan, records)
    csv_file(output / "runs.csv", records,
             ["index", "group", "label", "mode", "seed", "profit", "cost", "budget", "time_best_s",
              "elapsed_s", "certificate_verified"])
    csv_file(output / "best-by-instance.csv", rows,
             ["index", "group", "label", "mode", "runs", "best", "mean", "mean_time_to_run_best_s",
              "runs_attaining_instance_best", "mean_time_to_instance_best_s", "best_seeds"])
    csv_file(output / "win-tie-loss.csv", counts,
             ["group", "reference", "comparator", "instances", "wins", "ties", "losses"])
    atomic_json(output / "status.json", {"state": "complete", "validated_runs": len(records),
                                        "instances": len(plan["instances"]), "plan_id": plan["id"]})
    print("Verified %d runs; wrote runs.csv, best-by-instance.csv and win-tie-loss.csv" % len(records))


def prepare(args):
    suite = SUITES[args.suite]
    modes = args.modes or list(suite["modes"])
    require(len(modes) == len(set(modes)) and set(modes).issubset(suite["modes"]),
            "Modes must be distinct members of the selected suite")
    reference = args.reference or suite["reference"]
    require(reference in modes, "Reference must be included in --modes")
    require(1 <= args.time_limit <= 86400, "Time limit must be an integer from 1 to 86400")
    require(1 <= args.imax1 <= 10000000 and 1 <= args.imax2 <= 10000000, "Invalid iteration limits")
    require(math.isfinite(args.gamma) and 0 <= args.gamma <= 1000, "Invalid gamma")
    require(math.isfinite(args.lambda_value) and 0.000001 <= args.lambda_value <= 1000, "Invalid lambda")
    require(0 <= args.greedy_pct <= 100 and 0 <= args.ucb_pct <= 100
            and args.greedy_pct + args.ucb_pct <= 100, "Invalid mixed policy percentages")
    require(args.wall_timeout is None or args.wall_timeout > 0, "Wall timeout must be positive")
    output = Path(args.output).resolve()
    require(not output.exists(), "Output must be a new directory: " + str(output))
    binary = Path(args.solver) if args.solver else Path(__file__).resolve().parents[1] / "build" / suite["binary"]
    binary = binary.resolve(strict=True)
    require(binary.is_file() and os.access(binary, os.X_OK), "Solver must be an executable file")
    plan = {"schema": 1, "suite": args.suite, "modes": modes, "reference": reference,
            "instances": discover_instances(args), "seeds": seeds_from(args.seeds),
            "time_limit": args.time_limit, "clock": "POSIX process CPU seconds via std::clock",
            "parameters": {"imax1": args.imax1, "imax2": args.imax2,
                           "gamma": args.gamma, "lambda": args.lambda_value},
            "percentages": {"greedy_pct": args.greedy_pct, "ucb_pct": args.ucb_pct,
                            "random_pct": 100 - args.greedy_pct - args.ucb_pct},
            "solver": str(binary), "solver_sha256": sha256(binary),
            "runner_sha256": sha256(Path(__file__)), "output": str(output),
            "verify_moves": args.verify_moves, "wall_timeout": args.wall_timeout,
            "created_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "platform": platform.platform(), "python": platform.python_version()}
    plan["id"] = identity(plan)
    return plan


def run(args):
    plan = prepare(args)
    count = len(plan["instances"]) * len(plan["seeds"]) * len(plan["modes"])
    print("%s: %d instances x %d seeds x %d modes = %d runs; %d CPU seconds/run" %
          (plan["suite"], len(plan["instances"]), len(plan["seeds"]), len(plan["modes"]), count,
           plan["time_limit"]))
    if args.dry_run:
        print("Dry run only; no output directory was created and no solver was executed")
        return
    require(os.name == "posix", "Run experiments under Linux/WSL or another POSIX system; Windows std::clock is not a CPU timer")
    output = Path(plan["output"])
    output.mkdir(parents=True, exist_ok=False)
    atomic_json(output / "plan.json", plan)
    completed = 0
    try:
        for instance in plan["instances"]:
            for seed in plan["seeds"]:
                for mode in plan["modes"]:
                    require(sha256(plan["solver"]) == plan["solver_sha256"], "Solver changed during batch")
                    require(sha256(instance["path"]) == instance["sha256"], "Input changed during batch")
                    directory = run_directory(output, instance, mode, seed)
                    directory.mkdir(parents=True, exist_ok=False)
                    command = build_command(plan, instance, mode, seed, directory)
                    atomic_json(directory / "invocation.json", {"plan_id": plan["id"], "argv": command,
                                "solver_sha256": plan["solver_sha256"], "instance_sha256": instance["sha256"]})
                    with (directory / "stdout.txt").open("w", encoding="utf-8") as stdout, \
                         (directory / "stderr.txt").open("w", encoding="utf-8") as stderr:
                        process = subprocess.run(command, cwd=directory, stdout=stdout, stderr=stderr,
                                                 timeout=plan["wall_timeout"], check=False)
                    require(process.returncode == 0, "Solver failed with exit code %d: %s" %
                            (process.returncode, directory))
                    require(sha256(instance["path"]) == instance["sha256"], "Input changed while solver ran")
                    result = validate_run(plan, instance, mode, seed, directory)
                    atomic_json(directory / "result.json", result)
                    completed += 1
                    atomic_json(output / "status.json", {"state": "running", "validated_runs": completed,
                                                        "expected_runs": count, "plan_id": plan["id"]})
                    print("[%d/%d] %s %s seed=%d profit=%d" %
                          (completed, count, instance["label"], mode, seed, result["profit"]), flush=True)
        summarize(output)
    except (Exception, KeyboardInterrupt) as error:
        atomic_json(output / "failure.json", {"error": str(error) or type(error).__name__,
                                             "validated_runs": completed, "plan_id": plan["id"]})
        atomic_json(output / "status.json", {"state": "failed", "validated_runs": completed,
                                            "expected_runs": count, "plan_id": plan["id"]})
        raise


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    execute = commands.add_parser("run", help="Run a new, matched comparison batch")
    execute.add_argument("--suite", choices=SUITES, required=True)
    execute.add_argument("--solver", help="Executable path; defaults to build/LS-BMCP[-controls]")
    execute.add_argument("--data-root", default=".", help="Root of instance directories/manifest paths")
    source = execute.add_mutually_exclusive_group()
    source.add_argument("--manifest", help="CSV with path,input_type and optional group,label,sha256")
    source.add_argument("--instance", help="Run one input without a manifest")
    execute.add_argument("--input-type", type=int, choices=(1, 2))
    execute.add_argument("--groups", nargs="+", choices=GROUP_DIRS,
                         help="Directory groups; default all three; subset filters for manifests")
    execute.add_argument("--output", required=True, help="New directory; existing directories are refused")
    execute.add_argument("--seeds", default="1:20", help="Inclusive START:END or comma-separated integers")
    execute.add_argument("--time-limit", type=int, default=900, help="Per-run process CPU seconds")
    execute.add_argument("--modes", nargs="+", help="Subset of the selected suite's modes")
    execute.add_argument("--reference", help="Win/tie/loss reference (default mixed or qnicc)")
    execute.add_argument("--imax1", type=int, default=10000)
    execute.add_argument("--imax2", type=int, default=500)
    execute.add_argument("--gamma", type=float, default=1.0)
    execute.add_argument("--lambda", dest="lambda_value", type=float, default=0.9)
    execute.add_argument("--greedy-pct", type=int, default=50, help="Mixed mode only: greedy percentage")
    execute.add_argument("--ucb-pct", type=int, default=25, help="Mixed mode only: UCB percentage")
    execute.add_argument("--verify-moves", action="store_true", help="Expensive diagnostic state checks")
    execute.add_argument("--wall-timeout", type=float, help="Optional wall timeout per subprocess")
    execute.add_argument("--dry-run", action="store_true", help="Validate inputs and plan without writing/executing")
    summary = commands.add_parser("summarize", help="Recheck a complete batch and regenerate its CSV summaries")
    summary.add_argument("--output", required=True)
    args = parser.parse_args(argv)
    try:
        if args.command == "run":
            run(args)
        else:
            summarize(args.output)
        return 0
    except KeyboardInterrupt:
        print("Interrupted; incomplete output is retained for inspection", file=sys.stderr)
        return 130
    except (ValueError, OSError, KeyError, TypeError, subprocess.SubprocessError) as error:
        print("ERROR: " + str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
