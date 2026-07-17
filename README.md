# Irminsul Real-World Workload Analysis

[中文完整报告](REPORT_zh.md) · [English report](REPORT_en.md) · [Irminsul](https://github.com/BorderRegion/Irminsul)

This repository presents a reproducible analysis of a long-running Irminsul/Ledger database from a high-throughput Minecraft technical server.

The snapshot contains **85,067,117 actions**, occupies **11.87 GiB**, and spans **31.51 days**. It is useful as a real production workload for evaluating logging architecture, queue behavior, storage formats, query paths, and retention design.

## Headline results

| Metric | Result |
|---|---:|
| Actions | 85,067,117 |
| Snapshot size | 11.87 GiB |
| Actions without a player UUID | 98.05% |
| Redstone + TNT + gravity share | 89.3% |
| Peak one-second arrival rate | 145,050 actions/s |
| Peak one-minute volume | 1,397,877 actions |
| Global dictionary | 5,796,689 records / 2.09 GiB |
| Hottest chunk share | 13.3% |
| Top 10 chunk share | 54.7% |

The most important implementation finding is that a global string dictionary is being used for both low-cardinality registry identifiers and near-unique entity state snapshots. `objectState` alone accounts for 5,531,773 dictionary entries. Almost all dictionary bytes are dynamic NBT containing values such as entity UUID and position.

The workload also contains a command-generated burst of 145,050 records in one second. Under a one-second-granularity queue simulation, a 250,000-entry buffer requires approximately 76,127 actions/s of stable drain capacity to survive the worst observed burst without spilling. This is a workload model, not a measured database throughput benchmark.

## Engineering implications

- Use field-aware encoding: global dictionaries for registry IDs, raw or compressed blobs/local dictionaries for high-cardinality state.
- Batch new dictionary definitions and action writes into a single flush or group commit.
- Keep overflow I/O off the event enqueue path and avoid opening a file for every spilled action.
- Add segment metadata and sparse indexes so a small result page does not require a full cold count and scan.
- Stream cold scans and purge rewrites instead of materializing all retained records.
- Represent `/fill` and similar bulk operations with a compact bulk record rather than millions of independent objects.
- Separate short-retention redstone diagnostics from long-term audit and rollback data.

The reports link each source-level finding to the exact Irminsul baseline commit:
`6bcbfb25e9aaae509efff4419667efce66242ff7`.

## Repository layout

- `REPORT_zh.md` — full Chinese analysis.
- `REPORT_en.md` — English analysis and engineering recommendations.
- `charts/` — SVG charts generated from the aggregate data.
- `data/` — privacy-reviewed aggregate CSV files.
- `tools/irminsul_scan.cpp` — optimized two-pass LFDA/LFDS scanner.
- `tools/summarize_analysis.py` — queue simulation, aggregation, and chart/report generation.
- `tools/run_analysis.sh` — reproducible end-to-end entry point.

## Reproduction

Requirements: Linux, a C++20 compiler, Python 3, and optionally `zstd`.

```bash
./tools/run_analysis.sh /path/to/ledger-irminsul analysis-output
```

The scanner validates segment framing, IDs, timestamps, and tails while producing aggregate CSV files. It then performs a targeted second pass over hot chunks and burst windows. On the analysis host, the first pass parsed the snapshot at approximately 701 MiB/s.

Generated output can contain player aliases, exact world coordinates, and raw state samples. Review it before publishing. The `data/` directory in this repository excludes the raw database, player tables, exact-coordinate tables, and raw high-cardinality dictionary samples.

## Validation and limitations

All action, source, world, segment, daily, hourly, and minute totals reconcile to 85,067,117. Action bytes plus dictionary bytes and segment headers exactly reconcile to the snapshot file size. No ID gaps, duplicate IDs, timestamp reversals, corrupt segments, or truncated tails were found.

The database does not contain MSPT/TPS, CPU, garbage collection, player concurrency, or disk latency telemetry. Action rate, encoded bytes, and queue simulation are therefore pressure proxies. They must not be interpreted as proof of a specific TPS loss.

## License

The analysis tooling and documentation are distributed under LGPL-3.0, matching Irminsul. See [LICENSE.md](LICENSE.md).
