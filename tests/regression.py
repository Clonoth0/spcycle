"""Check source-level witnesses and allocation precision through the public CLI."""
import json
import subprocess
import sys
from pathlib import Path


def main():
    tool, source, build = sys.argv[1:]
    cases = [
        ("self_cycle", 1, "strong", 1), ("mutual", 2, "strong", 2),
        ("weak_back", 2, None, 0), ("cleared", 1, None, 0),
        ("direct", 2, None, 0), ("nested", 2, None, 0),
    ]
    for entry, objects, level, length in cases:
        cmd = [tool, "--constraint-engine", "interval", "-p", build, "--entry", entry, source]
        result = subprocess.run(cmd, capture_output=True, text=True)
        assert result.returncode == 0, (entry, result.stderr)
        lines = result.stdout.splitlines()
        witnesses = int(level is not None)
        assert lines[-1] == f"objects={objects} witnesses={witnesses}", (entry, lines)
        if level:
            assert lines[0].startswith(f"{level} cycle -> "), lines
            assert lines[0].count("next@") == length, lines
    invalid = subprocess.run([tool, "--context-depth", "-1"], capture_output=True)
    assert invalid.returncode != 0 and b"--context-depth" in invalid.stderr
    removed = subprocess.run([tool, "--engine", "abstract"], capture_output=True)
    assert removed.returncode == 2 and b"expected --engine symbolic" in removed.stderr
    source_lines = Path(source).read_text(encoding="utf-8").splitlines()

    def check_boundary(entry, marker, count, *evidence):
        cmd = [tool, "--constraint-engine", "interval", "-p", build, "--entry", entry, source]
        if marker:
            line, = [i for i, text in enumerate(source_lines, 1) if marker in text]
            cmd.extend(["--boundary-line", str(line)])
        result = subprocess.run(cmd, capture_output=True, text=True)
        assert result.returncode == 0, (entry, result.stderr)
        assert result.stdout.splitlines()[-1].endswith(f" witnesses={count}"), (entry, result.stdout)
        for token in evidence:
            assert token in result.stdout, (entry, token, result.stdout)

    check_boundary("branch_cycle", None, 1, "strong cycle", "retained keep=true")
    check_boundary("overwritten", None, 0)
    check_boundary("exclusive", None, 0)
    check_boundary("correlated", None, 0)
    check_boundary("field_alias", None, 0)
    check_boundary("sibling_field", None, 1, "strong cycle", " retained")
    check_boundary("scope_cleanup", "rooted boundary", 1, "externally-held", "live-groups: 2\n")
    check_boundary("scope_cleanup", None, 0)
    check_boundary("scope_cascade", "cascade boundary", 0, "live-groups: 1\n")
    check_boundary("early", "early boundary", 1, "retained stop=true", "live-groups: 0 1\n")
    check_boundary("early", None, 1, "retained stop=true")
    check_boundary("return_owner", None, 1, "externally-held")

    calls = {
        "linked_calls":        "strong",
        "unlinked_calls":      None,
        "self_argument":       "strong",
        "reset_field_copy":    "strong",
        "reset_field_ref":     None,
        "aliased_slots":       "strong",
        "copied_slots":        None,
        "allocated_in_helper": None,
        "call_branch":         "strong",
    }
    for entry, level in calls.items():
        cmd = [tool, "--constraint-engine", "interval", "-p", build, "--entry", entry, source]
        result = subprocess.run(cmd, capture_output=True, text=True)
        assert result.returncode == 0, (entry, result.stderr)
        lines = result.stdout.splitlines()
        findings = [line for line in lines if " cycle ->" in line]
        assert len(findings) == int(level is not None), (entry, lines)
        if level:
            assert findings[0].startswith(level + " cycle -> next@"), (entry, lines)
            assert " retained" in findings[0] and " call@" in findings[0], lines
        if entry == "linked_calls":
            assert "frame-pushes=2 frame-returns=2" in lines, lines
            assert findings[0].count("next@") == findings[0].count("call@") == 2, lines
        if entry == "call_branch":
            assert "remove=false" in findings[0], lines
        if entry == "allocated_in_helper":
            assert "objects=2" in lines[-1], lines
    def solve(entry):
        result = subprocess.run(
            [tool, "--constraint-engine", "interval", "-p", build, "--entry", entry, source],
            capture_output=True, text=True, timeout=20,
        )
        assert result.returncode == 0, (entry, result.stderr)
        return result.stdout

    for entry in ("shared_exit_direct", "shared_exit_nested"):
        output = solve(entry)
        assert f"objects=2 witnesses=0\n" in output, output
        assert "inconclusive" not in output, output

    recursive = solve("recursive_exit")
    assert "strong cycle" in recursive and "objects=1 witnesses=1" in recursive, recursive
    infinite = solve("never_returns")
    assert "no observed release boundary" in infinite and "frame-returns=0\n" in infinite, infinite
    assert "no observed release boundary" in solve("no_factory_exit")
    def analyze_json(entry, *extra):
        cmd = [tool, "--constraint-engine", "interval", "-p", build, "--entry", entry, "--format", "json", *extra, source]
        output = subprocess.check_output(cmd, encoding="utf-8", timeout=20)
        report = json.loads(output)
        assert report["entry"] == entry and report["execution_model"] == "explicit_stack", report
        assert Path(report["source"]).samefile(source), report["source"]
        return report

    defaults = analyze_json("linked_calls")["limits"]
    assert defaults == dict(max_call_depth=16, max_loop_iterations=5, max_states=10000,
                            solver_timeout_ms=1000, analysis_timeout_s=60)
    explicit = analyze_json("linked_calls", "--max-call-depth","16", "--max-loop-iterations","5",
                            "--max-states","10000", "--solver-timeout-ms","1000", "--analysis-timeout-s","60")
    assert explicit == analyze_json("linked_calls")
    for entry in ("never_returns", "no_factory_exit"):
        cut = analyze_json(entry, "--max-call-depth", "4")
        assert cut["peak_call_depth"] == 4 and cut["cutoffs"] == ["max_call_depth"]
        assert not cut["boundary_reached"] and cut["analysis_status"] == "inconclusive"
    for depth in (2, 3):
        recursive = analyze_json("recursive_exit", "--max-call-depth", str(depth))
        assert recursive["peak_call_depth"] == depth
        assert bool(recursive["diagnostics"]) == (depth == 3)
        assert recursive["analysis_status"] == ("complete" if depth == 3 else "inconclusive")
    assert analyze_json("five_iterations")["analysis_status"] == "complete"
    assert analyze_json("six_iterations")["cutoffs"] == ["max_loop_iterations"]
    assert analyze_json("six_iterations", "--max-loop-iterations", "6")["witnesses"] == 1
    for limit in (0, 5):
        split = analyze_json("while_or_cycle", "--max-loop-iterations", str(limit))
        assert split["cutoffs"] == ["max_loop_iterations"] and split["boundary_reached"]
        assert split["diagnostics"][0]["conditions"] == [{"parameter": "spin", "value": False}]
    assert analyze_json("zero_trips", "--max-loop-iterations", "0")["analysis_status"] == "complete"
    limited = analyze_json("linked_calls", "--max-states", "1")
    assert limited["cutoffs"] == ["max_states"] and limited["explored_states"] == 1

    report = analyze_json("shared_return_field")
    component, = report["diagnostics"]
    assert component["ownership"] == "retained" and component["confidence"] == "strong"
    assert len(component["objects"]) == 3 and len(component["edges"]) == 4
    ranked = component["candidates"]
    assert [c["rank"] for c in ranked] == [1, 2, 2]
    assert [c["coverage"] for c in ranked] == ["all", "partial", "partial"]
    assert [c["remaining_cyclic_objects"] for c in ranked] == [0, 2, 2]
    assert ranked[0]["field"] == "Leaf::link"
    assert {c["field"] for c in ranked[1:]} == {"Hub::link", "Hub::alternate"}
    assert len({c["field_id"] for c in ranked}) == 3
    for candidate in ranked:
        assert candidate["reason"] and candidate["requires_review"]
        loc = candidate["declaration"]
        assert Path(loc["file"]).samefile(source)
        field_name = candidate["field"].split("::")[-1]
        assert source_lines[loc["line"] - 1][loc["column"]-1:].startswith(field_name)
        writes = [edge["write"] for edge in component["edges"]
                  if edge["field_id"] == candidate["field_id"]]
        assert len(writes) == (2 if candidate["field"] == "Leaf::link" else 1)
        assert {w["line"] for w in writes} == {use["line"] for use in candidate["uses"]}
    partial, = analyze_json("no_single_cut")["diagnostics"]
    assert len(partial["candidates"]) == 2
    assert all(c["rank"] == 1 and c["coverage"] == "partial" and
               c["remaining_cyclic_objects"] == 1 for c in partial["candidates"])
    separate = analyze_json("separate_components")["diagnostics"]
    assert len(separate) == 2
    assert all(len(c["objects"]) == len(c["candidates"]) == 1 and
               c["candidates"][0]["coverage"] == "all" for c in separate)

    for entry in ("weak_self", "three_chain", "no_field_write"):
        assert analyze_json(entry)["diagnostics"] == [], (entry)
    triangle, = analyze_json("three_cycle")["diagnostics"]
    assert triangle["confidence"] == "strong" and len(triangle["objects"]) == 3
    assert len(triangle["edges"]) == 3 and triangle["ownership"] == "retained"
    chain = analyze_json("repeated_site")
    assert chain["analysis_status"] == "complete" and not chain["diagnostics"]
    assert not analyze_json("zero_trips")["diagnostics"]
    assert analyze_json("loop_retained")["witnesses"] > 0
    for entry in ("opaque_escape", "opaque_without_cycle", "opaque_child"):
        report = analyze_json(entry)
        note, = report["degradations"]
        loc = note["location"]
        assert note["reason"] == "opaque_call" and note["callee"] == "hold_external"
        assert Path(loc["file"]).samefile(source)
        assert source_lines[loc["line"]-1][loc["column"]-1:].startswith("hold_external(")
        if entry == "opaque_without_cycle":
            assert not report["diagnostics"]
        else:
            ring, = report["diagnostics"]
            assert (ring["confidence"],ring["ownership"],ring["candidates"]) == ("possible","unknown-external",[])
            assert ring["suppressed_candidates"] and all(
                c["ownership_class"] == "Unknown" and not c["recommend_weak_ptr"] and
                any(root.get("call") == loc for root in c["root_evidence"])
                for c in ring["suppressed_candidates"])
            assert "unknown_escape" in ring["uncertainty"] and ring["roots"][0]["call"] == loc
    reads = analyze_json("multiple_summary_targets")
    selected, = reads["diagnostics"]
    obj, = selected["objects"]
    assert selected["confidence"] == "strong" and selected["uncertainty"] == []
    assert "auto x = std::make_shared" in source_lines[obj["allocation"]["line"] - 1]
    for entry in ("field_alias", "sibling_field"):
        assert analyze_json(entry)["boundary_reached"]
    assert analyze_json("cleared")["diagnostics"] == []
    assert not analyze_json("never_returns")["boundary_reached"]
    direct = analyze_json("direct")
    assert direct["objects"] == 2 and direct["diagnostics"] == []
    rooted, = analyze_json("return_owner")["diagnostics"]
    assert rooted["ownership"] == "externally-held" and {"kind": "return"} in rooted["roots"]
    linked, = analyze_json("linked_calls")["diagnostics"]
    assert all(edge["call_lines"] for edge in linked["edges"])
    text = solve("shared_return_field")
    assert "#1 Leaf::link@" in text and "#2 Hub::link@" in text and "#2 Hub::alternate@" in text
    invalid_format = subprocess.run([tool, "--format", "unknown"], capture_output=True)
    assert invalid_format.returncode != 0 and b"--format" in invalid_format.stderr
    print("Explicit stack, limits, CFG, call, multi-cycle ranking and JSON regressions passed")


if __name__ == "__main__":
    main()
