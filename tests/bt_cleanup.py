"""Check that the default entry proves a release before cleanup of the observed board."""
import re

FIELD="BT::Blackboard::parent_bb_"


def check_point(report, source, strong):
    assert report["analysis_scope"]=="entry" and report["requested_boundary_line"] is None
    assert report["analysis_status"]=="complete",report["limitation"]
    point,=report["automatic_release_points"]
    site=point["site"]
    lines=source.splitlines()
    assert ".reset()" in lines[site["release_line"]-1] and ".expired()" in lines[site["observer_line"]-1]
    assert "unset(" in lines[site["unset_line"]-1] and site["release_line"]<site["observer_line"]<site["unset_line"]
    pair={site["parent_instance"],site["child_instance"]}
    assert len(pair)==2 and 0 not in pair
    assert point["verdict"]==("confirmed" if strong else "satisfied")
    snap,=[s for s in report["release_boundaries"] if s["event"]=="before_blackboard_cleanup"]
    assert snap["line"]==site["release_line"] and all(not o["roots"] for o in snap["objects"])
    assert set(point["lifetime"]["live_instances"] if strong else point["lifetime"]["released_instances"])==pair
    assert not report["live_groups"] or report["live_groups"]==[0]
    if strong:
        assert set(snap["cycle_cores"][0])==pair
        assert any(d["ownership"]=="retained" and d["boundary_line"]==snap["line"] for d in report["diagnostics"])
        assert report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS",report["cegis"]
        selected=report["cegis"]["selected"]
        assert [f["field"] for f in report["joint_repair"]["fields"] if f["field_id"] in selected]==[FIELD]
        v=report["repair_verification"]
        after,=v["automatic_release_points"]
        assert after["site"]==site and after["verdict"]=="satisfied" and set(after["lifetime"]["released_instances"])==pair
        assert v["states"]>0 and not v["counterexamples"] and not v["cutoffs"]
    else:
        assert not report["diagnostics"] and not report["cegis"]["selected"]
    return point


def regression(src,probe,initial,edits,analyze):
    results={}
    baseline=analyze("cycle_release")
    check_point(baseline,initial,False)
    self_cycle=initial.replace('    child.reset();','    child->set("self",child);\n    child.reset();',1)
    probe.write_text(self_cycle)
    other=analyze("cycle_release")
    assert other["analysis_status"]=="complete" and not other["automatic_release_points"]
    assert any(d["ownership"]=="retained" for d in other["diagnostics"])
    results["separate_self_cycle"]=other
    probe.write_text(initial)
    originals={p:(src/p).read_bytes() for p,*_ in edits}
    try:
        for p,old,new,count in edits:
            file=src/p
            s=file.read_text()
            assert s.count(old)==count
            file.write_text(s.replace(old,new))
        strong=analyze("cycle_release")
        check_point(strong,initial,True)
        results.update(weak=baseline,strong=strong)
        head,tail=initial.split("int navigation_release()",1)
        shifted="\n\n"+re.sub(r"\bobserved\b","sentinel",head.replace("cycle_release","review_release").replace('"child"','"link"'))
        cases={
            "renamed":(shifted,True),
            "last_alias":(head.replace("    parent.reset();","    auto last=parent; parent.reset();\n    last.reset();"),True),
            "legal_owner":(head.replace("    child.reset();","    auto extra=child;\n    child.reset();"),False),
            "unrelated_observer":(head.replace("if(auto retained=observed.lock())","if(auto retained=other.lock())")
                .replace('    child.reset();','    std::weak_ptr<Board> other=parent;\n    child.reset();'),False),
            "already_unset":(head.replace("    child.reset();",'    parent->unset("child");\n    child.reset();'),False),
            "not_returned":(head.replace("return freed;","return 0;"),False)}
        for label,(body,expected) in cases.items():
            source=body+"int navigation_release()"+tail
            if label=="renamed": source=re.sub(r"\bcycle_release\s*\(", "review_release(",source)
            probe.write_text(source)
            report=analyze("review_release" if label=="renamed" else "cycle_release")
            if expected: check_point(report,source,True)
            else:
                assert report["analysis_status"]=="complete",report["limitation"]
                assert not report["automatic_release_points"] and not report["cegis"]["selected"]
            results[label]=report
        probe.write_text(initial.replace('retained->unset("child")','retained->unset("other")',1))
        wrong=analyze("cycle_release")
        assert wrong["analysis_status"]=="complete" and not wrong["automatic_release_points"]
        assert any(d["ownership"]=="retained" for d in wrong["diagnostics"])
        results["wrong_cleanup_key"]=wrong
        probe.write_text(initial)
        limited=analyze("cycle_release","--max-states","1")
        assert limited["analysis_status"]=="inconclusive" and not limited["cegis"]["selected"]
        results["budget"]=limited
        return results
    finally:
        for p,data in originals.items(): (src/p).write_bytes(data)
        probe.write_text(initial)
