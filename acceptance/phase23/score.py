"""Recompute separate scores from reports, frozen inputs, source edits and native matrices."""
import difflib
import importlib.util
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from dispatch import HERE, OLD, check, digest, frozen, read, trace_matrix

ROOT=HERE.parents[1]
TOOL=ROOT/"build-acceptance/linux-phase23/spcycle"

def standard_cohorts():
    prev=HERE.parent/"phase21"
    sys.path.insert(0,str(prev))
    spec=importlib.util.spec_from_file_location("phase21_audit",prev/"verify.py")
    audit=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(audit)
    audit.HERE=HERE
    audit.TOOL=TOOL
    audit.OLD=prev
    original,variants,secondary={},{},{}
    for project in ("bt","spd"):
        audit.legacy(project,original,variants,secondary)
    audit.OLD=HERE.parent/"phase20"
    positive,controls=audit.signals()
    return dict(original=original,variants=variants,signals2_positive=positive),controls,secondary

def dispatch_cases():
    reg=read(frozen.PLAN)
    truth=read(frozen.TRUTH)
    data=read(HERE/"dispatch-results.json")
    seal=check()
    assert data["binary"]==digest(TOOL) and data["baseline"]==seal["analyzer_sha256"]
    assert data["registration"]==truth["registration"]==digest(frozen.PLAN) and data["truth"]==digest(frozen.TRUTH)
    assert set(data["rows"])==set(truth["native"])==set(reg["cases"])
    assert all(digest(OLD/f)==h for f,h in read(OLD/"scorecard.json")["evidence"].items())
    source=(OLD/"probe.cpp").read_bytes()
    assert digest(OLD/"probe.cpp")==reg["source"]
    positives,controls={},{}
    for entry,case in reg["cases"].items():
        row=data["rows"][entry]
        r=row["report"]
        verdict,reason=frozen.verdict(r,case,reg)
        assert verdict==row["verdict"] and not r["requested_boundary_line"] and r["entry"]==entry
        if verdict!="unknown":
            assert trace_matrix(r["signals2_protocol"],case,source.decode())==truth["native"][entry][0]
        fixed=False
        if "patch" in row:
            decision=r["cegis"]
            assert decision["selected"] and decision["status"]=="VERIFIED_WITHIN_BOUNDS"
            selections=[f for f in r["joint_repair"]["fields"] if f["field_id"] in decision["selected"]]
            modified=source
            edits=[e for f in selections for e in [f["type_edit"],*f["use_edits"]]]
            for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
                at=e["byte_offset"]
                end=at+len(e["old"].encode())
                assert modified[at:end]==e["old"].encode()
                modified=modified[:at]+e["new"].encode()+modified[end:]
            assert row["patch"]==list(difflib.unified_diff(source.decode().splitlines(),modified.decode().splitlines(),
                                                          fromfile="a/probe.cpp",tofile="b/probe.cpp",lineterm=""))
            expected=truth["native"][case["family"]+"_weak"]
            assert expected==[case["correct"]]*reg["repetitions"]
            replay=decision["iterations"][-1]["verification"]["signals2_reexecution"]
            post=row["post_report"]
            fixed=(bool(row["patch"]) and row["native"]=={**truth["native"],entry:expected}
                   and trace_matrix(replay,case,source.decode())==case["correct"]
                   and post["analysis_status"]=="complete" and not post["cegis"]["selected"]
                   and not any(p["verdict"]=="confirmed" for p in post["automatic_release_points"])
                   and trace_matrix(post["signals2_protocol"],case,modified.decode())==case["correct"])
        assert row["repaired"]==fixed
        if case["positive"]:
            positives[entry]=dict(hit=verdict=="hit",repaired=fixed,unknown=verdict=="unknown",reason=reason)
        else:
            controls[entry]=dict(confirmed_legal=verdict=="legal",false_positive=verdict=="false_positive",
                                 recommended=bool(r["cegis"]["selected"]),unknown=verdict=="unknown",reason=reason)
    return positives,controls

def main():
    groups,old_controls,secondary=standard_cohorts()
    groups["dispatch_positive"],controls=dispatch_cases()
    tests={}
    for name,n in (("linux",27),("windows",20)):
        suite=ET.parse(HERE/f"ctest-{name}.xml").getroot()
        assert int(suite.get("tests"))==n and all(int(suite.get(k,"0"))==0 for k in ("failures","errors","disabled","skipped"))
        tests[name]=n
    totals={k:dict(n=len(rows),hits=sum(r["hit"] for r in rows.values()),repairs=sum(r["repaired"] for r in rows.values()),
                   unknown=sum(r["unknown"] for r in rows.values())) for k,rows in groups.items()}
    legacy47={}
    for mode in ("interval","smt"):
        file=f"original47-{mode}.json"
        now,before=read(HERE/file),read(HERE.parent/"phase14"/file)
        assert now["analyzer_sha256"]==digest(TOOL) and now["input_sha256"]==before["input_sha256"]
        def labels(data):
            return {r["entry"]:[r[k] for k in ("truth","verdict","reason","limits","suite")] for r in data["runs"]}
        assert len(labels(now))==47 and labels(now)==labels(before)
        legacy47[mode]={k:sum(row[k] for row in now["summary"]) for k in ("TP","TN","FP","FN","unknown")}
    score=dict(legacy47=legacy47,binary=digest(TOOL),baseline=digest(OLD/"baseline.json"),previous_holdout=digest(OLD/"scorecard.json"),
        cohorts=totals,cases=groups,signals2_controls=old_controls,dispatch_controls=controls,tests=tests,
        secondary_changes=secondary,evidence={p.name:digest(p) for p in sorted(HERE.iterdir())
                                               if p.suffix in (".json",".xml") and p.name!="scorecard.json"})
    (HERE/"scorecard.json").write_text(json.dumps(score,indent=2)+"\n",encoding="utf8")
    print(totals,tests)

if __name__=="__main__":
    main()
