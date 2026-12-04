"""Default-entry ownership contracts on the pinned spdlog source, including a nonempty destructor drain."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BASE = ROOT / "acceptance/phase8"
sys.path.insert(0, str(BASE))
from injections import ARCH, PINS, REGISTRY, probe_spd, sha


def check(result, case, source, no_flush):
    assert result["analysis_status"] == "complete", (case, result["limitation"])
    assert result["boundary_reached"] and result["analysis_scope"] == "entry"
    assert result["requested_boundary_line"] is None and result["live_groups"] == [0]
    protocol, = result["spdlog_protocol"]
    pool_ok = case != "pool_owner"
    queued_ok = case != "queued_borrow"
    expected = dict(pool_expired_at_release=int(pool_ok), worker_stopped_at_release=int(pool_ok),
        accepted=1, late=int(not pool_ok), shutdown_errors=int(pool_ok), queued_logger_alive=int(queued_ok),
        queued_delivered=int(queued_ok))
    assert all(protocol["metrics"][k]==v for k,v in expected.items())
    checks = {c["contract"]: c for c in protocol["contracts"] if c["contract"] in ("pool_expired_at_release","queued_logger_alive")}
    assert set(checks) == {"pool_expired_at_release", "queued_logger_alive"}
    for key, ok, field in (("pool_expired_at_release", pool_ok, "thread_pool_"), ("queued_logger_alive", queued_ok, "worker_ptr")):
        c = checks[key]
        assert c["field"] == field and c["declaration"]["line"] > 0
        assert c["verdict"] == ("satisfied" if ok else "violated")
    events = protocol["events"]
    pools = [e["pool"] for e in events if e["event"] == "worker_started"]
    assert len(pools) == 2
    for pool in pools:
        names = [e["event"] for e in events if e["pool"] == pool]
        for event in ("enqueue_terminate", "worker_exit", "join_returned", "release_members"):
            assert names.count(event) == 1
        assert names.index("enqueue_terminate") < names.index("worker_exit") < names.index("join_returned") < names.index("release_members")
    first = [e for e in events if e["pool"] == pools[0]]
    assert [e["detail"] for e in first if e["event"] == "delivered"] == (["accepted"] if pool_ok else ["accepted", "late"])
    names = [e["event"] for e in first]
    assert names.index("stop_callback") < names.index("release_callback_capture") < names.index("join_returned")
    trigger = "pool.reset();" if pool_ok else "cleanup.reset();"
    assert next(e["line"] for e in first if e["event"] == "enqueue_terminate") == source.splitlines().index("    " + trigger) + 1
    if no_flush and pool_ok:
        assert names.index("enqueue_terminate") < names.index("delivered") < names.index("worker_exit")
    second = [e for e in events if e["pool"] == pools[1]]
    action = "delivered" if queued_ok else "expired_executor"
    assert [e["detail"] for e in second if e["event"] == action] == ["queued"]
    assert next(i for i,e in enumerate(second) if e["event"] == "gate_opened") < next(i for i,e in enumerate(second) if e["event"] == action)
    return protocol


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool", type=Path)
    parser.add_argument("compiler")
    parser.add_argument("--native-output", type=Path)
    args = parser.parse_args()
    tool = args.tool.resolve()
    archive = ROOT / "build-acceptance" / ARCH["spd"]
    if not archive.exists():
        print("Pinned spdlog source archive unavailable")
        return 77
    assert sha(archive) == PINS["spd"]
    cases = [("original", [])] + [(row[1],row[-1]) for row in REGISTRY if row[1] in ("pool_owner","queued_borrow","worker_cache")]
    records = {}
    with tempfile.TemporaryDirectory(prefix="shutdown-") as directory:
        work = Path(directory)
        with tarfile.open(archive) as tar:
            tar.extractall(work, filter="data")
        src = work / "spdlog-1.14.1"
        source = src / "final_probe.cpp"
        build = work / "build"
        build.mkdir()
        database = build / "compile_commands.json"
        db = BASE / "compile_commands-spd.json"
        prior = json.loads((BASE / "injections-spd.json").read_text())
        assert sha(db) == prior["database_sha256"]
        flags = ["-std=c++11", "-pthread", "-I" + str(src/"include")]
        old_root = Path(prior["compile_command"]["directory"]).parent
        database.write_bytes(db.read_bytes().replace(bytes(old_root), bytes(work)))

        def analyze(*options):
            out = subprocess.check_output([tool, "-p", build, "--entry", "main", "--format", "json", *options, source], timeout=90)
            return json.loads(out)

        for case, edits in cases:
            originals = {p: (src/p).read_text() for p, *_ in edits}
            for p, old, new, count in edits:
                path = src / p
                text = path.read_text()
                assert text.count(old) == count
                if case=="worker_cache" and "last_delivered_=" in new:
                    new=new.replace("last_delivered_=incoming_async_msg.worker_ptr;", "last_delivered_=incoming_async_msg.worker_ptr; last_delivered_.reset();")
                path.write_text(text.replace(old,new))
            for no_flush in (False, True):
                text = probe_spd()
                if no_flush:
                    text = text.replace("    logger->flush();", "    // drain the pending message at shutdown", 1)
                source.write_text(text)
                result = analyze("--constraint-engine", "smt")
                if case == "worker_cache":
                    assert result["analysis_status"] == "inconclusive" and "unreviewed spdlog" in result["limitation"]
                    assert not result["spdlog_protocol"]
                    break
                protocol = check(result, case, text, no_flush)
                label = case + ("_without_first_flush" if no_flush else "")
                records[label] = dict(protocol=protocol)
                if args.native_output and no_flush:
                    probe = build / "shutdown_probe"
                    subprocess.run([args.compiler, *flags, str(source), "-o", str(probe)], check=True, timeout=180)
                    observed = json.loads(subprocess.check_output([probe], timeout=30))
                    assert all(observed[k] == v for k,v in protocol["metrics"].items() if not (case=="pool_owner" and k=="sink_released"))
                    records[label]["native"] = observed
                if case=="original" and not no_flush:
                    check(analyze(), case, text, no_flush)
                    cut = analyze("--max-states","8")
                    assert cut["analysis_status"]=="inconclusive" and not cut["spdlog_protocol"]
            for p, original in originals.items():
                (src/p).write_text(original)
        source.write_text(probe_spd().replace("[&]{ ready.wait(); }", "[&]{}"))
        altered = analyze("--constraint-engine","smt")
        assert altered["analysis_status"] == "inconclusive" and not altered["spdlog_protocol"]
    if args.native_output:
        args.native_output.write_text(json.dumps(dict(tool_sha256=sha(tool), archive_sha256=sha(archive),
            baseline_database=sha(db), runs=records), indent=2) + "\n")
    print("Default spdlog entry, both ownership mutations, FIFO/destructor drains, cutoff and unsupported schedule passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())

