"""Evaluate two-node cycles in section 2.4 using the sealed analyzer and the previous M3 grader."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
import os
from pathlib import Path
import shutil
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PRIOR = HERE.parent / "m3-dispatch-holdout/experiment.py"
spec = importlib.util.spec_from_file_location("grader", PRIOR)
grader = importlib.util.module_from_spec(spec)
spec.loader.exec_module(grader)


def check(ok, message):
    if not ok:
        raise ValueError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=("register", "truth", "score"))
    parser.add_argument("--out", type=Path, default=HERE)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(exist_ok=True, parents=True)
    sealed = grader.read(HERE / "freeze.json")
    inputs = HERE / "inputs"
    data = grader.read(HERE / "registry.json")
    cases = data["cases"]
    libs = ROOT / "build-acceptance"
    spd = libs / "spdlog-1.14.1/include"
    bt = libs / "BehaviorTree.CPP-4.6.2/include"
    boost = Path(os.getenv("BOOST_SIGNALS_INCLUDE", "/mnt/e/anaconda3/Library/include/boost")).resolve()
    pins = grader.read(HERE.parent / "m3/dependencies.json")["sha256"]
    headers = [bt / "behaviortree_cpp/utils/signal.h", spd / "spdlog/sinks/callback_sink.h",
               boost / "signals2.hpp", boost / "version.hpp"]
    for path in headers:
        check(grader.digest(path) == pins[path.name], str(path))
    files = [*sorted(inputs.glob("*")), HERE / "freeze.json", HERE / "registry.json", Path(__file__).resolve(), PRIOR]
    registration = dict(files={str(p.relative_to(ROOT)): grader.digest(p) for p in files},
                        compiler=grader.run(["g++", "-dumpfullversion"]).strip(),
                        headers={p.name: grader.digest(p) for p in headers})
    reg = out / "registration.json"
    truth = out / "truth.json"
    if args.phase == "register":
        grader.record(reg, dict(utc=grader.now(), **registration))
        return
    registered = grader.read(reg)
    check(all(registered[k] == v for k, v in registration.items()), "registration changed")
    if out != HERE:
        baseline = grader.read(HERE / "registration.json")
        check(all(baseline[k] == v for k, v in registration.items()), "unregistered inputs")
    if args.phase == "score":
        observed = grader.read(truth)
        check(observed["registration"] == grader.digest(reg), "truth belongs to another registration")
        check(all(observed["native"][c["id"]] == c["expected_original"] for c in cases), "truth changed")
        (out / "diagnostics").mkdir(exist_ok=False)

    def run_case(case):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            family = case["family"]
            source = work / (family + ".cpp")
            shutil.copyfile(inputs / source.name, source)
            flags = ["-std=c++17", "-pthread", "-I" + str(inputs)]
            if family == "signals":
                (work / "boost").symlink_to(boost, target_is_directory=True)
                flags.append("-I" + tmp)
            if family in ("bt", "spd"):
                flags.append("-I" + str(bt if family == "bt" else spd))
            flags.extend("-D" + key for key in case["defines"])
            if args.phase == "truth":
                result = grader.native(source, flags, work)
                check(result == case["expected_original"], (case["id"], result))
                return result
            raw = out / "diagnostics" / case["id"]
            raw.mkdir()
            return grader.measure(case, source, flags, work, tool, raw)

    with tempfile.TemporaryDirectory() as temp:
        tool = Path(temp) / "spcycle"
        with zipfile.ZipFile(HERE / "frozen-linux.zip") as archive:
            tool.write_bytes(archive.read("spcycle"))
        check(grader.digest(tool) == sealed["binary"], "frozen executable changed")
        tool.chmod(0o700)
        with ThreadPoolExecutor(max_workers=2) as pool:
            results = []
            for case, result in zip(cases, pool.map(run_case, cases)):
                print(case["id"], result, flush=True)
                results.append(result)
    if args.phase == "truth":
        native = {c["id"]: trace for c, trace in zip(cases, results)}
        grader.record(truth, dict(utc=grader.now(), registration=grader.digest(reg), native=native))
        return
    groups = {"all": grader.counts(results)}
    for key in sorted({c["family"] for c in cases}):
        groups[key] = grader.counts([row for row in results if row["family"] == key])
    total = groups["all"]
    gates = {k: 100 * total[k] >= data["threshold_percent"] * total["positives"]
             for k in ("hits", "actual_repairs")}
    gates["negative_controls"] = total["confirmed_clear"] == total["negatives"]
    grader.record(out / "scores.json", dict(utc=grader.now(), binary=sealed["binary"],
                  registration=grader.digest(reg), truth=grader.digest(truth), rows=results,
                  groups=groups, gates=gates))
    print(json.dumps(groups, indent=2))


if __name__ == "__main__":
    main()
