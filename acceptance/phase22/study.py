"""Run native truth first, then analyze with the executable extracted from the verified archive."""
import argparse
import difflib
import json
import os
import shlex
import subprocess
import tempfile
import zipfile
from pathlib import Path
from freeze import HERE, ROOT, PREV, check, digest, read, record

PLAN = HERE/"registration.json"
TRUTH = HERE/"native-truth.json"

def run(cmd, timeout=180):
    return subprocess.run(cmd, capture_output=True, text=True, check=True, timeout=timeout).stdout

class Probe:
    def __init__(self, path, boost, reg):
        self.work = path
        self.src = path/"probe.cpp"
        self.src.write_bytes((HERE/"probe.cpp").read_bytes())
        inc = path/"include"
        inc.mkdir()
        if not (boost/"signals2.hpp").is_file():
            raise FileNotFoundError(boost/"signals2.hpp")
        (inc/"boost").symlink_to(boost.resolve(),target_is_directory=True)
        self.cli = [reg["compiler"], *reg["arguments"], "-I", str(inc)]
        self.reg = reg
        self.headers = read(PREV.parent/"phase20/signals-truth.json")["headers"]
        (path/"compile_commands.json").write_text(json.dumps([dict(directory=str(path),file=str(self.src),
            arguments=[*self.cli,"-c",str(self.src)])]))

    def matrix(self):
        # The ordinary TU is also the analyzer's TU. Instrumented replay adds only
        # phase markers and a counted destructor; both builds must agree on every snapshot.
        for name,extra in (("ordinary",[]),("destructor",["-DTRACE_DESTRUCTOR"])):
            deps=self.work/(name+".d")
            run([*self.cli,*extra,"-MMD","-MF",deps,self.src,"-o",self.work/name])
            inputs=shlex.split(deps.read_text().replace(chr(92)+"\n"," "))[1:]
            include=self.work/"include"
            hashes={str(p.relative_to(include)):digest(p) for file in inputs if (p:=Path(file)).is_relative_to(include)}
            assert hashes==self.headers, "Boost dependency set differs from the stage-20 pin"
        matrix={}
        for entry in self.reg["cases"]:
            trials=[]
            for _ in range(self.reg["repetitions"]):
                pair=[]
                for flag in self.reg["inputs"]:
                    args=[entry,str(int(flag))]
                    value=int(run([self.work/"ordinary",*args]))
                    observed,phase,count=map(int,run([self.work/"destructor",*args]).split())
                    assert observed==value and 0<=value<10**7
                    pair.append([value//10**i%10 for i in range(7)]+[phase,count])
                trials.append(pair)
            matrix[entry]=trials
        return matrix

def publish_truth(probe,reg):
    native=probe.matrix()
    mismatches=[k for k,v in native.items() if v!=[reg["cases"][k]["original"]]*reg["repetitions"]]
    result=dict(registration=digest(PLAN),source=digest(probe.src),metrics=reg["metrics"],
                compiler=run(["g++","-dumpfullversion"]).strip(),target=run(["g++","-dumpmachine"]).strip(),
                boost_header_count=len(probe.headers),boost_headers_truth=reg["boost_headers_truth"],
                native=native,preregistration_mismatches=mismatches)
    record(TRUTH,result)
    print("native truth:",len(native),"entries; deviations:",mismatches,flush=True)
    if mismatches:
        raise RuntimeError("native measurements differ from preregistration; inspect the recorded observations")

def verdict(report,case,reg):
    if report["analysis_status"]!="complete":
        return "unknown",report.get("limitation") or report["analysis_status"]
    points=report.get("automatic_release_points",[])
    at_site=[p for p in points if p["site"]["observer_line"]==case["line"]
             and p["site"]["input"].get("flag") is case["violation_flag"]]
    if not case["positive"] and any(p["verdict"]=="confirmed" for p in points):
        return "false_positive",None
    if not at_site:
        return "unknown","no registered deadline and input witness"
    if case["positive"]:
        if any(p["verdict"]=="confirmed" for p in at_site):
            return "hit",None
        return ("miss",None) if all(p["verdict"]=="satisfied" for p in at_site) else ("unknown","unresolved deadline")
    if report["cegis"]["selected"]:
        return "false_positive","repair recommended on legal control"
    traces={t["input"]["flag"]:t for t in report.get("signals2_protocol",[]) if "flag" in t["input"]}
    if set(traces)!={False,True} or not all(p["verdict"]=="satisfied" for p in at_site):
        return "unknown","incomplete control observations"
    for i,flag in enumerate(reg["inputs"]):
        events=traces[flag]["events"]
        counts=[sum(e["event"]=="delivered" and e["line"]==line for e in events) for line in case["dispatch_lines"]]
        if counts!=[case["original"][i][1],case["original"][i][4]]:
            return "unknown","current or next dispatch writes not corroborated"
    return "legal",None

def apply_selection(path,report):
    selected=set(report["cegis"]["selected"])
    assert report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and selected
    fields=[f for f in report["joint_repair"]["fields"] if f["field_id"] in selected]
    assert {f["field_id"] for f in fields}==selected
    before=after=path.read_bytes()
    edits=[]
    for f in fields:
        assert f["action"]=="weaken_and_lock" and f["use_edits"]
        edits.extend([f["type_edit"],*f["use_edits"]])
    limit=len(after)
    for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
        at=e["byte_offset"]
        old=e["old"].encode()
        assert Path(e["file"]).resolve()==path and 0<=at<at+len(old)<=limit and after[at:at+len(old)]==old
        after=after[:at]+e["new"].encode()+after[at+len(old):]
        limit=at
    path.write_bytes(after)
    return list(difflib.unified_diff(before.decode().splitlines(),after.decode().splitlines(),
                                    fromfile="a/probe.cpp",tofile="b/probe.cpp",lineterm=""))

def analyze(binary,probe,entry):
    return json.loads(run([binary,"-p",probe.work,"--entry",entry,"--constraint-engine","smt",
                           "--repair","maxsmt-cegis","--format","json",probe.src]))

def evaluate(probe,reg,seal):
    truth=read(TRUTH)
    assert truth["registration"]==digest(PLAN) and truth["source"]==digest(probe.src)
    assert not truth["preregistration_mismatches"]
    assert all(truth["native"][k]==[v["original"]]*reg["repetitions"] for k,v in reg["cases"].items())
    binary=probe.work/"spcycle"
    with zipfile.ZipFile(ROOT/seal["archive"]) as archive:
        binary.write_bytes(archive.read(seal["analyzer"]))
    binary.chmod(0o755)
    assert digest(binary)==reg["analyzer"]
    rows={}
    for entry,case in reg["cases"].items():
        probe.src.write_bytes((HERE/"probe.cpp").read_bytes())
        row=rows[entry]=dict(positive=case["positive"],attempted=False,repaired=False)
        try:
            report=row["report"]=analyze(binary,probe,entry)
            assert report["requested_boundary_line"] is None
            row["verdict"],row["reason"]=verdict(report,case,reg)
        except (subprocess.SubprocessError,ValueError) as exc:
            row.update(verdict="unknown",reason=str(exc))
            continue
        if report["cegis"]["selected"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS":
            row["attempted"]=True
            try:
                row["patch"]=apply_selection(probe.src,report)
                row["native"]=probe.matrix()
                row["post_report"]=analyze(binary,probe,entry)
                expected={**truth["native"],entry:[case["correct"]]*reg["repetitions"]}
                row["repaired"]=(case["positive"] and bool(row["patch"]) and row["native"]==expected
                                 and row["post_report"]["analysis_status"]=="complete"
                                 and not row["post_report"]["cegis"]["selected"]
                                 and not any(p["verdict"]=="confirmed" for p in row["post_report"]["automatic_release_points"]))
            except (AssertionError,KeyError,ValueError,subprocess.SubprocessError) as exc:
                row["repair_error"]=f"{type(exc).__name__}: {exc}"
        print(entry,row["verdict"],row["reason"],report["cegis"]["status"],flush=True)
    result=dict(analyzer=digest(binary),baseline=digest(HERE/"baseline.json"),registration=digest(PLAN),
                truth=digest(TRUTH),rows=rows)
    out=HERE/"evaluation.json"
    if not out.exists():
        record(out,result)
    else:
        # Temp paths and solver timings differ on a replay. Keep the first full JSON.
        prior=read(out)
        assert all(prior[k]==result[k] for k in ("analyzer","baseline","registration","truth"))
        assert set(rows)==set(prior["rows"])
        for k,row in rows.items():
            assert all(row.get(m)==prior["rows"][k].get(m) for m in ("verdict","reason","attempted","repaired","native","patch"))
    return result

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("action",choices=("truth","evaluate"))
    parser.add_argument("--boost",type=Path,default=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost")))
    args=parser.parse_args()
    reg=read(PLAN)
    seal=check()
    assert reg["baseline"]==digest(HERE/"baseline.json") and reg["analyzer"]==seal["analyzer_sha256"]
    assert reg["source"]==digest(HERE/"probe.cpp")
    assert reg["boost_headers_truth"]==digest(PREV.parent/"phase20/signals-truth.json")
    with tempfile.TemporaryDirectory(prefix="signals2-holdout-") as temp:
        probe=Probe(Path(temp),args.boost,reg)
        if args.action=="truth":
            publish_truth(probe,reg)
        else:
            evaluate(probe,reg,seal)

if __name__=="__main__":
    main()
