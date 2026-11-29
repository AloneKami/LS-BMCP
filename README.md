# LS-BMCP

Source code for **Problem-Oriented Local Search for the Budgeted Maximum Coverage Problem**.

BMCP selects subsets under a cost budget to maximize the total profit of their covered elements. This release provides two executable frontends for controlled local-search experiments, with contribution-based move evaluation, configuration control, and restricted-subspace perturbation (DeepOpt).

## Version and result provenance

This release contains the shared rerun implementations used for the additional configuration-control and subset-addition studies. The previous repository implementation is preserved at [revision 79de31a](https://github.com/AloneKami/LS-BMCP/tree/79de31a2364015c868c75c743448abcf64f85712). Historical main-comparison values have not been reproduced with the new executables. Record the exact revision, instance digests, seed set, and run plan when reporting results. Details and frozen source hashes are in [PROVENANCE.md](PROVENANCE.md).

The existing instance directories and `massive_instance_mapping.csv` are retained. No new example or instance files are included in this code update.

## Requirements and build

- Linux, including Linux running in WSL on Windows, for process-CPU-time experiments.
- GCC or Clang with C++17 and signed `__int128` support.
- CMake 3.16 or later.
- Python 3.10 or later for the experiment runner; only its standard library is used.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
python3 scripts/run_experiments.py --help
```

The executables are:

| Executable | Source | Comparison family |
|---|---|---|
| `build/LS-BMCP` | `src/subset_addition.cpp` | Greedy, greedy–UCB, greedy–random, and a parameterized mixture |
| `build/LS-BMCP-controls` | `src/configuration_controls.cpp` | QNICC, ordinary CC, and tabu |

Native MSVC does not support the exact-integer score comparisons used here. The CMake configuration checks the required integer extension. Use Linux/WSL for the documented CPU budget: Microsoft CRT `clock()` has different timing semantics.

## Direct solver interface

All solver options take a value. Select an existing input file through the `INSTANCE` environment variable, its type through `INPUT_TYPE`, and the output certificate through `CERTIFICATE`.

```bash
build/LS-BMCP --input_type "$INPUT_TYPE" --data_file "$INSTANCE" \
  --seed 1 --time_limit 900 --imax1 10000 --imax2 500 \
  --gamma 1 --lambda 0.9 --mode mixed \
  --greedy_pct 50 --ucb_pct 25 --certificate "$CERTIFICATE"
```

The existing `instance_small` and `instance_large` inputs use type `1` (dense incidence matrices). The `instance_massive` inputs use type `2` (sparse incidence pairs). Input subset and element identifiers are 1-based.

| Option | Default | Meaning |
|---|---:|---|
| `--input_type` | required | `1` for dense inputs or `2` for sparse inputs |
| `--data_file` | required | Input file path |
| `--seed` | `1` | Unsigned random seed |
| `--time_limit` | `900` | Search budget in process CPU seconds on Linux |
| `--imax1` | `10000` | Consecutive non-improving main-search iteration limit |
| `--imax2` | `500` | DeepOpt search iteration limit |
| `--gamma` | `1` | UCB exploration coefficient |
| `--lambda` | `0.9` | QNICC contribution-impact threshold multiplier |
| `--certificate` | unset | Output path for the final selected-subset certificate |
| `--verify_moves` | `0` | Set to `1` for expensive independent state checks after moves |

The frozen solver interfaces use key/value pairs; parameter help is documented here and in the Python runner.

### Subset-addition policies

Use `build/LS-BMCP` with one of the following `--mode` values. QNICC, DeepOpt, construction, and the removal rule are fixed within this family.

| Mode | Greedy addition | UCB addition | Uniform addition |
|---|---:|---:|---:|
| `greedy` | 100% | 0% | 0% |
| `ucb` (default) | 50% | 50% | 0% |
| `random` | 50% | 0% | 50% |
| `mixed` | `--greedy_pct` | `--ucb_pct` | Remaining percentage |

For `mixed`, the defaults are `--greedy_pct 50 --ucb_pct 25`, giving 25% uniform selection. Both percentages are integers from 0 to 100 and their sum must be at most 100. Explicit percentage arguments are accepted only with `--mode mixed`. These are branch-selection probabilities, so observed counts fluctuate. All branches use QNICC-eligible candidates. Only UCB-branch additions update bandit rewards and counts.

### Configuration controls

Use `build/LS-BMCP-controls --mode qnicc`, `--mode cc`, or `--mode tabu`. The default is `qnicc`. The addition rule is the 50% greedy / 50% UCB rule; DeepOpt and the other search components are fixed within this family.

- `qnicc` accumulates absolute changes in neighboring contributions. A moved subset receives `lambda` times its post-move contribution, and becomes eligible when its remaining value reaches zero.
- `cc` clears a moved subset's eligibility flag and reactivates it after a neighboring subset moves.
- `tabu` draws a tenure uniformly from the integers 0–9. A tabu move is admitted when it produces a feasible solution strictly better than the run's incumbent. A waiting step advances the tabu clock if all moves are blocked.

QNICC and CC reset candidate restrictions when every candidate for a required move direction is excluded. Configuration restrictions apply to the main search; the DeepOpt subsearch uses its fixed locking and move rules. These controls belong to the new shared framework and should be compared with its own `qnicc` reference.

## Repeated experiments

The runner records its resolved plan and uses a new output directory. Existing output directories are rejected, preventing accidental replacement of earlier experiments. It runs sequentially; the full budgets below require substantial CPU time.

The complete configuration-control protocol is 146 instances × 20 seeds × 3 modes:

```bash
python3 scripts/run_experiments.py run --suite controls \
  --data-root . --solver build/LS-BMCP-controls \
  --seeds 1:20 --time-limit 900 --output results/controls-900s
```

The network subset-addition comparison is 56 instances × 20 seeds × 4 modes:

```bash
python3 scripts/run_experiments.py run --suite addition \
  --data-root . --groups massive --solver build/LS-BMCP \
  --seeds 1:20 --time-limit 900 --greedy-pct 50 --ucb-pct 25 \
  --output results/addition-network-900s
```

Add `--dry-run` to inspect the plan without running solvers. Use `--modes` to select a subset of modes. If that subset omits the default reference, set `--reference` to one of the included modes. The group identifiers are `generated_small`, `generated_large`, and `massive`. Both frontends use `imax1=10000`, `imax2=500`, `gamma=1`, and `lambda=0.9` by default; the runner exposes the same parameters.

For selected inputs, the runner accepts `--instance PATH --input-type 1|2`, or `--manifest PATH`. A manifest contains `path,input_type` columns and can supply `label`, `group`, and raw-file `sha256` columns. Relative manifest paths are resolved against `--data-root`; they must stay within that directory. Original manifest and dataset identifiers should be recorded alongside reported results.

## Validation, logs, and summaries

Each run retains its invocation, full `TRACE` output, standard error, selected-subset certificate, and validated result. Certificates list space-separated, 1-based subset identifiers. The Python validator independently recomputes coverage, total cost, and objective from the input and certificate.

The search timer starts after input parsing. `TRACE` records the empty solution and subsequent strict incumbent improvements. Accepted incumbent discovery times are below the configured cutoff; final validation and output can complete after that cutoff. `RESULT` reports the best feasible objective, cost, budget, time to that result, elapsed search time, and diagnostic counts.

The runner checks certificates, the requested mode and seed, trace consistency, and incumbent discovery times before aggregating. Its summaries include:

- `runs.csv`: per-run results.
- `best-by-instance.csv`: Best and mean objective values, successful-seed counts, and two explicitly named time metrics. `mean_time_to_run_best_s` averages each run's own final-incumbent discovery time over all seeds. `mean_time_to_instance_best_s` averages only seeds attaining the instance-wide Best.
- `win-tie-loss.csv`: instance counts comparing **Best**, the maximum objective over all requested seeds. A larger value is a win, equality is a tie, and a smaller value is a loss. Counts do not by themselves establish statistical significance.

The default references are `mixed` for subset-addition comparisons and `qnicc` for configuration-control comparisons. Summaries keep the two families separate. Regenerate them from a completed output directory with:

```bash
python3 scripts/run_experiments.py summarize --output results/addition-network-900s
```

## Checks

```bash
python3 -m unittest discover -s tests -v
```

Tests generate temporary inputs and do not add example instances to the repository. Keep run directories, compiler versions, source revisions, and verification records with any new computational results.
