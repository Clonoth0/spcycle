"""Exercise protocol classification via the public CLI, including near-miss ASTs."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool, model = map(Path, sys.argv[1:])
original = model.read_text(encoding="utf-8-sig")
guard = "if (!pool) return false;"
clear_slot = "pool->pending.reset();"
opaque = """
void retain_external(std::shared_ptr<void>);
void save_destination(const std::shared_ptr<Logger>& logger) { retain_external(logger->pool); }
"""
cases = [
    ("reference", original, "LikelyBorrow", "MustOwn"),
    ("throw", original.replace(guard, "if (!pool) { throw 42; }"), "LikelyBorrow", "MustOwn"),
    ("noexcept_throw", original.replace("msg) {", "msg) noexcept {", 1)
     .replace(guard, "if (!pool) throw 42;"), "Unknown", "Unknown"),
    ("wrong_guard", original.replace(guard, "if (!msg) return false;"), "Unknown", "Unknown"),
    ("silent_success", original.replace(guard, "if (!pool) return true;"), "Unknown", "Unknown"),
    ("rebind", original.replace(guard, guard + " pool = logger->pool;"), "Unknown", "Unknown"),
    ("peek", original.replace(clear_slot, ""), "LikelyBorrow", "Unknown"),
    ("optional_delivery", original.replace("++worker->delivered;", "if (worker) ++worker->delivered;"),
     "LikelyBorrow", "Unknown"),
    ("escape", original.replace("void drain(", opaque + "void drain("), "Unknown", "MustOwn"),
]
with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    src = directory / "protocol.cpp"
    db = [dict(directory=tmp, file=str(src),
               arguments=[shutil.which("g++") or "clang++", "-std=c++17", "-c", str(src)])]
    (directory / "compile_commands.json").write_text(json.dumps(db), encoding="utf-8")
    for label, code, pool_class, worker_class in cases:
        src.write_text(code, encoding="utf-8")
        out = subprocess.check_output([str(tool.resolve()), "-p", tmp, "--entry", "spdlog_pending",
                                      "--format", "json", str(src)])
        component, = json.loads(out)["diagnostics"]
        fields = {c["field"]: c for c in component["candidates"]}
        assert set(fields) == {"Logger::pool", "Message::worker", "Pool::pending"}
        pool, worker = fields["Logger::pool"], fields["Message::worker"]
        assert (pool["ownership_class"], worker["ownership_class"]) == (pool_class, worker_class), label
        recommended = [key for key, c in fields.items() if c["recommend_weak_ptr"]]
        assert recommended == (["Logger::pool"] if pool_class == "LikelyBorrow" else []), label
        if pool_class == "LikelyBorrow":
            assert "error" in pool["edit_guidance"] and "skip" not in pool["edit_guidance"]
        if label == "reference":
            for c, kind, snippet in [(pool,"expired_error","return false"),
                                     (pool,"presence_guard","if (!pool)"),
                                     (worker,"dequeue",clear_slot),
                                     (worker,"required_delivery","++worker->delivered")]:
                evidence, = [e for e in c["use_evidence"] if e["kind"] == kind]
                loc = evidence["location"]
                assert Path(loc["file"]).samefile(src)
                assert snippet in code.splitlines()[loc["line"]-1]
print("Queue lifetime and explicit-error regressions passed")

