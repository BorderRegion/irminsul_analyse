# Irminsul 真实生电服数据库分析

数据快照：`2026-06-15T23:14:04+08:00` 至 `2026-07-17T11:34:13+08:00`（UTC+8），Irminsul 源码基线提交 `6bcbfb25e9aaae509efff4419667efce66242ff7`。

## 结论摘要

这不是普通玩家行为主导的日志库，而是一份典型的高强度生电服负载：共 **85,067,117 条动作、11.87 GiB、31.51 天**，其中 **98.05% 没有玩家 UUID**。红石、TNT、重力三类来源合计 **89.3%**。

最重要的工程结论有四个：

1. 全局字符串字典被高基数实体状态击穿。`objectState` 独占 **5,531,773 个字典项**，`oldObjectState` 另占 263,012 个；动态 NBT 字典记录占 **2.09 GiB**，约为全部字典的 **99.99%**。仅 `item-drop` 的首次字典定义就占 **1.99 GiB**。
2. `entity-kill` 只占 6.6% 的记录，却直接占用 4.75 GiB；`item-drop` 加上唯一实体状态字典后平均 **491.3 B/条**，不是表面记录的 104.8 B/条。
3. 压力具有“持续机器 + 极端突发”双重特征。最大 1 秒 **145,050 条**；最大 1 分钟 **1,397,877 条**。默认 25 万内存队列若要在该快照的最坏突发中完全不溢写，按 1 秒粒度估算，持久化端需持续达到约 **76,127 条/秒**。
4. 当前实现的冷查询、溢写和 purge 路径在 8500 万条规模下存在明显放大：搜索首页先全量 count 再取 page；每个冷分段先物化为列表；每个新字典串单独 `flush()`；队列溢写时每条动作单独打开/关闭输出流；purge 把全部保留记录放入内存并逐条写回。

数据库本身结构完整：动作 ID 连续，无重复、无时间倒序、无坏分段或尾部截断。状态日志记录了 60,183 条最终处于 rollback 状态的动作。

![每日活动](charts/daily.svg)

## 1. 数据规模与完整性

| 指标 | 结果 |
|---|---:|
| 动作记录 | 85,067,117 |
| 分段 | 95 × 约 128 MiB |
| 文件总量 | 11.87 GiB |
| 平均实际占用 | 149.8 B/动作 |
| 动作记录体 | 9.78 GiB |
| 字典记录 | 5,796,689 条 / 2.09 GiB |
| raw `extraData` | 12,385,854 条 / 4.71 GiB |
| 唯一区块 | 30,179 |
| 估算唯一坐标 | 10,470,625 |
| 玩家 UUID | 22 个（报告中已匿名） |
| ID 缺口/重复 | 0 / 0 |
| 损坏分段/坏尾部 | 0 / 0 B |

扫描器对 12 GiB 数据执行两遍：第一遍做全局统计，第二遍只对最热区块和突发窗口做精确归因。首遍本机扫描速度约 701 MiB/s；这是本机原生顺序解析能力，不等于 JVM 中实际冷查询延迟。

## 2. 时间压力与队列风险

日历跨度内有 **57.8% 的秒至少产生一条日志**。仅看活跃秒：P50=34、P90=123、P99=429、P99.9=798 条/秒。

| 窗口 | 峰值动作量 | 平均动作率 | 平均写入带宽 | 开始时间 |
|---|---:|---:|---:|---|
| 1 秒 | 145,050 | 145,050/s | 8.71 MiB/s | 2026-07-12T23:37:14+08:00 |
| 10 秒 | 998,117 | 99,812/s | 6.00 MiB/s | 2026-07-12T23:37:07+08:00 |
| 60 秒 | 1,397,877 | 23,298/s | 1.40 MiB/s | 2026-07-12T23:36:19+08:00 |
| 300 秒 | 1,409,230 | 4,697/s | 289.00 KiB/s | 2026-07-12T23:36:40+08:00 |
| 3600 秒 | 2,372,349 | 659/s | 95.97 KiB/s | 2026-07-13T20:29:31+08:00 |

最尖锐事件发生在 **2026-07-12 23:37**：一分钟写入 1,397,877 条，归因数据表明几乎全部是 `command → block-place → minecraft:air`。50 ms 桶的峰值是 **41,984 条**。这是批量 `/fill`/命令类变更应当采用“批次摘要或专用 bulk record”的直接证据。

队列情景模拟采用每秒到达量，并假设持久化端匀速消费；它不是实测吞吐，但能回答“某个稳定写速会积压多少”：

