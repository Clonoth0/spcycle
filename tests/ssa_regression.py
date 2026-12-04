"""Compare both backends and replay defined ownership witnesses in the compiled fixture."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("replay", type=Path)
parser.add_argument("--output", type=Path)
args = parser.parse_args()
source = Path(__file__).with_name("ssa_cases.cpp").resolve()
tool, native = args.tool.resolve(), args.replay.resolve()

# Exact set of cycle-producing entry values for these fixtures.
cycle_inputs = {
    "propagated": {2}, "separate_returns": set(), "return_witness": {2},
    "recursive_witness": {3}, "alias_witness": {2}, "short_call": {2},
    "mixed_square": {-2, 2}, "guarded_add": set(), "guarded_division": {2},
    "modulo_cast": {-1}, "loop_updates": {3},
}
# Check UB models using Python's unbounded integers. Never execute C++ UB.
undefined = {
    "overflow_only": ("signed_add_overflow", lambda n: n == 2**31 - 1),
    "mixed_square": ("signed_mul_overflow", lambda n: n*n > 2**31 - 1),
    "subtraction": ("signed_sub_overflow", lambda n: n == -(2**31)),
    "negation": ("signed_neg_overflow", lambda n: n == -(2**31)),
    "division": ("signed_div_overflow", lambda n: n == -(2**31)),
    "zero_divisor": ("division_by_zero", lambda n: n == 0),
    "invalid_shift": ("invalid_shift_count", lambda n: n == 32),
}
with tempfile.TemporaryDirectory() as tmp:
    Path(tmp,"compile_commands.json").write_text(json.dumps([dict(
        directory=str(source.parent), file=str(source),
        arguments=[shutil.which("g++") or "clang++","-std=c++17","-c",str(source)])]))

    def analyze(entry, mode, *options):
        cmd = [str(tool), "-p", tmp, "--entry", entry, "--constraint-engine", mode,
               "--format", "json", *options, str(source)]
        return json.loads(subprocess.check_output(cmd, encoding="utf-8", timeout=80))

    def replay(entry, n):
        return subprocess.check_output([str(native),entry,str(n)], text=True, timeout=10).strip()

    records = {}
    for entry in dict.fromkeys([*cycle_inputs, *undefined]):
        baseline = analyze(entry,"interval")
        result = analyze(entry,"smt")
        assert result["analysis_status"] == ("inconclusive" if entry in undefined else "complete"), (entry,result)
        assert not result["cutoffs"] and not result["degradations"], (entry,result)
        models = [d["witness"] for d in result["diagnostics"] if d["ownership"]=="retained"]
        assert bool(models) == bool(cycle_inputs.get(entry)), (entry,result)
        for model in models:
            assert model["n"] in cycle_inputs[entry] and replay(entry,model["n"])=="cycle", (entry,model)
        if entry in undefined:
            why, check = undefined[entry]
            events = result["undefined_behavior"]
            assert events and all(e["reason"]==why and e["line"]>0 and check(e["witness"]["n"]) for e in events), (entry,result)
        else:
            assert not result["undefined_behavior"]
        if entry in ("propagated","return_witness","recursive_witness","alias_witness","separate_returns"):
            assert baseline["analysis_status"]=="inconclusive" and result["frame_returns"]>0
        if entry=="recursive_witness":
            assert result["peak_call_depth"] >= 5
        if entry=="return_witness":
            assert any("ssa_" in formula for d in result["diagnostics"] for formula in d["smt_conditions"])
        grid = list(range(-4,7)) if entry in cycle_inputs else []
        for n in grid:
            expected = "cycle" if n in cycle_inputs[entry] else "clear"
            assert replay(entry,n)==expected, (entry,n,expected)
        records[entry] = dict(interval=baseline["analysis_status"], interval_reason=baseline["limitation"],
                              smt=result["analysis_status"], reason=result["limitation"], witnesses=models,
                              path_conditions=[d["smt_conditions"] for d in result["diagnostics"] if d["ownership"]=="retained"],
                              undefined_behavior=result["undefined_behavior"], frame_pushes=result["frame_pushes"],
                              frame_returns=result["frame_returns"],
                              peak_call_depth=result["peak_call_depth"], native_grid_runs=len(grid),
                              model_replays=len(models), queries=result["smt_statistics"])

    limited = analyze("recursive_witness","smt","--max-call-depth","2")
    assert limited["analysis_status"]=="inconclusive" and "max_call_depth" in limited["cutoffs"]
    records["recursive_depth_control"] = {"depth":2, "status":limited["analysis_status"], "cutoffs":limited["cutoffs"]}
if args.output:
    args.output.write_text(json.dumps(records,indent=2)+"\n",encoding="utf-8")
print(f"Validated {len(records)-1} paired SSA entries, native replays, UB witnesses and recursive depth cutoff")
