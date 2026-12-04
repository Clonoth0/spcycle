"""Replay the five Blackboard lifetime contracts on the original multi-TU database."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import tarfile

ROOT=Path(__file__).resolve().parents[1]
BASE=ROOT/"acceptance/phase8"
sys.path.insert(0,str(BASE))
from bt_cleanup import regression as cleanup_regression
from bt_cache_repair import apply_selected, selected_edits
from injections import ARCH, PINS, REGISTRY, sha

CASES={
    "navigation_release":("last_navigation","parent"),
    "root_release":("last_anchor","rootBlackboard"),
    "lookup_release":("last_lookup","getEntry"),
    "locked_release":("last_lock","getAnyLocked"),
    "creation_release":("last_created","set"),
}

def check(report,case,expected,field=None):
    assert report["analysis_status"]=="complete" and report["boundary_reached"],report["limitation"]
    assert report["analysis_scope"]=="entry" and report["requested_boundary_line"] is None
    trace,=report["blackboard_protocol"]
    assert trace["scope"]=="reviewed_blackboard_release" and trace["implementation"].endswith("/src/blackboard.cpp")
    assert trace["return_value"]==expected and trace["live_after_termination"]==0,(case,trace)
    if expected==-1:
        assert not trace["contracts"]
        return trace
    c,=trace["contracts"]
    assert c["verdict"]==("satisfied" if expected else "violated") and c["object_instance"]>0
    assert c["contract"]=="released_at_return"
    aliases=[a for a in trace["aliases"] if a["operation"]==CASES[case][1]]
    assert aliases
    alias=aliases[-1]
    if case=="root_release":
        assert alias["kind"]=="raw" and alias["instance"]!=c["object_instance"]
    else:
        assert alias["instance"]==c["object_instance"]
    if case=="locked_release": assert alias["kind"]=="borrowed Entry::value"
    if expected:
        assert not c["cache_paths"]
    else:
        path,=c["cache_paths"]; cache=path["cache"]
        assert c["field"]==cache["name"]==(field or CASES[case][0])
        assert cache["storage"]=="thread_local" and cache["strength"]=="strong"
        assert cache["target"]==c["object_instance"] and not path["strong_path"]
        assert cache["declaration"]["file"]==cache["write"]["file"]==trace["implementation"]
        assert cache["declaration"]["line"]>0 and cache["write"]["column"]>0
        assert trace["live_after_entry_locals"]>=1
        assert trace["cache_events"][-1]["action"]=="main_thread_exit"
    return trace


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("tool",type=Path)
    p.add_argument("--output",type=Path)
    p.add_argument("--cleanup-only",action="store_true")
    args=p.parse_args()
    archive=ROOT/"build-acceptance"/ARCH["bt"]
    if not archive.exists(): return 77
    assert sha(archive)==PINS["bt"]
    db=BASE/"compile_commands-bt.json"
    baseline=json.loads((BASE/"injections-bt.json").read_text())
    assert sha(db)==baseline["database_sha256"]
    records={}
    with tempfile.TemporaryDirectory(prefix="bt-cache-") as directory:
        work=Path(directory)
        with tarfile.open(archive) as tar: tar.extractall(work,filter="data")
        src=work/"BehaviorTree.CPP-4.6.2"
        probe=src/"final_probe.cpp"; probe.write_bytes((BASE/"bt_injection_probe.cpp").read_bytes())
        build=work/"build";build.mkdir()
        relocated=db.read_bytes().replace(bytes(Path(baseline["compile_command"]["directory"]).parent),bytes(work))
        (build/"compile_commands.json").write_bytes(relocated)
        def analyze(case,*options):
            out=subprocess.check_output([args.tool.resolve(),"-p",build,"--entry",case,"--format","json",
                "--constraint-engine","smt","--repair","maxsmt-cegis",*options,probe],timeout=90)
            result=json.loads(out)
            print(case,result["analysis_status"],result["limitation"],
                [(x["return_value"],[c["field"] for c in x["contracts"]]) for x in result["blackboard_protocol"]],flush=True)
            return result
        initial=probe.read_text()
        edits=next(row[-1] for row in REGISTRY if row[1]=="cycle_release")
        records["cycle_release"]=cleanup_regression(src,probe,initial,edits,analyze)
        if args.cleanup_only:
            if args.output:
                args.output.write_text(json.dumps(dict(tool_sha256=sha(args.tool),runs=records["cycle_release"]),indent=2)+"\n")
            return 0
        if args.output:
            with (src/"CMakeLists.txt").open("a") as cm:
                cm.write("\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE behaviortree_cpp)\n")
            subprocess.run(["cmake","-S",src,"-B",build,"-DCMAKE_EXPORT_COMPILE_COMMANDS=ON","-DCMAKE_BUILD_TYPE=Release",
                "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0","-DBTCPP_GROOT_INTERFACE=OFF","-DBTCPP_SQLITE_LOGGING=OFF",
                "-DBTCPP_UNIT_TESTS=OFF","-DBTCPP_BUILD_TOOLS=OFF","-DBTCPP_EXAMPLES=OFF"],check=True,stdout=subprocess.DEVNULL)
            assert (build/"compile_commands.json").read_bytes()==relocated
        def native(case,expected):
            subprocess.run(["cmake","--build",build,"--target","final_probe","--parallel","4"],check=True,stdout=subprocess.DEVNULL,timeout=1000)
            p=subprocess.run([build/"final_probe",case],text=True,capture_output=True,timeout=30)
            assert int(p.stdout.strip())==expected and p.returncode==int(expected<0),(case,p)
            return int(p.stdout.strip())
        for case in CASES:
            edit,=next(r[-1] for r in REGISTRY if r[1]==case)
            path,before,after,count=edit
            file=src/path; original=file.read_text()
            assert original.count(before)==count
            clean=analyze(case)
            file.write_text(original.replace(before,after))
            injected=analyze(case)
            check(clean,case,1);check(injected,case,0)
            assert clean["cegis"]["status"]=="NOT_APPLICABLE"
            applied=apply_selected(src,injected)
            assert len(applied["fields"])==1 and applied["fields"][0].endswith("::"+CASES[case][0])
            repaired=analyze(case)
            check(repaired,case,1)
            assert repaired["cegis"]["status"]=="NOT_APPLICABLE"
            records[case]={"original":clean,"injected":injected,"repaired":repaired}
            file.write_text(original)
        case="lookup_release"
        path,before,after,_=next(r[-1][0] for r in REGISTRY if r[1]==case)
        file=src/path; original=file.read_text()
        for label,entry,changed_probe,changed_cpp,expected,field in (
            ("wrong_parent","navigation_release",initial.replace("nav!=parent","nav!=child"),original,-1,None),
            ("wrong_root","root_release",initial.replace("()!=parent.get()","()!=middle.get()"),original,-1,None),
            ("missing_lock","locked_release",initial.replace('getAnyLocked("work")','getAnyLocked("absent")'),original,-1,None),
            ("renamed",case,initial,original.replace(before,after.replace("last_lookup","recent_entry")),0,"recent_entry"),
            ("weak",case,initial,original.replace(before,after.replace("std::shared_ptr<Entry> last_lookup","std::weak_ptr<Entry> last_lookup")),1,None),
            ("unrelated","navigation_release",initial,original.replace(before,after),1,None)):
            probe.write_text(changed_probe);file.write_text(changed_cpp)
            result=analyze(entry); trace=check(result,entry,expected,field)
            if label=="weak": assert trace["cache_events"][0]["cache"]["strength"]=="weak"
            if label=="unrelated": assert not trace["cache_events"]
            if expected==0:
                fields=selected_edits(result)
                assert [f["field"].split("::")[-1] for f in fields]==[field]
            else:
                assert not result["cegis"]["selected"]
            records[label]={"report":result}
            if args.output: records[label]["native"]=native(entry,expected)
        probe.write_text(initial)
        file.write_text(original.replace(before,after))
        injected=records[case]["injected"]
        field,=selected_edits(injected)
        policy=work/"repair.cost"
        policy.write_text("forbid "+field["field_id"]+"\n")
        forbidden=analyze(case,"--repair-cost",str(policy))
        assert not forbidden["cegis"]["selected"] and forbidden["cegis"]["status"]=="NO_REPAIR_IN_CURRENT_SPACE"
        budget=analyze(case,"--max-states",str(injected["explored_states"]+1))
        assert not budget["cegis"]["selected"] and budget["repair_verification"]["status"]=="UNVERIFIED"
        rules=work/"behavior.rules"
        rules.write_text("required_return "+case+" return_in 0\n")
        conflict=analyze(case,"--behavior-contracts",str(rules))
        assert not conflict["cegis"]["selected"] and conflict["repair_verification"]["status"]=="REJECTED"
        assert conflict["repair_verification"]["counterexamples"]
        _,old_create,new_create,_=next(r[-1][0] for r in REGISTRY if r[1]=="creation_release")
        file.write_text(original.replace(old_create,new_create).replace(before,after))
        double=analyze(case)
        assert {f["field"].split("::")[-1] for f in selected_edits(double)}=={"last_created","last_lookup"}
        apply_selected(src,double)
        check(analyze(case),case,1)
        file.write_text(original.replace(before,after.replace("last_lookup=it->second;","last_lookup=it->second; last_lookup.reset();")))
        result=analyze(case)
        assert result["analysis_status"]=="inconclusive" and "unreviewed" in result["limitation"] and not result["blackboard_protocol"]
        records["extra_effect"]=result["limitation"]
        file.write_text(original)
        interval=analyze(case,"--constraint-engine","interval")
        check(interval,case,1)
        budget=analyze(case,"--max-states","1")
        assert budget["analysis_status"]=="inconclusive" and not budget["blackboard_protocol"]
        (build/"compile_commands.json").write_text(json.dumps([c for c in json.loads(relocated) if not c["file"].endswith("/src/blackboard.cpp")]))
        missing=analyze(case)
        assert missing["analysis_status"]=="inconclusive" and "explicit compile command" in missing["limitation"] and not missing["blackboard_protocol"]
        records.update(interval=interval["analysis_status"],budget=budget["limitation"],missing_implementation=missing["limitation"])
    if args.output:
        args.output.write_text(json.dumps(dict(tool_sha256=sha(args.tool),database=sha(db),archive=sha(archive),runs=records),indent=2)+"\n")
    return 0

if __name__=="__main__":
    sys.exit(main())

