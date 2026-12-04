"""Print the acceptance tables from a complete benchmark JSONL."""
import json
from pathlib import Path
from statistics import median
import sys


def table(head, data):
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for row in data:
        print("| " + " | ".join(map(str, row)) + " |")
    print()


def rate(n, d):
    return f"{100*n/d:.1f}%" if d else "—"


def score(rows, strong_only=False):
    tp = fp = fn = strong = possible = 0
    for row in rows:
        expected = set(row["expected"])
        found = row["observed"]
        pred = {ring for ring, level in found.items() if not strong_only or level == "strong"}
        tp += len(expected & pred)
        fp += len(pred - expected)
        fn += len(expected - pred)
        strong += sum(x == "strong" for x in found.values())
        possible += sum(x == "possible" for x in found.values())
    return tp, fp, fn, rate(tp, tp+fp), rate(tp, tp+fn), strong, possible


def main():
    env, *samples = [json.loads(line) for line in Path(sys.argv[1]).read_text().splitlines()]
    # Archived measurements used call-string length; keep their tables readable.
    historical = "k" in samples[0]
    dimension = "k" if historical else "max_call_depth"
    counter = "contexts" if historical else "peak_depth"
    counter_label = "辅助函数上下文总数" if historical else "各入口峰值栈深之和"
    settings = sorted({r[dimension] for r in samples})
    entries = {r["entry"] for r in samples}
    assert len(samples) == len(entries)*len(settings)*3
    for entry in entries:
        for max_call_depth in settings:
            rows = [r for r in samples if (r["entry"], r[dimension]) == (entry,max_call_depth)]
            assert {r["trial"] for r in rows} == {0,1,2}
            assert all((r["status"], r.get("observed")) == (rows[0]["status"], rows[0].get("observed")) for r in rows)
    common = entries - {r["entry"] for r in samples if r["status"] != "ok"}
    stable = [r for r in samples if r["trial"] == 0 and r["entry"] in common]
    print("# 题目 A 实测数据\n")
    print(f"共 {len(entries)} 个入口、{len(samples)} 次运行。精度对照采用共同完成的 {len(common)} 个入口。\n")
    print("## 精度\n")
    accuracy, performance, groups, errors = [], [], [], []
    for max_call_depth in settings:
        subset = [r for r in stable if r[dimension] == max_call_depth]
        tp,fp,fn,p,r,definite,possible = score(subset)
        strict = score(subset, True)
        accuracy.append([max_call_depth,definite,possible,tp,fp,fn,p,r,*strict[3:5]])
        all_runs = [r for r in samples if r[dimension] == max_call_depth]
        durations = [sum(r["seconds"] for r in all_runs if r["trial"] == t and r["entry"] in common) for t in range(3)]
        performance.append([max_call_depth,f"{sum(r['status']=='ok' for r in all_runs)//3}/{len(entries)}",
                            sum(r["status"]=="timeout" for r in all_runs),
                            f"{median(durations):.3f}",f"{max(r['peak_bytes'] for r in all_runs if r['entry'] in common)/2**20:.2f}",
                            sum(r[counter] for r in subset),sum(r["objects"] for r in subset)])
        for group in dict.fromkeys(r["group"] for r in samples):
            g = [r for r in subset if r["group"] == group]
            all_g = [r for r in all_runs if r["group"] == group and r["trial"]==0]
            groups.append([group,max_call_depth,len(g),len(all_g),*score(g)[:3]])
        for row in subset:
            found, truth = set(row["observed"]), set(row["expected"])
            if found != truth:
                errors.append([max_call_depth,row["entry"],"; ".join(sorted(found-truth)) or "—",
                               "; ".join(sorted(truth-found)) or "—", ", ".join(row["reasons"])])
    table([dimension,"确定环","可能环","TP","FP","FN","精确率","召回率","仅确定精确率","仅确定召回率"],accuracy)
    print("## 性能与完成率\n")
    table([dimension,"完成入口","超时次数","共同集整轮耗时中位数（秒）","共同集最大峰值工作集（MiB）",counter_label,"堆组总数"],performance)
    print("## 各组结果\n")
    table(["组别","max_call_depth","共同集","总入口","TP","FP","FN"],groups)
    print("## 与真值不符的字段环\n")
    table([dimension,"入口","额外报告","遗漏","诊断原因"],errors)
    print("## 未完成入口\n")
    table([dimension,"入口","原因"],[(r[dimension],r["entry"],r["stderr"]) for r in samples if r["trial"]==0 and r["status"]!="ok"])


if __name__ == "__main__":
    main()
