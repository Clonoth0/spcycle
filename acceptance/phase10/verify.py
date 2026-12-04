"""Cross-check the new executables, saved traces, native observations and prior frozen inputs."""
from pathlib import Path
from collections import Counter
import hashlib
import json
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = HERE.parent / "phase8"
PRIOR = HERE.parent / "phase9"


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_baselines():
    seal = read(BASE / "manifest.json")
    assert sha(BASE / "frozen.zip") == seal["archive_sha256"]
    with zipfile.ZipFile(BASE / "frozen.zip") as archive:
        for name, digest in seal["files"].items():
            assert hashlib.sha256(archive.read(name)).hexdigest() == digest, name
    for name, digest in read(BASE / "results-manifest.json")["sha256"].items():
        assert sha(BASE / name) == digest, name
    previous = read(PRIOR / "summary.json")
    with zipfile.ZipFile(ROOT / "build-acceptance/phase9-source.zip") as archive:
        for name, digest in previous["sha256"].items():
            data = archive.read(name) if name in archive.namelist() else (ROOT / name).read_bytes()
            assert hashlib.sha256(data).hexdigest() == digest, name
    for os, suffix in (("windows", ".exe"), ("linux", "-linux")):
        assert sha(ROOT / ("build-acceptance/spcycle-phase9" + suffix)) == previous["tool_sha256"][os]
    return seal["archive_sha256"]


def verify_regressions(windows):
    suite = ET.parse(HERE / "ctest.xml").getroot()
    assert int(suite.get("tests")) == 19
    assert all(int(suite.get(k, "0")) == 0 for k in ("failures", "errors", "skipped", "disabled"))
    assert suite.find("testcase[@name='constructor_regression']") is not None
    metrics = {}
    for mode in ("interval", "smt"):
        new = read(HERE / f"original47-{mode}.json")
        previous = read(BASE / f"original47-{mode}.json")
        assert new["analyzer_sha256"] == windows and new["input_sha256"] == previous["input_sha256"]
        def results(data):
            return {r["entry"]: tuple(r[k] for k in ("truth", "verdict", "reason", "limits", "suite"))
                    for r in data["runs"]}
        assert len(results(new)) == 47 and results(new) == results(previous)
        metrics[mode] = {k: sum(s[k] for s in new["summary"]) for k in ("TP", "TN", "FP", "FN", "unknown", "ms")}
    return metrics


def verify_constructor(report):
    assert report["analysis_status"] == "inconclusive"
    assert "thread_pool on line 17: unsupported constructed object destructor" in report["limitation"]
    bindings = [b for b in report["constructor_bindings"] if b["allocation"]["line"] == 14]
    assert len(bindings) == 2
    assert {(b["field"], b["parameter"], b["effect"], b["default_argument"]) for b in bindings} == {
        ("ostream_", "os", "borrowed_reference", False), ("force_flush_", "force_flush", "scalar", True)}
    for b in bindings:
        assert b["declaration"]["file"].endswith("/spdlog/sinks/ostream_sink.h")
        assert b["argument"]["file"] == (b["declaration"] if b["default_argument"] else b["allocation"])["file"]


def snapshot(report, line):
    assert report["analysis_status"] == "complete" and report["boundary_reached"]
    assert report["analysis_scope"] == "spdlog_fenced_prefix"
    boundary, = [b for b in report["release_boundaries"] if b["event"] == "after" and b["line"] == line]
    return ({o["allocation"]["line"]: o for o in boundary["objects"]},
            {(e["from"], e["field"], e["to"]) for e in boundary["strong_edges"]})


def verify_spd(records, native):
    assert set(records) == set(native)
    observations = {}
    cache_reasons = {}
    for case, row in records.items():
        verify_constructor(row["full"])
        if case not in ("original", "pool_owner", "queued_borrow"):
            assert row["observations"] == {}
            reasons = {row[k]["limitation"] for k in ("pool", "pending")}
            reason, = reasons
            assert reason.startswith("unreviewed spdlog ownership effect in ")
            assert all(row[k]["analysis_status"] == "inconclusive" for k in ("pool", "pending"))
            cache_reasons[case] = reason
            continue
        released = case != "pool_owner"
        live = case != "queued_borrow"
        rule, = row["pool"]["recovery_contracts"]
        assert rule["deadline_line"] == 26 and rule["target_matched"] and rule["deadline_reached"]
        assert rule["verdict"] == ("satisfied" if released else "confirmed")
        objects, edges = snapshot(row["pool"], 26)
        pool, logger = objects[17], objects[18]
        assert (pool["ownership"] == "released") == released and logger["ownership"] == "rooted"
        assert ((logger["instance"], "thread_pool_", pool["instance"]) in edges) == (not released)
        objects, edges = snapshot(row["pending"], 44)
        queue, message, sender = objects[38], objects[43], objects[39]
        assert (queue["instance"], "pending message", message["instance"]) in edges
        assert ((message["instance"], "worker_ptr", sender["instance"]) in edges) == live
        assert (sender["ownership"] == "rooted") == live
        assert row["observations"] == dict(pool_released=released, queued_worker_alive=live)
        data = native[case]
        assert data["pool_expired_at_release"] == data["worker_stopped_at_release"] == int(released)
        assert data["shutdown_errors"] == int(released) and data["late"] == int(not released)
        assert data["queued_logger_alive"] == data["queued_delivered"] == int(live)
        assert data["accepted"] == data["queued_logger_expired_final"] == 1
        observations[case] = dict(contract=rule["verdict"], worker_alive=live, native=data)
    return observations, cache_reasons


