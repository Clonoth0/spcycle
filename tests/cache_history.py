"""Exercise AST-derived cache effects on pinned implementation TUs and the real default CLI."""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"acceptance/phase18"))
import study

def exercise(tool, project, native_output=None):
    with tempfile.TemporaryDirectory(prefix="history-regression-") as directory:
        src, build, probe, _ = study.prepare(project,Path(directory))
        original_probe=probe.read_text()
        native_records={}
        def native(entry, expected, label):
            if native_output is None:
                return
            study.compile_native(build)
            values=[int(study.run([build/"final_probe",entry])) for _ in range(3)]
            assert values==[expected]*3, (label,values)
            native_records[label]=values
        for case in study.CASES:
            if case["project"]!=project or case["id"] in ("lookup_and_lock","delivery_and_sink"):
                continue
            path=src/case["edits"][0][0]
            original=path.read_text()
            study.apply_injection(src,case["edits"])
            mutated=path.read_text()
            def analyze():
                result=json.loads(subprocess.check_output([tool,"-p",build,"--entry",case["entry"],
                    "--constraint-engine","smt","--repair","maxsmt-cegis","--format","json",probe],timeout=150))
                print(case["id"],result["analysis_status"],result["limitation"],result["cegis"]["status"],flush=True)
                return result
            result=analyze()
            assert result["analysis_status"]=="complete" and result["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
            assert len(result["cegis"]["selected"])==1
            events=result["blackboard_protocol" if project=="bt" else "spdlog_protocol"][0]["cache_events"]
            assert all(e["cache"]["write"]["line"]>0 for e in events)
            if case["id"].endswith("history"):
                assert {e["cache"]["slot"] for e in events}=={0,1}
                assert any(e["action"] in ("main_thread_exit","static_exit","static_destruction","process_exit")
                           for e in events), {e["action"] for e in events}
                assert any(e["action"]=="store" and e["cache"]["slot"]==1 and e["cache"]["source_slot"]==0
                           for e in events)
                teardown=[e["cache"]["slot"] for e in events if e["action"] in ("main_thread_exit","static_destruction")]
                assert teardown==[1,0]
            if case["id"]=="creation_history":
                # Separate control blocks prove the shifted slot keeps the first Entry
                # for one more creation, then releases it on the following overwrite.
                probe_text=original_probe.replace('    b.reset();\n    return observed.expired();\n}\nint main',
                    '    b->set("second", 41);\n    b->unset("new");\n    return observed.expired();\n}\nint main')
                assert probe_text!=original_probe
                for extra,expected in [("",0),('    b->set("third", 43);\n',1)]:
                    probe.write_text(probe_text.replace('    b->unset("new");', extra+'    b->unset("new");'))
                    report=analyze()
                    trace,=report["blackboard_protocol"]
                    assert trace["return_value"]==expected
                    native(case["entry"],expected,"after_third_creation" if extra else "after_second_creation")
                    if not expected:
                        c,=trace["contracts"]
                        assert {p["cache"]["slot"] for p in c["cache_paths"]}=={1}
                probe.write_text(original_probe)
                # Explicit release of the new slot removes the only persistent owner.
                path.write_text(mutated.replace("recent_creations[0] = entry;",
                                                "recent_creations[0] = entry;\n  recent_creations[0].reset();"))
                cleared=analyze()
                assert cleared["blackboard_protocol"][0]["return_value"]==1 and not cleared["cegis"]["selected"]
                native(case["entry"],1,"explicit_slot_reset")
                # An unmodeled arithmetic guard must remain inconclusive.
                path.write_text(mutated.replace("recent_creations[0] = entry;","if (key.size() % 2) recent_creations[0] = entry;"))
                guarded=analyze()
                assert guarded["analysis_status"]=="inconclusive" and not guarded["cegis"]["selected"]
            if case["id"]=="mutable_lookup":
                # An unsuccessful lookup writes an empty result into the mutable forwarding cache.
                probe.write_text(original_probe.replace('    b->unset("key");','    b->unset("key");\n    auto absent=b->getEntry("absent");'))
                missing=analyze()
                assert missing["blackboard_protocol"][0]["return_value"]==1
                native(case["entry"],1,"empty_forwarded_result")
                probe.write_text(original_probe)
            path.write_text(original)
        if native_output is not None:
            native_output.write_text(json.dumps(native_records,indent=2)+"\n",encoding="utf8")

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool",type=Path)
    parser.add_argument("projects",nargs="*")
    parser.add_argument("--native-bt",type=Path)
    args=parser.parse_args()
    for project in (args.projects or ["bt","spd"]):
        if not (ROOT/"build-acceptance"/study.ARCH[project]).exists():
            sys.exit(77)
        exercise(args.tool.resolve(),project,args.native_bt if project=="bt" else None)