| 假设持久化能力 | 峰值积压 | 超过 25 万队列的秒数 |
|---:|---:|---:|
| 1,000/s | 1,380,877 | 1,162 |
| 5,000/s | 1,312,877 | 224 |
| 10,000/s | 1,227,877 | 109 |
| 20,000/s | 1,058,845 | 52 |
| 50,000/s | 578,845 | 16 |
| 75,000/s | 260,141 | 2 |
| 100,000/s | 75,962 | 0 |
| 150,000/s | 0 | 0 |

`irminsulHotActionLimit=2,000,000` 在本快照末尾约覆盖 **42.0 小时**。在高峰日，这一窗口会进一步缩短；而全局字符串字典不受 hot limit 限制，所以限制热动作数并不能阻止字典常驻内存增长。

![秒级分位数](charts/second_percentiles.svg)

![小时热力图](charts/hourly_heatmap.svg)

## 3. 哪些机器和事件制造了负载

![动作占比](charts/action_share.svg)

![来源占比](charts/source_share.svg)

### 红石状态抖动

`redstone` 共 32,765,952 条，占 38.5%；其中 98.3% 是 `block-change`。仅铁活板门和橡木活板门的自状态转换就有 **27,857,306 条**，再加樱花栅栏门 2,870,704 条，说明门/活板门类 powered/open 状态是最大的持续噪声源。

对“审计与回滚”而言，连续记录同一坐标的瞬时开关状态价值有限；对“诊断红石机器”而言它又有价值。建议把它从默认永久审计日志拆成短保留期的诊断流，或按坐标+状态做 run-length/时间段压缩。

### TNT 链式放大

`tnt` 共 30,496,246 条，占 35.8%，组成是：

- 方块破坏 22,098,805 条；
- 物品掉落 5,332,908 条；
- 实体死亡 3,064,533 条。

同一次爆炸会同时生成破坏、掉落、死亡三类日志，既放大动作数，也把实体 NBT 带入数据库。TNT 还归因了约 1.90 GiB 的首次字典数据。

### 实体农场与物品产出

实体死亡前五位：`piglin` 1,564,223、`shulker` 1,540,329、`slime` 540,256、`creeper` 331,543、`zombie` 315,893。`entity-kill` 的完整实体 NBT 平均让记录达到 915.9 B，且死亡日志的 raw `extraData` 总计 4.41 GiB。

从可解析的物品 NBT `count` 汇总，数据库记录了约 34,418,717 件物品。`item-drop` 数量前五位：`warped_wart_block` 8,016,118、`cobblestone` 5,674,720、`cobbled_deepslate` 4,001,297、`warped_stem` 1,166,763、`redstone` 879,170。这可作为产线量级情报，但不是库存净增量：掉落、拾取、插入、移除可能重复描述同一批物品。

![动作与存储](charts/action_storage.svg)

## 4. 空间热点

最热单区块（公开数据中匿名为 Site A）记录 11,274,797 条，占全库 13.3%。Top 10 区块占 54.7%，Top 100 占 85.8%，负载高度集中。

按相邻区块聚类后，最大站点覆盖 63 个区块，合计 16,590,676 条。最热四个具体方块位置各被记录约 237.8 万次，合计超过 950 万次，表现为长期、高频的固定位置状态切换。公开版不包含服务器精确坐标表。

## 5. 存储结构发现

全库平均实际占用 149.8 B/动作。按总体平均增长约 **385.56 MiB/日**，按最近 7 个完整日约 **698.18 MiB/日**；不做清理时，按总体均值估算 90 天约 33.89 GiB，一年约 137.43 GiB。峰值完整日是 2026-06-17，产生 10,222,248 条动作、738.09 MiB 写入。

字典的设计目标是消除重复字符串，但本数据中：

- `object_state` 独占字典项 5,531,773 个，记录体积 1.99 GiB；
- `old_object_state` 独占 263,012 个，记录体积 101.37 MiB；
- 约 99.99% 的字典体积被识别为带 UUID/Pos 的动态 NBT；
- action、world、object、source 等真正低基数字段的字典总量只有几十 KiB。

这说明字典策略应当“按字段和基数选择”，不能把注册表 ID 与实体快照使用同一种全局字典。3 个代表性分段的 zstd -1 比例为 10.7%–14.5%（节省 85.5%–89.3%）。

## 6. 对 Irminsul 实现的具体建议

下列建议对应的源码证据（基线提交见报告开头）：