def main():
    linux = sha(ROOT / "build-acceptance/spcycle-phase10-linux")
    windows = sha(ROOT / "build-acceptance/spcycle-phase10.exe")
    result = dict(phase8_archive=verify_baselines(), executables=dict(linux=linux, windows=windows),
                  ctest=19, original47=verify_regressions(windows), upstream={})
    for project in ("bt", "spd"):
        run = read(HERE / f"upstream-{project}.json")
        prior = read(BASE / f"injections-{project}.json")
        assert run["tool_sha256"] == linux and run["archive_sha256"] == prior["archive"]
        assert run["baseline_database"] == prior["database_sha256"] == sha(BASE / f"compile_commands-{project}.json")
        rows = {r["id"]: r for r in run["runs"]}
        assert len(rows) == 6
        for previous in prior["runs"]:
            row = rows[previous["id"]]
            assert row["reproduced"] and row["metric"] == previous["metric"]
            assert row["original"] == row["restored"] == previous["original"]
            if project == "spd" and row["id"] == "pool_owner":
                # The flush promise is fulfilled before destruction of the worker-local message.
                diff = {k: [previous["variant"][k], v] for k, v in row["variant"].items()
                        if v != previous["variant"][k]}
                assert set(diff) <= {"sink_released", "worker_stopped_final"}
                result["pool_owner_exit_metric_changes"] = diff
            else:
                assert row["variant"] == previous["variant"]
            assert not row["report"]["cegis"]["selected"]
            assert not any(d["ownership"] == "retained" for d in row["report"]["diagnostics"])
        result["upstream"][project] = dict(reproduced=6, default_hits=0,
            default_inconclusive=sum(r["report"]["analysis_status"] == "inconclusive" for r in rows.values()))
        if project == "bt":
            check = run["checkpoint"]
            assert check["repaired"]["patch"] and check["repaired"]["selected"] == ["BT::Blackboard::parent_bb_"]
            assert check["injected"]["report"]["cegis"]["status"] == "VERIFIED_WITHIN_BOUNDS"
            for stage in ("upstream", "injected", "repaired"):
                data = check[stage]
                assert data["business"]["destroyed_at_deadline"] == (0 if stage == "injected" else 2)
                assert data["native"] == int(stage != "injected")
            assert check["upstream"]["business"] == check["repaired"]["business"]
        else:
            for row in rows.values():
                verify_constructor(row["report"])
            traces = read(HERE / "checkpoints.json")
            assert traces["tool_sha256"] == linux and traces["database_sha256"] == run["baseline_database"]
            assert traces["archive_sha256"] == run["archive_sha256"]
            assert set(traces["guard_regressions"]) == {"wrong_checkpoint", "changed_worker_gate"}
            native = {k: r["variant"] for k, r in rows.items()}
            native["original"] = rows["pool_owner"]["original"]
            observations, unknown = verify_spd(traces["runs"], native)
            result.update(spdlog_checkpoints=observations, spdlog_unreviewed=unknown)
            repeats = read(HERE / "repeat-native.json")
            assert repeats["archive_sha256"] == run["archive_sha256"] and repeats["database_sha256"] == run["baseline_database"]
            result["repeated_native"] = {}
            for name, trials in repeats["runs"].items():
                assert len(trials) == 30
                counts = Counter()
                for t in trials:
                    if t["exit"] != 0:
                        counts[f"exit={t['exit']}"] += 1
                        continue
                    data = t["metrics"]
                    for metric in ("pool_expired_at_release", "worker_stopped_at_release", "accepted", "late",
                                   "shutdown_errors", "queued_logger_alive", "queued_delivered"):
                        assert data[metric] == native[name][metric], (name, metric, t)
                    counts[f"stopped_final={data['worker_stopped_final']},sink_released={data['sink_released']}"] += 1
                result["repeated_native"][name] = dict(counts)
    result.update(checkpoint_defects=["cycle_release", "pool_owner", "queued_borrow"],
                  applied_and_verified=["cycle_release"], target=11, denominator=12)
    files = [p for p in HERE.iterdir() if p.is_file() and p.name != "summary.json"]
    files += [ROOT / p for p in ("CMakeLists.txt", "src/main.cpp", "src/constructor.hpp",
              "src/spdlog_schedule.hpp", "src/spdlog_transfers.inc", "src/repair_trace.hpp", "tests/constructor_regression.py")]
    result["sha256"] = {p.relative_to(ROOT).as_posix(): sha(p) for p in sorted(files)}
    (HERE / "summary.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf8")
    print("Verified both frozen baselines, 19 tests, both 47-entry suites, 12 injections, three checkpoint defects and one applied repair.")


if __name__ == "__main__":
    main()

