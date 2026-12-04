"""Check symbolic rewrites against separately compiled C++17 original and weak variants."""
import argparse
import hashlib
import json
from pathlib import Path
from pigeonhole import hard_guard
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("compiler")
parser.add_argument("--output", type=Path)
args = parser.parse_args()
tool = args.tool.resolve()
compiler = shutil.which(args.compiler) or args.compiler
tests = Path(__file__).resolve().parent
source = tests / "variant_cases.cpp"
contracts = tests / "variant.behavior"
deadlines = tests / "variant.contracts"
entries = ["optional_refresh", "explicit_error", "must_write", "required_live", "guard_observer", "pinned", "argument_lifetime"]
records = {}
controls = {}
replays = []

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

with tempfile.TemporaryDirectory() as directory:
    scratch = Path(directory)
    database = [{"file": str(source), "directory": directory,
                 "arguments": [compiler, "-std=c++17", "-c", str(source)]}]
    (scratch / "compile_commands.json").write_text(json.dumps(database))
    binaries = {}
    for field in ["original", "a", "c"]:
        exe = scratch / (field + ".exe")
        switches = [] if field == "original" else ["-DWEAK_" + field.upper()]
        subprocess.run([compiler, "-std=c++17", "-DNATIVE_REPLAY", *switches, str(source),
                        "-o", str(exe)], check=True, timeout=120)
        binaries[field] = exe

    def native(entry, field, bit):
        values = subprocess.check_output([str(binaries[field]), entry, str(int(bit))], timeout=15)
        return dict(zip(["result", "events", "live", "destroyed", "at_access"],
                        map(int, values.split()), strict=True))

    def analyze(entry, *, candidate=None, behavior=contracts, extra=()):
        policy = scratch / "policy.txt"
        field = "c" if entry == "guard_observer" else "a"
        # The fixed-trace case also offers the more expensive alternative b.
        policy.write_text("allow Node::" + field + " 1\n" +
                          ("allow Node::b 5\n" if entry == "required_live" else ""))
        cmd = [str(tool), "-p", directory, "--entry", entry, "--format", "json",
               "--constraint-engine", "smt", "--behavior-contracts", str(behavior),
               "--repair-cost", str(policy)]
        if candidate is None:
            cmd.extend(["--repair", "maxsmt", "--verify-repair"])
        else:
            manifest = scratch / "candidate.txt"
            manifest.write_text(candidate)
            cmd.extend(["--verify-fields", str(manifest)])
        if entry == "pinned":
            cmd += ["--contracts", str(deadlines)]
        return json.loads(subprocess.check_output([*cmd, *extra, str(source)], timeout=90))

    def replay(entry, field, failure):
        witness = failure["witness"]
        bit = witness.get("drop", witness.get("flag"))
        assert isinstance(bit, bool)
        before = native(entry, "original", bit)
        after = native(entry, field, bit)
        kind = failure["kind"]
        if kind == "live_before":
            assert before["at_access"] == 1 and after["at_access"] == 0
        elif kind == "event_any":
            assert before["events"] & 4 and not after["events"] & 4
        elif kind == "return_in":
            assert before["result"] == 1 and after["result"] == 0
        elif kind == "return_after":
            assert after["events"] == 2 and after["result"] == -1
        elif kind == "release_by":
            # pinned records bit 8 exactly at its nested-scope deadline.
            assert entry == "pinned" and not after["events"] & 8
        elif kind == "residual_cycle":
            assert after["live"] > 0
        else:
            raise AssertionError(failure)
        replays.append(dict(entry=entry, field=field, failure=failure, original=before, variant=after))

    for entry in entries:
        field = "c" if entry == "guard_observer" else "a"
        report = analyze(entry)
        proof = report["repair_verification"]
        rejected = entry in ("must_write", "required_live")
        assert proof["status"] == ("REJECTED" if rejected else "VERIFIED_WITHIN_BOUNDS"), (entry, proof)
        joint = report["joint_repair"]
        assert proof["selected"] == joint["selected"] and proof["origin"] == "maxsmt"
        chosen, = [f["field"] for f in joint["fields"] if f["field_id"] in proof["selected"]]
        assert chosen == "Node::" + field and proof["states"] > 0
        if entry == "required_live":
            assert joint["status"] == "structural_optimum" and joint["minimum_cost"] == 1
        if entry == "guard_observer":
            assert all(edge["field_id"] not in proof["selected"] for s in joint["evidence"] for edge in s["edges"])
            assert joint["evidence"] and joint["status"] == "proposal_for_reexecution"
            assert proof["lock_reads"] and not any(x["acquired"] for x in proof["lock_reads"])
        if entry in ("explicit_error", "must_write", "optional_refresh"):
            assert {x["acquired"] for x in proof["lock_reads"]} == {True, False}
        pairs = []
        for bit in (False, True):
            original, variant = [native(entry, v, bit) for v in ("original", field)]
            count = 4 if entry == "guard_observer" else 2
            assert original["live"] > 0 and variant["live"] == 0 and variant["destroyed"] == count
            if entry == "guard_observer":
                assert original["live"] == 3
            if entry == "argument_lifetime":
                assert original["result"] == 1 and variant["result"] == int(not bit)
            if entry == "optional_refresh":
                assert (variant["result"], variant["events"]) == ((0, 0) if bit else (1, 1))
            if entry == "explicit_error":
                assert (variant["result"], variant["events"]) == ((-1, 2) if bit else (1, 1))
            if entry == "must_write":
                assert original["result"] == 1 and original["events"] == 4
                assert (variant["result"], variant["events"]) == ((0, 0) if bit else (1, 4))
            if entry == "pinned":
                assert original["at_access"] == variant["at_access"] == 1
                assert original["events"] == 0 and variant["events"] == 8
                assert proof["recovery_contracts"][0]["verdict"] == "satisfied"
            pairs.append(dict(input=bit, original=original, variant=variant))
        assert all(s["lifetime"]["live_instances"] == [] for s in proof["paths"])
        for failure in proof["counterexamples"]:
            replay(entry, field, failure)
        records[entry] = dict(optimizer=joint, verification=proof, native=pairs)

    # Independently supplied combination or empty baseline, with no optimizer.
    same = analyze("guard_observer", candidate="Node::c")
    assert same["joint_repair"] is None and same["repair_verification"]["status"] == "VERIFIED_WITHIN_BOUNDS"
    controls["supplied_guard"] = same["repair_verification"]
    unchanged = analyze("pinned", candidate="")["repair_verification"]
    assert unchanged["status"] == "REJECTED" and {f["kind"] for f in unchanged["counterexamples"]} == {"residual_cycle", "release_by"}
    for failure in unchanged["counterexamples"]:
        replay("pinned", "original", failure)
    controls["unchanged_pinned"] = unchanged

    # Accepting either return code alone would miss an error-branch contract violation.
    wrong = scratch / "wrong.behavior"
    wrong.write_text(contracts.read_text().replace("return_after 74 -1", "return_after 74 1"))
    mismatch = analyze("explicit_error", behavior=wrong)["repair_verification"]
    assert mismatch["status"] == "REJECTED" and len(mismatch["counterexamples"]) == 1
    replay("explicit_error", "a", mismatch["counterexamples"][0])
    controls["error_code_mismatch"] = mismatch

    capped = analyze("must_write", extra=["--max-states", "1"])["repair_verification"]
    assert capped["status"] == "UNVERIFIED" and "max_states" in capped["reason"]
    controls["budget"] = capped
    original_steps = analyze("must_write")["explored_states"]
    partial = analyze("must_write", extra=["--max-states", str(original_steps + 2)])
    proof = partial["repair_verification"]
    assert partial["analysis_status"] == "complete" and proof["status"] == "UNVERIFIED"
    assert proof["states"] == 2 and proof["cutoffs"] == ["max_states"]
    controls["variant_budget"] = proof
    missing_site = scratch / "absent.behavior"
    missing_site.write_text("missing pinned live_before 118 9999")
    absent = analyze("pinned", behavior=missing_site)["repair_verification"]
    assert absent["status"] == "UNVERIFIED" and "not reached" in absent["reason"]
    controls["unreached"] = absent
    for entry, reason in [("variant_opaque", "opaque"), ("variant_overflow", "undefined behavior")]:
        report = analyze(entry)
        proof = report["repair_verification"]
        assert report["analysis_status"] == "complete" and proof["states"] > 0
        assert proof["status"] == "UNVERIFIED" and reason in proof["reason"], (entry, proof)
        controls[entry] = proof

    # Only the rewritten program reaches the hard predicate. Supply the proposal
    # directly so that the 1 ms timeout measures path solving, not MaxSMT.
    params, guard = hard_guard()
    hard = scratch / "variant_timeout.cpp"
    hard.write_text("#include <memory>\nstruct N { std::shared_ptr<N> a; };\n"
                    f"void hard({params}) {{ auto h=std::make_shared<N>(); auto t=std::make_shared<N>(); "
                    "h->a=t; t.reset(); if(h->a) return; "
                    f"if ({guard}) return; }}")
    (scratch / "compile_commands.json").write_text(json.dumps([
        dict(directory=directory, file=str(hard), arguments=[compiler, "-std=c++17", "-c", str(hard)])]))
    candidate = scratch / "timed-fields"
    candidate.write_text("N::a")
    timed = json.loads(subprocess.check_output([str(tool), "-p", directory, "--entry", "hard",
        "--verify-fields", str(candidate), "--constraint-engine", "smt", "--solver-timeout-ms", "1",
        "--format", "json", str(hard)], timeout=90))
    proof = timed["repair_verification"]
    assert timed["analysis_status"] == "complete" and proof["status"] == "UNVERIFIED"
    assert proof["reason"] == "solver_timeout" and "solver_timeout" in proof["cutoffs"]
    controls["variant_solver_timeout"] = proof

if args.output:
    args.output.write_text(json.dumps(dict(tool_sha256=digest(tool), source_sha256=digest(source),
        behavior_sha256=digest(contracts), deadlines_sha256=digest(deadlines), compiler=compiler,
        entries=records, controls=controls, native_counterexample_replays=replays), indent=2) + "\n")
print(f"{len(records)} paired entries, {len(replays)} native counterexample replays, {len(controls)} controls passed")
