"""Connect single-message and single-key models to observations of the pinned C++ libraries."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
from cegis_replay import run_session


def check_protocol(project, tool, run_native):
    src = here / "phase7_protocols.cpp"
    queue = project == "spdlog"
    entry = "queued_owner" if queue else "root_after_parent_release"
    costs = ("allow Message::worker 1\nallow Logger::pool 5" if queue else "allow Board::parent_bb_ 1")
    rule = ("queued_must_live queued_owner live_before 11 18" if queue else
            "fallback_root root_after_parent_release return_in 0")
    with tempfile.TemporaryDirectory() as tmp:
        db = Path(tmp)
        (db / "compile_commands.json").write_text(json.dumps([dict(directory=tmp, file=str(src),
                arguments=["c++", "-std=c++17", "-c", str(src)])]))
        (db / "edits").write_text(costs)
        (db / "business").write_text(rule)

        def replay(request):
            fail = request["counterexample"]
            if (queue and request["entry"] == entry and request["fields"] == ["Message::worker"] and
                    fail["contract"] == "queued_must_live" and fail["kind"] == "live_before" and
                    fail["line"] == 18 and fail["witness"] == {}):
                observed = run_native("weak_worker")
                confirmed = observed["queued_logger_alive"] == 0 and observed["queued_delivered"] == 0
                return dict(request=request, verdict="confirmed" if confirmed else "mismatch",
                            observation=observed, upstream_field="async_msg::worker_ptr")
            return dict(request=request, verdict="unknown")

        report = run_session([str(tool), "-p", tmp, "--entry", entry, "--constraint-engine", "smt",
            "--repair", "maxsmt-cegis", "--format", "json", "--replay-stdio", "--repair-cost", str(db/"edits"),
            "--behavior-contracts", str(db/"business"), str(src)], replay)
    rows = report["cegis"]["iterations"]
    expected = [["Message::worker"], ["Logger::pool"]] if queue else [["Board::parent_bb_"]]
    assert [r["fields"] for r in rows] == expected and report["cegis"]["status"] == "VERIFIED_WITHIN_BOUNDS"
    applied = run_native("restored_pool" if queue else "restored_parent")
    if queue:
        assert applied["pool_expired_at_release"] == applied["shutdown_errors"] == applied["queued_delivered"] == 1
    else:
        assert applied["child_is_root"] == applied["parent_released"] == applied["child_released"] == 1
        assert applied["old_value_visible"] == 0
    return dict(entry=entry, model_sha256=hashlib.sha256(src.read_bytes()).hexdigest(), policy=costs,
                contract=rule, search=report["cegis"], native_replays=report["native_replays"],
                applied_native=applied)
