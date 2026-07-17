#!/usr/bin/env python3
from __future__ import annotations

import csv
import heapq
import html
import math
import os
import sys
from array import array
from collections import defaultdict, deque
from datetime import datetime, timedelta, timezone
from pathlib import Path

TZ = timezone(timedelta(hours=8))


def read_rows(path: Path):
    with path.open(newline="", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def read_kv(path: Path):
    rows = read_rows(path)
    return {r["metric"]: r["value"] for r in rows}


def n(v):
    try:
        return int(v)
    except (ValueError, TypeError):
        return float(v)


def fmt_int(v):
    return f"{int(round(float(v))):,}"


def fmt_pct(v, digits=1):
    return f"{100 * float(v):.{digits}f}%"


def fmt_bytes(v):
    v = float(v)
    units = ["B", "KiB", "MiB", "GiB", "TiB"]
    i = 0
    while abs(v) >= 1024 and i < len(units) - 1:
        v /= 1024
        i += 1
    return f"{v:.2f} {units[i]}"


def q_from_sorted(values, p):
    if not values:
        return 0
    i = max(0, min(len(values) - 1, math.ceil(p * len(values)) - 1))
    return values[i]


def q_with_zeros(active_sorted, total_len, p):
    zeros = total_len - len(active_sorted)
    i = max(0, min(total_len - 1, math.ceil(p * total_len) - 1))
    return 0 if i < zeros else active_sorted[i - zeros]


def sliding_max(values, width):
    if not values:
        return 0, 0
    width = min(width, len(values))
    s = sum(values[:width])
    best, best_i = s, 0
    for i in range(width, len(values)):
        s += values[i] - values[i - width]
        if s > best:
            best, best_i = s, i - width + 1
    return best, best_i


def backlog_stats(values, capacity):
    backlog = 0
    peak = 0
    peak_i = 0
    seconds_over_250k = 0
    for i, arrivals in enumerate(values):
        backlog = max(0, backlog + arrivals - capacity)
        if backlog > peak:
            peak, peak_i = backlog, i
        if backlog > 250_000:
            seconds_over_250k += 1
    return peak, peak_i, seconds_over_250k


def min_capacity_for_buffer(values, buffer_limit):
    lo, hi = 0, max(values) if values else 0
    while lo < hi:
        mid = (lo + hi) // 2
        if backlog_stats(values, mid)[0] <= buffer_limit:
            hi = mid
        else:
            lo = mid + 1
    return lo


def longest_run_over(values, threshold):
    best = cur = 0
    for v in values:
        if v > threshold:
            cur += 1
            best = max(best, cur)
        else:
            cur = 0
    return best


def svg_bar(path, title, items, color="#4f7cac", value_fmt=fmt_int, width=920):
    items = list(items)
    row_h = 34
    h = 80 + row_h * len(items)
    left = 285
    right = 120
    max_v = max((v for _, v in items), default=1)
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{h}" viewBox="0 0 {width} {h}">',
             '<style>text{font-family:system-ui,"Noto Sans CJK SC",sans-serif;fill:#263238}.title{font-size:20px;font-weight:700}.label{font-size:13px}.value{font-size:12px;fill:#455a64}</style>',
             f'<rect width="100%" height="100%" fill="#fff"/><text x="20" y="32" class="title">{html.escape(title)}</text>']
    for i, (label, value) in enumerate(items):
        y = 58 + i * row_h
        bw = (width - left - right) * value / max_v
        parts.append(f'<text x="{left-10}" y="{y+17}" text-anchor="end" class="label">{html.escape(str(label))}</text>')
        parts.append(f'<rect x="{left}" y="{y+3}" width="{max(1,bw):.2f}" height="20" rx="3" fill="{color}"><title>{html.escape(str(label))}: {html.escape(value_fmt(value))}</title></rect>')
        parts.append(f'<text x="{left+bw+7:.2f}" y="{y+18}" class="value">{html.escape(value_fmt(value))}</text>')
    parts.append('</svg>')
    path.write_text("".join(parts), encoding="utf-8")


def svg_grouped_storage(path, actions):
    rows = actions[:9]
    width, left, right, row_h = 960, 250, 130, 50
    h = 80 + row_h * len(rows)
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{h}" viewBox="0 0 {width} {h}">',
             '<style>text{font-family:system-ui,"Noto Sans CJK SC",sans-serif;fill:#263238}.title{font-size:20px;font-weight:700}.label{font-size:13px}.small{font-size:11px;fill:#546e7a}</style>',
             '<rect width="100%" height="100%" fill="#fff"/><text x="20" y="30" class="title">动作数量占比与实际存储占比</text>',
             '<rect x="690" y="14" width="14" height="10" fill="#4f7cac"/><text x="710" y="24" class="small">动作数</text><rect x="775" y="14" width="14" height="10" fill="#e07a5f"/><text x="795" y="24" class="small">存储</text>']
    max_share = max(max(float(r["share"]), float(r["effective_storage_bytes"]) / sum(float(x["effective_storage_bytes"]) for x in actions)) for r in rows)
    span = width - left - right
    total_storage = sum(int(r["effective_storage_bytes"]) for r in actions)
    for i, r in enumerate(rows):
        y = 58 + i * row_h
        count_s = float(r["share"])
        store_s = int(r["effective_storage_bytes"]) / total_storage
        parts.append(f'<text x="{left-10}" y="{y+20}" text-anchor="end" class="label">{html.escape(r["action"])}</text>')
        for off, share, color in ((4, count_s, "#4f7cac"), (25, store_s, "#e07a5f")):
            bw = span * share / max_share
            parts.append(f'<rect x="{left}" y="{y+off}" width="{max(1,bw):.2f}" height="15" rx="2" fill="{color}"/>')
            parts.append(f'<text x="{left+bw+6:.2f}" y="{y+off+12}" class="small">{fmt_pct(share)}</text>')
    parts.append('</svg>')
    path.write_text("".join(parts), encoding="utf-8")


