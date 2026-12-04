"""Run the frozen external holdout with an existing native spcycle binary (Linux)."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

here = Path(__file__).resolve().parent
truth = json.loads((here / "blackboard_oracle.json").read_text(encoding="utf-8-sig"))
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("archive", type=Path)
parser.add_argument("tool", type=Path)
parser.add_argument("output", type=Path)
parser.add_argument("--work-dir", type=Path, help="retain sources, databases and binaries for inspection")
parser.add_argument("--phase7", action="store_true", help="run CEGIS and physically restore the injected parent")
parser.add_argument("--jobs", type=int, default=4)
parser.add_argument("--observe-precleanup", action="store_true", help="also measure immediately after the last external reader resets")
args = parser.parse_args()
tool = args.tool.resolve()
work = args.work_dir or Path(tempfile.mkdtemp(prefix="btcpp-holdout-"))

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def run(cmd, **kwargs):
    return subprocess.check_output(list(map(str, cmd)), text=True, **kwargs)

def configure(src, build):
    run(["cmake", "-S", src, "-B", build, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0",
         "-DBTCPP_GROOT_INTERFACE=OFF", "-DBTCPP_SQLITE_LOGGING=OFF",
         "-DBTCPP_UNIT_TESTS=OFF", "-DBTCPP_BUILD_TOOLS=OFF", "-DBTCPP_EXAMPLES=ON"])

def edit(path, before, after, count):
    content = path.read_text()
    if content.count(before) != count:
        raise ValueError((path, before))
    path.write_text(content.replace(before, after))

def analyze(build, src, case, boundary=None):
    path = src / case["file"]
    db = json.loads((build / "compile_commands.json").read_text())
    command, = [c for c in db if Path(c["file"]) == path]
    cmd = [str(tool), "-p", str(build), "--entry", case["entry"], "--format", "json",
           str(path)]
    if args.phase7:
        cmd[1:1] = ["--constraint-engine", "smt", "--repair", "maxsmt-cegis"]
    if boundary is not None:
        cmd[1:1] = ["--boundary-line", str(boundary)]
    row = dict(variant=case["variant"], source=case["file"], entry=case["entry"],
               scope=case["scope"], compile_command=command, safe=case["safe"])
    try:
        if boundary is not None: row["requested_line"] = boundary
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=90)
    except subprocess.TimeoutExpired:
        return dict(row, status="timeout", recommendations=[])
    row.update(exit_code=proc.returncode, stderr=proc.stderr.strip())
    if proc.returncode:
        return dict(row, status="error", recommendations=[])
    data = json.loads(proc.stdout)
    picks = {c["field"] for d in data["diagnostics"] for c in d["candidates"]
             if c["recommend_weak_ptr"]}
    if args.phase7:
        joint = data["joint_repair"]
        verified = set(data["cegis"]["selected"])
        picks = {f["field"] for f in joint["fields"] if f["field_id"] in verified}
    if picks - set(case["safe"]) - set(case.get("unsafe", [])):
        raise ValueError(f"Additional recommendation needs independent adjudication: {picks}")
    return dict(row, status=("inconclusive" if data.get("analysis_status") == "inconclusive" else
                             "completed" if data["boundary_reached"] else "no_boundary"),
                diagnostic=data, recommendations=sorted(picks))

if digest(args.archive) != truth["archive_sha256"]:
    raise ValueError("Unexpected upstream archive")
rows, variants, observations = [], {}, []
for variant in (("upstream", "strong_parent", "restored_parent") if args.phase7 else ("upstream", "strong_parent")):
    root = work / variant
    root.mkdir(parents=True, exist_ok=True)
    src = root / "BehaviorTree.CPP-4.6.2"
    build = root / "build"
    # Extract a pristine archive for each variant. No changes to analyzer rules.
    with tarfile.open(args.archive) as archive:
        archive.extractall(root, filter="data")
    header = src / "include/behaviortree_cpp/blackboard.h"
    implementation = src / "src/blackboard.cpp"
    pristine_hashes = [digest(header), digest(implementation)]
    if variant in ("strong_parent", "restored_parent"):
        edit(src / "include/behaviortree_cpp/blackboard.h",
             "std::weak_ptr<Blackboard> parent_bb_;", "std::shared_ptr<Blackboard> parent_bb_;", 1)
        edit(src / "src/blackboard.cpp", "parent_bb_.lock()", "parent_bb_", 6)
    if variant == "restored_parent":
        edit(header, "std::shared_ptr<Blackboard> parent_bb_;", "std::weak_ptr<Blackboard> parent_bb_;", 1)
        # Restore precisely the six lock sites, preserving unrelated parent_bb_ uses.
        with tarfile.open(args.archive) as archive:
            original = archive.extractfile(src.name + "/src/blackboard.cpp").read()
        if implementation.read_bytes() != original.replace(b"parent_bb_.lock()", b"parent_bb_"):
            raise ValueError("unexpected implementation change")
        implementation.write_bytes(original)
        if [digest(header), digest(implementation)] != pristine_hashes:
            raise ValueError("restoration mismatch")
    configure(src, build)
    db = build / "compile_commands.json"
    pristine = json.loads(db.read_text())
    original_hash = digest(db)
    if variant == "upstream":
        for case in truth["cases"]:
            if case["variant"] == variant and case["file"].startswith("examples/"):
                rows.append(analyze(build, src, case))
    # Register one extra executable through the upstream build system.
    shutil.copyfile(here / "blackboard_holdout.cpp", src / "holdout_probe.cpp")
    with (src / "CMakeLists.txt").open("a") as cmake:
        cmake.write("\nadd_executable(holdout_probe holdout_probe.cpp)\n"
                    "target_link_libraries(holdout_probe PRIVATE behaviortree_cpp)\n")
    configure(src, build)
    extended = json.loads(db.read_text())
    if [c for c in extended if Path(c["file"]) != src / "holdout_probe.cpp"] != pristine:
        raise ValueError("Probe target changed upstream compilation commands")
    base = "upstream" if variant == "restored_parent" else variant
    case = dict(next(c for c in truth["cases"] if c["variant"] == base and c["entry"] == "ownership_case"), variant=variant)
    rows.append(analyze(build, src, case))
    if args.observe_precleanup:
        line, = [i for i, s in enumerate((src / case["file"]).read_text().splitlines(), 1) if s.strip() == "reader.reset();"]
        observations.append(analyze(build, src, case, line))
    targets = ["holdout_probe"]
    if variant == "upstream":
        targets.extend(["t16_global_blackboard", "t17_blackboard_backup"])
    print(f"Building {variant} {targets}", flush=True)
    with (root / "build.log").open("w") as log:
        subprocess.run(["cmake", "--build", build, "--parallel", str(args.jobs), "--target", *targets],
                       check=True, stdout=log)
    observed = json.loads(run([build / "holdout_probe"], timeout=30))
    expected = truth["expected_business" if variant != "strong_parent" else "expected_counterfactual"]
    if observed != expected:
        raise ValueError((variant, observed, expected))
    info = dict(source_hashes=[digest(header), digest(implementation)], pristine_db_sha256=original_hash, pristine_entries=len(pristine),
                extended_db_sha256=digest(db), extended_entries=len(extended), runtime=observed)
    if variant == "upstream":
        stdout = run([build / "examples/t16_global_blackboard"], timeout=30)
        series = re.findall(r"\[While loop\] value: (\d+) value_sqr: (\d+)", stdout)
        if series != [("1","1"),("2","4"),("3","9")]:
            raise ValueError(stdout)
        info["tutorial_stdout"] = stdout
        backup = run([build / "examples/t17_blackboard_backup"], timeout=30)
        before, marker, encoded = backup.partition("--- blackboard serialized as JSON: ----")
        if not marker or before.count("done") != 2 or not json.loads(encoded):
            raise ValueError(backup)
        info["backup_tutorial_stdout"] = backup
    variants[variant] = info

summary = {}
group = rows
hits = sum(len(set(r["recommendations"]) & set(r["safe"])) for r in group)
fp = sum(len(set(r["recommendations"]) - set(r["safe"])) for r in group)
fn = sum(len(set(r["safe"]) - set(r["recommendations"])) for r in group)
done = [r for r in group if r["status"] == "completed"]
summary = dict(cases=len(group), completed=len(done), hits=hits, false_positive=fp,
                  end_to_end_missed=fn, missed_on_completed=sum(
                      len(set(r["safe"]) - set(r["recommendations"])) for r in done))
result = dict(project=truth["project"], tag=truth["tag"], sha256=digest(args.archive),
              analyzer_sha256=digest(tool), variants=variants, runs=rows, summary=summary)
if args.observe_precleanup:
    result["precleanup"] = observations
    summary_before = {}
    group = observations
    by_variant = {r["variant"]: r for r in group}
    strong = by_variant["strong_parent"]
    components = strong.get("diagnostic", {}).get("diagnostics", [])
    fields = [c for d in components for c in d["candidates"] if c["field"] == truth["field"]]
    safe = set(strong["safe"])
    summary_before = dict(
        completed=sum(r["status"] == "completed" for r in group),
        structural_field_hit=int(bool(fields)),
        upstream_cycle_count=len(by_variant["upstream"].get("diagnostic", {}).get("diagnostics", [])),
        classifications=sorted({c["ownership_class"] for c in fields}),
        hits=len(safe.intersection(strong["recommendations"])),
        missed=len(safe.difference(strong["recommendations"])),
        false_positive=sum(len(set(r["recommendations"]) - set(r["safe"])) for r in group))
    result["precleanup_summary"] = summary_before
if args.phase7:
    from phase7_protocols import check_protocol
    result["protocol"] = check_protocol("behaviortree", tool, lambda variant:
        json.loads(run([work / variant / "build/holdout_probe"], timeout=30)))
args.output.write_text(json.dumps(result, indent=2)+"\n")
print(json.dumps(summary), flush=True)




