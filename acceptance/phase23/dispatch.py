"""Compare both dispatches and the observed target's disposal site with the phase-22 oracle."""
import argparse
import json
import os
import re
import sys
import tempfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
OLD=HERE.parent/"phase22"
sys.dont_write_bytecode=True
sys.path.insert(0,str(OLD))
import study as frozen
from freeze import check, digest, read

def trace_matrix(traces,case,source):
    by_input={t["input"]["flag"]:t for t in traces}
    assert len(traces)==2 and set(by_input)=={False,True}
    phases={}
    phase=0
    for i,line in enumerate(source.splitlines(),1):
        m=re.match(r"\s*PHASE\((\d+)\);",line)
        if m: phase=int(m[1])
        phases[i]=phase
    result=[]
    for flag in (False,True):
        t=by_input[flag]
        samples=t["observers"]
        assert len(samples)==5 and all(p["site"]["input"]=={"flag":flag} for p in samples)
        obj,={p["site"]["target_instance"] for p in samples}
        assert [p["site"]["observer_line"] for p in samples]==sorted(p["site"]["observer_line"] for p in samples)
        a,b,c,d,e=[int(p["expired"]) for p in samples]
        first,second=[sum(ev["event"]=="delivered" and ev["line"]==line for ev in t["events"]) for line in case["dispatch_lines"]]
        dropped=[x for x in t["disposals"] if x["instance"]==obj]
        assert len(dropped)==1 and t["delivered"]==first+second
        result.append([a,first,b,c,second,d,e,phases[dropped[0]["line"]],len(dropped)])
    return result

def run(tool,boost,physical,output=None):
    seal=check()
    reg=read(frozen.PLAN)
    truth=read(frozen.TRUTH)
    evidence=read(OLD/"scorecard.json")["evidence"]
    assert all(digest(OLD/f)==h for f,h in evidence.items()) and digest(OLD/"probe.cpp")==reg["source"]==truth["source"]
    rows={}
    with tempfile.TemporaryDirectory(prefix="signal-dispatch-") as directory:
        probe=frozen.Probe(Path(directory),boost,reg)
        if physical:
            assert probe.matrix()==truth["native"]
        for entry,case in reg["cases"].items():
            probe.src.write_bytes((OLD/"probe.cpp").read_bytes())
            report=frozen.analyze(tool,probe,entry)
            status,reason=frozen.verdict(report,case,reg)
            row=rows[entry]=dict(report=report,positive=case["positive"],verdict=status,reason=reason,repaired=False)
            print(entry,status,reason,report["cegis"]["status"],flush=True)
            if status=="unknown": continue
            source=probe.src.read_text()
            row["symbolic"]=trace_matrix(report["signals2_protocol"],case,source)
            assert row["symbolic"]==truth["native"][entry][0],(entry,row["symbolic"])
            if report["cegis"]["selected"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS":
                verification=report["cegis"]["iterations"][-1]["verification"]
                row["simulation"]=trace_matrix(verification["signals2_reexecution"],case,source)
                assert row["simulation"]==case["correct"]
                if physical:
                    row["patch"]=frozen.apply_selection(probe.src,report)
                    row["native"]=probe.matrix()
                    post=row["post_report"]=frozen.analyze(tool,probe,entry)
                    row["repaired"]=(bool(row["patch"]) and row["native"]=={**truth["native"],entry:[case["correct"]]*reg["repetitions"]}
                        and post["analysis_status"]=="complete" and not post["cegis"]["selected"]
                        and not any(p["verdict"]=="confirmed" for p in post["automatic_release_points"])
                        and trace_matrix(post["signals2_protocol"],case,probe.src.read_text())==case["correct"])
        if output:
            output.write_text(json.dumps(dict(binary=digest(tool),baseline=seal["analyzer_sha256"],truth=digest(frozen.TRUTH),
                                               registration=digest(frozen.PLAN),rows=rows),indent=2)+"\n")
    return rows

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("tool",type=Path)
    p.add_argument("--physical",action="store_true")
    p.add_argument("--output",type=Path)
    args=p.parse_args()
    boost=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost"))
    run(args.tool.resolve(),boost,args.physical,args.output)
