"""Recompute phase-25 scores from the frozen oracles, full reports and physical patch runs."""
import difflib
import json
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
TOOL=ROOT/"build-acceptance/linux-phase25/spcycle"

def legacy():
    # Each published audit imports its own phase's 'study'/'score' modules.
    # Execute the older audit in a separate interpreter to keep the pins distinct.
    sys.path.insert(0,str(HERE.parent/"phase23"))
    import score as old
    old.HERE=HERE
    old.TOOL=TOOL
    groups,controls,secondary=old.standard_cohorts()
    groups["dispatch_positive"],dispatch_controls=old.dispatch_cases()
    return groups,controls,dispatch_controls,secondary

def audit():
    from reentrant import OLD, check, compare, decision, digest, previous, read
    seal=check()
    groups,controls,dispatch_controls,secondary=json.loads(subprocess.check_output(
        [sys.executable,"-B",__file__,"--legacy"],text=True))
    reg=read(previous.PLAN)
    truth=read(previous.TRUTH)["native"]
    original=(OLD/"probe.cpp").read_bytes()
    result=read(HERE/"recursive-results.json")
    assert result["binary"]==digest(TOOL) and seal["analyzer_sha256"]==result["baseline"]
    assert digest(previous.PLAN)==result["registration"] and digest(previous.TRUTH)==result["truth"]
    assert all(digest(OLD/f)==h for f,h in read(OLD/"scorecard.json")["evidence"].items())
    assert all(digest(OLD/f)==h for f,h in reg["files"].items())
    assert digest(OLD/"probe.cpp")==reg["source"] and set(result["rows"])==set(truth)==set(reg["cases"])
    pos,neg={},{}
    for name,c in reg["cases"].items():
        row=result["rows"][name]
        r=row["report"]
        assert r["entry"]==name and r["requested_boundary_line"] is None
        verdict,reason=decision(r,c)
        assert verdict==row["verdict"] and reason==row["reason"]
        if verdict!="unknown":
            compare(r["signals2_protocol"],c,original.decode(),truth[name][0])
        fixed=False
        if row.get("patch"):
            optimum=r["cegis"]
            assert optimum["status"]=="VERIFIED_WITHIN_BOUNDS" and optimum["selected"]
            fields=[f for f in r["joint_repair"]["fields"] if f["field_id"] in optimum["selected"]]
            modified=original
            limit=len(modified)
            edits=[e for f in fields for e in [f["type_edit"],*f["use_edits"]]]
            for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
                start=e["byte_offset"]
                end=start+len(e["old"].encode())
                assert 0<=start<end<=limit and modified[start:end]==e["old"].encode()
                modified=modified[:start]+e["new"].encode()+modified[end:]
                limit=start
            assert row["patch"]==list(difflib.unified_diff(original.decode().splitlines(),modified.decode().splitlines(),
                                                          fromfile="a/probe.cpp",tofile="b/probe.cpp",lineterm=""))
            correct=truth[c["family"]+"_weak"]
            sim=optimum["iterations"][-1]["verification"]
            compare(sim["signals2_reexecution"],c,original.decode(),correct[0])
            post=row["post_report"]
            compare(post["signals2_protocol"],c,modified.decode(),correct[0])
            fixed=row["native"]=={**truth,name:correct} and decision(post,c,True)[0]=="legal"
        assert row["repaired"]==fixed
        if c["positive"]:
            pos[name]=dict(hit=verdict=="hit",repaired=fixed,unknown=verdict=="unknown",reason=reason)
        else:
            neg[name]=dict(confirmed_legal=verdict=="legal",false_positive=verdict=="false_positive",
                           recommended=bool(r["cegis"]["selected"]),unknown=verdict=="unknown",reason=reason)
    groups["recursive_positive"]=pos
    totals={k:dict(n=len(rows),hits=sum(r["hit"] for r in rows.values()),repairs=sum(r["repaired"] for r in rows.values()),
                   unknown=sum(r["unknown"] for r in rows.values())) for k,rows in groups.items()}
    tests={}
    for name,count in (("linux",28),("windows",20)):
        xml=ET.parse(HERE/f"ctest-{name}.xml").getroot()
        assert int(xml.get("tests"))==count and all(int(xml.get(k,"0"))==0 for k in ("errors","failures","skipped","disabled"))
        tests[name]=count
    legacy47={}
    for mode in ("smt","interval"):
        file=f"original47-{mode}.json"
        now,old=read(HERE/file),read(HERE.parent/"phase23"/file)
        def labels(data):
            return {r["entry"]:[r[k] for k in ("truth","verdict","reason","limits","suite")] for r in data["runs"]}
        assert len(labels(now))==47 and labels(now)==labels(old) and now["input_sha256"]==old["input_sha256"]
        assert now["analyzer_sha256"]==digest(TOOL)
        legacy47[mode]={k:sum(x[k] for x in now["summary"]) for k in ("TP","TN","FP","FN","unknown")}
    score=dict(binary=digest(TOOL),baseline=digest(OLD/"baseline.json"),first_holdout=digest(OLD/"scorecard.json"),
               tests=tests,legacy47=legacy47,cohorts=totals,cases=groups,
               signals2_controls=controls,dispatch_controls=dispatch_controls,recursive_controls=neg,secondary_changes=secondary,
               evidence={p.name:digest(p) for p in sorted(HERE.iterdir()) if p.suffix in (".json",".xml") and p.name!="scorecard.json"})
    (HERE/"scorecard.json").write_text(json.dumps(score,indent=2)+"\n",encoding="utf8")
    print(totals,tests)
if __name__=="__main__":
    if sys.argv[1:]==["--legacy"]: print(json.dumps(legacy()))
    else: audit()
