"""Score native repairs independently of detection and compare the two fixed cohorts."""
import hashlib
import json
import xml.etree.ElementTree as ET
from pathlib import Path
from rerun import HERE, ROOT, module

def read(p):
    return json.loads(p.read_bytes())

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def row(report,hit,repaired,applied):
    assert report["analysis_scope"]=="entry" and report["requested_boundary_line"] is None
    unknown=report["analysis_status"]=="inconclusive"
    return dict(hit=bool(hit and not unknown),native_repair=bool(repaired),unknown=unknown,
                reason=report["limitation"],fields=applied.get("fields",applied.get("selected",[])))

def main():
    prior=HERE.parent/"phase18"
    previous=read(prior/"scorecard.json")
    assert all(sha(prior/p)==h for p,h in previous["evidence_sha256"].items())
    freeze=read(prior/"freeze.json")
    assert sha(ROOT/freeze["zip"])==freeze["sha256"]
    old=read(HERE.parent/"phase17/summary.json")
    truth=module(prior/"study.py")
    assert truth.truth_lock()==read(prior/"truth-lock.json")
    binary=sha(ROOT/"build-acceptance/linux-phase19/spcycle")
    out=dict(binary=binary,baseline_archive=freeze["sha256"],ctest={},original={},variants={},counts={})
    for platform,expected in [("linux",23),("windows",19)]:
        suite=ET.parse(HERE/f"ctest-{platform}.xml").getroot()
        assert int(suite.attrib["tests"])==expected and all(int(suite.get(k,"0"))==0 for k in ("errors","failures","skipped","disabled"))
        out["ctest"][platform]=expected
    native_slots=read(HERE/"slot-native.json")
    expected={"empty_forwarded_result":1,"after_second_creation":0,"after_third_creation":1,"explicit_slot_reset":1}
    assert native_slots=={k:[v]*3 for k,v in expected.items()}
    out["slot_native"]=native_slots
    windows=sha(ROOT/"build-acceptance/windows-phase19/spcycle.exe")
    out["windows_binary"]=windows
    out["original47"]={}
    for backend in ("interval","smt"):
        now=read(HERE/f"original47-{backend}.json")
        then=read(HERE.parent/"phase17"/f"original47-{backend}.json")
        def labels(data):
            return {r["entry"]: tuple(r[k] for k in ("truth","verdict","reason","limits","suite")) for r in data["runs"]}
        assert len(now["runs"])==47 and labels(now)==labels(then) and now["input_sha256"]==then["input_sha256"]
        assert now["analyzer_sha256"]==windows
        out["original47"][backend]={k:sum(s[k] for s in now["summary"]) for k in ("TP","TN","FP","FN","unknown")}
    for project in ("bt","spd"):
        earlier=read(HERE.parent/"phase17"/f"upstream-{project}.json")
        records=read(HERE/f"upstream-{project}.json")
        assert records["tool_sha256"]==binary and records["baseline_database"]==earlier["baseline_database"]
        former={r["id"]:r for r in earlier["runs"]}
        assert {r["id"] for r in records["runs"]}==set(former)
        for r in records["runs"]:
            key=r["id"]
            assert r["original"]==former[key]["original"] and r["variant"]==former[key]["variant"] and r["reproduced"]
            assert r["original"]==r["restored"]
            report=r["report"]
            a=r.get("applied_repair",{})
            repaired=bool(a and a["patch"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS")
            if key=="cycle_release":
                hit=any(p["verdict"]=="confirmed" for p in report["automatic_release_points"])
                repaired=repaired and a["business"]==records["checkpoint"]["upstream"]["business"] and a["native"]==1
            elif project=="bt":
                hit="released_at_return" in truth.violations(report,project)
                repaired=repaired and a["business"]==records["cache_business_baseline"][key] and a["native"]==1
            else:
                hit=r["metric"] in truth.violations(report,project)
                repaired=repaired and a["native_runs"]==[r["original"]]*3
            if repaired:
                assert a["report"]["analysis_status"]=="complete" and not a["report"]["cegis"]["selected"]
            out["original"][key]=row(report,hit,repaired,a)
        actual=read(HERE/f"evaluate-{project}.json")
        native=read(prior/f"truth-{project}.json")
        assert actual["binary"]==binary and actual["seal"]==sha(prior/"truth-lock.json")
        assert all(actual[k]==native[k] for k in ["probe","archive","database","freeze","design"])
        cases={c["id"]:c for c in truth.CASES if c["project"]==project}
        assert set(cases)==set(actual["cases"])
        for r in actual["controls"].values():
            assert r["analysis_status"]=="complete" and not truth.violations(r,project) and not r["cegis"]["selected"]
        for k,r in actual["cases"].items():
            c=cases[k]
            assert r["inputs"]==native["cases"][k]["inputs"] and all(
                v[m]==0 for v in native["cases"][k]["native"] for m in c["metrics"])
            report=r["report"]
            hit=set(c["metrics"])<=set(truth.violations(report,project))
            a=r.get("applied",{})
            repaired=bool(a and a["patch"] and a["native"]==native["controls"][c["entry"]] and
                          report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and
                          not truth.violations(a["report"],project) and not a["report"]["cegis"]["selected"] and
                          a["report"]["analysis_status"]=="complete")
            if k in ("creation_history","sink_history"):
                for version in (report,a["report"]):
                    trace,=version["blackboard_protocol" if project=="bt" else "spdlog_protocol"]
                    events=trace["cache_events"]
                    assert any(e["action"]=="store" and e["cache"]["slot"]==1 and
                               e["cache"]["source_slot"]==0 for e in events)
                    assert [e["cache"]["slot"] for e in events if e["action"] in
                            ("main_thread_exit","static_destruction")]==[1,0]
            entry=row(report,hit,repaired,a)
            assert (entry["hit"],repaired,entry["unknown"])==(r["hit"],r["repaired"],r["unknown"])
            entry["before"]=previous["projects"][project]["cases"][k]["limitation"]
            out["variants"][k]=entry
    assert set(old["injections"])==set(out["original"])
    def counts(rows):
        return dict(n=len(rows),hits=sum(r["hit"] for r in rows),
                    actual_repairs=sum(r["native_repair"] for r in rows),unknown=sum(r["unknown"] for r in rows))
    out["per_project"]={}
    for cohort in ("original","variants"):
        out["counts"][cohort]=counts(list(out[cohort].values()))
        out["per_project"][cohort]={}
        for project in ("bt","spd"):
            keys=([k for k,r in old["injections"].items() if r["project"]==project] if cohort=="original"
                  else [c["id"] for c in truth.CASES if c["project"]==project])
            out["per_project"][cohort][project]=counts([out[cohort][k] for k in keys])
    files=list(HERE.glob("*.xml"))+list(HERE.glob("upstream-*.json"))+list(HERE.glob("evaluate-*.json"))+list(HERE.glob("original47-*.json"))+[HERE/"slot-native.json"]
    out["evidence"]={p.name:sha(p) for p in sorted(files)}
    source_files=list((ROOT/"src").glob("*"))+[ROOT/"CMakeLists.txt",ROOT/"tests/cache_history.py",
        HERE/"rerun.py",HERE/"verify.py"]
    out["source_sha256"]={p.relative_to(ROOT).as_posix():sha(p) for p in sorted(source_files) if p.is_file()}
    (HERE/"scorecard.json").write_bytes((json.dumps(out,indent=2)+"\n").encode())
    print(out["counts"],out["ctest"])

if __name__=="__main__":
    main()
