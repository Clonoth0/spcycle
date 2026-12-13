"""Re-test known cases without modifying the registered experiment or its archive."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import tempfile

from experiment import HERE, ROOT, check, grader
from importlib.util import module_from_spec, spec_from_file_location

spec = spec_from_file_location("previous", HERE.parent / "m3-dispatch-followup/retest.py")
previous = module_from_spec(spec)
spec.loader.exec_module(previous)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", type=Path)
    parser.add_argument("out", type=Path)
    args = parser.parse_args()
    tool = args.tool.resolve(strict=True)
    out = args.out.resolve()
    old = grader.read(HERE / "scores.json")
    reg = grader.read(HERE / "registration.json")
    truth = grader.read(HERE / "truth.json")
    check(old["registration"] == truth["registration"] == grader.digest(HERE / "registration.json") and
          old["truth"] == grader.digest(HERE / "truth.json"), "registration or truth changed")
    for name, digest in reg["files"].items():
        check(grader.digest(ROOT / name) == digest, name)
    boost, bt, spd = previous.verify_inputs()
    compiler = grader.run(["g++", "-dumpfullversion"]).strip()
    check(compiler == reg["compiler"], "compiler changed")
    inputs = HERE / "inputs"
    cases = grader.read(HERE / "registry.json")["cases"]
    binary = grader.digest(tool)
    raw = out / "diagnostics"
    raw.mkdir(parents=True, exist_ok=False)

    def evaluate(case):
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
            check(truth["native"][case["id"]] == case["expected_original"], case["id"])
            dest = raw / case["id"]
            dest.mkdir()
            return grader.measure(case, source, flags, work, tool, dest)

    with ThreadPoolExecutor(max_workers=2) as pool:
        rows = []
        for row in pool.map(evaluate, cases):
            rows.append(row)
            print(row["id"], row["detection"], row["actual_repair"],
                  row.get("repair_reason") or row["reason"], flush=True)
    check(binary == grader.digest(tool), "binary changed")
    groups = {"all": grader.counts(rows)}
    for key in sorted({c["family"] for c in cases}):
        groups[key] = grader.counts([row for row in rows if row["family"] == key])
    grader.record(out / "scores.json", dict(utc=grader.now(), binary=binary,
                  first_score=grader.digest(HERE / "scores.json"), truth=old["truth"],
                  rows=rows, groups=groups))


if __name__ == "__main__":
    main()
