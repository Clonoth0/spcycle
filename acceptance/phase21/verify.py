"""Recompute cohort metrics from default reports, native results and the frozen truth."""
import json
import xml.etree.ElementTree as ET
from signals import HERE, OLD, ROOT, read, sha

TOOL = ROOT/"build-acceptance/linux-phase21-final/spcycle"

def violations(report, project):
    traces = report["blackboard_protocol" if project=="bt" else "spdlog_protocol"]
    return {c["contract"] for trace in traces for c in trace["contracts"]
            if c["verdict"]=="violated" and c["line"]>0 and c["object_instance"]>0}

def verified(report, edit):
    return bool(edit and edit["patch"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
                and report["cegis"]["selected"] and edit["report"]["analysis_status"]=="complete"
                and not edit["report"]["cegis"]["selected"])

def score(report, hit, fixed):
    assert report["requested_boundary_line"] is None
    unknown = report["analysis_status"]!="complete"
    return dict(hit=hit and not unknown, repaired=fixed and not unknown, unknown=unknown, reason=report["limitation"])

def legacy(project, original, variants, secondary):
    current = read(HERE/f"upstream-{project}.json")
    frozen = read(OLD/f"upstream-{project}.json")
    assert current["tool_sha256"]==sha(TOOL)
    assert all(current[k]==frozen[k] for k in ("baseline_database","archive_sha256"))
    previous = {r["id"]:r for r in frozen["runs"]}
    assert len(current["runs"])==6 and {r["id"] for r in current["runs"]}==set(previous)
    for row in current["runs"]:
        key = row["id"]
        prev = previous[key]
        report = row["report"]
        metric = row["metric"]
        assert metric==prev["metric"] and row["reproduced"] and row["restored"]==row["original"]==prev["original"]
        if key=="pool_owner":
            changed = {k:[prev["variant"][k],v] for k,v in row["variant"].items() if prev["variant"][k]!=v}
            assert set(changed)<={"sink_released","worker_stopped_final"} and row["variant"][metric]==0
            secondary[key]=changed
        else:
            assert row["variant"]==prev["variant"]
        if key=="cycle_release":
            hit=any(p["verdict"]=="confirmed" for p in report["automatic_release_points"])
        else:
            hit=("released_at_return" if project=="bt" else metric) in violations(report,project)
        patch=row.get("applied_repair")
        fixed=verified(report,patch)
        if fixed and project=="bt":
            business=(frozen["checkpoint"]["upstream"]["business"] if key=="cycle_release"
                      else frozen["cache_business_baseline"][key])
            fixed=patch["business"]==business and patch["all_probe_returns"]=={k:v["original"] for k,v in previous.items()}
        elif fixed:
            fixed=patch["native_runs"]==[prev["original"]]*3
        original[key]=score(report,hit,fixed)
    current=read(HERE/f"evaluate-{project}.json")
    truth=read(OLD.parent/"phase18"/f"truth-{project}.json")
    assert current["binary"]==sha(TOOL) and all(current[k]==truth[k] for k in ("design","freeze","database","probe","archive"))
    cases=[c for c in read(OLD.parent/"phase18/design.json")["cases"] if c["project"]==project]
    assert {c["id"] for c in cases}==set(current["cases"])
    for case in cases:
        key=case["id"]
        row=current["cases"][key]
        assert row["inputs"]==truth["cases"][key]["inputs"]
        report=row["report"]
        patch=row.get("applied")
        fixed=verified(report,patch) and patch["native"]==truth["controls"][case["entry"]]
        item=score(report,set(case["metrics"])<=violations(report,project),fixed)
        assert all(item[k]==row[k] for k in ("hit","repaired","unknown"))
        variants[key]=item

def comparable_traces(traces, source):
    # Edits change byte offsets. Match obligations at the same dispatch line and slot.
    compared=[]
    for t in traces:
        deliveries=[]
        for signature in t["business"]["required_deliveries"]:
            event, offset, slot=map(int, signature.split("/"))
            line=source.count(b"\n",0,offset)+1
            assert t["events"][event]==dict(event="delivered",line=line,slot=slot)
            deliveries.append((event,line,slot))
        compared.append({**t,"business":deliveries})
    return compared

def signals():
    results=read(HERE/"signals-results.json")
    truth=read(OLD/"signals-truth.json")
    cases=read(OLD/"registration.json")["cases"]
    assert results["binary"]==sha(TOOL) and results["truth"]==sha(OLD/"signals-truth.json")
    assert set(results["rows"])==set(cases)
    positive,controls={},{}
    for key,case in cases.items():
        row=results["rows"][key]
        report=row["report"]
        traces={t["input"]["keep"]:t for t in report["signals2_protocol"]}
        assert set(traces)=={True,False} and report["requested_boundary_line"] is None
        for keep,t in traces.items():
            p,=t["observers"]
            assert p["site"]["input"]=={"keep":keep} and p["site"]["observer_line"]>0 and p["site"]["target_instance"]>0
            assert int(p["verdict"]=="satisfied")+10*t["delivered"]==case["original"][int(keep)]
        hit=any(p["verdict"]=="confirmed" and p["site"]["input"]=={"keep":True}
                for p in report["automatic_release_points"])
        assert hit==row["hit"]
        if case["positive"]:
            patch=row.get("applied")
            fixed=verified(report,patch)
            if fixed:
                expected={**truth["native"], key:[case["correct"]]*3}
                fixed=patch["native"]==expected and patch["fields"]==[case["field"]]
                source=(OLD/"signals.cpp").read_bytes()
                modified=source
                edits=[e for f in report["joint_repair"]["fields"] if f["field_id"] in report["cegis"]["selected"]
                       for e in [f["type_edit"],*f["use_edits"]]]
                for e in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
                    at=e["byte_offset"]
                    end=at+len(e["old"].encode())
                    assert modified[at:end]==e["old"].encode()
                    modified=modified[:at]+e["new"].encode()+modified[end:]
                replays=report["cegis"]["iterations"][-1]["verification"]["signals2_reexecution"]
                assert comparable_traces(replays,source)==comparable_traces(patch["report"]["signals2_protocol"],modified)
            assert fixed==row["repaired"]
            positive[key]=score(report,hit,fixed)
        else:
            controls[key]=dict(confirmed_legal=report["analysis_status"]=="complete" and all(
                p["verdict"]=="satisfied" for t in traces.values() for p in t["observers"]),
                false_positive=hit,recommended=bool(report["cegis"]["selected"]),unknown=row["unknown"],reason=report["limitation"])
    counter=results["required_delivery_counterexample"]
    assert counter["original"]==[[1,11]]*3 and counter["forced_weak"]==[[1,1]]*3
    return positive,controls

def main():
    seal=read(OLD/"new-freeze.json")
    assert sha(ROOT/seal["binary"])==seal["sha256"] and sha(ROOT/seal["source_archive"])==seal["archive_sha256"]
    assert all(sha(OLD/k)==h for k,h in {**seal["evidence"],**seal["ctest"]}.items())
    assert sha(OLD/"signals-results.json")==read(OLD/"scorecard.json")["holdout_results"]
    tests={}
    for platform,count in (("linux",26),("windows",20)):
        suite=ET.parse(HERE/f"ctest-{platform}.xml").getroot()
        assert int(suite.get("tests"))==count and all(int(suite.get(k,"0"))==0 for k in ("errors","failures","skipped","disabled"))
        tests[platform]=count
    original,variants,secondary={},{},{}
    for project in ("bt","spd"):
        legacy(project,original,variants,secondary)
    positive,controls=signals()
    cases=dict(original=original,variants=variants,signals2_positive=positive)
    cohorts={k:dict(n=len(v),hits=sum(x["hit"] for x in v.values()),repairs=sum(x["repaired"] for x in v.values()),
                    unknown=sum(x["unknown"] for x in v.values())) for k,v in cases.items()}
    output=dict(analyzer=sha(TOOL),baseline_seal=sha(OLD/"new-freeze.json"),frozen_scorecard=sha(OLD/"scorecard.json"),
                cohorts=cohorts,signals2_controls=controls,cases=cases,tests=tests,secondary_changes=secondary,
                evidence={p.name:sha(p) for p in sorted(HERE.iterdir()) if p.suffix in (".json",".xml") and p.name!="scorecard.json"})
    (HERE/"scorecard.json").write_bytes((json.dumps(output,indent=2)+"\n").encode())
    print(cohorts, controls)

if __name__=="__main__":
    main()