| 实现热点 | 源码位置 | 当前行为 |
|---|---|---|
| 字典注册 | [`IrminsulLedgerStore.kt:594`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L594) | `objectState/oldObjectState` 与低基数 ID 一起进入全局字典 |
| 字典写入 | [`IrminsulLedgerStore.kt:1438`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L1438) | 每个新字符串写入后立即 `flush()`，可选择继续 `force(false)` |
| 搜索分页 | [`IrminsulLedgerStore.kt:163`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L163) | 先 `countMatchingActions()` 全量计数，再读取当页 |
| 冷段扫描 | [`IrminsulLedgerStore.kt:829`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L829) | 每个分段先完整物化成 `ArrayList<StoredAction>` |
| 队列溢写 | [`ActionQueueService.kt:106`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L106) / [`:242`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L242) | 入队线程同步进入溢写，且每条打开、关闭一次输出流 |
| purge 重写 | [`IrminsulLedgerStore.kt:248`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L248) | 全部 retained actions 驻留 `ArrayList`，然后按单条 list 写回 |

### P0：优先修复

1. **字段感知编码。** action/world/object/source/playerName 继续字典化；`objectState/oldObjectState/extraData` 根据长度、字段类型和近期去重命中率，在 raw、局部字典、压缩 blob 之间选择。ItemEntity 的 UUID/Pos/Motion 使它天然近乎唯一，不应进入全局字典。
2. **字典按分段或 epoch 生命周期管理。** 当前启动会把所有字典值同时放进 `stringDictionary` 与 `stringIds`。本快照仅 UTF-8 载荷就有 2.04 GiB，JVM 中加上 String、byte[]、HashMap 节点、装箱 Int 和两张哈希表后会显著更大。hot action 限制并没有限制这部分。
3. **真正批量写。** `writeString()` 每新增一个字典值都 `flush()`；本库对应至少 5,796,689 次字典 flush。应在一个 batch 内先收集全部新字典项，再与 action 一次写出、一次 flush/group-commit。
4. **溢写路径不能逐条开关文件。** 当前 `spillAction()` 在队列满时为每条动作创建并关闭输出流，而且该调用从事件入队路径同步进入。改为长生命周期 append channel + 专用溢写线程/批次；主线程只做有界内存复制。
5. **冷查询先用段级元数据。** 每段保存 count、ID/time 范围、action/source/world 计数、chunk 粗索引或 Bloom/bitmap。最新 8 条不应为了页数先扫描全部 12 GiB。
6. **冷扫描逐条流式消费。** 当前 `readSegmentActions()` 先把一个 128 MiB 分段全部构造成 `ArrayList<StoredAction>`；应提供 forward iterator，并为 reverse 查询写稀疏 offset 索引。

### P1：面向生电负载优化

1. 对 `/fill`、WorldEdit 类批量操作写一条 bulk header + 紧凑位置/区间记录，避免 140 万条/分钟的对象与队列风暴。
2. 将高频 redstone 门/活板门状态放入短保留诊断流，或对同坐标的连续状态做 RLE；永久审计层只保留稳定终态、玩家触发或异常窗口。
3. TNT 场景中区分“回滚必需数据”和“可推导数据”。方块破坏已经能推导许多掉落，非玩家生成的 ItemEntity 不必总保存完整 UUID/运动 NBT。
4. 关闭后的冷分段支持 zstd seekable/chunk 压缩。样本压缩比说明空间潜力很大，但必须保留块索引，避免查询时整段解压。
5. 重写 purge：当前实现把全部 retained actions 装入 `ArrayList`，再 `writer.write(listOf(action))` 逐条刷新。应流式读旧段、批量写临时新段、校验后原子切换；8500 万规模下不要全量驻留。

### P2：必须补齐的可观测性

建议持续暴露并落盘：每秒 accepted/persisted/spilled/dropped、队列高水位、batch 条数/字节/耗时、字典新值数、flush/fsync 延迟、冷扫描字节数与段数、purge/rollback 每 tick 耗时，并和 MSPT、GC pause、磁盘 await 一起采集。只有这些指标才能把本报告的“压力代理”升级为真实 TPS/延迟因果分析。

## 7. 限制与复现

数据库没有 TPS/MSPT、CPU、GC、在线人数和磁盘延迟，因此本报告能精确回答日志量、写入体积、热点与实现放大，不能证明某一秒实际掉到多少 TPS。50 ms 桶是事件时间戳聚合，不等同于服务器 tick profiler。

复现：

```bash
./tools/run_analysis.sh ledger-irminsul analysis-output
```

本仓库的经脱敏汇总位于 `data/`：`summary.csv`、`pressure_metrics.csv`、`actions.csv`、`sources.csv`、`objects.csv`、`top_windows.csv`、`queue_scenarios.csv`、`dictionary_profile.csv` 等。原始数据库、玩家表和精确坐标未公开。
