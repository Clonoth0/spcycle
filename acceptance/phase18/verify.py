"""Audit saved evidence and write the disjoint holdout scorecard (no build required)."""
from pathlib import Path
import json
from study import HERE, ROOT, BASE, CASES, REPEATS, digest, load, save, check_freeze, truth_lock

def statuses(report, project):
    assert report["requested_boundary_line"] is None and report["analysis_scope"]=="entry"
    traces = report["blackboard_protocol" if project=="bt" else "spdlog_protocol"]
    return {c["contract"]:c for t in traces for c in t["contracts"]}

def clean_report(report, project):
    contracts = statuses(report,project)
    expected = {"released_at_return"} if project=="bt" else {
        "released_after_drain","sink_released","pool_expired_at_release","queued_logger_alive","queued_logger_expired_final"}
    return (report["analysis_status"]=="complete" and report["boundary_reached"] and
            expected==set(contracts) and all(c["verdict"]=="satisfied" for c in contracts.values())
            and not report["cegis"]["selected"])

def verify():
    check_freeze()
    assert load(HERE/"truth-lock.json")==truth_lock()
    summary=load(ROOT/"acceptance/phase17/summary.json")
    freeze=load(HERE/"freeze.json")
    for name, h in summary["source_sha256"].items():
        assert h==freeze["files"][name]
    for name, h in summary["files"].items():
        assert h==freeze["files"]["acceptance/phase17/"+name]
    original=summary["injections"]
    assert len(original)==12 and all(c["default_hit"] and c["default_repair"] for c in original.values())
    out=dict(frozen_original=dict(n=12, hits=12, native_repairs=12),projects={})
    for project in ("bt","spd"):
        truth=load(HERE/f"truth-{project}.json")
        actual=load(HERE/f"evaluate-{project}.json")
        assert actual["binary"]==summary["binaries"]["linux"] and actual["seal"]==digest(HERE/"truth-lock.json")
        for name in ("design","freeze","database","archive","probe"):
            assert truth[name]==actual[name]
        assert actual["design"]==digest(HERE/"design.json") and actual["database"]==digest(BASE/f"compile_commands-{project}.json")
        selected=[c for c in CASES if c["project"]==project]
        assert set(c["id"] for c in selected)==set(truth["cases"])==set(actual["cases"])
        assert set(actual["controls"])==set(truth["controls"])=={c["entry"] for c in selected}
        results={}
        group=dict(n=len(selected), hits=0, native_repairs=0, unknown=0, complete_misses=0,
                   clean_entries=len(actual["controls"]), clean_verified=0, cases=results)
        for report in actual["controls"].values():
            group["clean_verified"]+=int(clean_report(report,project))
        for case in selected:
            key=case["id"]
            entry=case["entry"]
            row=actual["cases"][key]
            report=row["report"]
            assert report["entry"]==entry and row["inputs"]==truth["cases"][key]["inputs"]
            control=truth["controls"][entry]
            native=truth["cases"][key]["native"]
            assert len(control)==len(native)==REPEATS
            assert all(v==control[0] for v in control) and all(v==native[0] for v in native)
            assert all(control[0][m]==1 and native[0][m]==0 for m in case["metrics"])
            contracts=statuses(report,project)
            unknown=report["analysis_status"]=="inconclusive"
            hit=(report["analysis_status"]=="complete" and report["boundary_reached"] and
                 all(m in contracts and contracts[m]["verdict"]=="violated" and contracts[m]["line"]>0
                     and contracts[m]["object_instance"]>0 for m in case["metrics"]))
            applied=row.get("applied")
            repaired=False
            if applied:
                assert report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and report["cegis"]["selected"]
                assert applied["patch"] and applied["fields"]
                assert set(applied["fields"])=={f["field"] for f in report["joint_repair"]["fields"]
                                                if f["field_id"] in report["cegis"]["selected"]}
                repaired=applied["native"]==control and clean_report(applied["report"],project)
            assert (hit,unknown,repaired)==(row["hit"],row["unknown"],row["repaired"])
            results[key]=dict(entry=entry, hit=hit, native_repair=repaired, unknown=unknown,
                              limitation=report["limitation"], status=report["cegis"]["status"],
                              edits=applied["fields"] if applied else [], metrics=case["metrics"])
            group["hits"]+=int(hit)
            group["unknown"]+=int(unknown)
            group["complete_misses"]+=int(not hit and not unknown)
            group["native_repairs"]+=int(repaired)
        out["projects"][project]=group
    out["holdout_totals"]={k:sum(g[k] for g in out["projects"].values()) for k in
                           ("n","hits","native_repairs","unknown","complete_misses","clean_entries","clean_verified")}
    out["evidence_sha256"]={f.name:digest(f) for f in HERE.glob("*.json") if f.name!="scorecard.json"}
    save("scorecard.json",out)
    print(json.dumps(out["holdout_totals"]))

if __name__=="__main__":
    verify()
