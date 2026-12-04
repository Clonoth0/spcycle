"""Collect native truth before invoking the archived binary; preserve the original evidence on replay."""
import argparse
import difflib
import json
import os
import subprocess
import tempfile
import zipfile
from pathlib import Path
from freeze import HERE, ROOT, check, digest, read, record
from native import PIN, Probe, run
from score import decision

PLAN=HERE/"registration.json"
TRUTH=HERE/"native-truth.json"

def truth(probe,reg):
    matrix=probe.matrix()
    deviations=[]
    for entry,case in reg["cases"].items():
        trials=matrix[entry]
        for pair in trials:
            for i,sample in enumerate(pair):
                if pair!=trials[0] or any(sample[k]!=v for k,v in case["original"][i].items()):
                    deviations.append(dict(entry=entry,drop=reg["inputs"][i],actual=sample,expected=case["original"][i]))
    record(TRUTH,dict(registration=digest(PLAN),source=digest(probe.src),headers=digest(PIN),header_count=len(read(PIN)["headers"]),
                      compiler=run(["g++","-dumpfullversion"]).strip(),target=run(["g++","-dumpmachine"]).strip(),
                      native=matrix,deviations=deviations))
    print("native truth",len(matrix),"entries; deviations",len(deviations),flush=True)
    if deviations: raise RuntimeError("registered expectations differ; inspect the preserved native record")

def analyze(binary,probe,entry):
    return json.loads(run([binary,"-p",probe.work,"--entry",entry,"--constraint-engine","smt",
                           "--repair","maxsmt-cegis","--format","json",probe.src]))

def apply_selection(src,report):
    chosen=report["cegis"]["selected"]
    assert chosen and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
    fields=[f for f in report["joint_repair"]["fields"] if f["field_id"] in chosen]
    assert len(fields)==len(chosen) and all(f["action"]=="weaken_and_lock" and f["use_edits"] for f in fields)
    edits=[e for f in fields for e in [f["type_edit"],*f["use_edits"]]]
    before=after=src.read_bytes()
    limit=len(after)
    for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
        start=e["byte_offset"]
        stop=start+len(e["old"].encode())
        assert Path(e["file"]).resolve()==src and 0<=start<stop<=limit and after[start:stop]==e["old"].encode()
        after=after[:start]+e["new"].encode()+after[stop:]
        limit=start
    src.write_bytes(after)
    return list(difflib.unified_diff(before.decode().splitlines(),after.decode().splitlines(),fromfile="a/probe.cpp",tofile="b/probe.cpp",lineterm=""))

def evaluate(probe,reg,seal):
    oracle=read(TRUTH)
    assert oracle["registration"]==digest(PLAN) and oracle["source"]==digest(probe.src) and not oracle["deviations"]
    binary=probe.work/"spcycle"
    with zipfile.ZipFile(ROOT/seal["archive"]) as archive:
        binary.write_bytes(archive.read(seal["analyzer"]))
    binary.chmod(0o755)
    assert digest(binary)==reg["analyzer"]
    rows={}
    for entry,case in reg["cases"].items():
        probe.src.write_bytes((HERE/"probe.cpp").read_bytes())
        row=rows[entry]=dict(attempted=False,repaired=False)
        try:
            r=row["report"]=analyze(binary,probe,entry)
            assert r["requested_boundary_line"] is None
            row["verdict"],row["reason"]=decision(r,case)
        except (subprocess.SubprocessError,ValueError) as e:
            row.update(verdict="unknown",reason=str(e),execution_error=str(e))
            continue
        if r["cegis"]["selected"] and r["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS":
            row["attempted"]=True
            try:
                row["patch"]=apply_selection(probe.src,r)
                row["native"]=probe.matrix()
                row["post_report"]=analyze(binary,probe,entry)
                expected={**oracle["native"],entry:oracle["native"][case["family"]+"_weak"]}
                row["repaired"]=bool(case["positive"] and row["patch"] and row["native"]==expected and
                                     decision(row["post_report"],case,True)[0]=="legal")
            except (subprocess.SubprocessError,ValueError,AssertionError,KeyError) as e:
                row["repair_error"]=f"{type(e).__name__}: {e}"
        print(entry,row["verdict"],row["reason"],r["cegis"]["status"],flush=True)
    result=dict(baseline=digest(HERE/"baseline.json"),analyzer=digest(binary),registration=digest(PLAN),truth=digest(TRUTH),rows=rows)
    out=HERE/"evaluation.json"
    if out.exists():
        previous=read(out)
        assert all(result[k]==previous[k] for k in ("analyzer","registration","baseline","truth"))
        for k,row in rows.items():
            assert all(row.get(f)==previous["rows"][k].get(f) for f in ("verdict","reason","attempted","repaired","patch","native"))
    else: record(out,result)

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("action",choices=["truth","evaluate"])
    p.add_argument("--boost",type=Path,default=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost")))
    a=p.parse_args()
    seal=check()
    reg=read(PLAN)
    assert reg["baseline"]==digest(HERE/"baseline.json") and reg["analyzer"]==seal["analyzer_sha256"]
    assert reg["source"]==digest(HERE/"probe.cpp") and reg["headers"]==digest(PIN)
    assert all(digest(HERE/k)==h for k,h in reg["files"].items())
    with tempfile.TemporaryDirectory(prefix="signals-reentrant-") as temp:
        probe=Probe(Path(temp),a.boost,reg)
        if a.action=="truth": truth(probe,reg)
        else: evaluate(probe,reg,seal)
