# Irminsul Production Database Analysis

Snapshot: `2026-06-15T23:14:04+08:00` to `2026-07-17T11:34:13+08:00`. Source baseline: [Irminsul commit `6bcbfb25`](https://github.com/BorderRegion/Irminsul/commit/6bcbfb25e9aaae509efff4419667efce66242ff7).

## Executive summary

This is a machine-dominated technical-server workload rather than a conventional player-audit workload. The database contains **85,067,117 actions**, occupies **11.87 GiB**, and spans **31.51 days**. **98.05%** of actions have no player UUID. Redstone, TNT, and gravity account for **89.3%** of all records.

Four conclusions stand out:

1. The global string dictionary is defeated by high-cardinality entity state. `objectState` exclusively accounts for **5,531,773 dictionary entries**, while `oldObjectState` adds 263,012. Dynamic NBT occupies approximately **99.99% of dictionary bytes**. First-use dictionary definitions attributed to `item-drop` alone occupy **1.99 GiB**.
2. `entity-kill` represents only 6.6% of records but directly consumes 4.75 GiB. After first-use dictionary bytes are attributed, `item-drop` costs an effective **491.3 bytes/action**, rather than its visible action-record average of 104.8 bytes.
3. The workload combines persistent machine activity with extreme bursts. The maximum is **145,050 actions in one second** and **1,397,877 actions in one minute**.
4. At this scale, the current cold-query, dictionary-write, queue-spill, and purge paths introduce substantial amplification.

The database is structurally consistent: IDs are continuous, with no duplicate IDs, timestamp reversals, corrupt segments, or truncated tails.

![Daily activity](charts/daily.svg)

## Dataset and integrity

| Metric | Result |
|---|---:|
| Action records | 85,067,117 |
| Segments | 95, approximately 128 MiB each |
| Total file size | 11.87 GiB |
| Actual total bytes/action | 149.8 B |
| Action record body | 9.78 GiB |
| Dictionary records | 5,796,689 / 2.09 GiB |
| Raw `extraData` | 12,385,854 records / 4.71 GiB |
| Unique chunks | 30,179 |
| Estimated unique positions | 10,470,625 |
| ID gaps / duplicates | 0 / 0 |

The database was scanned twice. The first pass produced global statistics; the second pass performed targeted attribution for burst windows and spatial hotspots. The first pass reached approximately 701 MiB/s on the analysis host. This is native sequential parsing speed, not a JVM cold-query benchmark.

## Time pressure and queue risk

At least one record was generated in **57.8% of all calendar seconds**. Among active seconds, the action-rate distribution is P50=34, P90=123, P99=429, and P99.9=798 actions/s.

| Window | Peak actions | Average rate | Encoded write rate | Start time |
|---|---:|---:|---:|---|
| 1 second | 145,050 | 145,050/s | 8.71 MiB/s | 2026-07-12 23:37:14 +08:00 |
| 10 seconds | 998,117 | 99,812/s | 6.00 MiB/s | 2026-07-12 23:37:07 +08:00 |
| 60 seconds | 1,397,877 | 23,298/s | 1.40 MiB/s | 2026-07-12 23:36:19 +08:00 |
| 300 seconds | 1,409,230 | 4,697/s | 289.00 KiB/s | 2026-07-12 23:36:40 +08:00 |

The sharpest event is almost entirely `command → block-place → minecraft:air`. The peak 50 ms bucket contains **41,984 actions**. This is direct evidence that `/fill`, WorldEdit, and similar changes should support a compact bulk record.

For a queue simulation with one-second arrivals and a constant drain rate:

| Assumed drain | Peak backlog | Seconds above 250,000 |
|---:|---:|---:|
| 10,000/s | 1,227,877 | 109 |
| 20,000/s | 1,058,845 | 52 |
| 50,000/s | 578,845 | 16 |
| 75,000/s | 260,141 | 2 |
| 100,000/s | 75,962 | 0 |

The minimum modeled stable rate that keeps the peak at or below 250,000 is approximately **76,127 actions/s**. This is a burst-survival model, not measured Irminsul throughput.

![Active-second percentiles](charts/second_percentiles.svg)

![Hourly heatmap](charts/hourly_heatmap.svg)

## Workload composition

![Action share](charts/action_share.svg)

![Source share](charts/source_share.svg)

### Redstone state churn

`redstone` contributes 32,765,952 records, or 38.5% of the database. 98.3% are `block-change` events. Iron-trapdoor and oak-trapdoor self-transitions alone account for **27,857,306 records**, with cherry fence gates adding 2,870,704.

These state transitions may be useful for short-term machine diagnostics, but their value is limited in a permanent audit log. A short-retention diagnostic stream or coordinate/state run-length encoding would preserve diagnostic value at much lower cost.

### TNT amplification

`tnt` contributes 30,496,246 records:

- 22,098,805 block breaks;
- 5,332,908 item drops;
- 3,064,533 entity kills.

A single explosion can generate break, drop, and death records while also introducing complete entity NBT. TNT is attributed approximately 1.90 GiB of first-use dictionary definitions.

### Entity farms and item production

The most frequently killed entities are piglins (1,564,223), shulkers (1,540,329), slimes (540,256), creepers (331,543), and zombies (315,893). Raw `extraData` for entity deaths occupies 4.41 GiB.

Parseable item NBT contains a total `count` of approximately 34,418,717 items. This is useful as a production-scale proxy, but it is not net inventory growth because drop, pickup, insert, and remove records can describe the same items repeatedly.

![Action count and storage](charts/action_storage.svg)

## Spatial concentration

The hottest individual chunk accounts for **13.3%** of all records. The top 10 chunks account for **54.7%**, and the top 100 for **85.8%**. The largest adjacent-chunk site contains 16,590,676 records. Four fixed block positions each produced approximately 2.378 million records.

Exact server coordinates are intentionally omitted from the public dataset because they do not affect the engineering conclusion.

## Storage findings

Average total growth is approximately 385.56 MiB/day; the latest seven complete days average 698.18 MiB/day. At the overall average, unbounded retention projects to approximately 33.89 GiB over 90 days and 137.43 GiB over one year.

The dictionary contains 5,796,689 records and occupies 2.09 GiB:

- `object_state`: 5,531,773 exclusive entries / 1.99 GiB;
- `old_object_state`: 263,012 exclusive entries / 101.37 MiB;
- almost all dictionary bytes are recognized as dynamic NBT containing UUID/position-like fields;
- genuine low-cardinality fields such as action, world, object ID, and source require only tens of KiB.

Three representative segments compressed with zstd level 1 to 10.7%–14.5% of their original size, a saving of **85.5%–89.3%**. Closed cold segments are therefore strong candidates for indexed seekable or chunked compression.

## Source-level findings

| Finding | Source evidence | Current behavior |
|---|---|---|
| Dictionary registration | [`IrminsulLedgerStore.kt:594`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L594) | State snapshots use the same global dictionary as low-cardinality IDs. |
| Dictionary writes | [`IrminsulLedgerStore.kt:1438`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L1438) | Each new string is followed by `flush()` and optionally `force(false)`. |
| Search pagination | [`IrminsulLedgerStore.kt:163`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L163) | A full count is performed before fetching a page. |
| Cold scans | [`IrminsulLedgerStore.kt:829`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L829) | A complete segment is materialized as an `ArrayList`. |
| Queue spill | [`ActionQueueService.kt:106`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L106), [`:242`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L242) | The enqueue path synchronously opens and closes an output stream per spilled action. |
| Purge rewrite | [`IrminsulLedgerStore.kt:248`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L248) | Retained actions are held in memory and rewritten one action at a time. |

## Recommended priorities

### P0

1. Introduce field-aware encoding and a bounded dictionary lifecycle.
2. Batch dictionary definitions and actions into one flush/group commit.
3. Move spill I/O to a dedicated batched writer with a long-lived append channel.
4. Add segment metadata, sparse offsets, and streaming cold iterators.
5. Rewrite purge as a streaming temporary-segment rewrite followed by validation and atomic replacement.

### P1

1. Add compact records for bulk command operations.
2. Separate short-retention redstone diagnostics from permanent audit data.
3. Avoid storing complete UUID/motion NBT for non-player ItemEntities when it is not required for rollback.
4. Compress closed cold segments using indexed seekable or chunked zstd.

### Observability required for causal performance analysis

Persist accepted/persisted/spilled/dropped rates, queue high-water marks, batch size and latency, new dictionary values, flush/fsync latency, cold bytes scanned, and purge/rollback work per tick. Correlate them with MSPT, GC pauses, player concurrency, and disk latency.

## Limitations

The database contains no TPS/MSPT, CPU, GC, player concurrency, or disk latency telemetry. The analysis precisely measures log volume, encoded storage, hotspots, and implementation amplification, but cannot prove the TPS observed at any timestamp. A 50 ms timestamp bucket is not a server tick profiler.

The privacy-reviewed aggregate CSV files are available in [`data/`](data/). The raw database, player tables, exact-coordinate tables, and raw dynamic NBT samples are not published.
