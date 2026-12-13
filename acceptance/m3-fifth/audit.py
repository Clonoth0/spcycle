"""Offline evidence verification. No subprocesses, compiler, solver or third-party packages."""
import datetime
import sys
import xml.etree.ElementTree as ET
import zipfile
from grading import (HERE, ROOT, INPUT, Path, require, digest, sha, read, registration,
                     inventory, classify, weak_edit, apply, counts, gates)

SEAL = "375cb3376b662c48d82943e0a84ae3e0bff7cbc7792dd8a637f6d2dcf708d991"


def check_build():
    require(digest(HERE / "freeze.json") == SEAL, "freeze manifest")
    f = read(HERE / "freeze.json")
    for name, value in f["evidence"].items():
        require(digest(HERE / name) == value, name)
    with zipfile.ZipFile(HERE / "frozen-linux.zip") as z:
        require(z.namelist() == ["spcycle"] and sha(z.read("spcycle")) == f["binary"], "binary")
    require(digest(HERE.parent / "m3-fourth/freeze.json") == f["fourth"], "fourth freeze")
    for os, count in (("linux", 33), ("windows", 24)):
        suite = ET.parse(HERE / (os + ".xml")).getroot()
        require(len(suite.findall("testcase")) == count and
                all(int(suite.get(k)) == 0 for k in ("skipped", "failures", "disabled")), os)
    old = read(HERE.parent / "m3-fourth/legacy.json")
    for mode in ("interval", "smt"):
        data = read(HERE / "legacy.json")[mode]
        require(data["analyzer_sha256"] == f["binary"] and len(data["runs"]) == 47, mode)
        require([sum(g[k] for g in data["summary"]) for k in ("TP","TN","FP","FN","unknown")]
                == [19,25,0,0,3], mode)
        require(all(r[k] == o[k] for r,o in zip(data["runs"],old[mode]["runs"])
                    for k in ("suite","entry","truth","verdict","reason","queries","states")), mode)
    return f


def graph(case, default):
    exits = [b for b in default["release_boundaries"] if b["event"] == "exit"]
    require(exits, "missing exit")
    for snap in exits:
        edges = sorted([e["from"], e["to"]] for e in snap["strong_edges"])
        require(edges == sorted(case["expected_edges"]), (case["id"], edges))
        if case["family"] == "tail_live":
            require(any(o["ownership"] == "indirectly_retained" and not o["cycle_member"]
                        for o in snap["objects"]), "tail")
        if case["family"] == "figure8":
            require(len(snap["cycle_cores"]) == 1 and len(snap["cycle_cores"][0]) == 3, "hub SCC")


def check_cegis(case, patch, src, folder, oracle):
    search = patch["cegis"]
    bad, good = (("Hub::a", "Target::b") if case["family"] == "tail_live"
                 else ("Task::worker", "Worker::pool"))
    steps = search["iterations"]
    require(steps[0]["fields"] == [bad] and steps[0]["cost"] == 1 and steps[0]["blocked"], bad)
    require(steps[-1]["fields"] == [good] and search["minimum_verified_cost"] == 5 and
            steps[-1]["verification"]["status"] == "VERIFIED_WITHIN_BOUNDS", good)
    require(patch["native_replays"], "absent receipt")
    for receipt in patch["native_replays"]:
        req = receipt["request"]
        if receipt["verdict"] != "confirmed":
            continue
        obs = receipt["observation"]
        require((folder / obs["source"]).read_bytes() == weak_edit(src, req["fields"]), "replay bytes")
        failure = req["counterexample"]
        bit = str(int(failure["witness"].get("drop", True)))
        idx = case["targets"][failure["contract"]]
        require(failure["kind"] == "live_before" and obs["input"] == bit and
                obs["original"] == oracle[bit] and obs["original"][0][idx] == 1 and
                obs["candidate"][0] == obs["candidate"][1] and obs["candidate"][0][idx] == 0, obs)
    require(any(r["verdict"] == "confirmed" and r["request"]["fields"] == [bad]
                and r["observation"]["input"] == "1" for r in patch["native_replays"]), bad)


