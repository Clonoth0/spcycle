"""Run one immutable phase. Use --out NEW_DIR for a fresh independent reproduction."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import datetime
import json
import shutil
import subprocess
import sys
import tempfile
import zipfile

from grading import (HERE, ROOT, INPUT, Path, require, read, sha, digest, registration,
                     inventory, classify, weak_edit, apply, counts, gates)
sys.path.insert(0, str(ROOT))
from cegis_replay import run_session


def now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def record(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as file:
        json.dump(data, file, indent=2, ensure_ascii=False)
        file.write("\n")


def run(args):
    return subprocess.run(args, text=True, capture_output=True, check=True, timeout=120).stdout.strip()


def run_native_twice(source, flags, work, inputs):
    exe = work / "probe"
    run(["g++", *flags, "-DM5_NATIVE", str(source), "-o", str(exe)])
    traces = {}
    for bit in inputs:
        pair = [run([str(exe), bit]) for _ in range(2)]
        require(pair[0] == pair[1], (source.name, bit, pair))
        traces[bit] = [list(map(int, text.split())) for text in pair]
    return traces


def score(case, source, flags, work, tool, raw, truth):
    raw.mkdir()
    original = source.read_bytes()
    db = [dict(directory=str(work), file=str(source),
               arguments=["g++", *flags, "-c", str(source)])]
    record(work / "compile_commands.json", db)
    base = [str(tool), "-p", str(work), "--format", "json"]
    if case["summaries"]:
        base += ["--library-summaries", str(INPUT / case["summaries"])]
    cmd = base + [str(source)]
    record(raw / "commands.json", dict(database=db, detection=cmd))
    row = dict(id=case["id"], positive=case["positive"], detection="unknown",
               repair_mode=case["repair_mode"], actual_repair=False)
    try:
        first = json.loads(run(cmd))
        record(raw / "default.json", first)
        row["detection"] = classify(first)
        if row["detection"] == "unknown":
            row["reason"] = first.get("limitation") or str(first.get("degradations"))
        if row["detection"] != "cycle":
            return row
        repair = base + ["--entry", "exercise", "--repair", case["repair_mode"]]
        if case["repair_mode"] == "exit-reset":
            record(raw / "repair-command.json", repair + [str(source)])
            candidate = json.loads(run(repair + [str(source)]))
            result = candidate
        else:
            repair.extend(["--repair-cost", str(INPUT / case["costs"]),
                           "--behavior-contracts", str(INPUT / case["behavior"]),
                           "--replay-stdio", str(source)])
            record(raw / "repair-command.json", repair)

            def oracle(request):
                failure = request["counterexample"]
                require(request["entry"] == "exercise" and failure["kind"] == "live_before", failure)
                index = case["targets"][failure["contract"]]
                bit = str(int(failure["witness"].get("drop", True)))
                trial = work / "trial.cpp"
                trial.write_bytes(weak_edit(original, request["fields"]))
                step = raw / ("replay-" + str(len(list(raw.glob("replay-*.cpp")))) + ".cpp")
                shutil.copyfile(trial, step)
                observed = run_native_twice(trial, flags, work, [bit])[bit]
                ref = truth[bit]
                lost = ref[0][index] == 1 and observed[0][index] == 0
                return dict(request=request, verdict="confirmed" if lost else "mismatch",
                            observation=dict(original=ref, candidate=observed, input=bit,
                                             target=index, source=step.name))

            candidate = run_session(repair, oracle)
            result = candidate["cegis"]
        record(raw / "candidate.json", candidate)
        row["status"] = result["status"]
        if row["status"] != "VERIFIED_WITHIN_BOUNDS":
            row["reason"] = result.get("reason")
            return row
        source.write_bytes(apply(original, case, candidate))
        shutil.copyfile(source, raw / source.name)
        post = json.loads(run(cmd))
        record(raw / "post.json", post)
        native = run_native_twice(source, flags, work, case["inputs"])
        record(raw / "native.json", native)
        row["actual_repair"] = (classify(post) == "clear" and
                                all(native[k] == [v, v] for k, v in case["expected_repaired"].items()))
        if not row["actual_repair"]:
            row["reason"] = "post analysis or native observations disagree"
    except (ValueError, OSError, KeyError, RuntimeError, subprocess.SubprocessError) as e:
        row["reason"] = str(e) + (getattr(e, "stderr", None) or "")
        record(raw / "failure.json", row)
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase", choices=["register", "truth", "score"])
    parser.add_argument("--out", type=Path, default=HERE)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    reg, truth = out / "registration.json", out / "truth.json"
    freeze = read(HERE / "freeze.json")
    cases = read(HERE / "registry.json")["cases"]
    for name, h in freeze["evidence"].items():
        require(digest(HERE / name) == h, name)
    files = registration()
    compiler = run(["g++", "-dumpfullversion"])
    if out != HERE:
        require(files == read(HERE / "registration.json")["files"], "unregistered inputs")
    if args.phase == "register":
        require(len({c["id"] for c in cases}) == 12, "case list")
        record(reg, dict(utc=now(), files=files, compiler=compiler))
        print("registered", digest(reg))
        return
    require(read(reg)["files"] == files and read(reg)["compiler"] == compiler, "registration drift")
    if args.phase == "score":
        ref = read(truth)
        require(ref["registration"] == digest(reg), "truth linkage")
        for c in cases:
            require(ref["native"][c["id"]] == {k: [v, v] for k, v in c["expected_original"].items()}, c["id"])
        (out / "diagnostics").mkdir()

    def evaluate(c):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            source = work / c["source"]
            shutil.copyfile(INPUT / source.name, source)
            flags = ["-std=c++17", "-I" + str(INPUT), *("-D" + x for x in c["defines"])]
            if args.phase == "truth":
                obs = run_native_twice(source, flags, work, c["inputs"])
                require(obs == {k: [v, v] for k, v in c["expected_original"].items()}, (c["id"], obs))
                return obs
            return score(c, source, flags, work, tool, out / "diagnostics" / c["id"], ref["native"][c["id"]])

    with tempfile.TemporaryDirectory() as tmp:
        tool = Path(tmp) / "spcycle"
        if args.phase == "score":
            with zipfile.ZipFile(HERE / "frozen-linux.zip") as archive:
                tool.write_bytes(archive.read("spcycle"))
            require(digest(tool) == freeze["binary"], "binary mismatch")
            tool.chmod(0o700)
        with ThreadPoolExecutor(max_workers=3) as pool:
            rows = []
            for c, result in zip(cases, pool.map(evaluate, cases)):
                print(c["id"], result, flush=True)
                rows.append(result)
    if args.phase == "truth":
        record(truth, dict(utc=now(), registration=digest(reg),
                           native={c["id"]: obs for c, obs in zip(cases, rows)}))
    else:
        total = counts(rows)
        record(out / "scores.json", dict(utc=now(), truth=digest(truth), binary=freeze["binary"],
                                         files=inventory(out / "diagnostics"), cases=rows,
                                         totals=total, gates=gates(total)))
        print(total, gates(total))


if __name__ == "__main__":
    main()
