"""Inspect a bounded spdlog repair and apply its selected type edits to the disposable upstream checkout."""
import difflib
import hashlib
from collections import defaultdict
from pathlib import Path

EXPECTED = dict(pool_expired_at_release=1, worker_stopped_at_release=1, accepted=1, late=0,
                shutdown_errors=1, queued_logger_alive=1, queued_delivered=1, released_after_drain=1,
                queued_logger_expired_final=1, sink_released=1)


def verified_fields(report):
    decision = report["cegis"]
    joint = report["joint_repair"]
    assert report["analysis_status"] == "complete" and decision["status"] == "VERIFIED_WITHIN_BOUNDS"
    assert joint["scope"] == "spdlog_cache_release"
    selected = set(decision["selected"])
    assert selected and selected == set(joint["required_cache_ids"]) | set(joint.get("required_protocol_ids",[]))
    fields = [f for f in joint["fields"] if f["field_id"] in selected]
    assert len(fields) == len(selected)
    v = decision["iterations"][-1]["verification"]
    assert v["status"] == decision["status"] and v["states"] > 0 and v["exit_paths"] > 0
    assert not v["cutoffs"] and not v["counterexamples"]
    replay, = v["spdlog_reexecution"]
    assert replay["metrics"] == EXPECTED
    assert replay["live_after_main_locals"] == replay["live_after_termination"] == 0
    assert all(c["verdict"] == "satisfied" for c in replay["contracts"])
    names = {e["cache"]["name"] for e in replay["cache_events"] if e["action"] == "store" and e["cache"]["strength"] == "weak"}
    for f in fields:
        if f.get("action","weaken")=="weaken":
            assert f["field"].split("::")[-1] in names and not f.get("use_edits")
        elif f.get("action","weaken")=="weaken_and_lock":
            assert f["field"].endswith("::thread_pool_") and len(f["use_edits"])==2
            assert all(u["new"]=="thread_pool_.lock()" for u in f["use_edits"])
            assert {e["detail"] for e in replay["events"] if e["event"]=="pool_lock_acquired"}=={"info","flush"}
            assert any(e["event"]=="pool_lock_expired" and e["detail"]=="info" for e in replay["events"])
        else:
            assert f.get("action","weaken")=="strengthen" and f["field"].endswith("::worker_ptr") and len(f["use_edits"])==2
            assert any(e["event"]=="message_owns_executor" and e["detail"]=="queued" for e in replay["events"])
    return fields


def apply_selected(src, report):
    fields = verified_fields(report)
    root = src.resolve()
    grouped = defaultdict(list)
    for field in fields:
        edit = field["type_edit"]
        path = Path(edit["file"]).resolve()
        assert path == Path(field["declaration"]["file"]).resolve()
        if field.get("action","weaken")=="strengthen":
            assert edit["new"]=="async_logger_ptr"
        else:
            assert edit["new"].startswith("std::weak_ptr<")
        for part in [edit,*field.get("use_edits",[])]:
            target=Path(part["file"]).resolve()
            assert target.relative_to(root).as_posix() in {
                "include/spdlog/details/thread_pool.h", "include/spdlog/details/thread_pool-inl.h",
                "include/spdlog/async_logger.h", "include/spdlog/async_logger-inl.h"}
            grouped[target].append(part)
    patches, digests, updates = [], {}, {}
    for path, edits in grouped.items():
        name = path.relative_to(root).as_posix()
        before = after = path.read_bytes()
        limit = len(before)
        for edit in sorted(edits,key=lambda e:e["byte_offset"],reverse=True):
            offset = edit["byte_offset"]
            old, new = edit["old"].encode(), edit["new"].encode()
            if not (new and 0 <= offset < offset+len(old) <= limit and
                    before[offset:offset+len(old)] == old):
                raise ValueError(f"invalid or stale cache type edit in {name}")
            after = after[:offset] + new + after[offset+len(old):]
            limit = offset
        patches.extend(difflib.unified_diff(before.decode().splitlines(),after.decode().splitlines(),
                                            "a/"+name,"b/"+name,lineterm=""))
        digests[name] = dict(before=hashlib.sha256(before).hexdigest(),after=hashlib.sha256(after).hexdigest())
        updates[path] = after
    for path, data in updates.items():
        path.write_bytes(data)
    return dict(fields=[f["field"] for f in fields],patch=patches,files=digests)
