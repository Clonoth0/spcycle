"""Adjudicate detection and native repairs independently on the frozen injection denominator."""
import hashlib
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from zipfile import ZipFile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FROZEN = HERE.parent / "phase8"
PREVIOUS = HERE.parent / "phase16"
sys.path.insert(0, str(ROOT / "tests"))
from bt_cache_regression import CASES, check as board_check
from bt_cache_repair import selected_edits
from bt_cleanup import check_point
from spdlog_cache_repair import verified_fields, EXPECTED
from spdlog_caches import CACHE, check_cache, protocol
from spdlog_shutdown import check, probe_spd, sha


def read(path):
    return json.loads(path.read_bytes())


def main():
    seal = read(FROZEN / "manifest.json")
    assert sha(FROZEN / "frozen.zip") == seal["archive_sha256"]
    for name, digest in read(FROZEN / "results-manifest.json")["sha256"].items():
        assert sha(FROZEN / name) == digest
    previous = read(PREVIOUS / "summary.json")
    with ZipFile(ROOT / "build-acceptance/phase16-source.zip") as snapshot:
        for name, digest in previous["source_sha256"].items():
            assert hashlib.sha256(snapshot.read(name)).hexdigest() == digest
    for name, digest in previous["files"].items():
        assert sha(PREVIOUS / name) == digest
    summary = dict(stage8_archive=seal["archive_sha256"], binaries={}, ctest={}, original47={}, injections={})
    for platform, ext, xml, count in (("linux","-linux","ctest-linux.xml",22),("windows",".exe","ctest.xml",19)):
        assert sha(ROOT / f"build-acceptance/spcycle-phase16{ext}") == previous["binaries"][platform]
        summary["binaries"][platform] = sha(ROOT / f"build-acceptance/spcycle-phase17{ext}")
        suite = ET.parse(HERE / xml).getroot()
        assert int(suite.get("tests")) == count and all(int(suite.get(k,"0")) == 0 for k in ("failures","errors","skipped","disabled"))
        summary["ctest"][platform] = count
    for mode in ("interval","smt"):
        filename = f"original47-{mode}.json"
        now, old = read(HERE / filename), read(FROZEN / filename)
        def labels(data):
            return {r["entry"]:tuple(r[k] for k in ("truth","verdict","reason","limits","suite")) for r in data["runs"]}
        assert labels(now) == labels(old) and len(labels(now)) == 47 and now["input_sha256"] == old["input_sha256"]
        assert now["analyzer_sha256"] == summary["binaries"]["windows"]
        summary["original47"][mode] = {k:sum(s[k] for s in now["summary"]) for k in ("TP","TN","FP","FN","unknown")}

    controls=read(HERE/"cleanup-controls.json")
    assert controls["tool_sha256"]==summary["binaries"]["linux"]
    tests=controls["runs"]
    for name in ("strong","renamed","last_alias"):
        assert tests[name]["automatic_release_points"][0]["verdict"]=="confirmed"
        assert tests[name]["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
    assert tests["weak"]["automatic_release_points"][0]["verdict"]=="satisfied"
    for name in ("legal_owner","unrelated_observer","already_unset","not_returned"):
        assert not tests[name]["automatic_release_points"] and not tests[name]["cegis"]["selected"]
    for name in ("separate_self_cycle","wrong_cleanup_key"):
        assert not tests[name]["automatic_release_points"] and any(d["ownership"]=="retained" for d in tests[name]["diagnostics"])
    assert tests["budget"]["analysis_status"]=="inconclusive"
    for project in ("bt","spd"):
        current = read(HERE / f"upstream-{project}.json")
        prior = read(FROZEN / f"injections-{project}.json")
        assert current["tool_sha256"] == summary["binaries"]["linux"] and current["archive_sha256"] == prior["archive"]
        assert current["baseline_database"] == sha(FROZEN / f"compile_commands-{project}.json") == prior["database_sha256"]
        assert sorted(r["id"] for r in current["runs"]) == sorted(r["id"] for r in prior["runs"])
        expected = {r["id"]:r["original"] for r in current["runs"]}
        for r in current["runs"]:
            case, report, metric = r["id"], r["report"], r["metric"]
            frozen, = [p for p in prior["runs"] if p["id"] == case]
            assert metric == frozen["metric"] and r["reproduced"] and r["restored"] == r["original"]
            def value(d):
                return d if project == "bt" else d[metric]
            assert value(r["original"]) == value(frozen["original"]) != value(r["variant"]) == value(frozen["variant"])
            assert report["analysis_status"] == "complete" and report["boundary_reached"]
            row = dict(project=project, default_hit=False, default_repair=False, checkpoint_repair=False)
            if case in CASES:
                board_check(current["baseline_static"][case],case,1)
                trace = board_check(report,case,0)
                row["default_hit"] = trace["contracts"][0]["verdict"] == "violated"
                fields = selected_edits(report)
                applied = r["applied_repair"]
                row["selected"] = [f["field"] for f in fields]
                assert row["selected"] == applied["fields"] and len(fields) == 1
                assert applied["patch"] and applied["injected_sha256"] != applied["repaired_sha256"]
                assert applied["native"] == 1 and applied["all_probe_returns"] == expected
                baseline = current["cache_business_baseline"][case]
                assert applied["business"] == baseline and all(v == 1 for v in baseline.values())
                assert r["injected_business"] == dict(baseline,released_at_deadline=0,destructors_at_deadline=0)
                board_check(applied["report"],case,1)
                assert not applied["report"]["cegis"]["selected"]
                row["default_repair"] = True
            elif project == "spd":
                base = protocol(current["baseline_static"]["main"])
                trace = check_cache(report,case) if case in CACHE else check(report,case,probe_spd(),False)
                assert all(c["verdict"] == "satisfied" for c in base["contracts"])
                assert all(base["metrics"][k] == r["original"][k] for k in base["metrics"])
                assert trace["metrics"][metric] == r["variant"][metric]
                row["default_hit"] = any(c["contract"] == metric and c["verdict"] == "violated" for c in trace["contracts"])
                fields=verified_fields(report)
                applied=r["applied_repair"]
                row["selected"]=[f["field"] for f in fields]
                assert row["selected"]==applied["fields"] and len(fields)==1
                expected_field=CACHE[case][0] if case in CACHE else {"pool_owner":"thread_pool_","queued_borrow":"worker_ptr"}[case]
                assert row["selected"][0].split("::")[-1]==expected_field
                if case not in CACHE:
                    field,=fields
                    assert len(applied["files"])==2 and len(field["use_edits"])==2
                    row.update(action=field["action"], use_sites=len(field["use_edits"]))
                assert applied["patch"] and all(d["before"]!=d["after"] for d in applied["files"].values())
                assert len(applied["native_runs"])==3
                assert all(obs==r["original"] for obs in applied["native_runs"])
                assert all(r["original"][k]==v for k,v in EXPECTED.items())
                clean_report=applied["report"]
                assert check(clean_report,"original",probe_spd(),False)["metrics"]==EXPECTED
                assert all(c["verdict"]=="satisfied" for c in protocol(clean_report)["contracts"])
                assert not clean_report["cegis"]["selected"]
                row["reexecution_states"]=report["repair_verification"]["states"]
                row["native_processes"]=len(applied["native_runs"])
                row["pool_expired_at_release"]=applied["native_runs"][0]["pool_expired_at_release"]
                row["queued_delivered"]=applied["native_runs"][0]["queued_delivered"]
                row["default_repair"]=True
            else:
                assert case=="cycle_release"
                source=(FROZEN/"bt_injection_probe.cpp").read_text()
                check_point(current["baseline_static"][case],source,False)
                point=check_point(report,source,True)
                applied=r["applied_repair"]
                assert applied["selected"]==["BT::Blackboard::parent_bb_"] and applied["patch"]
                assert applied["all_probe_returns"]==expected and applied["native"]==1
                check_point(applied["report"],source,False)
                assert applied["business"]==current["checkpoint"]["upstream"]["business"]
                assert applied["business"]["destroyed_at_deadline"]==2
                row.update(default_hit=True,default_repair=True,selected=applied["selected"],site=point["site"])
                ck = current["checkpoint"]
                assert ck["injected"]["report"]["cegis"]["status"] == "VERIFIED_WITHIN_BOUNDS"
                assert ck["injected"]["native"] == 0 and ck["injected"]["business"]["destroyed_at_deadline"] == 0
                assert ck["repaired"]["selected"] == ["BT::Blackboard::parent_bb_"] and ck["repaired"]["patch"]
                assert ck["repaired"]["native"] == 1 and ck["repaired"]["business"] == ck["upstream"]["business"]
                assert ck["repaired"]["business"]["destroyed_at_deadline"] == 2
                row["checkpoint_repair"] = True
            summary["injections"][case] = row
    rows = summary["injections"].values()
    summary["counts"] = dict(denominator=len(rows), default_detection=sum(r["default_hit"] for r in rows),
        default_native_repair=sum(r["default_repair"] for r in rows),
        detection_with_checkpoint=sum(r["default_hit"] or r["checkpoint_repair"] for r in rows),
        native_repair_with_checkpoint=sum(r["default_repair"] or r["checkpoint_repair"] for r in rows))
    assert summary["counts"] == dict(denominator=12, default_detection=12, default_native_repair=12,
                                     detection_with_checkpoint=12, native_repair_with_checkpoint=12)
    sources = ("src/blackboard_cleanup.hpp","tests/bt_cleanup.py","src/blackboard_implementation.hpp", "src/main.cpp", "src/joint_repair.hpp",
               "src/repair_verification.hpp", "tests/bt_cache_regression.py", "tests/bt_cache_repair.py",
               "src/spdlog_transfers.inc","src/spdlog_cache_sites.hpp","src/spdlog_cache_state.inc","src/spdlog_schedule.hpp",
               "tests/spdlog_cache_repair.py","tests/spdlog_caches.py")
    summary["source_sha256"] = {name:sha(ROOT / name) for name in sources}
    summary["files"] = {p.name:sha(p) for p in sorted(HERE.iterdir()) if p.is_file() and p.name != "summary.json"}
    (HERE / "summary.json").write_text(json.dumps(summary,indent=2)+"\n",encoding="utf8")
    print(summary["counts"])


if __name__ == "__main__":
    main()