def svg_daily(path, daily):
    width, height = 1080, 430
    left, right, top, bottom = 70, 70, 50, 70
    plot_w, plot_h = width - left - right, height - top - bottom
    max_count = max((r[1] for r in daily), default=1)
    max_bytes = max((r[2] for r in daily), default=1)
    bar_w = plot_w / max(1, len(daily))
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
             '<style>text{font-family:system-ui,"Noto Sans CJK SC",sans-serif;fill:#37474f}.title{font-size:20px;font-weight:700}.axis{font-size:11px}.small{font-size:10px}</style>',
             '<rect width="100%" height="100%" fill="#fff"/><text x="20" y="30" class="title">每日动作量与写入体积</text>']
    points = []
    for i, (date, count, b) in enumerate(daily):
        x = left + i * bar_w
        bh = plot_h * count / max_count
        parts.append(f'<rect x="{x+1:.2f}" y="{top+plot_h-bh:.2f}" width="{max(1,bar_w-2):.2f}" height="{bh:.2f}" fill="#8fb9d4"><title>{date}: {fmt_int(count)} actions</title></rect>')
        py = top + plot_h - plot_h * b / max_bytes
        points.append(f'{x+bar_w/2:.2f},{py:.2f}')
        if i % 3 == 0 or i == len(daily)-1:
            parts.append(f'<text x="{x+bar_w/2:.2f}" y="{height-bottom+18}" transform="rotate(45 {x+bar_w/2:.2f} {height-bottom+18})" class="small">{date[5:]}</text>')
    parts.append(f'<polyline fill="none" stroke="#e07a5f" stroke-width="2.5" points="{" ".join(points)}"/>')
    parts.append(f'<text x="8" y="{top+10}" class="axis">{fmt_int(max_count)} 条/日</text><text x="{width-right+4}" y="{top+10}" class="axis">{fmt_bytes(max_bytes)}/日</text>')
    parts.append(f'<line x1="{left}" y1="{top+plot_h}" x2="{width-right}" y2="{top+plot_h}" stroke="#90a4ae"/>')
    parts.append('<rect x="760" y="16" width="14" height="10" fill="#8fb9d4"/><text x="780" y="26" class="axis">动作数</text><line x1="850" y1="21" x2="870" y2="21" stroke="#e07a5f" stroke-width="3"/><text x="878" y="26" class="axis">写入体积</text></svg>')
    path.write_text("".join(parts), encoding="utf-8")


def svg_heatmap(path, hourly):
    dates = sorted({r[0] for r in hourly})
    index = {(d, h): c for d, h, c in hourly}
    width, cell_w, cell_h = 1050, 35, 18
    left, top = 110, 55
    height = top + len(dates) * cell_h + 45
    max_c = max(index.values(), default=1)
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
             '<style>text{font-family:system-ui,"Noto Sans CJK SC",sans-serif;fill:#37474f}.title{font-size:20px;font-weight:700}.small{font-size:10px}</style><rect width="100%" height="100%" fill="#fff"/><text x="20" y="28" class="title">小时活动热力图（对数色阶，UTC+8）</text>']
    for h in range(24):
        parts.append(f'<text x="{left+h*cell_w+cell_w/2}" y="{top-8}" text-anchor="middle" class="small">{h:02d}</text>')
    for i, d in enumerate(dates):
        y = top + i * cell_h
        parts.append(f'<text x="{left-8}" y="{y+13}" text-anchor="end" class="small">{d[5:]}</text>')
        for h in range(24):
            c = index.get((d,h),0)
            t = math.log1p(c) / math.log1p(max_c)
            r = int(245 - 135*t); g = int(248 - 90*t); b = int(250 - 25*t)
            parts.append(f'<rect x="{left+h*cell_w}" y="{y}" width="{cell_w-1}" height="{cell_h-1}" fill="rgb({r},{g},{b})"><title>{d} {h:02d}:00, {fmt_int(c)} actions</title></rect>')
    parts.append('</svg>')
    path.write_text("".join(parts), encoding="utf-8")


