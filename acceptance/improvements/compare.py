"""Rerun the frozen path and repair tasks with a new binary, without changing the sealed artifacts."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
inputs = root / "acceptance/phase8/inputs"
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
tool = args.tool.resolve()
cases = json.loads((inputs / "truth.json").read_text(encoding="utf8"))
modes = json.loads((inputs.parent / "manifest.json").read_text(encoding="utf8"))["configs"]
paths, repairs = [], []
compiler = shutil.which("g++")
if not compiler:
    raise SystemExit("g++ required for independent replay")

with tempfile.TemporaryDirectory() as work:
    tmp = Path(work)
    sources = [inputs / (suite + ".cpp") for suite in ("paths", "repairs")]
    db = [dict(directory=str(inputs), file=str(s), arguments=[compiler, "-std=c++17", "-c", str(s)]) for s in sources]
    (tmp / "compile_commands.json").write_text(json.dumps(db), encoding="utf8")
    for mask in range(8):
        subprocess.run([compiler, "-std=c++17", "-DNATIVE", f"-DMASK={mask}", sources[1], "-o", tmp / f"native{mask}"], check=True)
    for c in cases:
        if c["suite"] not in ("paths", "repairs"):
            continue
        name = c["entry"]
        cmd = [tool, "-p", tmp, "--entry", name, "--format", "json"]
        if c["suite"] == "paths":
            row = dict(entry=name, positive=c["positive"])
            for label, switches in (("off", ["--no-conflict-learning","--no-model-reuse"]), ("cores_only",["--no-model-reuse"]), ("on", [])):
                d = json.loads(subprocess.check_output([*cmd, *modes["B2"], *switches, sources[0]], timeout=90))
                hits = [g for g in d["diagnostics"] if g["ownership"] == "retained"]
                assert d["analysis_status"] == "complete" and d["boundary_reached"] and bool(hits) == c["positive"], name
                for hit in hits:
                    x, y = (hit["witness"][key] for key in ("x","y"))
                    assert 0 <= x < 8 and 0 <= y < 8 and c["native_exit_bits_x_major"][8*x+y], name
                row[label] = d["solver_profile"]["path_queries"]
                if label == "on":
                    row["reused_sat"] = d["smt_statistics"]["reused_sat"]
                    row["pruned_by_core"] = d["smt_statistics"]["pruned_by_core"]
            paths.append(row)
            continue
        def observe(mask, drop):
            return list(map(int, subprocess.check_output([tmp/f"native{mask}", name, str(int(drop))], timeout=8).split()))[:2]
        def mask_of(fields):
            return sum(1 << "abc".index(f.split("::")[-1]) for f in fields)
        cmd += [*modes["B5"], "--repair-cost", inputs / (name + ".costs"), "--behavior-contracts", inputs/"business.rules", sources[1]]
        with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf8") as proc:
            report = None
            for line in proc.stdout:
                d = json.loads(line)
                if d.get("type") != "replay_request":
                    report = d
                    continue
                failure = d["counterexample"]
                mask = mask_of(d["fields"])
                drop = failure["witness"]["drop"]
                before, after = observe(mask, drop)
                assert [before, after] == c["oracle"][str(mask)]["observations"][int(drop)]
                kind = failure["kind"]
                if kind == "live_before":
                    confirmed = failure["contract"] == c["rule"].split()[0] and not before & (1 << c["target"])
                elif kind == "release_by":
                    confirmed = bool(after & (1 << (int(failure["detail"].split()[1]) - 1)))
                else:
                    confirmed = kind == "residual_cycle" and bool(after)
                proc.stdin.write("C" if confirmed else "U")
                proc.stdin.flush()
            assert proc.wait(timeout=90) == 0 and report
        s = report["cegis"]
        if c["best"] is None:
            assert s["status"] == "NO_REPAIR_IN_CURRENT_SPACE", (name,s)
        else:
            assert s["status"] == "VERIFIED_WITHIN_BOUNDS", (name,s)
            mask = mask_of(s["iterations"][-1]["fields"])
            oracle = c["oracle"][str(mask)]
            assert oracle["feasible"] and oracle["cost"] == c["best"] == s["minimum_verified_cost"]
            assert [observe(mask, drop) for drop in (False,True)] == oracle["observations"]
        repairs.append(dict(entry=name, status=s["status"], cost=s["minimum_verified_cost"]))
assert len(paths) == 36 and len(repairs) == 30
summary = dict(path_correct=len(paths), queries_off=sum(r["off"] for r in paths), queries_cores_only=sum(r["cores_only"] for r in paths), queries_on=sum(r["on"] for r in paths),
               verified=sum(r["status"]=="VERIFIED_WITHIN_BOUNDS" for r in repairs), no_solution=sum(r["cost"] is None for r in repairs))
assert summary["verified"] == 26 and summary["no_solution"] == 4
args.output.write_text(json.dumps(dict(binary=hashlib.sha256(tool.read_bytes()).hexdigest(),summary=summary,paths=paths,repairs=repairs),indent=2)+"\n",encoding="utf8")
print(summary)
