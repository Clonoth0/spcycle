"""Run the phase20 Signals2 registration against a new tool. Use only selected source edits."""
import argparse
import difflib
import hashlib
import json
import os
import shlex
import subprocess
import tempfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
OLD=HERE.parent/"phase20"
ROOT=HERE.parents[1]
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def read(p): return json.loads(p.read_bytes())
def save(p,d): p.write_bytes((json.dumps(d,indent=2)+"\n").encode())
def run(cmd): return subprocess.check_output(cmd,text=True,timeout=240)

def apply_fields(src,report):
    decision=report["cegis"]
    assert report["analysis_status"]=="complete" and decision["status"]=="VERIFIED_WITHIN_BOUNDS"
    fields=[f for f in report["joint_repair"]["fields"] if f["field_id"] in decision["selected"]]
    assert fields and len(fields)==len(decision["selected"])
    before=after=src.read_bytes()
    edits=[]
    for f in fields:
        assert f["action"]=="weaken_and_lock" and f["use_edits"]
        edits.extend([f["type_edit"],*f["use_edits"]])
    limit=len(before)
    for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
        at=e["byte_offset"]
        old=e["old"].encode()
        assert Path(e["file"]).resolve()==src.resolve() and 0<=at<at+len(old)<=limit
        assert before[at:at+len(old)]==old
        after=after[:at]+e["new"].encode()+after[at+len(old):]
        limit=at
    src.write_bytes(after)
    return dict(fields=[f["field"] for f in fields],patch=list(difflib.unified_diff(
        before.decode().splitlines(),after.decode().splitlines(),fromfile="a/signals.cpp",tofile="b/signals.cpp",lineterm="")))

def study(tool,boost,output,debug=False):
    truth=read(OLD/"signals-truth.json")
    plan=read(OLD/"registration.json")
    seal=read(OLD/"new-freeze.json")
    if not debug:
        assert sha(ROOT/seal["binary"])==seal["sha256"] and sha(ROOT/seal["source_archive"])==seal["archive_sha256"]
    assert sha(OLD/"signals-truth.json")==seal["truth"] and truth["plan"]==sha(OLD/"registration.json")==seal["registration"]
    code=(OLD/"signals.cpp").read_bytes()
    assert hashlib.sha256(code).hexdigest()==plan["source_sha256"]
    with tempfile.TemporaryDirectory(prefix="signal-replay-") as temp:
        work=Path(temp)
        (work/"include").mkdir()
        (work/"include/boost").symlink_to(boost.resolve(),target_is_directory=True)
        cpp=work/"signals.cpp";cpp.write_bytes(code)
        cli=["g++","-std=c++17","-pthread","-I",str(work/"include")]
        save(work/"compile_commands.json",[dict(directory=str(work),file=str(cpp),arguments=cli+["-c",str(cpp)])])
        def build():
            run(cli+["-MMD","-MF",work/"deps",cpp,"-o",work/"probe"])
            deps=shlex.split((work/"deps").read_text().replace("\\\n"," "))[1:]
            assert {str(Path(p).relative_to(work/"include")):sha(Path(p)) for p in deps if str(work/"include") in p}==truth["headers"]
        def observe():
            return {k:[[int(run([work/"probe",k,str(b)])) for b in (0,1)] for _ in range(3)] for k in plan["cases"]}
        def analyze(entry):
            return json.loads(run([tool,"-p",work,"--entry",entry,"--constraint-engine","smt","--repair","maxsmt-cegis","--format","json",cpp]))
        if not debug:
            build()
            assert observe()==truth["native"]
        rows={}
        for k,c in plan["cases"].items():
            cpp.write_bytes(code)
            r=analyze(k)
            print(k,r["analysis_status"],r["limitation"],r["cegis"]["status"],flush=True)
            lines=code.decode().splitlines()
            start=next(i for i,l in enumerate(lines) if l.startswith("int "+k+"("))
            line=next(i+1 for i,l in enumerate(lines) if i>start and "observer.expired()" in l)
            points=r.get("automatic_release_points",[])
            hit=r["analysis_status"]=="complete" and any(p["verdict"]=="confirmed" and p["site"]["observer_line"]==line and
                  p["site"]["input"].get("keep") is True for p in points)
            row=rows[k]=dict(report=r,positive=c["positive"],hit=hit,repaired=False,unknown=r["analysis_status"]!="complete")
            if debug: continue
            if r["cegis"]["selected"]:
                a=row["applied"]=apply_fields(cpp,r)
                build()
                a["native"]=observe()
                a["report"]=analyze(k)
                row["repaired"]=a["native"]=={name:([c["correct"]]*3 if k==name else truth["native"][name]) for name in plan["cases"]}
                assert a["report"]["analysis_status"]=="complete" and not a["report"]["cegis"]["selected"]
            if not row["unknown"]:
                traces=r["signals2_protocol"]
                assert len(traces)==2 and {t["input"]["keep"] for t in traces}=={False,True}
                for t in traces:
                    point,=t["observers"]
                    value=int(point["verdict"]=="satisfied")+10*t["delivered"]
                    assert value==c["original"][int(t["input"]["keep"])]
        counterexample=None
        if not debug:
            old=b"std::shared_ptr<Target> target;\n    void operator()() const { target->write(); }"
            new=b"std::weak_ptr<Target> target;\n    void operator()() const { if (auto p=target.lock()) p->write(); }"
            assert code.count(old)==1
            cpp.write_bytes(code.replace(old,new))
            build()
            observed=observe()
            assert observed=={**truth["native"],"required_delivery":[[1,1]]*3}
            counterexample=dict(entry="required_delivery",field="Job::target",original=truth["native"]["required_delivery"],
                                forced_weak=observed["required_delivery"],old=old.decode(),new=new.decode())
        if output:
            save(output,dict(binary=sha(tool),truth=sha(OLD/"signals-truth.json"),rows=rows,
                             required_delivery_counterexample=counterexample))
        return rows

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("tool",type=Path)
    p.add_argument("--boost",type=Path,default=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost")))
    p.add_argument("--debug",action="store_true")
    p.add_argument("--output",type=Path)
    a=p.parse_args()
    study(a.tool.resolve(),a.boost,a.output,a.debug)
