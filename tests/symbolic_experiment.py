"""Symbolic CLI experiment. Verdict counts refer to rootless cycles at entry exit."""
import argparse
import hashlib
import json
import shutil
import subprocess
import tempfile
from pathlib import Path
from time import perf_counter

parser = argparse.ArgumentParser()
parser.add_argument("tool", type=Path)
parser.add_argument("--constraint-engine", choices=("interval","smt"), default="interval")
parser.add_argument("--output", type=Path)
parser.add_argument("--repair",choices=["maxsmt","maxsmt-cegis"],help="also record joint structural optimization")
parser.add_argument("--verify-repair", action="store_true")
parser.add_argument("--repair-scope",choices=["retained","all"])
parser.add_argument("--legacy", action="store_true", help="also replay 32 frozen entry-level labels")
args = parser.parse_args()
if args.repair_scope and not args.repair:
    parser.error("--repair-scope requires --repair")
root = Path(__file__).resolve().parents[1]
cases = {"two_allocations":False, "two_allocations_ring":True, "rolling_chain":False,
         "last_self":True, "different_returns":False, "alias_guard":True,
         "impossible_alias":False, "incompatible_guards":False, "compatible_guards":True,
         "clear_before_exit":False, "escapes":None, "integer_guard":True,"impossible_range":False,"narrow_range":True,"nonlinear":None}
suite = [(root/"examples/symbolic_cases.cpp", cases)]
if args.legacy:
    old = {}
    for line in (root/"acceptance/oracle.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            _,entry,*rings = line.split()
            old[entry] = rings != ["-"]
    suite.append((root/"examples/cycles.cpp",old))

rows = []
with tempfile.TemporaryDirectory() as tmp:
    db = [dict(directory=str(src.parent),file=str(src),
               arguments=[shutil.which("g++") or "clang++","-std=c++17","-c",str(src)]) for src,_ in suite]
    Path(tmp,"compile_commands.json").write_text(json.dumps(db))
    def run(src,entry,budget):
        cmd = [str(args.tool.resolve()),"-p",tmp,"--entry",entry,
               "--format","json","--constraint-engine",args.constraint_engine,"--max-states",str(budget),str(src)]
        if args.verify_repair: cmd.insert(1,"--verify-repair")
        if args.repair: cmd[1:1]=["--repair",args.repair]
        if args.repair_scope: cmd[1:1]=["--repair-scope",args.repair_scope]
        start = perf_counter()
        proc = subprocess.run(cmd,capture_output=True,text=True,encoding="utf-8",timeout=90)
        elapsed = round(1000*(perf_counter()-start),1)
        assert proc.returncode == 0, (entry, proc.stderr)
        d = json.loads(proc.stdout)
        assert d["engine"] == "symbolic", d
        assert d["constraint_backend"] == args.constraint_engine
        partial = bool(proc.returncode or d.get("analysis_status")=="inconclusive" or d.get("degradations") or not d.get("boundary_reached"))
        cycles = [c for c in d.get("diagnostics",[]) if c["ownership"]=="retained"]
        cycles=[{key:c[key] for key in ("confidence","boundary_line","conditions","objects","edges","witness","smt_conditions")} for c in cycles]
        return dict(entry=entry, backend=args.constraint_engine, smt_statistics=d["smt_statistics"], joint_repair=d["joint_repair"], repair_verification=d.get("repair_verification"), cegis=d.get("cegis"), undefined_behavior=d.get("undefined_behavior",[]), lifetime_snapshots=d["lifetime_snapshots"], recovery_contracts=d["recovery_contracts"], release_boundaries=d["release_boundaries"], limits=d["limits"],peak_call_depth=d["peak_call_depth"],engine="symbolic",budget=budget,ms=elapsed,states=d.get("explored_states"), queries=d.get("predicate_queries"),
                    verdict="unknown" if partial else "cycle" if cycles else "clear",
                    reason=d.get("limitation") or proc.stderr.strip() or ("opaque effects" if d.get("degradations") else None), cycles=cycles)
    for src,labels in suite:
        for entry,truth in labels.items():
            row=run(src,entry,10000)
            row.update(truth=truth,suite=src.stem)
            rows.append(row)
            if src.stem=="symbolic_cases":
                assert row["verdict"]==({True:"cycle",False:"clear",None:"unknown"}[truth]),row
                if entry=="nonlinear" and args.constraint_engine=="smt":
                    assert any(u["reason"]=="signed_mul_overflow" for u in row["undefined_behavior"]),row
                    assert any(3 < c["witness"]["n"]**2 <= 2**31-1 for c in row["cycles"]),row
                if entry=="narrow_range":
                    if args.constraint_engine == "smt":
                        assert row["cycles"][0]["witness"]["n"] in (4, 6)
                    else:
                        cond, = row["cycles"][0]["conditions"]
                        assert cond["ranges"]==[[4,4],[6,6]] and cond["example_value"]==4
                for cycle in row["cycles"]:
                    ids=[o["instance"] for o in cycle["objects"]]
                    assert len(set(ids))==len(ids) and min(ids)>0
            elif entry=="opaque_escape":
                assert row["verdict"]=="unknown",row
            else:
                assert row["verdict"]==("cycle" if truth else "clear"),row
    limited=run(suite[0][0],"rolling_chain",3)
    assert limited["verdict"]=="unknown" and limited["reason"]=="max_states",limited
summary=[]
for src,_ in suite:
    group=[r for r in rows if r["suite"]==src.stem]
    counts=dict(TP=0,TN=0,FP=0,FN=0,unknown=0)
    for r in group:
        if r["verdict"]=="unknown" or r["truth"] is None: counts["unknown"]+=1
        else:
            pos=r["verdict"]=="cycle"
            counts[("T" if pos==r["truth"] else "F")+("P" if pos else "N")]+=1
    summary.append(dict(suite=src.stem,backend=args.constraint_engine,engine="symbolic",**counts,ms=round(sum(r["ms"] for r in group))))
if args.output:
    inputs = [src for src, _ in suite]
    if args.legacy:
        inputs.append(root / "acceptance/oracle.txt")
    hashes = {str(p.relative_to(root).as_posix()): hashlib.sha256(p.read_bytes()).hexdigest() for p in inputs}
    record = dict(constraint_engine=args.constraint_engine,repair=args.repair,verify_repair=args.verify_repair,repair_scope=args.repair_scope,
                  analyzer_sha256=hashlib.sha256(args.tool.read_bytes()).hexdigest(),
                  input_sha256=hashes, compile_commands=db, summary=summary, runs=rows, budget_control=limited)
    args.output.write_text(json.dumps(record, indent=2)+"\n", encoding="utf-8")
print(json.dumps(summary))


