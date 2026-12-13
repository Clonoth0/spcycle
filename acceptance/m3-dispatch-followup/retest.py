"""Re-test both sealed M3 groups from main; run in Linux/WSL."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FIRST = HERE.parent / "m3"
SECOND = HERE.parent / "m3-dispatch-holdout"


def load_grader():
    spec = importlib.util.spec_from_file_location("registered_grader", SECOND / "experiment.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


grader = load_grader()


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_inputs():
    for name, digest in grader.read(FIRST / "truth.json")["manifest"].items():
        assert sha(ROOT / name) == digest, name
    registration = grader.read(SECOND / "registration.json")
    assert registration["manifest"] == grader.manifest()
    assert grader.read(SECOND / "scores.json")["truth"] == sha(SECOND / "truth.json")
    assert grader.read(SECOND / "truth.json")["registration"] == sha(SECOND / "registration.json")
    boost = Path(os.getenv("BOOST_SIGNALS_INCLUDE", "/mnt/e/anaconda3/Library/include/boost")).resolve()
    libs = ROOT / "build-acceptance"
    bt = libs / "BehaviorTree.CPP-4.6.2/include"
    spd = libs / "spdlog-1.14.1/include"
    for header in (boost / "signals2.hpp", boost / "version.hpp", spd / "spdlog/details/log_msg.h",
                   spd / "spdlog/sinks/callback_sink.h"):
        assert sha(header) == registration["headers"][header.name]
    assert sha(bt / "behaviortree_cpp/utils/signal.h") == grader.read(FIRST / "dependencies.json")["sha256"]["signal.h"]
    return boost, bt, spd


def evaluate(tool, suite, case, paths, work):
    first = suite == FIRST
    inputs = suite / "inputs"
    family = case["family"]
    source = work / ((case["id"] if first else family) + ".cpp")
    shutil.copyfile(inputs / source.name, source)
    # Group one's main only exists in the instrumented native build.
    if first:
        with source.open("ab") as f:
            f.write(b"\n#ifndef M3_NATIVE\nint main() { scenario(); }\n#endif\n")
    boost, bt, spd = paths
    (work / "boost").symlink_to(boost, target_is_directory=True)
    includes = {"signals": work, "sink": spd, "spd": spd, "bt": bt}
    flags = ["-std=c++17", "-pthread", "-I" + str(inputs)]
    if family in includes:
        flags.append("-I" + str(includes[family]))
    flags.extend("-D" + macro for macro in case.get("defines", []))
    summary = ["--library-summaries", str(inputs / "pulse.json")] if family == "pulse" else []
    db = [dict(directory=str(work), file=str(source), arguments=["g++", *flags, "-c", str(source)])]
    (work / "compile_commands.json").write_text(json.dumps(db))

    def analyze(*opts):
        return json.loads(grader.run([str(tool), "-p", str(work), "--format", "json", *summary, *opts, str(source)]))

    native = grader.native(source, flags, work)
    assert native == grader.read(suite / "truth.json")["native"][case["id"]]
    report = analyze()
    assert report["entry"] == "main"
    row = dict(id=case["id"], family=family, entry=report["entry"], positive=case["positive"],
               detection=grader.classify(report),
               reason=report["limitation"], reached=report["boundary_reached"], original_native=native,
               repair_selected=False, actual_repair=False)
    if row["detection"] == "cycle":
        candidate = analyze("--entry", "scenario" if first else "exercise", "--repair", "exit-reset")
        row.update(repair_status=candidate["status"], repair_reason=candidate["reason"])
        if candidate["status"] == "VERIFIED_WITHIN_BOUNDS":
            row["repair_selected"] = True
            grader.apply_edits(source, candidate["edits"])
            row["edits"] = [{k: edit[k] for k in ("byte_offset", "old", "new")} for edit in candidate["edits"]]
            row["patched_sha256"] = sha(source)
            post = analyze()
            assert post["entry"] == "main"
            row["post"] = grader.classify(post)
            row["patched_native"] = grader.native(source, flags, work)
            row["actual_repair"] = (row["positive"] and row["post"] == "clear" and
                                    row["patched_native"] == case["goal" if first else "required_after_edit"])
    print(case["id"], row["detection"], row["actual_repair"], row.get("repair_reason") or row["reason"], flush=True)
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    tool = args.tool.resolve(strict=True)
    paths = verify_inputs()
    files = [ROOT / "CMakeLists.txt", *sorted(p for p in (ROOT / "src").rglob("*") if p.is_file())]
    result = dict(binary_sha256=sha(tool), compiler=grader.run(["g++", "-dumpfullversion"]).strip(),
                  source={str(p.relative_to(ROOT)): sha(p) for p in files}, groups={})
    if args.output.exists():
        parser.error("Choose an unused output path to preserve previous results")
    for label, suite in (("first", FIRST), ("second", SECOND)):
        rows = []
        for case in grader.read(suite / "registry.json")["cases"]:
            with tempfile.TemporaryDirectory() as tmp:
                rows.append(evaluate(tool, suite, case, paths, Path(tmp)))
        result["groups"][label] = dict(first_score_sha256=sha(suite / "scores.json"), truth_sha256=sha(suite / "truth.json"),
                                       metrics=grader.counts(rows), rows=rows)
    if result["binary_sha256"] != sha(tool) or any(sha(ROOT / k) != v for k, v in result["source"].items()):
        raise RuntimeError("Analyzer changed during replay")
    grader.record(args.output, result)


if __name__ == "__main__":
    main()
