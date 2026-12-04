"""Score recursive dispatch against the exact frozen event stream, including destruction."""
import argparse
import json
import os
import re
import sys
import tempfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
OLD=HERE.parent/"phase24"
sys.dont_write_bytecode=True
sys.path.insert(0,str(OLD))
import study as previous
from freeze import check,digest,read
from native import Probe
from score import decision

def compare(traces,case,source,expected):
    phases={}
    phase="setup"
    for i,line in enumerate(source.splitlines(),1):
        m=re.search(r"/\* TRACE_(RESET_BEFORE|RETURNED|RESET_BETWEEN|FINAL_RESET|CLEANUP|EXIT) \*/",line)
        if m: phase=m[1].lower()
        phases[i]=phase
    by_input={t["input"]["drop"]:t for t in traces}
    assert len(traces)==2 and set(by_input)=={False,True}
    for flag,t in by_input.items():
        oracle=expected[int(flag)]
        points=t["observers"]
        assert [p["site"]["observer_line"] for p in points]==case["observations"]
        assert all(p["site"]["input"]=={"drop":flag} for p in points)
        watched,={p["site"]["target_instance"] for p in points}
        slots={}
        stream=[]
        for e in t["timeline"]:
            kind=e["event"]
            if kind=="connect":
                slots[e["instance"]]={case["target_connect"]:"T",case["marker_connect"]:"M"}.get(e["line"])
            elif kind=="delivered":
                assert e["line"]=={1:case["outer_line"],2:case["inner_line"]}[e["depth"]]
                stream.append(str(e["depth"])+slots[e["instance"]])
            elif kind in ("enter","leave"):
                assert e["depth"]==2 and e["line"]==case["inner_line"]
                stream.append(">" if kind=="enter" else "<")
            elif kind=="dispose" and e["instance"]==watched:
                stream.append("D@"+({1:"outer",2:"inner"}.get(e["depth"]) or phases[e["line"]]))
        assert stream==oracle["events"],(flag,stream,oracle)
        assert [p["expired"] for p in points]==[oracle["digits"][i] for i in (0,3,4,5)]
        assert t["delivered"]==oracle["outer"]+oracle["inner"]

def run(tool,boost,physical=False,output=None):
    seal=check()
    plan=read(previous.PLAN)
    record=read(previous.TRUTH)
    assert not record["deviations"] and record["source"]==plan["source"]==digest(OLD/"probe.cpp")
    assert all(digest(OLD/f)==h for f,h in read(OLD/"scorecard.json")["evidence"].items())
    assert all(digest(OLD/f)==h for f,h in plan["files"].items())
    oracle=record["native"]
    rows={}
    with tempfile.TemporaryDirectory(prefix="recursive-signal-") as tmp:
        probe=Probe(Path(tmp),boost,plan)
        if physical: assert probe.matrix()==oracle
        for entry,case in plan["cases"].items():
            probe.src.write_bytes((OLD/"probe.cpp").read_bytes())
            r=previous.analyze(tool,probe,entry)
            verdict,reason=decision(r,case)
            row=rows[entry]=dict(report=r,verdict=verdict,reason=reason,repaired=False)
            print(entry,verdict,reason,r["cegis"]["status"],flush=True)
            if verdict=="unknown": continue
            compare(r["signals2_protocol"],case,probe.src.read_text(),oracle[entry][0])
            if r["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and r["cegis"]["selected"]:
                correct=oracle[case["family"]+"_weak"]
                compare(r["cegis"]["iterations"][-1]["verification"]["signals2_reexecution"],case,probe.src.read_text(),correct[0])
                if physical:
                    row["patch"]=previous.apply_selection(probe.src,r)
                    row["native"]=probe.matrix()
                    post=row["post_report"]=previous.analyze(tool,probe,entry)
                    compare(post["signals2_protocol"],case,probe.src.read_text(),correct[0])
                    row["repaired"]=bool(case["positive"] and row["patch"] and decision(post,case,True)[0]=="legal"
                                         and row["native"]=={**oracle,entry:correct})
    if output:
        output.write_text(json.dumps(dict(binary=digest(tool),baseline=seal["analyzer_sha256"],truth=digest(previous.TRUTH),
                                          registration=digest(previous.PLAN),rows=rows),indent=2)+"\n")
    return rows

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("tool",type=Path)
    p.add_argument("--physical",action="store_true")
    p.add_argument("--output",type=Path)
    a=p.parse_args()
    run(a.tool.resolve(),Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost")),a.physical,a.output)
