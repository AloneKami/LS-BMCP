# Implementation provenance

This release replaces the previous repository frontend with two frozen sources for additional controlled reruns. The dataset directories and `massive_instance_mapping.csv` retain their previous Git objects.

| Source | SHA-256 |
|---|---|
| `src/subset_addition.cpp` | `9ce2faf433be4155943d92bc85e7633857238e6d818587d5629ed6e7017448b0` |
| `src/configuration_controls.cpp` | `d796e2541bbcb4668e119e72b57dfdd867bca6954c5c19abf56e71c1e77d1044` |

Both sources are copied byte-for-byte from the respective controlled-run implementations. Build configuration and the Python batch/validation interface are packaged separately. Compiler choice, floating-point arithmetic, CPU timing, and randomized tie-breaking can affect trajectories and should be reported with results.

The [previous repository revision](https://github.com/AloneKami/LS-BMCP/tree/79de31a2364015c868c75c743448abcf64f85712) remains available through Git history. Its `BMCP/BMCP.cpp` matches the recovered original snapshot after CRLF normalization. This establishes source correspondence for that file; it does not certify every historical job's executable or launch settings.

The historical and new frameworks differ in several search-control details, including the UCB bonus, greedy candidate selection, QNICC release conditions, and restart/stagnation handling. Historical main-comparison values and original component-ablation summaries should retain their own source/run provenance. They have not been reproduced with the executables in this release.

For new controlled tests, compare configuration variants within `LS-BMCP-controls`, and addition policies within `LS-BMCP`. The experiment runner uses the complete requested seed set, independently verifies final certificates, and retains strict-improvement traces. Its aggregate time metric is the mean discovery time of each run's own final incumbent, rather than a mean conditional on attaining the instance-wide Best.

The documented standard rerun protocol is seeds 1–20 and 900 process CPU seconds per run on Linux. These settings specify new runs; they do not retroactively establish the settings of historical experiments. A short validation run is an implementation check and is not a replacement for the full experimental protocol.
