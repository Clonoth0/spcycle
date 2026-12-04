"""Validate B against declaration-level contracts, independently of A's rank."""
import json
from pathlib import Path
import subprocess
import sys

tool, source, db = sys.argv[1:]
lines = Path(source).read_text(encoding="utf-8-sig").splitlines()
cases = [
    ("refresh_cycle", "LikelyBorrow", True, {"read", "copy", "argument", "dereference", "contract"}),
    ("write_cycle", "MustOwn", False, {"read", "copy", "argument", "dereference", "contract"}),
    ("return_cycle", "MayOwn", False, {"read", "copy", "return"}),
    ("escape_cycle", "Unknown", False, {"read", "unknown", "contract"}),
    ("indirect_escape_cycle", "Unknown", False, {"read", "unknown", "contract"}),
    ("returned_escape_cycle", "Unknown", False, {"read", "return", "copy", "unknown"}),
]

for entry, expected, recommend, kinds in cases:
    result = subprocess.check_output([tool, "-p", db, "--entry", entry, "--format", "json", source], encoding="utf-8")
    component, = json.loads(result)["diagnostics"]
    candidate, = component["candidates"]
    assert candidate["coverage"] == "all" and candidate["remaining_cyclic_objects"] == 0
    assert candidate["ownership_class"] == expected, (entry, candidate)
    assert candidate["recommend_weak_ptr"] is recommend, (entry, candidate)
    evidence = candidate["use_evidence"]
    assert kinds <= {e["kind"] for e in evidence}, evidence
    for e in evidence:
        loc = e["location"]
        assert Path(loc["file"]).samefile(source)
        assert 0 < loc["line"] <= len(lines) and 0 < loc["column"] <= len(lines[loc["line"]-1])
    if entry in ("write_cycle", "refresh_cycle"):
        assert len(component["objects"]) == len(component["edges"]) == 2
        contract = "must_complete" if entry == "write_cycle" else "skip_if_expired"
        assert any(contract in lines[e["location"]["line"]-1] for e in evidence if e["kind"] == "contract")
    if entry.endswith("escape_cycle"):
        assert any("hold_external(" in lines[e["location"]["line"]-1]
                   for e in evidence if e["kind"] == "unknown")
    if entry == "returned_escape_cycle":
        assert any(e["reason"] == "unknown escape through opaque or indirect call"
                   for e in evidence), evidence
    if recommend:
        assert {o["object_id"] for o in candidate["released_at_boundary"]} == {
            o["id"] for o in component["objects"]}
        assert "lock" in candidate["edit_guidance"].lower()
    else:
        assert candidate["edit_guidance"] is None
print("Declaration-use classifications, evidence locations and escape veto passed")
