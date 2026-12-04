"""Paired SCC-level comparison. Run with analyzer path and output JSON path."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("output", type=Path)
args = parser.parse_args()
oracle = json.loads((here / "b_oracle.json").read_text(encoding="utf-8-sig"))
sources = [here.parent / "examples/field_usage.cpp", here / "b_cases.cpp"]
rows = []
with tempfile.TemporaryDirectory() as directory:
    db = [{"directory": str(s.parent), "file": str(s),
           "arguments": [shutil.which("g++") or "clang++", "-std=c++17", "-c", str(s)]}
          for s in sources]
    Path(directory, "compile_commands.json").write_text(json.dumps(db), encoding="utf-8")
    for src in sources:
        for entry, truth in oracle[src.name].items():
            out = subprocess.check_output([str(args.tool.resolve()), "-p", directory,
                "--entry", entry, "--format", "json", str(src)])
            component, = json.loads(out)["diagnostics"]
            candidates = component["candidates"]
            names = [c["field"] for c in candidates]
            if set(names) != set(truth) or len(names) != len(truth):
                raise ValueError((entry, names, truth))
            rows.append(dict(entry=entry, truth=truth,
                candidates=[{key: c[key] for key in ("field","rank","coverage",
                            "ownership_class","recommend_weak_ptr")} for c in candidates],
                A=[c["field"] for c in candidates if c["coverage"] == "all"],
                B=[c["field"] for c in candidates if c["recommend_weak_ptr"]]))

def score(group, method):
    feasible = top1 = top3 = covered = missed = nohit = safe = unsafe = unknown = 0
    for row in group:
        picks, truth = row[method], row["truth"]
        hits = [truth[p] == "safe" for p in picks]
        feasible += "safe" in truth.values()
        covered += bool(picks)
        top1 += any(hits[:1])
        top3 += any(hits[:3])
        missed += "safe" in truth.values() and not picks
        nohit += "safe" in truth.values() and not any(hits)
        safe += sum(hits)
        unsafe += sum(truth[p] == "unsafe" for p in picks)
        unknown += sum(truth[p] == "unknown" for p in picks)
    return dict(top1=[top1, feasible], top3=[top3, feasible], coverage=[covered, len(group)],
                wrong=[unsafe, safe+unsafe], abstained_feasible=[missed, feasible],
                no_correct_fix=[nohit, feasible], recommended_unknown=unknown)

summary = {method: score(rows, method) for method in ("A","B")}
args.output.write_text(json.dumps(dict(summary=summary, runs=rows), indent=2)+"\n", encoding="utf-8")
print(json.dumps(summary))
