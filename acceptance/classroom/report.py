"""Recalculate P1 evidence from the archive, or compare a fresh Linux run."""
import argparse
import csv
import hashlib
import io
import itertools
import json
from pathlib import Path
import statistics
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
MODES = ("off", "cores", "both")
LEAK = "LeakSanitizer: detected memory leaks"


def read(path):
    return json.loads(path.read_bytes())


def check(ok, msg):
    if not ok:
        raise ValueError(msg)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def benchmark(folder, binary):
    env = read(folder/"env.json")
    check(env["sha256"] == binary and env["script"] == sha((HERE/"bench.py").read_text().encode()), "version")
    sanity = read(folder/"sanity.json")
    check("warning:" in sanity["csa"] and "leak" in sanity["csa"].lower()
          and sanity["lsan"]["exit"] == 23 and LEAK in sanity["lsan"]["report"], "control")
    rows = read(folder/"comparison.json")
    clang = read(folder/"clang-lsan.json")
    check(len(rows) == len(clang) == len({r["case"] for r in rows}) == 14, "case coverage")
    truth = []
    predictions = {k: [] for k in ["spcycle","csa","gcc","clang_false","clang"]}
    inputs = []
    for row, detail in zip(rows, clang):
        name = row["case"]
        raw = read(folder/(name+".json"))
        check((folder/(name+".cpp")).read_bytes().replace(b"\r\n", b"\n") ==
              (HERE/"results"/(name+".cpp")).read_bytes().replace(b"\r\n", b"\n"), name)
        check(row == raw["row"] == {k: detail[k] for k in row}, name)
        alive = row["alive"]
        check(len(alive)==2 and all(0 <= i <= 3 for i in alive) and row["positive"] == any(alive), name)
        truth.append(any(alive))
        d = raw["analysis"]
        check(d["analysis_status"]=="complete" and d["boundary_reached"] and not d["cutoffs"], name)
        witnesses = [g["witness"]["flag"] for g in d["diagnostics"] if g["ownership"] == "retained"]
        check(row["spcycle"] == bool(witnesses) and all(isinstance(w,bool) and alive[int(w)] for w in witnesses), name)
        check(row["csa_warnings"] == raw["clang"].count("warning:"), name)
        predictions["spcycle"].append(bool(witnesses))
        predictions["csa"].append(bool(row["csa_warnings"]))
        detected = {}
        for key, reports, log in [("gcc",raw["lsan"],"report"),("clang",detail["clang_lsan"],"stderr")]:
            bits = [LEAK in r[log] for r in reports]
            check(len(bits)==2 and [r["exit"] for r in reports] == [23*int(b) for b in bits], name)
            check(bits == (row["lsan"] if key=="gcc" else [r["detected"] for r in reports]), name)
            predictions[key].append(any(bits))
            detected[key] = bits
        predictions["clang_false"].append(detected["clang"][0])
        inputs.append(dict(case=name,alive=alive,witnesses=witnesses,**detected))

    def score(pred):
        pairs = list(zip(truth,pred))
        return dict(tp=pairs.count((True,True)), fp=pairs.count((False,True)),
                    fn=pairs.count((True,False)), tn=pairs.count((False,False)))

    summary = dict(positive=sum(truth), positive_runs=sum(bool(i) for r in inputs for i in r["alive"]),
                   scores={k:score(p) for k,p in predictions.items()}, cases=inputs)
    data = read(folder/"scale.json")
    index = {(r["n"],r["mode"],r["trial"]):r for r in data}
    check(len(data)==len(index)==81, "scale coverage")
    medians = []
    for n,mode in itertools.product(range(1,10),MODES):
        sample = [index[n,mode,k] for k in range(3)]
        check(all(v["hit"] is True and not v["cutoffs"] and not v["reason"] for v in sample), (n,mode))
        check(len({(v["states"],v["queries"]) for v in sample})==1, "unstable search")
        medians.append(dict(n=n,mode=mode,**{k:statistics.median(v[k] for v in sample)
                            for k in ("states","queries","ms","solver_us")}))
    return summary, medians


