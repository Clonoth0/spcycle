"""Validate and apply only the type edits selected by the analyzer in an extracted BT tree."""
import difflib
import hashlib
from pathlib import Path


def selected_edits(report):
    decision = report["cegis"]
    assert report["analysis_status"] == "complete" and decision["status"] == "VERIFIED_WITHIN_BOUNDS"
    selected = set(decision["selected"])
    joint = report["joint_repair"]
    assert selected and selected == set(joint["required_cache_ids"])
    fields = [f for f in joint["fields"] if f["field_id"] in selected]
    assert len(fields) == len(selected)
    verification = decision["iterations"][-1]["verification"]
    assert verification["status"] == decision["status"] and verification["states"] > 0
    assert not verification["counterexamples"] and not verification["cutoffs"]
    def observations(traces):
        indexed={}
        for trace in traces:
            contract,=trace["contracts"]
            key=(tuple(sorted(trace.get("input",{}).items())),contract["line"],contract["object_instance"])
            assert key not in indexed
            indexed[key]=(trace,contract)
        return indexed
    original=observations(report["blackboard_protocol"])
    replay=observations(verification["blackboard_reexecution"])
    assert original.keys()==replay.keys() and any(c["verdict"]=="violated" for _,c in original.values())
    for key,(trace,contract) in replay.items():
        assert trace["aliases"]==original[key][0]["aliases"] and trace["return_value"]==1
        assert contract["verdict"]=="satisfied" and not contract["cache_paths"]
    return fields


def apply_selected(src, report):
    fields = selected_edits(report)
    path = (src / "src/blackboard.cpp").resolve()
    before = path.read_bytes()
    after = before
    limit = len(before)
    for f in sorted(fields, key=lambda f: f["type_edit"]["byte_offset"], reverse=True):
        edit = f["type_edit"]
        assert Path(edit["file"]).resolve() == path == Path(f["declaration"]["file"]).resolve()
        offset = edit["byte_offset"]
        old = edit["old"].encode()
        new = edit["new"].encode()
        assert new.startswith(b"std::weak_ptr<") and 0 <= offset < offset + len(old) <= limit
        if before[offset:offset + len(old)] != old:
            raise ValueError("cache type changed since analysis")
        after = after[:offset] + new + after[offset + len(old):]
        limit = offset
    patch = list(difflib.unified_diff(before.decode().splitlines(), after.decode().splitlines(),
                                      "a/src/blackboard.cpp", "b/src/blackboard.cpp", lineterm=""))
    assert patch
    path.write_bytes(after)
    return dict(fields=[f["field"] for f in fields], patch=patch,
                injected_sha256=hashlib.sha256(before).hexdigest(),
                repaired_sha256=hashlib.sha256(after).hexdigest())
