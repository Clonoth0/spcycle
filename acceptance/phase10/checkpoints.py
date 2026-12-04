"""Replay the two synchronized ownership checks in the original spdlog translation unit."""
import argparse
import json
from pathlib import Path
import sys
import tarfile
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
BASE=HERE.parent/"phase8"
sys.path.insert(0,str(BASE))
from injections import ARCH, PINS, REGISTRY, probe_spd, readrun, sha


def evaluate(tool, only=None):
    previous=json.loads((BASE/"injections-spd.json").read_text())
    archive=ROOT/"build-acceptance"/ARCH["spd"]
    db=BASE/"compile_commands-spd.json"
    assert sha(archive)==PINS["spd"] and sha(db)==previous["database_sha256"]
    source=probe_spd()
    line=lambda text:source.splitlines().index(text)+1
    release=line("    pool.reset();")
    pending=line("    sender.reset();")
    tasks=[("original",[])]+[(r[1],r[-1]) for r in REGISTRY if r[0]=="spd"]
    records={}
    guards={}
    with tempfile.TemporaryDirectory(prefix="spdlog-contracts-") as tmp:
        work=Path(tmp)
        with tarfile.open(archive) as tar:
            tar.extractall(work,filter="data")
        src=work/"spdlog-1.14.1"
        probe=src/"final_probe.cpp"
        probe.write_text(source)
        build=work/"build"
        build.mkdir()
        old_root=Path(previous["compile_command"]["directory"]).parent
        (build/"compile_commands.json").write_bytes(db.read_bytes().replace(bytes(old_root),bytes(work)))
        rules=work/"release.rules"
        alloc_pool=line("    auto pool = std::make_shared<Pool>(8, 1, []{}, [stopped]{ ++*stopped; });")
        alloc_sender=line('    auto sender = std::make_shared<Logger>("sender", sink, queue);')
        rules.write_text(f"last_pool_owner main release_by {alloc_pool} after:{release}\n")
        for case,edits in tasks:
            if only and case!=only: continue
            original={p:(src/p).read_text() for p,_,_,_ in edits}
            for p,old,new,count in edits:
                path=src/p
                contents=path.read_text()
                assert contents.count(old)==count
                path.write_text(contents.replace(old,new))
            args=[str(tool),"-p",str(build),"--format","json","--constraint-engine","smt","--entry","main"]
            row={}
            for label,options in (("full",[]),("pool",["--spdlog-fenced-through",str(release),"--contracts",str(rules)]),
                                  ("pending",["--spdlog-fenced-through",str(pending)])):
                report=json.loads(readrun([*args,*options,str(probe)]))
                row[label]=report
                print(case,label,report["analysis_status"],report["limitation"],flush=True)
            if case=="original":
                # A different synchronization point or callback invalidates this audited schedule.
                def rejects(line, reason):
                    report=json.loads(readrun([*args,"--spdlog-fenced-through",str(line),str(probe)]))
                    assert report["analysis_status"]=="inconclusive" and reason in report["limitation"]
                    assert not report["boundary_reached"]
                    return report["limitation"]
                guards["wrong_checkpoint"]=rejects(release+1,"requires the pool-release or sender-release checkpoint")
                altered=source.replace("[&]{ ready.wait(); }","[&]{ }")
                assert altered!=source
                try:
                    probe.write_text(altered)
                    guards["changed_worker_gate"]=rejects(pending,"unreviewed queue schedule or callback")
                finally:
                    probe.write_text(source)
            observations={}
            if row["pool"]["analysis_status"]=="complete":
                check,=row["pool"]["recovery_contracts"]
                assert check["target_matched"] and check["deadline_reached"]
                observations["pool_released"]=check["verdict"]=="satisfied"
            if row["pending"]["analysis_status"]=="complete":
                snap,=[b for b in row["pending"]["release_boundaries"] if b["line"]==pending]
                logger,=[o for o in snap["objects"] if o["allocation"]["line"]==alloc_sender]
                live=logger["ownership"]!="released"
                edges=snap["strong_edges"]
                enqueued,=[e for e in edges if e["field"]=="pending message"]
                kept=any(e["from"]==enqueued["to"] and e["to"]==logger["instance"] and e["field"]=="worker_ptr"
                         for e in edges)
                assert live==kept
                observations["queued_worker_alive"]=live
            row["observations"]=observations
            records[case]=row
            for p,s in original.items(): (src/p).write_text(s)
    return dict(tool_sha256=sha(tool),database_sha256=sha(db),archive_sha256=sha(archive),runs=records,guard_regressions=guards)


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("tool",type=Path)
    p.add_argument("--only")
    p.add_argument("--output",type=Path)
    args=p.parse_args()
    result=evaluate(args.tool.resolve(),args.only)
    if args.output: args.output.write_text(json.dumps(result,indent=2)+"\n")

