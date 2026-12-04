"""Seal a native truth before development, then evaluate a separately sealed binary."""
import argparse
import hashlib
import json
import shlex
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def read(p): return json.loads(p.read_bytes())
def save(p,data): p.write_bytes((json.dumps(data,indent=2)+"\n").encode())
def run(args): return subprocess.check_output(args,text=True,timeout=180)
def evaluate(mode,boost):
    plan=read(HERE/"registration.json")
    source=HERE/"signals.cpp"
    assert sha(source)==plan["source_sha256"] and sha(boost/"version.hpp")==plan["boost_version_sha256"]
    with tempfile.TemporaryDirectory(prefix="signals-holdout-") as tmp:
        work=Path(tmp)
        (work/"include").mkdir()
        (work/"include/boost").symlink_to(boost.resolve(),target_is_directory=True)
        cpp=work/"signals.cpp"
        shutil.copyfile(source,cpp)
        cli=["g++","-std=c++17","-pthread","-I",str(work/"include")]
        save(work/"compile_commands.json",[dict(directory=str(work),file=str(cpp),arguments=cli+["-c",str(cpp)])])
        def build():
            run(cli+["-MMD","-MF",str(work/"deps"),str(cpp),"-o",str(work/"probe")])
        def observe():
            return {k:[[int(run([work/"probe",k,str(bit)])) for bit in (0,1)] for _ in range(3)] for k in plan["cases"]}
        build()
        deps=shlex.split((work/"deps").read_text().replace("\\\n"," "))[1:]
        headers={str(Path(s).relative_to(work/"include")):sha(Path(s)) for s in deps if str(work/"include") in s}
        assert "boost/signals2.hpp" in headers
        stamp=dict(plan=sha(HERE/"registration.json"),headers=headers)
        native=observe()
        assert all(v==[plan["cases"][k]["original"]]*3 for k,v in native.items())
        truth=HERE/"signals-truth.json"
        if mode=="truth":
            data=dict(**stamp,native=native)
            if truth.exists(): assert read(truth)==data
            else: save(truth,data)
            return
        seal=read(HERE/"new-freeze.json")
        tool=(HERE.parents[1]/seal["binary"]).resolve()
        assert sha(tool)==seal["sha256"] and sha(truth)==seal["truth"] and sha(HERE/"registration.json")==seal["registration"]
        assert read(truth)==dict(**stamp,native=native)
        rows={}
        for entry,c in plan["cases"].items():
            shutil.copyfile(source,cpp)
            cmd=[tool,"-p",work,"--entry",entry,"--constraint-engine","smt","--repair","maxsmt-cegis","--format","json",cpp]
            try:
                process=subprocess.run(cmd,text=True,capture_output=True,timeout=180,check=True)
                report=json.loads(process.stdout)
            except (subprocess.SubprocessError,ValueError) as error:
                rows[entry]=dict(report=None,positive=c["positive"],hit=False,unknown=True,repaired=False,
                    execution_error=str(error),stderr=str(getattr(error,"stderr","") or "")[-3000:])
                continue
            complete=report["analysis_status"]=="complete"
            confirmed=[p for p in report["automatic_release_points"] if p["verdict"]=="confirmed"]
            # Only a violation on the registered path counts at its observed deadline.
            lines=source.read_text().splitlines()
            start=next(i for i,l in enumerate(lines) if l.startswith("int "+entry+"("))
            observer=next(i+1 for i,l in enumerate(lines) if i>start and "observer.expired()" in l)
            hit=complete and any(p["site"].get("observer_line")==observer and
                                 p["site"].get("input",{}).get("keep") is True for p in confirmed)
            row=dict(report=report,positive=c["positive"],hit=hit,unknown=not complete,repaired=False)
            fields=[f["field"] for f in report["joint_repair"]["fields"] if f["field_id"] in report["cegis"]["selected"]]
            if fields==[c["field"]] and c["positive"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS":
                cls=c["field"].split("::")[0]
                before=cpp.read_text()
                start=before.index("struct "+cls+" {")
                end=before.index("\n};",start)
                old=before[start:end]
                new=old.replace("std::shared_ptr<Target> target","std::weak_ptr<Target> target").replace("auto p = target)","auto p = target.lock())")
                assert old!=new
                cpp.write_text(before[:start]+new+before[end:])
                row["edit"]=dict(old=old,new=new)
                try:
                    build()
                    repaired=observe()
                    row.update(native=repaired,repaired=all(v==([c["correct"]]*3 if k==entry else native[k]) for k,v in repaired.items()))
                except subprocess.SubprocessError as error:
                    row["repair_error"]=str(error)
            rows[entry]=row
        save(HERE/"signals-results.json",dict(binary=sha(tool),truth=sha(truth),rows=rows))
if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("mode",choices=["truth","evaluate"])
    p.add_argument("--boost",type=Path,default=Path("/mnt/e/anaconda3/Library/include/boost"))
    a=p.parse_args()
    evaluate(a.mode,a.boost)
