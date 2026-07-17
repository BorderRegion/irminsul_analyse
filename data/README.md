# Published aggregate data

These CSV files are the privacy-reviewed aggregates used by the reports and charts.

Useful entry points:

- `summary.csv` — snapshot size, action count, integrity, and scan metrics.
- `pressure_metrics.csv` — active-second percentiles and modeled queue capacity.
- `top_windows.csv` — maximum 1/10/60/300/3600-second windows.
- `queue_scenarios.csv` — constant-drain queue simulations.
- `actions.csv` and `sources.csv` — workload and storage attribution.
- `dictionary_profile.csv` — dictionary cardinality and dynamic-NBT classification.
- `compression_sample.csv` — zstd results for representative segments.
- `daily.csv` and `hourly.csv` — time aggregates used by the charts.
- `top_burst_details.csv` — action/source/object attribution for selected burst windows.

Not published:

- the raw LFDA/LFDS database;
- player tables or player aliases;
- exact world coordinates and chunk tables;
- raw high-cardinality dictionary values or entity NBT;
- large intermediate second/minute tables that can be regenerated locally.

All counts are derived from the same 85,067,117-action snapshot. The action, source, world, segment, and time-bucket totals were reconciled during final validation.