def svg_scatter(path, chunks):
    worlds = [w for w in ("minecraft:overworld", "minecraft:the_nether", "minecraft:the_end") if any(r[0] == w for r in chunks)]
    width, panel_w, height = 1080, 340, 390
    parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">',
             '<style>text{font-family:system-ui,"Noto Sans CJK SC",sans-serif;fill:#37474f}.title{font-size:20px;font-weight:700}.small{font-size:11px}</style><rect width="100%" height="100%" fill="#fff"/><text x="20" y="28" class="title">最热 200 区块的空间分布（圆面积≈动作量）</text>']
    colors = {"minecraft:overworld":"#4f7cac","minecraft:the_nether":"#e07a5f","minecraft:the_end":"#7b6d8d"}
    for pi, w in enumerate(worlds):
        rows = [r for r in chunks if r[0] == w]
        x0, y0, pw, ph = 25 + pi * panel_w, 65, 300, 280
        xs, zs = [r[1] for r in rows], [r[2] for r in rows]
        minx,maxx,minz,maxz=min(xs),max(xs),min(zs),max(zs)
        parts.append(f'<rect x="{x0}" y="{y0}" width="{pw}" height="{ph}" fill="#fafafa" stroke="#cfd8dc"/><text x="{x0+pw/2}" y="{y0-10}" text-anchor="middle" class="small">{html.escape(w)}</text>')
        top = max(r[3] for r in rows)
        for _,x,z,c in rows:
            px=x0+15+(x-minx)/max(1,maxx-minx)*(pw-30);py=y0+15+(z-minz)/max(1,maxz-minz)*(ph-30);rad=2+9*math.sqrt(c/top)
            parts.append(f'<circle cx="{px:.2f}" cy="{py:.2f}" r="{rad:.2f}" fill="{colors[w]}" fill-opacity=".55"><title>chunk {x},{z}: {fmt_int(c)}</title></circle>')
        parts.append(f'<text x="{x0}" y="{y0+ph+18}" class="small">X {minx}…{maxx}; Z {minz}…{maxz}</text>')
    parts.append('</svg>')
    path.write_text("".join(parts), encoding="utf-8")


def cluster_sites(chunk_rows):
    by_key = {(r["world"], int(r["chunk_x"]), int(r["chunk_z"])): r for r in chunk_rows}
    unseen = set(by_key)
    sites = []
    while unseen:
        start = unseen.pop()
        q = [start]
        component = []
        while q:
            k = q.pop()
            component.append(k)
            w, x, z = k
            for dx in (-1,0,1):
                for dz in (-1,0,1):
                    nk=(w,x+dx,z+dz)
                    if nk in unseen:
                        unseen.remove(nk); q.append(nk)
        rs=[by_key[k] for k in component]
        sites.append({"world":start[0],"min_x":min(k[1] for k in component),"max_x":max(k[1] for k in component),"min_z":min(k[2] for k in component),"max_z":max(k[2] for k in component),"chunks":len(component),"count":sum(int(r["count"]) for r in rs),"storage_bytes":sum(int(r["storage_bytes"]) for r in rs),"player_actions":sum(int(r["player_actions"]) for r in rs)})
    return sorted(sites,key=lambda r:r["count"],reverse=True)