def history(path, binary):
    native = read(path/"native.json")
    mapped = read(path/"mapped.json")
    check(native["tool"]==binary and native["blobs"]==mapped["blobs"] and
          mapped["commit_url"].endswith(native["commit"]), "upstream pins")
    check(native["native"]["before"]==[[2,1,1,1]]*2 and
          native["native"]["after"]==mapped["native"]==[[2,1,0,0]]*2, "header replay")
    for name in ("before","after"):
        d = read(path/(name+".json"))
        check(d["analysis_status"]=="inconclusive" and "unsupported constructed base class" in d["limitation"], name)
    d = read(path/"projection.json")
    a,b = d["cegis"]["iterations"]
    check(a["fields"]==["TreeNode::child"] and a["blocked"] and a["verification"]["status"]=="REJECTED"
          and b["fields"]==[mapped["field"]]==["TreeNode::parent"] and a["cost"]==b["cost"]==1
          and d["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS", "field selection")
    receipt = d["native_replays"][0]
    check(receipt["verdict"]=="confirmed" and receipt["observation"]==dict(original=[1,1,1],edit=[0,0,0]),
          "counterexample replay")
    post = read(path/"post.json")
    check(post["analysis_status"]=="complete" and not post["diagnostics"]
          and read(path/"replay.json")==dict(original=[1,1,1],selected=[1,0,0]), "post-edit")
    return mapped


def lifetime(file):
    data = read(file)
    prefix = (ROOT/"tests/variant_cases.cpp").read_text().split("int guard_observer(",1)[0]
    check(data["prefix_sha256"]==sha(prefix.encode()), "required_live source")
    runs = json.loads((ROOT/"demo/index.html").read_text(encoding="utf8").split(
        '<script id="evidence" type="application/json">')[1].split('</script>')[0])["runs"]
    rows = []
    for r in data["rows"]:
        demo = runs[r["edit"]][str(int(r["drop"]))]
        check((r["live"],r["value"],r["destroyed"]) == (demo["atCheck"],demo["result"],demo["destroyed"])
              and r["leak"]==(LEAK in r["stderr"])==(r["edit"]=="original")
              and r["exit"]==23*int(r["leak"]), "checkpoint")
        rows.append({k:v for k,v in r.items() if k!="stderr"})
    check([(r["edit"],r["drop"]) for r in rows]==list(itertools.product(("original","a","b"),(False,True))), "six runs")
    return rows


def boundary(path,binary):
    data = read(path/"boundary.json")
    a,b = data["rows"]
    check(data["binary"]==binary and a["n"]==10 and a["status"]=="complete" and a["boundary"]
          and a["states"]==8187 and not a["cutoffs"] and a["diagnostics"]==512, "n=10")
    check(b["n"]==11 and b["status"]=="inconclusive" and b["cutoffs"]==["max_states"]
          and b["states"]==10000 and not b["boundary"], "n=11")
    return data["rows"]

def plot(values):
    lines = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1180 425" width="1180" height="425">',
             '<title>spcycle · 独立布尔条件数与探索开销</title>',
             '<rect width="1180" height="425" fill="white"/>',
             '<g font-family="Microsoft YaHei, Noto Sans CJK SC, sans-serif" font-size="15" fill="#102d42">']
    colors = ["#a43b19","#57739d","#006d63"]
    def label(x,y,s,extra=""):
        lines.append(f'<text x="{x}" y="{y}" {extra}>{s}</text>')
    label(25,38,"独立条件增加时，减少查询仍无法避免路径增长",'font-size="23" font-weight="bold"')
    for i, legend in enumerate(["关闭两项","仅冲突学习","再加模型复用"]):
        x = 688+i*145
        lines.append(f'<circle cx="{x}" cy="32" r="5" fill="{colors[i]}"/>')
        label(x+13,38,legend)
    for j,(key,title,cap) in enumerate([("states","探索状态数",4200),("queries","路径求解查询数",3200),("ms","端到端时间（毫秒）",4200)]):
        left = 74+387*j
        label(left,91,title,'font-size="19" font-weight="bold"')
        for k in range(5):
            y = 324-50*k
            lines.append(f'<path d="M{left} {y}h294" stroke="#c9d9dd"/>')
            label(left-9,y+5,cap*k//4,'text-anchor="end"')
        for k in range(9):
            label(left+36*k,348,k+1,'text-anchor="middle"')
        for i,mode in enumerate(MODES):
            points = [(left+36*(v["n"]-1),round(324-200*v[key]/cap,2)) for v in values if v["mode"]==mode]
            coords = " ".join(f"{x},{y}" for x,y in points)
            lines.append(f'<polyline points="{coords}" stroke="{colors[i]}" stroke-width="{5-1.5*i}" fill="none"/>')
            for x,y in points:
                lines.append(f'<circle cx="{x}" cy="{y}" r="{5-i*1.5}" fill="{colors[i]}"/>')
    label(25,397,"横轴为独立布尔量 n，每个条件判断两次。首轮各配置取 3 次中位数。状态数完全重合，查询和时间部分重合。")
    return "\n".join(lines+["</g></svg>",""])


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    action = cli.add_mutually_exclusive_group()
    action.add_argument("--write",action="store_true",help="regenerate summary files from the archive")
    action.add_argument("--compare",type=Path,help="folder with results/, limit/, history/ and lifetime.json")
    args = cli.parse_args()
    freeze = HERE.parent/"m3-fourth"
    binary = read(freeze/"freeze.json")["binary"]
    with zipfile.ZipFile(freeze/"frozen-linux.zip") as z:
        check(sha(z.read("spcycle"))==binary, "frozen binary")
    summary, first = benchmark(HERE/"results",binary)
    with zipfile.ZipFile(HERE/"repeat.zip") as z:
        second, repeat = benchmark(zipfile.Path(z),binary)
    mapped = history(HERE/"history",binary)
    live = lifetime(HERE/"lifetime.json")
    limits = boundary(HERE/"limit",binary)

    def stable(a,b):
        return [[(r[k]) for k in ("n","mode","states","queries")] for r in a] == [
                [r[k] for k in ("n","mode","states","queries")] for r in b]

    check(second==summary and stable(first,repeat), "repeat disagreement")
    buf = io.StringIO()
    writer = csv.DictWriter(buf,fieldnames=["run",*first[0]],lineterminator="\n")
    writer.writeheader()
    for name,data in [("first",first),("repeat",repeat)]:
        writer.writerows(dict(run=name,**r) for r in data)
    metrics = dict(binary=binary,**summary,lifetime=live,limit=limits,mapped=mapped)
    for name,content in [("metrics.json",json.dumps(metrics,indent=2)+"\n"),
                         ("scale.csv",buf.getvalue()),("scale.svg",plot(first))]:
        if args.write:
            (HERE/name).write_bytes(content.encode())
        else:
            check((HERE/name).read_text(encoding="utf8")==content, "stale "+name)
    if args.compare:
        root = args.compare
        current, values = benchmark(root/"results",binary)
        check(current==summary and stable(first,values), "comparison differs")
        check(history(root/"history",binary)==mapped and lifetime(root/"lifetime.json")==live,"replay differs")
        boundary(root/"limit",binary)
        print("Fresh run matches archived outcomes and search counts. Timings may vary.")
    print(summary["scores"])
    print("PASS: 14 cases x 2 inputs, 2 x 81 measurements, 2 limits, 6 checkpoint runs, historical replay")


if __name__ == "__main__":
    main()
