"""Audit cohort decisions against locked evidence without running the analyzer."""
from collections import Counter
from freeze import HERE, check, digest, read, record

def sites(report,case,flag):
    return [p for p in report.get("automatic_release_points",[]) if p["site"]["observer_line"]==case["deadline_line"]
            and p["site"]["input"].get("drop") is flag and p["site"].get("target_instance",0)>0]

def decision(report,case,corrected=False):
    if report["analysis_status"]!="complete":
        return "unknown",report["limitation"] or report["analysis_status"]
    witnessed=sites(report,case,True)
    if not corrected and case["positive"]:
        if any(p["verdict"]=="confirmed" for p in witnessed):
            return "hit",None
        return ("miss",None) if witnessed and all(p["verdict"]=="satisfied" for p in witnessed) else ("unknown","missing deadline witness")
    if any(p["verdict"]=="confirmed" for p in report.get("automatic_release_points",[])) or report["cegis"]["selected"]:
        return "false_positive","reported violation or repair on legal variant"
    traces={t["input"].get("drop"):t for t in report.get("signals2_protocol",[])}
    if set(traces)!={False,True} or not witnessed:
        return "unknown","missing input or release observation"
    for flag,t in traces.items():
        expected=case["correct" if corrected else "original"][int(flag)]
        points={p["site"]["observer_line"]:p for p in t["observers"] if p["site"]["input"].get("drop") is flag}
        if any(line not in points for line in case["observations"]):
            return "unknown","missing lifetime snapshots"
        snapshots=[points[line].get("expired") for line in case["observations"]]
        if snapshots!=[expected["digits"][i] for i in (0,3,4,5)]:
            return "unknown","lifetime snapshots disagree with registered truth"
        labels={}
        writes=[]
        for e in t["events"]:
            if e["event"]=="connect":
                labels[e["slot"]]={case["target_connect"]:"T",case["marker_connect"]:"M"}.get(e["line"])
            if e["event"]=="delivered":
                who=labels.get(e["slot"])
                depth={case["outer_line"]:"1",case["inner_line"]:"2"}.get(e["line"])
                if not who or not depth:
                    return "unknown","unresolved write source or dispatch level"
                writes.append(depth+who)
        if writes!=expected["writes"]:
            return "unknown","inner/outer write order or counts disagree with native truth"
    return "legal",None

def audit():
    seal=check()
    reg=read(HERE/"registration.json")
    native=read(HERE/"native-truth.json")
    result=read(HERE/"evaluation.json")
    assert reg["analyzer"]==result["analyzer"]==seal["analyzer_sha256"]
    assert reg["source"]==native["source"]==digest(HERE/"probe.cpp")
    assert reg["baseline"]==result["baseline"]==digest(HERE/"baseline.json")
    assert native["registration"]==result["registration"]==digest(HERE/"registration.json")
    assert all(digest(HERE/f)==h for f,h in reg["files"].items())
    assert result["truth"]==digest(HERE/"native-truth.json") and not native["deviations"]
    assert set(result["rows"])==set(native["native"])==set(reg["cases"])
    reasons=Counter()
    cases={}
    for entry,c in reg["cases"].items():
        native_runs=native["native"][entry]
        assert len(native_runs)==reg["repetitions"] and all(pair==native_runs[0] for pair in native_runs)
        for i,sample in enumerate(native_runs[0]):
            assert all(sample[k]==v for k,v in c["original"][i].items())
        row=result["rows"][entry]
        report=row.get("report")
        if report is None:
            assert row.get("execution_error")
            verdict,reason="unknown",row["execution_error"]
        else:
            assert report["requested_boundary_line"] is None and report["entry"]==entry
            verdict,reason=decision(report,c)
        assert (verdict,reason)==(row["verdict"],row["reason"])
        attempt=bool(report and report["cegis"]["selected"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS")
        assert attempt==row["attempted"]
        fixed=False
        if attempt and row.get("patch") and row.get("post_report"):
            oracle=native["native"][c["family"]+"_weak"]
            fixed=c["positive"] and row["native"]=={**native["native"],entry:oracle} and decision(row["post_report"],c,True)[0]=="legal"
        assert bool(fixed)==row["repaired"]
        if verdict=="unknown": reasons[reason]+=1
        cases[entry]=dict(positive=c["positive"],verdict=verdict,reason=reason,attempted=attempt,repaired=bool(fixed))
    pos=[r for r in cases.values() if r["positive"]]
    neg=[r for r in cases.values() if not r["positive"]]
    stats=dict(positive=dict(n=len(pos),hits=sum(r["verdict"]=="hit" for r in pos),repairs=sum(r["repaired"] for r in pos),
                            misses=sum(r["verdict"]=="miss" for r in pos),unknown=sum(r["verdict"]=="unknown" for r in pos)),
               controls=dict(n=len(neg),legal=sum(r["verdict"]=="legal" for r in neg),false_positives=sum(r["verdict"]=="false_positive" for r in neg),
                            unknown=sum(r["verdict"]=="unknown" for r in neg)),
               all_cases=dict(n=len(cases),unknown=sum(reasons.values()),physical_attempts=sum(r["attempted"] for r in cases.values())))
    record(HERE/"scorecard.json",dict(stats=stats,cases=cases,unknown_reasons=dict(reasons),
           evidence={k:digest(HERE/k) for k in ("baseline.json","registration.json","native-truth.json","evaluation.json")}))
    print(stats)
if __name__=="__main__": audit()