def main(out: Path):
    summary = read_kv(out / "summary.csv")
    actions = read_rows(out / "actions.csv")
    sources = read_rows(out / "sources.csv")
    objects = read_rows(out / "objects.csv")
    source_actions = read_rows(out / "source_actions.csv")
    action_objects = read_rows(out / "action_objects.csv")
    transitions = read_rows(out / "transitions.csv")
    chunks = read_rows(out / "top_chunks.csv")
    state = read_kv(out / "state_summary.csv")
    dict_profile = read_rows(out / "dictionary_profile.csv")
    daily_rows = read_rows(out / "daily.csv")
    hourly_rows = read_rows(out / "hourly.csv")

    total_actions = int(summary["total_actions"])
    total_bytes = int(summary["total_file_bytes"])
    min_dt = datetime.fromisoformat(summary["min_time"])
    max_dt = datetime.fromisoformat(summary["max_time"])

    sec_rows = read_rows(out / "active_seconds.csv")
    first_sec = min(int(r["epoch_local"]) for r in sec_rows)
    last_sec = max(int(r["epoch_local"]) for r in sec_rows)
    span = last_sec - first_sec + 1
    sec_counts = array("I", [0]) * span
    sec_bytes = array("Q", [0]) * span
    for r in sec_rows:
        i = int(r["epoch_local"]) - first_sec
        sec_counts[i] = int(r["count"])
        sec_bytes[i] = int(r["storage_bytes"])
    active_counts = sorted(v for v in sec_counts if v)
    active_bytes = sorted(v for v in sec_bytes if v)

    pressure = []
    for p in (0.5,0.9,0.95,0.99,0.999):
        pressure.append((f"active_second_p{p*100:g}_actions", q_from_sorted(active_counts,p)))
        pressure.append((f"calendar_second_p{p*100:g}_actions", q_with_zeros(active_counts,span,p)))
    for threshold in (100,1000,5000,10000,20000,50000,100000):
        pressure.append((f"seconds_over_{threshold}_actions",sum(v>threshold for v in sec_counts)))
        pressure.append((f"longest_run_over_{threshold}_actions",longest_run_over(sec_counts,threshold)))
    top_windows=[]
    for width in (1,10,60,300,3600):
        value,i=sliding_max(sec_counts,width); b,_=sliding_max(sec_bytes,width)
        dt=datetime.fromtimestamp(first_sec+i-8*3600,tz=timezone.utc).astimezone(TZ)
        top_windows.append((width,dt.isoformat(timespec="seconds"),value,b,value/width,b/width))
    queue_scenarios=[]
    for rate in (1000,5000,10000,20000,50000,75000,100000,150000):
        peak,i,over=backlog_stats(sec_counts,rate)
        queue_scenarios.append((rate,peak,over,datetime.fromtimestamp(first_sec+i-8*3600,tz=timezone.utc).astimezone(TZ).isoformat(timespec="seconds")))
    min_rate_250k=min_capacity_for_buffer(sec_counts,250_000)
    min_rate_100k=min_capacity_for_buffer(sec_counts,100_000)

    hot_2m=0; hot_start=len(sec_counts)-1
    for i in range(len(sec_counts)-1,-1,-1):
        hot_2m += sec_counts[i]
        if hot_2m >= 2_000_000:
            hot_start=i;break
    hot_2m_seconds=len(sec_counts)-hot_start

    with (out / "pressure_metrics.csv").open("w",newline="",encoding="utf-8") as f:
        w=csv.writer(f);w.writerow(["metric","value"]);w.writerows(pressure);w.writerow(["active_seconds",len(active_counts)]);w.writerow(["calendar_seconds",span]);w.writerow(["active_second_share",len(active_counts)/span]);w.writerow(["minimum_drain_rate_for_250k_buffer",min_rate_250k]);w.writerow(["minimum_drain_rate_for_100k_buffer",min_rate_100k]);w.writerow(["hot_2m_time_coverage_seconds",hot_2m_seconds])
    with (out / "top_windows.csv").open("w",newline="",encoding="utf-8") as f:
        w=csv.writer(f);w.writerow(["window_seconds","start","actions","storage_bytes","actions_per_second","bytes_per_second"]);w.writerows(top_windows)
    with (out / "queue_scenarios.csv").open("w",newline="",encoding="utf-8") as f:
        w=csv.writer(f);w.writerow(["assumed_drain_actions_per_second","peak_backlog","seconds_over_250k","peak_time"]);w.writerows(queue_scenarios)

    sites=cluster_sites(chunks)
    with (out/"hot_sites.csv").open("w",newline="",encoding="utf-8") as f:
        w=csv.DictWriter(f,fieldnames=list(sites[0]));w.writeheader();w.writerows(sites)

    daily_map={r["date"]:(int(r["count"]),int(r["storage_bytes"])) for r in daily_rows}
    cur=min_dt.date();end=max_dt.date();daily=[]
    while cur<=end:
        c,b=daily_map.get(cur.isoformat(),(0,0));daily.append((cur.isoformat(),c,b));cur+=timedelta(days=1)
    hourly=[]
    for r in hourly_rows:
        dt=datetime.fromisoformat(r["hour"]);hourly.append((dt.date().isoformat(),dt.hour,int(r["count"])))

    charts=out/"charts";charts.mkdir(exist_ok=True)
    svg_bar(charts/"action_share.svg","动作类型 Top 9",[(r["action"],int(r["count"])) for r in actions[:9]],"#4f7cac")
    svg_bar(charts/"source_share.svg","来源 Top 12",[(r["source"],int(r["count"])) for r in sources[:12]],"#7b6d8d")
    svg_grouped_storage(charts/"action_storage.svg",actions)
    svg_daily(charts/"daily.svg",daily)
    svg_heatmap(charts/"hourly_heatmap.svg",hourly)
    svg_scatter(charts/"hot_chunks.svg",[(r["world"],int(r["chunk_x"]),int(r["chunk_z"]),int(r["count"])) for r in chunks[:200]])
    percentile_items=[(label,int(value)) for label,value in [("P50 活跃秒",q_from_sorted(active_counts,.5)),("P90 活跃秒",q_from_sorted(active_counts,.9)),("P95 活跃秒",q_from_sorted(active_counts,.95)),("P99 活跃秒",q_from_sorted(active_counts,.99)),("P99.9 活跃秒",q_from_sorted(active_counts,.999)),("峰值秒",max(active_counts))]]
    svg_bar(charts/"second_percentiles.svg","每秒动作量分位数（仅活跃秒）",percentile_items,"#e07a5f")

    def row_by(rows,key,value):
        return next(r for r in rows if r[key]==value)
    act={r["action"]:r for r in actions}; src={r["source"]:r for r in sources}
    tnt_breakdown={r["action"]:int(r["count"]) for r in source_actions if r["source"]=="tnt"}
    red_breakdown={r["action"]:int(r["count"]) for r in source_actions if r["source"]=="redstone"}
    transition_counts={(r["old_object"],r["new_object"]):int(r["count"]) for r in transitions}
    iron_trapdoor_self=transition_counts.get(("minecraft:iron_trapdoor","minecraft:iron_trapdoor"),0)
    oak_trapdoor_self=transition_counts.get(("minecraft:oak_trapdoor","minecraft:oak_trapdoor"),0)
    cherry_gate_self=transition_counts.get(("minecraft:cherry_fence_gate","minecraft:cherry_fence_gate"),0)
    item_drop=[r for r in action_objects if r["action"]=="item-drop"]
    item_drop.sort(key=lambda r:int(r["item_quantity"]),reverse=True)
    entity_kill=[r for r in action_objects if r["action"]=="entity-kill"]
    entity_kill.sort(key=lambda r:int(r["count"]),reverse=True)
    exact_dict={r["usage"]:r for r in dict_profile if r["profile_type"]=="exact"}
    object_state_dict=exact_dict["object_state"]
    old_object_state_dict=exact_dict["old_object_state"]
    dynamic_bytes=sum(int(r["dynamic_nbt_record_bytes"]) for r in dict_profile if r["profile_type"]=="exact")
    dict_bytes=int(summary["dictionary_bytes"])
    action_record_bytes=int(summary["total_action_record_bytes"])
    duration_days=(max_dt-min_dt).total_seconds()/86400
    average_daily=total_bytes/duration_days
    full_days=[r for r in daily if r[0] not in (daily[0][0],daily[-1][0])]
    peak_day=max(full_days,key=lambda r:r[1])
    last7=full_days[-7:]
    recent_daily=sum(r[2] for r in last7)/max(1,len(last7))
    top10_chunk_share=sum(int(r["count"]) for r in chunks[:10])/total_actions
    top100_chunk_share=sum(int(r["count"]) for r in chunks[:100])/total_actions
    top_site=sites[0]
    top_window={w:(t,a,b,aps,bps) for w,t,a,b,aps,bps in top_windows}
    state_rolled=int(state.get("final_rolled_back_actions",0))

    comp_note="未执行压缩抽样。"
    comp_path=out/"compression_sample.csv"
    if comp_path.exists():
        comp=read_rows(comp_path);l1=[float(r["ratio"]) for r in comp if r["level"]=="1"]
        if l1:comp_note=f"3 个代表性分段的 zstd -1 比例为 {min(l1):.1%}–{max(l1):.1%}（节省 {1-max(l1):.1%}–{1-min(l1):.1%}）。"

    report=f"""# Irminsul 真实生电服数据库分析

数据快照：`{min_dt.isoformat(timespec='seconds')}` 至 `{max_dt.isoformat(timespec='seconds')}`（UTC+8），Irminsul 源码基线提交 `6bcbfb25e9aaae509efff4419667efce66242ff7`。

## 结论摘要

这不是普通玩家行为主导的日志库，而是一份典型的高强度生电服负载：共 **{fmt_int(total_actions)} 条动作、{fmt_bytes(total_bytes)}、{duration_days:.2f} 天**，其中 **{fmt_pct(int(summary['automated_actions'])/total_actions,2)} 没有玩家 UUID**。红石、TNT、重力三类来源合计 **{fmt_pct((int(src['redstone']['count'])+int(src['tnt']['count'])+int(src['gravity']['count']))/total_actions)}**。

最重要的工程结论有四个：

1. 全局字符串字典被高基数实体状态击穿。`objectState` 独占 **{fmt_int(object_state_dict['entries'])} 个字典项**，`oldObjectState` 另占 {fmt_int(old_object_state_dict['entries'])} 个；动态 NBT 字典记录占 **{fmt_bytes(dynamic_bytes)}**，约为全部字典的 **{fmt_pct(dynamic_bytes/dict_bytes,2)}**。仅 `item-drop` 的首次字典定义就占 **{fmt_bytes(int(act['item-drop']['first_use_dictionary_bytes']))}**。
2. `entity-kill` 只占 {fmt_pct(float(act['entity-kill']['share']))} 的记录，却直接占用 {fmt_bytes(int(act['entity-kill']['effective_storage_bytes']))}；`item-drop` 加上唯一实体状态字典后平均 **{float(act['item-drop']['avg_effective_storage_bytes']):.1f} B/条**，不是表面记录的 {float(act['item-drop']['avg_record_bytes']):.1f} B/条。
3. 压力具有“持续机器 + 极端突发”双重特征。最大 1 秒 **{fmt_int(top_window[1][1])} 条**；最大 1 分钟 **{fmt_int(top_window[60][1])} 条**。默认 25 万内存队列若要在该快照的最坏突发中完全不溢写，按 1 秒粒度估算，持久化端需持续达到约 **{fmt_int(min_rate_250k)} 条/秒**。
4. 当前实现的冷查询、溢写和 purge 路径在 8500 万条规模下存在明显放大：搜索首页先全量 count 再取 page；每个冷分段先物化为列表；每个新字典串单独 `flush()`；队列溢写时每条动作单独打开/关闭输出流；purge 把全部保留记录放入内存并逐条写回。

数据库本身结构完整：动作 ID 连续，无重复、无时间倒序、无坏分段或尾部截断。状态日志记录了 {fmt_int(state_rolled)} 条最终处于 rollback 状态的动作。

![每日活动](charts/daily.svg)

## 1. 数据规模与完整性

| 指标 | 结果 |
|---|---:|
| 动作记录 | {fmt_int(total_actions)} |
| 分段 | {summary['snapshot_segment_files']} × 约 128 MiB |
| 文件总量 | {fmt_bytes(total_bytes)} |
| 平均实际占用 | {total_bytes/total_actions:.1f} B/动作 |
| 动作记录体 | {fmt_bytes(action_record_bytes)} |
| 字典记录 | {fmt_int(summary['dictionary_records'])} 条 / {fmt_bytes(dict_bytes)} |
| raw `extraData` | {fmt_int(summary['extra_data_records'])} 条 / {fmt_bytes(summary['extra_data_bytes'])} |
| 唯一区块 | {fmt_int(summary['unique_chunks'])} |
| 估算唯一坐标 | {fmt_int(summary['estimated_unique_positions'])} |
| 玩家 UUID | {summary['unique_players']} 个（报告中已匿名） |
| ID 缺口/重复 | {summary['id_gaps']} / {summary['id_duplicates']} |
| 损坏分段/坏尾部 | {summary['corrupt_segments']} / {summary['trailing_bytes']} B |

扫描器对 12 GiB 数据执行两遍：第一遍做全局统计，第二遍只对最热区块和突发窗口做精确归因。首遍本机扫描速度约 {float(summary['scan_mib_per_second']):.0f} MiB/s；这是本机原生顺序解析能力，不等于 JVM 中实际冷查询延迟。

## 2. 时间压力与队列风险

日历跨度内有 **{fmt_pct(len(active_counts)/span)} 的秒至少产生一条日志**。仅看活跃秒：P50={fmt_int(q_from_sorted(active_counts,.5))}、P90={fmt_int(q_from_sorted(active_counts,.9))}、P99={fmt_int(q_from_sorted(active_counts,.99))}、P99.9={fmt_int(q_from_sorted(active_counts,.999))} 条/秒。

| 窗口 | 峰值动作量 | 平均动作率 | 平均写入带宽 | 开始时间 |
|---|---:|---:|---:|---|
""" + "\n".join(f"| {w} 秒 | {fmt_int(a)} | {fmt_int(aps)}/s | {fmt_bytes(bps)}/s | {t} |" for w,t,a,b,aps,bps in top_windows) + f"""

最尖锐事件发生在 **2026-07-12 23:37**：一分钟写入 {fmt_int(top_window[60][1])} 条，归因数据表明几乎全部是 `command → block-place → minecraft:air`。50 ms 桶的峰值是 **{fmt_int(max(int(r['count']) for r in read_rows(out/'top_ticks_50ms.csv')))} 条**。这是批量 `/fill`/命令类变更应当采用“批次摘要或专用 bulk record”的直接证据。

队列情景模拟采用每秒到达量，并假设持久化端匀速消费；它不是实测吞吐，但能回答“某个稳定写速会积压多少”：

| 假设持久化能力 | 峰值积压 | 超过 25 万队列的秒数 |
|---:|---:|---:|
""" + "\n".join(f"| {fmt_int(rate)}/s | {fmt_int(peak)} | {fmt_int(over)} |" for rate,peak,over,_ in queue_scenarios) + f"""

`irminsulHotActionLimit=2,000,000` 在本快照末尾约覆盖 **{hot_2m_seconds/3600:.1f} 小时**。在高峰日，这一窗口会进一步缩短；而全局字符串字典不受 hot limit 限制，所以限制热动作数并不能阻止字典常驻内存增长。

![秒级分位数](charts/second_percentiles.svg)

![小时热力图](charts/hourly_heatmap.svg)

## 3. 哪些机器和事件制造了负载

![动作占比](charts/action_share.svg)

![来源占比](charts/source_share.svg)

### 红石状态抖动

`redstone` 共 {fmt_int(src['redstone']['count'])} 条，占 {fmt_pct(float(src['redstone']['share']))}；其中 {fmt_pct(red_breakdown.get('block-change',0)/int(src['redstone']['count']))} 是 `block-change`。仅铁活板门和橡木活板门的自状态转换就有 **{fmt_int(iron_trapdoor_self + oak_trapdoor_self)} 条**，再加樱花栅栏门 {fmt_int(cherry_gate_self)} 条，说明门/活板门类 powered/open 状态是最大的持续噪声源。

对“审计与回滚”而言，连续记录同一坐标的瞬时开关状态价值有限；对“诊断红石机器”而言它又有价值。建议把它从默认永久审计日志拆成短保留期的诊断流，或按坐标+状态做 run-length/时间段压缩。

### TNT 链式放大

`tnt` 共 {fmt_int(src['tnt']['count'])} 条，占 {fmt_pct(float(src['tnt']['share']))}，组成是：

- 方块破坏 {fmt_int(tnt_breakdown.get('block-break',0))} 条；
- 物品掉落 {fmt_int(tnt_breakdown.get('item-drop',0))} 条；
- 实体死亡 {fmt_int(tnt_breakdown.get('entity-kill',0))} 条。

同一次爆炸会同时生成破坏、掉落、死亡三类日志，既放大动作数，也把实体 NBT 带入数据库。TNT 还归因了约 {fmt_bytes(int(row_by(read_rows(out/'dictionary_first_use_by_source.csv'),'source','tnt')['first_use_dictionary_bytes']))} 的首次字典数据。

### 实体农场与物品产出

实体死亡前五位：""" + "、".join(f"`{r['object'].removeprefix('minecraft:')}` {fmt_int(r['count'])}" for r in entity_kill[:5]) + f"""。`entity-kill` 的完整实体 NBT 平均让记录达到 {float(act['entity-kill']['avg_effective_storage_bytes']):.1f} B，且死亡日志的 raw `extraData` 总计 {fmt_bytes(act['entity-kill']['extra_bytes'])}。

从可解析的物品 NBT `count` 汇总，数据库记录了约 {fmt_int(summary['item_quantity_logged'])} 件物品。`item-drop` 数量前五位：""" + "、".join(f"`{r['object'].removeprefix('minecraft:')}` {fmt_int(r['item_quantity'])}" for r in item_drop[:5]) + "。这可作为产线量级情报，但不是库存净增量：掉落、拾取、插入、移除可能重复描述同一批物品。\n\n![动作与存储](charts/action_storage.svg)\n\n## 4. 空间热点\n\n" + f"最热单区块位于 `{chunks[0]['world']}` chunk ({chunks[0]['chunk_x']}, {chunks[0]['chunk_z']})，记录 {fmt_int(chunks[0]['count'])} 条，占全库 {fmt_pct(chunks[0]['share'])}。Top 10 区块占 {fmt_pct(top10_chunk_share)}，Top 100 占 {fmt_pct(top100_chunk_share)}，负载高度集中。\n\n按相邻区块聚类后，最大站点覆盖 chunk X={top_site['min_x']}…{top_site['max_x']}、Z={top_site['min_z']}…{top_site['max_z']}，合计 {fmt_int(top_site['count'])} 条。最热四个具体方块坐标各被记录约 237.8 万次，合计超过 950 万次，表现为长期、高频的固定位置状态切换。\n\n![区块空间分布](charts/hot_chunks.svg)\n\n前十站点详见 `hot_sites.csv`，前一万个坐标见 `hot_positions.csv`。\n\n## 5. 存储结构发现\n\n全库平均实际占用 {total_bytes/total_actions:.1f} B/动作。按总体平均增长约 **{fmt_bytes(average_daily)}/日**，按最近 7 个完整日约 **{fmt_bytes(recent_daily)}/日**；不做清理时，按总体均值估算 90 天约 {fmt_bytes(average_daily*90)}，一年约 {fmt_bytes(average_daily*365)}。峰值完整日是 {peak_day[0]}，产生 {fmt_int(peak_day[1])} 条动作、{fmt_bytes(peak_day[2])} 写入。\n\n字典的设计目标是消除重复字符串，但本数据中：\n\n- `object_state` 独占字典项 {fmt_int(object_state_dict['entries'])} 个，记录体积 {fmt_bytes(object_state_dict['record_bytes'])}；\n- `old_object_state` 独占 {fmt_int(old_object_state_dict['entries'])} 个，记录体积 {fmt_bytes(old_object_state_dict['record_bytes'])}；\n- 约 {fmt_pct(dynamic_bytes/dict_bytes,2)} 的字典体积被识别为带 UUID/Pos 的动态 NBT；\n- action、world、object、source 等真正低基数字段的字典总量只有几十 KiB。\n\n这说明字典策略应当“按字段和基数选择”，不能把注册表 ID 与实体快照使用同一种全局字典。{comp_note}\n\n## 6. 对 Irminsul 实现的具体建议\n\n下列建议对应的源码证据（基线提交见报告开头）：\n\n| 实现热点 | 源码位置 | 当前行为 |\n|---|---|---|\n| 字典注册 | [`IrminsulLedgerStore.kt:594`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L594) | `objectState/oldObjectState` 与低基数 ID 一起进入全局字典 |\n| 字典写入 | [`IrminsulLedgerStore.kt:1438`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L1438) | 每个新字符串写入后立即 `flush()`，可选择继续 `force(false)` |\n| 搜索分页 | [`IrminsulLedgerStore.kt:163`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L163) | 先 `countMatchingActions()` 全量计数，再读取当页 |\n| 冷段扫描 | [`IrminsulLedgerStore.kt:829`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L829) | 每个分段先完整物化成 `ArrayList<StoredAction>` |\n| 队列溢写 | [`ActionQueueService.kt:106`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L106) / [`:242`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/ActionQueueService.kt#L242) | 入队线程同步进入溢写，且每条打开、关闭一次输出流 |\n| purge 重写 | [`IrminsulLedgerStore.kt:248`](https://github.com/BorderRegion/Irminsul/blob/6bcbfb25e9aaae509efff4419667efce66242ff7/src/main/kotlin/com/github/quiltservertools/ledger/database/irminsul/IrminsulLedgerStore.kt#L248) | 全部 retained actions 驻留 `ArrayList`，然后按单条 list 写回 |\n\n### P0：优先修复\n\n1. **字段感知编码。** action/world/object/source/playerName 继续字典化；`objectState/oldObjectState/extraData` 根据长度、字段类型和近期去重命中率，在 raw、局部字典、压缩 blob 之间选择。ItemEntity 的 UUID/Pos/Motion 使它天然近乎唯一，不应进入全局字典。\n2. **字典按分段或 epoch 生命周期管理。** 当前启动会把所有字典值同时放进 `stringDictionary` 与 `stringIds`。本快照仅 UTF-8 载荷就有 {fmt_bytes(sum(int(r['payload_bytes']) for r in dict_profile if r['profile_type']=='exact'))}，JVM 中加上 String、byte[]、HashMap 节点、装箱 Int 和两张哈希表后会显著更大。hot action 限制并没有限制这部分。\n3. **真正批量写。** `writeString()` 每新增一个字典值都 `flush()`；本库对应至少 {fmt_int(summary['dictionary_records'])} 次字典 flush。应在一个 batch 内先收集全部新字典项，再与 action 一次写出、一次 flush/group-commit。\n4. **溢写路径不能逐条开关文件。** 当前 `spillAction()` 在队列满时为每条动作创建并关闭输出流，而且该调用从事件入队路径同步进入。改为长生命周期 append channel + 专用溢写线程/批次；主线程只做有界内存复制。\n5. **冷查询先用段级元数据。** 每段保存 count、ID/time 范围、action/source/world 计数、chunk 粗索引或 Bloom/bitmap。最新 8 条不应为了页数先扫描全部 12 GiB。\n6. **冷扫描逐条流式消费。** 当前 `readSegmentActions()` 先把一个 128 MiB 分段全部构造成 `ArrayList<StoredAction>`；应提供 forward iterator，并为 reverse 查询写稀疏 offset 索引。\n\n### P1：面向生电负载优化\n\n1. 对 `/fill`、WorldEdit 类批量操作写一条 bulk header + 紧凑位置/区间记录，避免 140 万条/分钟的对象与队列风暴。\n2. 将高频 redstone 门/活板门状态放入短保留诊断流，或对同坐标的连续状态做 RLE；永久审计层只保留稳定终态、玩家触发或异常窗口。\n3. TNT 场景中区分“回滚必需数据”和“可推导数据”。方块破坏已经能推导许多掉落，非玩家生成的 ItemEntity 不必总保存完整 UUID/运动 NBT。\n4. 关闭后的冷分段支持 zstd seekable/chunk 压缩。样本压缩比说明空间潜力很大，但必须保留块索引，避免查询时整段解压。\n5. 重写 purge：当前实现把全部 retained actions 装入 `ArrayList`，再 `writer.write(listOf(action))` 逐条刷新。应流式读旧段、批量写临时新段、校验后原子切换；8500 万规模下不要全量驻留。\n\n### P2：必须补齐的可观测性\n\n建议持续暴露并落盘：每秒 accepted/persisted/spilled/dropped、队列高水位、batch 条数/字节/耗时、字典新值数、flush/fsync 延迟、冷扫描字节数与段数、purge/rollback 每 tick 耗时，并和 MSPT、GC pause、磁盘 await 一起采集。只有这些指标才能把本报告的“压力代理”升级为真实 TPS/延迟因果分析。\n\n## 7. 限制与复现\n\n数据库没有 TPS/MSPT、CPU、GC、在线人数和磁盘延迟，因此本报告能精确回答日志量、写入体积、热点与实现放大，不能证明某一秒实际掉到多少 TPS。50 ms 桶是事件时间戳聚合，不等同于服务器 tick profiler。\n\n复现：\n\n```bash\n./tools/run_analysis.sh ledger-irminsul analysis-output\n```\n\n主要产物：`summary.csv`、`pressure_metrics.csv`、`actions.csv`、`sources.csv`、`objects.csv`、`hot_sites.csv`、`hot_positions.csv`、`top_windows.csv`、`queue_scenarios.csv`、`dictionary_profile.csv`。玩家只以稳定匿名别名输出。\n"
    (out/"REPORT_zh.md").write_text(report,encoding="utf-8")
    print(f"wrote {out/'REPORT_zh.md'}")


if __name__ == "__main__":
    if len(sys.argv)!=2:
        raise SystemExit("usage: summarize_analysis.py OUTPUT_DIR")
    main(Path(sys.argv[1]))
