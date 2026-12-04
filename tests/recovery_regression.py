"""Release contracts against C++ weak probes and destructors, including complete input enumeration."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool",type=Path)
parser.add_argument("replay",type=Path)
parser.add_argument("--output",type=Path)
args=parser.parse_args()
tool,replay=args.tool.resolve(),args.replay.resolve()
source=Path(__file__).with_name("recovery_cases.cpp").resolve()
manifest=source.with_name("recovery.contracts")
lines=source.read_text().splitlines()
markers={m[1]:i for i,line in enumerate(lines,1) if (m:=re.search(r"[;}] POINT\((\w+)\)",line))}
oracle={}
for line in manifest.read_text().splitlines():
    if line and not line.startswith("#"):
        rule,expect=line.split("#")
        ident,entry,*_=rule.split()
        oracle.setdefault(entry,{})[ident]=expect.strip()

def run_native(entry,bit):
    output=subprocess.check_output([str(replay),entry,str(int(bit))],text=True,timeout=10)
    snapshots={}
    for row in output.splitlines():
        label,*ids=row.split()
        snapshots[label]=dict(live=[int(s[1:]) for s in ids if s[0]=="+"],
                              destroyed=[int(s[1:]) for s in ids if s[0]=="-"])
    return snapshots

# Run the complete input domain before consulting the analyzer.
native={entry:{str(bit):run_native(entry,bit) for bit in ([0,1] if entry in ("cleanup_pair","absent") else [0])}
        for entry in oracle if entry!="unknown_root"}
assert native["cleanup_pair"]["0"]["exit"]==dict(live=[1,2,3,4],destroyed=[])
assert native["cleanup_pair"]["1"]["detached"]==dict(live=[1],destroyed=[2,3,4])
assert native["cleanup_pair"]["1"]["exit"]==dict(live=[],destroyed=[2,3,4,1])
assert native["scope_cleanup"]["0"]["scope_end"]["destroyed"]==[1,2]
assert native["transfer"]["0"]["exit"]["live"]==[1,2]

records={}
with tempfile.TemporaryDirectory() as tmp:
    Path(tmp,"compile_commands.json").write_text(json.dumps([dict(
        directory=str(source.parent),file=str(source),arguments=[shutil.which("g++") or "clang++","-std=c++17","-c",str(source)])]))

    def analyze(entry,mode,*opts):
        cmd=[str(tool),"-p",tmp,"--entry",entry,"--constraint-engine",mode,"--format","json",*opts,str(source)]
        return json.loads(subprocess.check_output(cmd,encoding="utf-8",timeout=75))

    for mode in ("interval","smt"):
        cases=records[mode]={}
        for entry,expected in oracle.items():
            opts=["--contracts",str(manifest)]
            observe={"cleanup_pair":"before","scope_cleanup":"scope_live","repeated_site":"one_dead"}.get(entry)
            if observe:
                opts+=["--boundary-line",str(markers[observe])]
            r=analyze(entry,mode,*opts)
            results={c["id"]:c["verdict"] for c in r["recovery_contracts"]}
            assert results==expected,(entry,mode,results,expected,r["limitation"])
            assert (r["analysis_status"]=="complete")==(entry!="unknown_root"),(entry,r)
            samples=r["release_boundaries"]
            cases[entry]=dict(results=r["recovery_contracts"],snapshots=samples,replays=[])
            evidenced=set()
            for b in samples:
                by_id={o["instance"]:o for o in b["objects"]}
                if entry=="unknown_root":
                    o=by_id[1]
                    assert o["cycle_member"] and o["ownership"]=="unknown_external"
                    assert o["roots"][0]["kind"]=="possible_external" and o["roots"][0]["location"]["line"]>0
                    assert b["checks"][0]["uncertain"]==[1]
                    continue
                bit=int(b["witness"].get("clean",b["witness"].get("create",False)))
                label="exit" if b["event"]=="exit" else next(k for k,v in markers.items() if v==b["line"])
                actual=native[entry][str(bit)][label]
                alive=sorted(n for n,o in by_id.items() if o["ownership"]!="released")
                dead=sorted(n for n,o in by_id.items() if o["ownership"]=="released")
                assert alive==actual["live"] and dead==sorted(actual["destroyed"]),(mode,entry,label,bit,b,actual)
                for c in b["checks"]:
                    if c["live_at_deadline"]:
                        assert results[c["id"]]=="confirmed" and set(c["live_at_deadline"])<=set(alive)
                        # Replay the reported input, even when the native grid already contains it.
                        assert run_native(entry,bit)[label]==actual
                        cases[entry]["replays"].append(dict(contract=c["id"],witness=b["witness"],
                            boundary=label,instances=c["live_at_deadline"],observed=actual))
                        evidenced.add(c["id"])
                if entry=="cleanup_pair" and label=="before":
                    assert not b["checks"] and b["cycle_cores"]==[[1,2]]
                    assert all(o["ownership"]=="rooted" for o in by_id.values())
                    root,=by_id[4]["roots"]
                    assert root["kind"]=="local" and root["path"]==[1,2,3,4]
                    assert "@alloc A" in lines[root["location"]["line"]-1]
                if entry=="cleanup_pair" and label=="deadline" and not bit:
                    assert [by_id[n]["ownership"] for n in (1,2,3,4)]==["rootless_cycle"]*2+["indirectly_retained"]*2
                    assert not any(o["roots"] for o in by_id.values())
                    assert by_id[4]["retaining_cycles"]==[dict(core=[1,2],path=[2,3,4])]
                if entry=="shared_tail":
                    leaf=by_id[3]
                    assert sorted(p["path"] for p in leaf["retaining_cycles"])==[[1,3],[2,3]]
                    assert leaf["ownership"]==("rooted" if label=="independent" else "indirectly_retained")
                if entry=="transfer":
                    root,=by_id[2]["roots"]
                    assert root["kind"]=="return" and root["path"]==[1,2] and "return p" in lines[root["location"]["line"]-1]
                if entry=="repeated_site" and label=="exit":
                    check,=b["checks"]
                    assert check["released"]==[2] and check["live_at_deadline"]==[1]
            assert evidenced=={k for k,v in results.items() if v=="confirmed"},(entry,mode,evidenced)
        for entry,expected in (("transfer","exempt"),("scope_cleanup","satisfied"),("cleanup_pair","confirmed")):
            r=analyze(entry,mode)
            rule,=r["recovery_contracts"]
            assert rule["basis"]=="non_escaping_local_exit" and rule["verdict"]==expected
            if entry=="transfer":
                check,=r["release_boundaries"][0]["checks"]
                assert sorted(check["permitted_root"])==[1,2] and not check["live_at_deadline"]
            cases["inferred_"+entry]=dict(contracts=r["recovery_contracts"],snapshots=r["release_boundaries"])
        partial=analyze("cutoff_sibling",mode,"--max-loop-iterations","1")
        rule,=partial["recovery_contracts"]
        assert rule["verdict"]=="inconclusive" and not rule["complete"] and "max_loop_iterations" in partial["cutoffs"]
        assert any(b["checks"][0]["live_at_deadline"]==[1] and not b["witness"]["spin"] for b in partial["release_boundaries"])
        cases["partial_counterexample"]=dict(cutoffs=partial["cutoffs"],contracts=[rule],snapshots=partial["release_boundaries"])
        limited=analyze("cleanup_pair",mode,"--contracts",str(manifest),"--max-states","2")
        assert "max_states" in limited["cutoffs"] and all(c["verdict"]=="inconclusive" and not c["complete"] for c in limited["recovery_contracts"])
        cases["budget_control"]=dict(cutoffs=limited["cutoffs"],contracts=limited["recovery_contracts"])

    invalid=Path(tmp,"invalid.contracts")
    for contents,error in (("id transfer release_by 0 exit","positive"), ("id transfer release_by 1 later","deadline"),
                           ("id transfer release_by 1 exit\nid transfer release_by 2 exit","duplicate"),
                           ("id other release_by 1 exit","no contracts")):
        invalid.write_text(contents)
        p=subprocess.run([str(tool),"-p",tmp,"--entry","transfer","--contracts",str(invalid),str(source)],
                         capture_output=True,encoding="utf-8",timeout=30)
        assert p.returncode!=0 and error in p.stderr,(contents,p.stderr)

if args.output:
    hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (source,manifest,tool,replay)}
    args.output.write_text(json.dumps(dict(sha256=hashes,native=native,modes=records),indent=2)+"\n",encoding="utf-8")
print(f"{sum(map(len,oracle.values()))} declared contracts checked in both modes; native replays and boundary controls passed")
