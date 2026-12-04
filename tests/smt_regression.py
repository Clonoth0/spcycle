"""Exercise the public CLI, replay its witness in C++, and force a native Z3 timeout."""
import argparse
import itertools
from pigeonhole import hard_guard
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("replay", type=Path)
parser.add_argument("--z3-cli", type=Path, help="independently recheck the exported UNSAT query")
parser.add_argument("--output", type=Path)
args = parser.parse_args()
tool, native = args.tool.resolve(), args.replay.resolve()
source = Path(__file__).resolve().with_name("smt_cases.cpp")


def replay(entry, x, y):
    return subprocess.check_output([str(native), entry, str(x), str(y)], text=True).strip()


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    params, guard = hard_guard()
    hard = work / "timeout.cpp"
    hard.write_text(f"void hard({params}) {{ if ({guard}) return; }}\n")
    db = [dict(directory=str(src.parent), file=str(src), arguments=[
        shutil.which("g++") or "clang++", "-std=c++17", "-c", str(src)]) for src in (source, hard)]
    (work/"compile_commands.json").write_text(json.dumps(db))

    def analyze(entry, mode, *extra, src=source):
        cmd = [str(tool), "-p", temp, "--entry", entry, "--constraint-engine", mode,
               "--format", "json", *map(str, extra), str(src)]
        return json.loads(subprocess.check_output(cmd, timeout=40, encoding="utf-8"))

    results = {}
    for entry in ("exclusive_pair", "feasible_pair"):
        baseline = analyze(entry, "interval")
        assert baseline["analysis_status"] == "inconclusive", baseline
        dump = work / entry
        report = analyze(entry, "smt", "--dump-smt", dump)
        stats = report["smt_statistics"]
        assert report["analysis_status"] == "complete" and report["boundary_reached"], report
        files = list(dump.glob("query-*.smt2"))
        assert len(files) == stats["sat"] + stats["unsat"] and stats["sat"] > 0
        for x, y in itertools.product(range(-2, 3), repeat=2):
            expected = "cycle" if entry == "feasible_pair" and y < x < 0 else "clear"
            assert replay(entry, x, y) == expected, (entry, x, y)
        evidence = dict(interval=baseline["limitation"], status=report["analysis_status"], queries=stats,
                        native_grid_inputs=25)
        if entry == "exclusive_pair":
            assert stats["unsat"] > 0 and not report["diagnostics"]
            dumps = [p.read_text() for p in files]
            proof, = [q for q in dumps if "result unsat" in q and "(bvsgt" in q and "(bvsge" in q
                      and "(not " not in q]
            assert "(check-sat)" in proof
            evidence["infeasible_path_smt2"] = proof
            if args.z3_cli:
                checked = subprocess.check_output([str(args.z3_cli.resolve()), "-in"], input=proof,
                                                  text=True, timeout=10).strip()
                assert checked == "unsat", checked
                evidence["standalone_recheck"] = checked
        else:
            diagnostic, = report["diagnostics"]
            assert diagnostic["ownership"] == "retained" and len(diagnostic["objects"]) == 2
            model = diagnostic["witness"]
            assert model["y"] < model["x"] < 0
            assert replay(entry, model["x"], model["y"]) == "cycle"
            evidence.update(witness=model, replay="cycle", conditions=diagnostic["smt_conditions"])
        results[entry] = evidence

    timed = analyze("hard", "smt", "--solver-timeout-ms", 1, src=hard)
    stats = timed["smt_statistics"]
    assert timed["analysis_status"] == "inconclusive" and "solver_timeout" in timed["cutoffs"], timed
    assert stats["timeout"] > 0 and stats["last_reason_unknown"], timed
    results["timeout"] = dict(status=timed["analysis_status"], cutoffs=timed["cutoffs"], queries=stats)

if args.output:
    args.output.write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
print("Exclusive path UNSAT, native SAT replay and Z3 timeout passed")