def inspect(case, row, folder, truth):
    key = case["id"]
    require((row["id"],row["positive"],row["repair_mode"]) ==
            (key,case["positive"],case["repair_mode"]), key)
    expected = {k: [v,v] for k,v in case["expected_original"].items()}
    require(expected == truth, key)
    for k, v in case["expected_repaired"].items():
        n = (len(v)-3)//2
        require(v[:n+2] == expected[k][0][:n+2] and v[n+2:] == [0]*n+[n], key)
    cmd = read(folder/"commands.json")["detection"]
    require("--entry" not in cmd and ("--library-summaries" in cmd) == bool(case["summaries"]), key)
    if case["summaries"]:
        require(Path(cmd[cmd.index("--library-summaries")+1]).name == case["summaries"], key)
    if (folder/"failure.json").exists():
        require(row == read(folder/"failure.json") and not row["actual_repair"], key)
    if not (folder/"default.json").exists():
        require((folder/"failure.json").exists() and row["detection"] == "unknown", key)
        return
    first = read(folder/"default.json")
    require(first["entry"] == "main" and classify(first) == row["detection"], key)
    if row["detection"] != "cycle":
        require(not row["actual_repair"] and not (folder/"candidate.json").exists(), key)
        return
    if case["positive"]:
        graph(case, first)
    if not (folder/"candidate.json").exists():
        require((folder/"failure.json").exists() and not row["actual_repair"], key)
        return
    patch = read(folder/"candidate.json")
    reset = case["repair_mode"] == "exit-reset"
    result = patch if reset else patch["cegis"]
    require(row["status"] == result["status"], key)
    if result["status"] != "VERIFIED_WITHIN_BOUNDS" or (folder/"failure.json").exists():
        require(not row["actual_repair"], key)
        return
    src = (INPUT/case["source"]).read_bytes()
    require((folder/case["source"]).read_bytes() == apply(src, case, patch), key)
    if not reset:
        check_cegis(case, patch, src, folder, truth)
    elif case["family"] == "figure8":
        require(patch["edits"][0]["new"].count(".reset();") == 2 and
                any(len(a["atoms"]) == 1 and a["verification"]["status"] == "REJECTED"
                    for a in patch["attempts"]), "both cycles")
    post = read(folder/"post.json")
    expected = {k: [v,v] for k,v in case["expected_repaired"].items()}
    ok = post["entry"] == "main" and classify(post) == "clear" and read(folder/"native.json") == expected
    require(row["actual_repair"] == ok, key)


def main(out):
    freeze = check_build()
    reg, truth, scores = [read(out/n) for n in ("registration.json","truth.json","scores.json")]
    if out == HERE and (HERE/"seal.json").exists():
        for n,h in read(HERE/"seal.json").items():
            require(digest(HERE/n) == h, n)
    dates = [datetime.datetime.fromisoformat(d["utc"]) for d in (freeze,reg,truth,scores)]
    require(dates == sorted(dates) and reg["files"] == registration(), "order or inputs")
    require(truth["registration"] == digest(out/"registration.json") and
            scores["truth"] == digest(out/"truth.json") and scores["binary"] == freeze["binary"], "chain")
    require(scores["files"] == inventory(out/"diagnostics"), "diagnostic bytes")
    cases = read(HERE/"registry.json")["cases"]
    rows = scores["cases"]
    require(len(cases) == len(rows) == 12 and len({c["id"] for c in cases}) == 12, "registry")
    for case, row in zip(cases, rows):
        inspect(case,row,out/"diagnostics"/case["id"],truth["native"][case["id"]])
    total = counts(rows)
    require(total == scores["totals"] and total["positive"] == total["negative"] == 6, total)
    require(gates(total) == scores["gates"], "gate computation")
    print("Evidence verified:", total, "thresholds:", gates(total))
    if not all(gates(total).values()):
        raise SystemExit("Evidence intact, acceptance thresholds not met")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else HERE)
