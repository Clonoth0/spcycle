"""Seal and score the M3 mutation / message-field holdout. Run with Linux Python and g++."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
INPUTS = HERE / "inputs"
DEFAULT_TOOL = ROOT / "build/m3-dispatch-holdout/spcycle"


def read(path):
    return json.loads(path.read_bytes())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def record(path, data):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2)
        stream.write("\n")


def now():
    return datetime.now(timezone.utc).isoformat()


def run(args):
    return subprocess.run(args, capture_output=True, text=True, check=True, timeout=180).stdout


def manifest():
    files = [*INPUTS.glob("*"), HERE / "registry.json", HERE / "experiment.py", HERE / "freeze.json"]
    return {str(path.relative_to(HERE)): digest(path) for path in sorted(files)}


def native(source, flags, work):
    exe = work / "probe"
    run(["g++", *flags, "-DM3_NATIVE", str(source), "-o", str(exe)])
    # Confirm fresh processes agree on destruction and both dispatch snapshots.
    traces = [list(map(int, run([str(exe)]).split())) for _ in range(2)]
    if traces[0] != traces[1]:
        raise ValueError(f"Unstable native observations: {traces}")
    return traces[0]


def classify(report):
    if report["analysis_status"] != "complete" or not report["boundary_reached"]:
        return "unknown"
    if any(d["ownership"] == "retained" for d in report["diagnostics"]):
        return "cycle"
    return "clear"


def apply_edits(source, edits):
    if not edits:
        raise ValueError("Tool verified an empty patch")
    data = source.read_bytes()
    for edit in sorted(edits, key=lambda e: -e["byte_offset"]):
        at = edit["byte_offset"]
        if not Path(edit["file"]).samefile(source) or edit["old"] or data[at:at + 1] != b"}":
            raise ValueError("Edit outside registered exit-reset grammar")
        data = data[:at] + edit["new"].encode() + data[at:]
    source.write_bytes(data)


def measure(case, source, flags, work, tool, raw):
    db = [dict(directory=str(work), file=str(source), arguments=["g++", *flags, "-c", str(source)])]
    (work / "compile_commands.json").write_text(json.dumps(db))
    def analyze(*options):
        return json.loads(run([str(tool), "-p", str(work), "--format", "json", *options, str(source)]))

    first = analyze()
    record(raw / "default.json", first)
    outcome = classify(first)
    row = dict(id=case["id"], family=case["family"], positive=case["positive"], detection=outcome,
               reason=first.get("limitation"), repair_selected=False, actual_repair=False)
    if outcome != "cycle":
        return row
    patch = analyze("--entry", "exercise", "--repair", "exit-reset")
    record(raw / "candidate.json", patch)
    row["repair_status"] = patch["status"]
    row["repair_reason"] = patch.get("reason")
    if patch["status"] != "VERIFIED_WITHIN_BOUNDS":
        return row
    row["repair_selected"] = True
    apply_edits(source, patch["edits"])
    shutil.copy2(source, raw / source.name)
    post = analyze()
    record(raw / "post.json", post)
    row["post"] = classify(post)
    try:
        row["patched_native"] = native(source, flags, work)
    except subprocess.CalledProcessError as exc:
        row["native_failure"] = exc.stderr or str(exc)
    row["actual_repair"] = (case["positive"] and row["post"] == "clear" and
                            row.get("patched_native") == case["required_after_edit"])
    return row


def counts(rows):
    positives = [r for r in rows if r["positive"]]
    negatives = [r for r in rows if not r["positive"]]
    return dict(positives=len(positives), negatives=len(negatives),
                hits=sum(r["detection"] == "cycle" for r in positives),
                actual_repairs=sum(r["actual_repair"] for r in positives),
                selected=sum(r["repair_selected"] for r in rows),
                false_positives=sum(r["detection"] == "cycle" for r in negatives),
                confirmed_clear=sum(r["detection"] == "clear" for r in negatives),
                unknown_positive=sum(r["detection"] == "unknown" for r in positives),
                unknown_negative=sum(r["detection"] == "unknown" for r in negatives))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=["register", "truth", "score"])
    parser.add_argument("--out", type=Path, default=HERE)
    parser.add_argument("--tool", type=Path, default=DEFAULT_TOOL)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    tool = args.tool.resolve(strict=True)
    seal = read(HERE / "freeze.json")
    if digest(tool) != seal["binary"] or digest(ROOT / seal["baseline"]) != seal["baseline_sha256"]:
        raise ValueError("Frozen executable or baseline evidence differs")
    registry = read(HERE / "registry.json")
    boost = Path(os.getenv("BOOST_SIGNALS_INCLUDE", "/mnt/e/anaconda3/Library/include/boost")).resolve()
    spd = ROOT / "build-acceptance/spdlog-1.14.1/include"
    headers = [boost / "signals2.hpp", boost / "version.hpp", spd / "spdlog/sinks/callback_sink.h",
               spd / "spdlog/details/log_msg.h"]
    versions = {p.name: digest(p) for p in headers}
    pins = read(ROOT / seal["baseline"])["upstream_headers"]
    if any(versions[name] != pins[name] for name in ("signals2.hpp", "version.hpp", "callback_sink.h")):
        raise ValueError("Upstream version differs from the preceding M3 evaluation")

    registration = dict(manifest=manifest(), headers=versions, compiler=run(["g++", "-dumpfullversion"]).strip())
    reg_path = out / "registration.json"
    truth_path = out / "truth.json"
    if args.phase == "register":
        record(reg_path, dict(utc=now(), **registration))
        return
    registered = read(reg_path)
    if any(registered[k] != v for k, v in registration.items()):
        raise ValueError("Registration no longer matches the experiment")
    if args.phase == "score":
        truth = read(truth_path)
        if truth["registration"] != digest(reg_path) or any(
                truth["native"][c["id"]] != c["expected_original"] for c in registry["cases"]):
            raise ValueError("Native observations do not match registration")
        evidence = out / "diagnostics"
        evidence.mkdir(exist_ok=False)

    rows = []
    observations = {}
    for case in registry["cases"]:
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / "boost").symlink_to(boost, target_is_directory=True)
            source = work / (case["family"] + ".cpp")
            shutil.copyfile(INPUTS / source.name, source)
            flags = ["-std=c++17", "-pthread", "-I" + str(INPUTS),
                     "-I" + str(work if case["family"] == "signals" else spd)]
            flags.extend("-D" + name for name in case["defines"])
            if args.phase == "truth":
                trace = native(source, flags, work)
                if trace != case["expected_original"]:
                    raise ValueError(f"Native disagreement {case['id']}: {trace}")
                observations[case["id"]] = trace
            else:
                raw = evidence / case["id"]
                raw.mkdir()
                rows.append(measure(case, source, flags, work, tool, raw))
    if args.phase == "truth":
        record(truth_path, dict(utc=now(), registration=digest(reg_path), native=observations))
        return
    groups = {"all": counts(rows)}
    for family in ("signals", "sink"):
        groups[family] = counts([r for r in rows if r["family"] == family])
    all_cases = groups["all"]
    required = registry["threshold_percent"] * all_cases["positives"]
    gates = {k: 100 * all_cases[k] >= required for k in ("hits", "actual_repairs")}
    record(out / "scores.json", dict(utc=now(), binary=digest(tool), registration=digest(reg_path),
                                      truth=digest(truth_path), rows=rows, groups=groups, gates=gates))
    print(json.dumps(dict(groups=groups, gates=gates), indent=2))


if __name__ == "__main__":
    main()
