"""Summarize the sealed single-factor scan and ablation timings, retaining all cutoffs."""
import gzip
import json
from collections import Counter, defaultdict
from math import ceil
from statistics import median
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

from freeze import HERE, verify, write


def measured(name, expected):
    with gzip.open(HERE/(name+".jsonl.gz"),"rt",encoding="utf8") as stream:
        rows = [json.loads(line) for line in stream]
    assert len(rows)==expected and Counter(r["rep"] for r in rows)=={i:expected//6 for i in range(6)}
    return [r for r in rows if r["rep"]>0]


def stats(rows):
    wall = sorted(r["wall_ms"] for r in rows)
    memory = [r["peak_bytes"]/1048576 for r in rows]
    cut = Counter(r["reason"] or r["execution"] for r in rows if r["cell"].startswith("U"))
    status = Counter(r["execution"] for r in rows)
    outcomes = defaultdict(set)
    for r in rows:
        outcomes[r["entry"]].add((r["cell"], r["repair"]))
    return dict(runs=len(rows), entries=len(outcomes), decided=sum(not r["cell"].startswith("U") for r in rows),
                correct=sum(r["cell"] in ("TP","TN") for r in rows), reasons=dict(cut), execution=dict(status),
                median_ms=round(median(wall),2), p95_ms=round(wall[ceil(.95*len(wall))-1],2),
                median_mib=round(median(memory),2), max_mib=round(max(memory),2),
                median_states=median(r["states"] for r in rows), median_predicates=median(r["predicates"] for r in rows),
                median_queries=median(r["solver_queries"] for r in rows), median_solver_ms=round(median(r["solver_us"] for r in rows)/1000,3),
                candidate_rounds=sum(r["candidates"] for r in rows), verifications=sum(r["verifications"] for r in rows),
                repair_status=dict(Counter(r["repair"] for r in rows if r["repair"])),
                unstable=[k for k,v in outcomes.items() if len(v)>1],
                tool_errors=status["tool_error"], watchdogs=status["watchdog"],
                limited_entries=sorted({r["entry"] for r in rows if r["cell"].startswith("U")}))


def main():
    m=verify()
    timing=measured("performance",1116)
    scan=measured("budgets",504)
    modes={k:stats([r for r in timing if r["mode"]==k]) for k in m["configs"]}
    grid={}
    for k,values in m["grid"].items():
        grid[k]={}
        for value in values:
            key=("default",0) if value==m["defaults"][k] else (k,value)
            group=[r for r in scan if (r["sweep"],r["value"])==key]
            assert len(group)==30
            grid[k][value]=stats(group)
    per_entry={}
    for r in timing:
        per_entry.setdefault((r["mode"],r["entry"]),[]).append(r)
    write(HERE/"timing-summary.json",dict(modes=modes,grid=grid,by_entry=[
        dict(mode=k,entry=e,summary=stats(rows)) for (k,e),rows in per_entry.items()]))
    lines=["# 第八阶段性能与单因素扫描", "",
           "同机顺序启动分析器，每个入口预热 1 次，正式 5 次，轮换模式或参数顺序。耗时从进程启动至退出，含 Clang 前端及需要的原生反馈；峰值内存为 Windows 记录的分析器进程工作集，不含子进程。不同模式会改变探索或验证工作量。最终两组计时在上游构建、CTest 和原生复核结束后串行重跑。数值用于本机同配置对照。", "",
           "## 30 个压力入口和 1 个修复入口", "",
           "每行 31 × 5 = 155 次正式执行。P95 用向上取整的最近秩。状态、谓词、求解调用和求解耗时取逐次中位数；候选轮与变体验证取总次数。求解调用计入路径可行性和优化。可判定指原版检测完成且达到边界，修复状态单独计数。", "",
           "|模式|可判定/155|耗时中位/P95 ms|工作集中位/最大 MiB|状态/谓词/求解次数中位|求解中位 ms|候选轮/变体验证|watchdog/工具错误|",
           "|---|---:|---:|---:|---:|---:|---:|---:|"]
    for k,s in modes.items():
        lines.append(f"|{k}|{s['decided']}/155|{s['median_ms']} / {s['p95_ms']}|{s['median_mib']} / {s['max_mib']}|{s['median_states']:g} / {s['median_predicates']:g} / {s['median_queries']:g}|{s['median_solver_ms']}|{s['candidate_rounds']} / {s['verifications']}|{s['watchdogs']} / {s['tool_errors']}|")
    lines.extend(["","|模式|原版检测未决原因（次数）|修复终态（次数）|","|---|---|---|"])
    def counts(d):
        return "、".join(f"{k} ({v})" for k,v in d.items()) or "无"
    for k,s in modes.items():
        lines.append(f"|{k}|{counts(s['reasons'])}|{counts(s['repair_status'])}|")
    lines.extend(["","## 单因素扫描","",
                  "固定入口为 depth_12、loop_6、branch_6、scc_9（B2），fields_5 和 edit_00_0（B5）。每档 6 × 5 = 30 次。默认档在五栏复用同一批观测；18 个展示档对应 14 个实际配置。图及表包含内部截断和外层超时所消耗的时间。","","![五种预算的可判定率和耗时](budget-scan.png)","",
                  "|参数|取值|检测可判定/30|B5 已验证/10|耗时中位/P95 ms|未决入口|未决原因（次数）|外层超时/工具错误|",
                  "|---|---:|---:|---:|---:|---|---|---:|"])
    for k,levels in grid.items():
        for v,s in levels.items():
            lines.append(f"|{k}|{v}{'（默认）' if v==m['defaults'][k] else ''}|{s['decided']}/30|{s['repair_status'].get('VERIFIED_WITHIN_BOUNDS',0)}/10|{s['median_ms']} / {s['p95_ms']}|{', '.join(s['limited_entries']) or '无'}|{counts(s['reasons'])}|{s['watchdogs']} / {s['tool_errors']}|")
    lines.extend(["","未决原因取分析器给出的主要原因。按入口的状态、耗时、RSS、求解与变体验证计数见机器可读汇总。默认预算在小型案例上表现相同的参数档，对更大程序的效果仍待测量。[逐入口汇总](timing-summary.json) · [全部性能测量](performance.jsonl.gz) · [全部预算测量](budgets.jsonl.gz)",""])
    (HERE/"性能与预算.md").write_text("\n".join(lines),encoding="utf8")
    fig,axes=plt.subplots(2,5,figsize=(12.8,4.7),sharey="row",layout="constrained")
    titles=["Call depth","Loop iterations","Explored states","Solver timeout (ms)","Entry timeout (s)"]
    for i,((k,levels),title) in enumerate(zip(grid.items(),titles)):
        x=list(range(len(levels)))
        for row,metric,color in [(0,"decided","#176865"),(1,"median_ms","#935424")]:
            ax=axes[row,i]
            y=[v[metric]*(100/30 if row==0 else 1) for v in levels.values()]
            ax.plot(x,y,color=color,marker="o",linewidth=1.6)
            ax.axvline(list(levels).index(m["defaults"][k]),alpha=.35,color="grey",linestyle="--")
            ax.set_xticks(x,labels=[str(v//1000)+"k" if k=="max_states" and v>=1000 else str(v) for v in levels])
            ax.grid(axis="y",alpha=.22)
        axes[0,i].set_title(title,fontsize=10)
    axes[0,0].set(ylim=(0,105),ylabel="Decided runs (%)")
    axes[1,0].set_ylabel("Median wall time (ms)")
    fig.savefig(HERE/"budget-scan.png",dpi=140)
    plt.close(fig)


if __name__=="__main__":
    main()
