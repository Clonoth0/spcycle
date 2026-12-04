"""Two passes over six preregistered variants. Run with Linux and the pinned phase17 binary."""
import argparse
import hashlib
import json
import shlex
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = HERE.parent / "phase8"
sys.path.insert(0, str(BASE))
sys.path.insert(0, str(ROOT / "tests"))
from injections import ARCH, PINS, probe_spd
from bt_cache_repair import apply_selected as apply_bt
from spdlog_cache_repair import apply_selected as apply_spd

def digest(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()

def load(file):
    return json.loads(file.read_bytes())

def save(name, obj):
    (HERE / name).write_bytes((json.dumps(obj, indent=2) + "\n").encode())

DESIGN = HERE / "design.json"
CASES = load(DESIGN)["cases"]
REPEATS = load(DESIGN)["repeats"]
TOOL = ROOT / load(DESIGN)["binary"]
FREEZE = HERE / "freeze.json"

def check_freeze():
    f = load(FREEZE)
    assert digest(DESIGN) == "ba7bed3e60836955ab058454738c8f5e9690071ffe94ee8eb351805d055694a9"
    assert digest(ROOT / f["zip"]) == f["sha256"]
    assert all(digest(ROOT / p) == h for p, h in f["files"].items())
    assert all(digest(ROOT / "build-acceptance" / p) == h for p, h in f["archives"].items())

def truth_lock():
    return {p:digest(HERE/p) for p in ["freeze.json","design.json","truth-bt.json","truth-spd.json"]}

def run(cmd, cwd=None):
    return subprocess.check_output([str(arg) for arg in cmd], cwd=cwd, text=True, timeout=1200)

def prepare(project, work):
    bt = project == "bt"
    src = work / ("BehaviorTree.CPP-4.6.2" if bt else "spdlog-1.14.1")
    build = work / "build"
    probe = src / "final_probe.cpp"
    archive = ROOT / "build-acceptance" / ARCH[project]
    assert digest(archive) == PINS[project]
    with tarfile.open(archive) as tar:
        tar.extractall(work, filter="data")
    probe.write_text((BASE/"bt_injection_probe.cpp").read_text() if bt else probe_spd())
    target = "behaviortree_cpp" if bt else "spdlog::spdlog_header_only"
    with (src/"CMakeLists.txt").open("a") as cm:
        cm.write(f"\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE {target})\n")
    opts = ["-DBTCPP_GROOT_INTERFACE=OFF","-DBTCPP_SQLITE_LOGGING=OFF","-DBTCPP_UNIT_TESTS=OFF",
            "-DBTCPP_BUILD_TOOLS=OFF","-DBTCPP_EXAMPLES=OFF"] if bt else ["-DSPDLOG_BUILD_EXAMPLE=OFF"]
    run(["cmake","-S",src,"-B",build,"-DCMAKE_EXPORT_COMPILE_COMMANDS=ON","-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0",*opts])
    db = build / "compile_commands.json"
    prev = load(BASE/f"injections-{project}.json")
    old = Path(prev["compile_command"]["directory"]).parent
    original = BASE/f"compile_commands-{project}.json"
    assert db.read_bytes().replace(bytes(work),bytes(old)) == original.read_bytes()
    return src, build, probe, original

def compile_native(build):
    run(["cmake","--build",build,"--target","final_probe","--parallel","5"])

def compile_business(build, probe):
    # Use the probe's actual flags and linker command; keep the analysis TU and DB intact.
    row, = [r for r in load(build/"compile_commands.json") if r["file"] == str(probe)]
    args = shlex.split(row["command"])
    obj = build/"business.o"
    args[args.index("-o")+1] = obj
    args[args.index(str(probe))] = HERE.parent/"phase14/cache_behavior.cpp"
    run(args,cwd=row["directory"])
    link = shlex.split((build/"CMakeFiles/final_probe.dir/link.txt").read_text())
    link[link.index("CMakeFiles/final_probe.dir/final_probe.cpp.o")] = obj
    link[link.index("-o")+1] = build/"business"
    run(link,cwd=build)

def observe(project, build, entry):
    if project == "spd":
        return json.loads(run([build/"final_probe"]))
    return dict(released_at_return=int(run([build/"final_probe",entry])),
                business=json.loads(run([build/"business",entry])))

def analyze(build, probe, entry):
    return json.loads(run([TOOL,"-p",build,"--entry",entry,"--constraint-engine","smt",
                           "--repair","maxsmt-cegis","--format","json",probe]))

def violations(report, project):
    traces = report["blackboard_protocol" if project=="bt" else "spdlog_protocol"]
    return sorted({c["contract"] for t in traces for c in t["contracts"]
                   if c["verdict"]=="violated" and c["line"]>0 and c["object_instance"]>0})

def apply_injection(src, edits):
    for name, before, after, count in edits:
        file = src/name
        original = file.read_text()
        assert original.count(before)==count, (name,before)
        file.write_text(original.replace(before,after))

def collect(project, mode):
    bt = project=="bt"
    cases = [c for c in CASES if c["project"]==project]
    with tempfile.TemporaryDirectory(prefix=f"spcycle-holdout-{project}-") as directory:
        src, build, probe, db = prepare(project, Path(directory))
        files = {src/e[0] for case in cases for e in case["edits"]}
        clean = {p:p.read_bytes() for p in files}
        entries = sorted({case["entry"] for case in cases})
        result = dict(design=digest(DESIGN), freeze=digest(FREEZE), database=digest(db),
                      probe=digest(probe), archive=PINS[project], controls={}, cases={})
        def repeat(entry):
            return [observe(project,build,entry) for _ in range(REPEATS)]
        if mode=="truth":
            compile_native(build)
            if bt:
                compile_business(build,probe)
            result["controls"] = {e:repeat(e) for e in entries}
        else:
            truth = load(HERE/f"truth-{project}.json")
            result["seal"] = digest(HERE/"truth-lock.json")
            result["binary"] = digest(TOOL)
            result["controls"] = {e:analyze(build,probe,e) for e in entries}
        for case in cases:
            key, entry = case["id"], case["entry"]
            for path, data in clean.items():
                if path.read_bytes()!=data:
                    path.write_bytes(data)
            apply_injection(src,case["edits"])
            inputs = {str(p.relative_to(src)):digest(p) for p in sorted(clean)}
            row = dict(inputs=inputs)
            if mode=="truth":
                compile_native(build)
                # All BT injections change the shared library's .cpp only.
                observed = repeat(entry)
                control = result["controls"][entry]
                assert all(r==control[0] for r in control) and all(r==observed[0] for r in observed)
                assert all(control[0][m]==1 and observed[0][m]==0 for m in case["metrics"])
                if bt:
                    assert all(v==1 for v in control[0]["business"].values())
                    assert observed[0]["business"]==dict(control[0]["business"],released_at_deadline=0,destructors_at_deadline=0)
                else:
                    assert all(v==int(m!="late") for m,v in control[0].items()) and len(control[0])==11
                row["native"]=observed
            else:
                assert inputs==truth["cases"][key]["inputs"]
                report = row["report"] = analyze(build,probe,entry)
                found = violations(report,project)
                row["hit"] = report["analysis_status"]=="complete" and set(case["metrics"])<=set(found)
                row["unknown"] = report["analysis_status"]!="complete"
                row["repaired"] = False
                if report["cegis"]["selected"] and report["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS":
                    patch = row["applied"] = (apply_bt if bt else apply_spd)(src,report)
                    compile_native(build)
                    if bt:
                        compile_business(build,probe)
                    patch["native"] = repeat(entry)
                    patch["report"] = analyze(build,probe,entry)
                    row["repaired"] = (patch["native"]==truth["controls"][entry] and
                        patch["report"]["analysis_status"]=="complete" and not violations(patch["report"],project)
                        and not patch["report"]["cegis"]["selected"])
            result["cases"][key]=row
            print(mode,project,key, {k:row[k] for k in ("hit","unknown","repaired") if k in row},flush=True)
        save(f"{mode}-{project}.json",result)

if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["truth","seal","evaluate"])
    parser.add_argument("project", nargs="?", choices=["bt","spd"])
    args=parser.parse_args()
    check_freeze()
    if args.mode=="seal":
        lock=truth_lock()
        if (HERE/"truth-lock.json").exists():
            assert load(HERE/"truth-lock.json")==lock
        else:
            save("truth-lock.json",lock)
    else:
        assert args.project
        if args.mode=="evaluate":
            assert load(HERE/"truth-lock.json")==truth_lock()
        elif (HERE/"truth-lock.json").exists():
            raise SystemExit("truth already sealed; use a fresh copy to replicate")
        collect(args.project,args.mode)
