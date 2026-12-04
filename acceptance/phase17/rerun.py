"""Rebuild each frozen upstream injection and independently exercise selected source edits."""
import argparse
import json
import sys
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent / "phase9"))
from run_upstream import (ARCH, PINS, REGISTRY, ROOT, FROZEN, FIELD, apply_parent_repair,
                          checkpoint_rules, probe_spd, run, save, sha)
sys.path.insert(0,str(ROOT / "tests"))
from bt_cache_repair import apply_selected
from bt_cache_regression import CASES, check
from bt_cleanup import check_point

from spdlog_cache_repair import apply_selected as apply_spd, EXPECTED
from spdlog_caches import CACHE, check_cache
from spdlog_shutdown import check as check_shutdown


def study(project, tool, work):
    archive = ROOT/"build-acceptance"/ARCH[project]
    previous = json.loads((FROZEN/f"injections-{project}.json").read_text())
    assert sha(archive)==PINS[project]==previous["archive"]
    with tarfile.open(archive) as tar:
        tar.extractall(work, filter="data")
    bt = project=="bt"
    src = work/("BehaviorTree.CPP-4.6.2" if bt else "spdlog-1.14.1")
    build = work/"build"
    probe = src/"final_probe.cpp"
    source = (FROZEN/"bt_injection_probe.cpp").read_text() if bt else probe_spd()
    probe.write_text(source)
    target = "behaviortree_cpp" if bt else "spdlog::spdlog_header_only"
    with (src/"CMakeLists.txt").open("a") as f:
        f.write(f"\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE {target})\n")
    opts = (["-DBTCPP_GROOT_INTERFACE=OFF","-DBTCPP_SQLITE_LOGGING=OFF","-DBTCPP_UNIT_TESTS=OFF",
             "-DBTCPP_BUILD_TOOLS=OFF","-DBTCPP_EXAMPLES=OFF"] if bt else ["-DSPDLOG_BUILD_EXAMPLE=OFF"])
    run(["cmake","-S",src,"-B",build,"-DCMAKE_EXPORT_COMPILE_COMMANDS=ON","-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0",*opts])
    db = build/"compile_commands.json"
    baseline_db = FROZEN/f"compile_commands-{project}.json"
    old_work = Path(previous["compile_command"]["directory"]).parent
    assert sha(baseline_db)==previous["database_sha256"]
    assert db.read_bytes().replace(bytes(work),bytes(old_work))==baseline_db.read_bytes()

    def compile_probe():
        run(["cmake","--build",build,"--target","final_probe","--parallel","5"],timeout=1000)

    def native(case):
        obs=run([build/"final_probe",case] if bt else [build/"final_probe"],timeout=30)
        return int(obs) if bt else json.loads(obs)

    def analyze(case, *args):
        return json.loads(run([tool,"-p",build,"--entry",case if bt else "main","--constraint-engine","smt",
                               "--repair","maxsmt-cegis","--format","json",*args,probe]))

    def observe_behavior():
        try:
            probe.write_text((HERE.parent/"phase9/board_behavior.cpp").read_text())
            compile_probe()
            return json.loads(run([build/"final_probe"]))
        finally:
            probe.write_text(source)
            compile_probe()

    def cache_business(entries):
        try:
            probe.write_bytes((HERE.parent/"phase14/cache_behavior.cpp").read_bytes())
            compile_probe()
            return {entry:json.loads(run([build/"final_probe",entry])) for entry in entries}
        finally:
            probe.write_text(source)
            compile_probe()

    def checkpoint():
        rules, boundary=checkpoint_rules(source,work)
        return dict(rules=rules.read_text(),business_rule=(work/"business.rules").read_text(),
                    report=analyze("cycle_release","--contracts",rules,"--behavior-contracts",work/"business.rules",
                    "--boundary-line",str(boundary)),native=native("cycle_release"),business=observe_behavior())

    compile_probe()
    cases=[r for r in REGISTRY if r[0]==project]
    clean={case:native(case) for _,case,*_ in cases}
    base_reports={case:analyze(case) for case in (clean if bt else ["main"])}
    reports=dict(tool_sha256=sha(tool),archive_sha256=sha(archive),baseline_database=sha(baseline_db),
                 database_sha256=sha(db),compile_commands=json.loads(db.read_text()),baseline_static=base_reports,
                 runs=[],checkpoint={})
    if bt:
        reports["checkpoint"]["upstream"]=checkpoint()
        reports["cache_business_baseline"]=cache_business(CASES)
    for _,case,metric,expected,edits in cases:
        originals={p:(src/p).read_text() for p,_,_,_ in edits}
        for p,old,new,count in edits:
            path=src/p
            text=path.read_text()
            assert text.count(old)==count
            path.write_text(text.replace(old,new))
        compile_probe()
        observed=native(case)
        baseline=clean[case] if bt else clean[case][metric]
        actual=observed if bt else observed[metric]
        row=dict(id=case,metric=metric,original=clean[case],variant=observed,
                 reproduced=baseline==expected and actual!=expected,report=analyze(case))
        assert row["reproduced"]
        if bt and case in CASES:
            check(row["report"],case,0)
            row["injected_business"]=cache_business([case])[case]
            repair=apply_selected(src,row["report"])
            compile_probe()
            repair["native"]=native(case)
            repair["all_probe_returns"]={entry:native(entry) for entry in clean}
            repair["business"]=cache_business([case])[case]
            repair["report"]=analyze(case)
            check(repair["report"],case,1)
            assert not repair["report"]["cegis"]["selected"]
            assert repair["all_probe_returns"]==clean and repair["native"]==1
            expected=reports["cache_business_baseline"][case]
            assert all(v==1 for v in expected.values()) and repair["business"]==expected
            assert row["injected_business"]==dict(expected,released_at_deadline=0,destructors_at_deadline=0)
            row["applied_repair"]=repair
        elif not bt:
            if case in CACHE:
                check_cache(row["report"],case)
            else:
                check_shutdown(row["report"],case,source,False)
            repaired=apply_spd(src,row["report"])
            compile_probe()
            repaired["native_runs"]=[native(case) for _ in range(3)]
            assert all(obs==clean[case] for obs in repaired["native_runs"])
            repaired["report"]=analyze(case)
            trace=check_shutdown(repaired["report"],"original",source,False)
            assert trace["metrics"]==EXPECTED and all(c["verdict"]=="satisfied" for c in trace["contracts"])
            assert not repaired["report"]["cegis"]["selected"]
            row["applied_repair"]=repaired
        elif case=="cycle_release":
            check_point(base_reports[case],source,False)
            check_point(row["report"],source,True)
            reports["checkpoint"]["injected"]=checkpoint()
            report=row["report"]
            declarations={f["field_id"]:f["field"] for f in report["joint_repair"]["fields"]}
            selected=[declarations[key] for key in report["cegis"]["selected"]]
            assert selected==[FIELD]
            patch=apply_parent_repair(src,selected)
            compile_probe()
            repaired_report=analyze(case)
            check_point(repaired_report,source,False)
            returns={entry:native(entry) for entry in clean}
            assert returns==clean
            measured=observe_behavior()
            assert measured==reports["checkpoint"]["upstream"]["business"]
            row["applied_repair"]=dict(selected=selected,patch=patch,report=repaired_report,
                native=returns[case],all_probe_returns=returns,business=measured)
            repaired=reports["checkpoint"]["repaired"]=checkpoint()
            repaired.update(selected=selected,patch=patch)
        else:
            raise AssertionError(case)
        for p,old in originals.items():
            path=src/p
            if path.read_text()!=old:
                path.write_text(old)
        reports["runs"].append(row)
        print(project,case,"reproduced",row["report"]["cegis"]["status"],flush=True)
    compile_probe()
    for row in reports["runs"]:
        row["restored"]=native(row["id"])
        assert row["restored"]==row["original"]
    save(HERE/f"upstream-{project}.json",reports)
    if bt:
        checks=reports["checkpoint"]
        for label, required in (("upstream","satisfied"),("injected","confirmed"),("repaired","satisfied")):
            obs=checks[label]
            assert [c["verdict"] for c in obs["report"]["recovery_contracts"]]==[required,required]
            expected=label!="injected"
            assert obs["native"]==int(expected)
            business=obs["business"]
            assert all(business[k] for k in ("reads","alive_before","cleanup_ok","live_lookup","local_lookup"))
            assert business["destroyed_at_deadline"]==2*int(expected)
            assert business["released_before_cleanup"]==business["expired_parent_fallback"]==int(expected)
        assert checks["repaired"]["business"]==checks["upstream"]["business"]



if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool",type=Path)
    parser.add_argument("project",choices=("bt","spd","all"),nargs="?",default="all")
    args=parser.parse_args()
    for project in (("bt","spd") if args.project=="all" else (args.project,)):
        with tempfile.TemporaryDirectory(prefix="spcycle-phase17-") as directory:
            study(project,args.tool.resolve(),Path(directory))
