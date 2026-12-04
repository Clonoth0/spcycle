"""Replay the phase-eight injection registry and adjudicate the BT pre-cleanup candidate."""
import argparse
import difflib
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FROZEN = HERE.parent/"phase8"
sys.path.insert(0, str(FROZEN))
from injections import ARCH, BC, BH, PINS, REGISTRY, probe_spd, sha

FIELD = "BT::Blackboard::parent_bb_"


def run(args, timeout=120, cwd=None):
    return subprocess.check_output(args, text=True, timeout=timeout, cwd=cwd)


def save(path, obj):
    path.write_text(json.dumps(obj, indent=2)+"\n", encoding="utf8")


def apply_parent_repair(src, selected):
    if selected != [FIELD]:
        raise ValueError(f"No native rewrite registered for {selected}")
    patch = []
    for filename in (BH, BC):
        path = src/filename
        old = path.read_text()
        if filename == BH:
            edited, n = re.subn(r"std::shared_ptr<Blackboard>(\s+parent_bb_;)",r"std::weak_ptr<Blackboard>\1",old)
            assert n==1
        else:
            edited, n = re.subn(r"\bparent_bb_\b(?!\.lock\()", "parent_bb_.lock()", old)
            assert n==6
        path.write_text(edited)
        patch.extend(difflib.unified_diff(old.splitlines(), edited.splitlines(), filename, filename, lineterm=""))
    return patch


def checkpoint_rules(source,work):
    lines=source.splitlines()
    parent=lines.index("    auto parent=Board::create();")+1
    child=lines.index("    auto child=Board::create(parent);")+1
    boundary=lines.index("    parent.reset();")+1
    rules=work/"checkpoint.rules"
    rules.write_text(f"parent cycle_release release_by factory-call:{parent} after:{boundary}\n"
                     f"child cycle_release release_by factory-call:{child} after:{boundary}\n")
    (work/"business.rules").write_text("released_before_cleanup cycle_release return_in 1\n")
    return rules,boundary


def static_checkpoint(tool,work):
    previous=json.loads((FROZEN/"injections-bt.json").read_text())
    database=FROZEN/"compile_commands-bt.json"
    assert sha(database)==previous["database_sha256"]
    old_work=Path(previous["compile_command"]["directory"]).parent
    with tarfile.open(ROOT/"build-acceptance"/ARCH["bt"]) as tar:
        tar.extractall(work, filter="data")
    build=work/"build"
    build.mkdir()
    (build/"compile_commands.json").write_text(database.read_text().replace(str(old_work),str(work)))
    src=work/"BehaviorTree.CPP-4.6.2"
    probe=src/"final_probe.cpp"
    source=(FROZEN/"bt_injection_probe.cpp").read_text()
    probe.write_text(source)
    rules,boundary=checkpoint_rules(source,work)
    for variant in ("upstream","injected"):
        if variant=="injected":
            for p,old,new,count in next(r[-1] for r in REGISTRY if r[1]=="cycle_release"):
                path=src/p
                text=path.read_text()
                assert text.count(old)==count
                path.write_text(text.replace(old,new))
        report=json.loads(run([tool,"-p",build,"--entry","cycle_release","--format","json","--constraint-engine","smt",
                               "--repair","maxsmt-cegis","--contracts",rules,"--boundary-line",str(boundary),"--behavior-contracts",work/"business.rules",probe]))
        print(variant,[r["verdict"] for r in report["recovery_contracts"]],report["cegis"]["status"],
              [(i["fields"],i["verification"]["reason"]) for i in report["cegis"]["iterations"]],flush=True)
        if variant=="injected":
            assert report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"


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
            probe.write_text((HERE/"board_behavior.cpp").read_text())
            compile_probe()
            return json.loads(run([build/"final_probe"]))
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
        assert not row["report"]["cegis"]["selected"], "inspect newly selected default candidate"
        if case=="cycle_release":
            strong=reports["checkpoint"]["injected"]=checkpoint()
            report=strong["report"]
            decision=report["cegis"]
            declarations={f["field_id"]:f["field"] for f in report["joint_repair"]["fields"]}
            selected=[declarations[key] for key in decision["selected"]]
            if decision["status"]=="VERIFIED_WITHIN_BOUNDS" and selected==[FIELD]:
                patch=apply_parent_repair(src,selected)
                compile_probe()
                repaired=reports["checkpoint"]["repaired"]=checkpoint()
                repaired.update(selected=selected,patch=patch)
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
    parser.add_argument("project",choices=["bt","spd","checkpoint"])
    parser.add_argument("--tool",type=Path,default=ROOT/"build-acceptance/spcycle-phase9-linux")
    args=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="spcycle-upstream-") as directory:
        if args.project=="checkpoint":
            static_checkpoint(args.tool.resolve(),Path(directory))
        else:
            study(args.project,args.tool.resolve(),Path(directory))

