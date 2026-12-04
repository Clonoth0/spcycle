"""Recompute three disjoint scorecards from default reports, physical patches and native runs."""
from seal import HERE,ROOT,read,sha
import json

def contracts(report,project):
    traces=report["blackboard_protocol" if project=="bt" else "spdlog_protocol"]
    return {c["contract"] for t in traces for c in t["contracts"] if c["verdict"]=="violated"
            and c["line"]>0 and c["object_instance"]>0}

def totals(rows):
    return dict(n=len(rows),hits=sum(r["hit"] for r in rows),repairs=sum(r["repaired"] for r in rows),
                unknown=sum(r["unknown"] for r in rows))

def audit():
    seal=read(HERE/"new-freeze.json")
    assert sha(ROOT/seal["binary"])==seal["sha256"] and sha(ROOT/seal["source_archive"])==seal["archive_sha256"]
    assert all(sha(HERE/f)==h for f,h in {**seal["evidence"],**seal["ctest"]}.items())
    b=read(HERE/"baseline.json")
    assert sha(ROOT/b["archive"])==b["sha256"]
    old=HERE.parent/"phase19"
    groups={"original":{},"variants":{}}
    secondary_changes={}
    for project in ("bt","spd"):
        data=read(HERE/f"upstream-{project}.json")
        previous={r["id"]:r for r in read(old/f"upstream-{project}.json")["runs"]}
        assert data["tool_sha256"]==seal["sha256"]
        for row in data["runs"]:
            key=row["id"]
            r=row["report"]
            assert row["original"]==previous[key]["original"] and row["metric"]==previous[key]["metric"]
            if key=="pool_owner":
                old_variant=previous[key]["variant"]
                differences={k:[old_variant[k],v] for k,v in row["variant"].items() if v!=old_variant[k]}
                assert set(differences)<={"sink_released","worker_stopped_final"}
                assert row["variant"][row["metric"]]==old_variant[row["metric"]]==0
                secondary_changes[key]=differences
            else:
                assert row["variant"]==previous[key]["variant"]
            assert row["reproduced"] and row["restored"]==row["original"] and r["requested_boundary_line"] is None
            unknown=r["analysis_status"]!="complete"
            hit=(any(p["verdict"]=="confirmed" for p in r["automatic_release_points"]) if key=="cycle_release"
                 else ("released_at_return" if project=="bt" else row["metric"]) in contracts(r,project))
            patch=row.get("applied_repair",{})
            fixed=bool(patch and patch["patch"] and r["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and
                       patch["report"]["analysis_status"]=="complete" and not patch["report"]["cegis"]["selected"])
            if fixed and project=="bt":
                fixed=patch["all_probe_returns"]=={k:v["original"] for k,v in previous.items()} and patch["business"]==(
                    data["checkpoint"]["upstream"]["business"] if key=="cycle_release" else data["cache_business_baseline"][key])
            elif fixed:
                fixed=patch["native_runs"]==[row["original"]]*3
            groups["original"][key]=dict(project=project,hit=hit and not unknown,repaired=fixed,unknown=unknown,reason=r["limitation"])
        data=read(HERE/f"evaluate-{project}.json")
        truth=read(HERE.parent/"phase18"/f"truth-{project}.json")
        design=read(HERE.parent/"phase18/design.json")
        assert data["binary"]==seal["sha256"]
        for c in (c for c in design["cases"] if c["project"]==project):
            key=c["id"]
            row=data["cases"][key]
            assert row["inputs"]==truth["cases"][key]["inputs"]
            r=row["report"]; a=row.get("applied",{})
            unknown=r["analysis_status"]!="complete"
            hit=not unknown and set(c["metrics"])<=contracts(r,project)
            fixed=bool(a and a["patch"] and a["native"]==truth["controls"][c["entry"]] and
                       r["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and
                       a["report"]["analysis_status"]=="complete" and not a["report"]["cegis"]["selected"])
            assert (hit,fixed,unknown)==(row["hit"],row["repaired"],row["unknown"])
            groups["variants"][key]=dict(project=project,hit=hit,repaired=fixed,unknown=unknown,reason=r["limitation"])
    test=read(HERE/"development.json")
    assert test["retention"]["before"]["native"]==[[1,0]]*3 and test["retention"]["after"]["native"]==[[1,1]]*3
    assert test["business"]["rejection"]["repair_verification"]["status"]=="REJECTED"
    results=read(HERE/"signals-results.json")
    assert results["binary"]==seal["sha256"] and results["truth"]==seal["truth"]
    plan=read(HERE/"registration.json")["cases"]
    assert set(results["rows"])==set(plan)
    positive={}; controls={}
    for key,row in results["rows"].items():
        r=row["report"]
        assert row["positive"]==plan[key]["positive"] and (r is None or r["requested_boundary_line"] is None)
        score=dict(hit=row["hit"],repaired=row["repaired"],unknown=r is None or r["analysis_status"]!="complete",reason=r["limitation"] if r else row["execution_error"],
                   recommendation=r["cegis"]["selected"] if r else [])
        (positive if row["positive"] else controls)[key]=score
    groups["holdout_positive"]=positive
    output=dict(cohorts={k:totals(list(g.values())) for k,g in groups.items()},cases=groups,holdout_controls=controls,secondary_native_changes=secondary_changes,
                native_truth=seal["truth"],analyzer=seal["sha256"],holdout_results=sha(HERE/"signals-results.json"))
    (HERE/"scorecard.json").write_bytes((json.dumps(output,indent=2)+"\n").encode())
    print(output["cohorts"],controls)
if __name__=="__main__": audit()
