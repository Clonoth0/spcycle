"""Recompute the holdout score separately from the frozen development cohorts."""
from collections import Counter
from freeze import HERE, PREV, check, digest, read, record
from study import PLAN, TRUTH, verdict

def audit():
    seal=check()
    reg=read(PLAN)
    truth=read(TRUTH)
    evaluated=read(HERE/"evaluation.json")
    assert evaluated["baseline"]==reg["baseline"]==digest(HERE/"baseline.json")
    assert evaluated["analyzer"]==reg["analyzer"]==seal["analyzer_sha256"]
    assert evaluated["registration"]==truth["registration"]==digest(PLAN)
    assert evaluated["truth"]==digest(TRUTH)
    assert reg["source"]==truth["source"]==digest(HERE/"probe.cpp")
    assert reg["boost_headers_truth"]==truth["boost_headers_truth"]==digest(PREV.parent/"phase20/signals-truth.json")
    assert set(evaluated["rows"])==set(truth["native"])==set(reg["cases"])
    assert not truth["preregistration_mismatches"]
    result={}
    reasons=Counter()
    for name,case in reg["cases"].items():
        original=truth["native"][name]
        assert len(original)==reg["repetitions"] and all(pair==case["original"] for pair in original)
        control=truth["native"][case["family"]+"_weak"]
        assert all(pair==case["correct"] for pair in control)
        row=evaluated["rows"][name]
        report=row.get("report")
        if report is None:
            assert row["verdict"]=="unknown" and row["reason"]
            status,reason,selected="unknown",row["reason"],[]
        else:
            assert report["entry"]==name and report["requested_boundary_line"] is None
            assert report["constraint_backend"]=="smt" and report["execution_model"]=="explicit_stack"
            status,reason=verdict(report,case,reg)
            assert (status,reason)==(row["verdict"],row["reason"])
            selected=report["cegis"]["selected"]
        attempt=bool(selected and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS")
        assert attempt==row["attempted"]
        fixed=False
        if attempt and row.get("patch") and "post_report" in row:
            post=row["post_report"]
            fixed=(case["positive"] and row["native"]=={**truth["native"],name:control}
                   and post["analysis_status"]=="complete" and not post["cegis"]["selected"]
                   and not any(p["verdict"]=="confirmed" for p in post["automatic_release_points"]))
        assert fixed==row["repaired"]
        if status=="unknown":
            reasons[reason]+=1
        result[name]=dict(positive=case["positive"],verdict=status,selected=selected,attempted=attempt,
                          actual_repair=fixed,reason=reason,original=case["original"],expected=case["correct"])
    positive=[r for r in result.values() if r["positive"]]
    controls=[r for r in result.values() if not r["positive"]]
    allrows=list(result.values())
    stats=dict(positive=dict(n=len(positive),hits=sum(r["verdict"]=="hit" for r in positive),
                   actual_repairs=sum(r["actual_repair"] for r in positive),unknown=sum(r["verdict"]=="unknown" for r in positive)),
               controls=dict(n=len(controls),confirmed_legal=sum(r["verdict"]=="legal" for r in controls),
                   false_positives=sum(r["verdict"]=="false_positive" for r in controls),unknown=sum(r["verdict"]=="unknown" for r in controls)),
               total=dict(n=len(allrows),unknown=sum(r["verdict"]=="unknown" for r in allrows),
                   selected=sum(bool(r["selected"]) for r in allrows),physical_attempts=sum(r["attempted"] for r in allrows)))
    record(HERE/"scorecard.json",dict(stats=stats,unknown_reasons=dict(reasons),cases=result,
           frozen_binary=evaluated["analyzer"],frozen_development_scorecard=digest(PREV/"scorecard.json"),
           evidence={p.name:digest(p) for p in (HERE/"baseline.json",PLAN,TRUTH,HERE/"evaluation.json")}))
    return stats

if __name__=="__main__":
    print(audit())
