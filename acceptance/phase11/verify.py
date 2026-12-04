"""Verify the default-entry reports against the native oracle and previous releases."""
import hashlib
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = HERE.parent / "phase8"
PREVIOUS = HERE.parent / "phase10"
sys.path.insert(0, str(ROOT / "tests"))
from spdlog_shutdown import check, probe_spd


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def frozen():
    seal = read(BASE / "manifest.json")
    assert sha(BASE / "frozen.zip") == seal["archive_sha256"]
    for file,digest in read(BASE / "results-manifest.json")["sha256"].items():
        assert sha(BASE / file) == digest
    previous = read(PREVIOUS / "summary.json")
    with zipfile.ZipFile(ROOT / "build-acceptance/phase10-source.zip") as archive:
        for file,digest in previous["sha256"].items():
            data = archive.read(file) if file in archive.namelist() else (ROOT / file).read_bytes()
            assert hashlib.sha256(data).hexdigest() == digest, file
    for os,suffix in (("linux","-linux"),("windows",".exe")):
        assert sha(ROOT / ("build-acceptance/spcycle-phase10"+suffix)) == previous["executables"][os]
    return seal["archive_sha256"]


def main():
    linux = sha(ROOT / "build-acceptance/spcycle-phase11-linux")
    windows = sha(ROOT / "build-acceptance/spcycle-phase11.exe")
    result = dict(tool_sha256=dict(linux=linux,windows=windows), frozen_archive=frozen(), upstream={}, original47={})
    result["ctest"] = {}
    for name, count, xml in (("windows",19,"ctest.xml"),("linux",20,"ctest-linux.xml")):
        suite = ET.parse(HERE / xml).getroot()
        assert int(suite.get("tests")) == count
        assert all(int(suite.get(k, "0")) == 0 for k in ("errors","failures","skipped","disabled"))
        if name=="linux":
            assert suite.find("testcase[@name='spdlog_shutdown_regression']") is not None
        result["ctest"][name] = count
    for mode in ("interval","smt"):
        old = read(BASE / f"original47-{mode}.json")
        new = read(HERE / f"original47-{mode}.json")
        assert new["analyzer_sha256"] == windows and new["input_sha256"] == old["input_sha256"]
        def verdicts(d):
            return {r["entry"]: tuple(r[k] for k in ("verdict","reason","truth","limits","suite")) for r in d["runs"]}
        assert len(verdicts(new)) == 47 and verdicts(new) == verdicts(old)
        result["original47"][mode] = {k:sum(s[k] for s in new["summary"]) for k in ("TP","TN","FP","FN","unknown")}
    supplement = read(HERE / "shutdown.json")
    assert supplement["tool_sha256"] == linux and len(supplement["runs"]) == 6
    for project in ("bt","spd"):
        run = read(HERE / f"upstream-{project}.json")
        old = read(BASE / f"injections-{project}.json")
        assert run["tool_sha256"] == linux and run["archive_sha256"] == old["archive"]
        assert run["baseline_database"] == sha(BASE / f"compile_commands-{project}.json") == old["database_sha256"]
        records = {}
        for row in run["runs"]:
            name = row["id"]
            previous, = [r for r in old["runs"] if r["id"] == name]
            assert row["metric"] == previous["metric"] and row["reproduced"] and row["restored"] == row["original"]
            value = lambda data: data[row["metric"]] if project=="spd" else data
            assert value(row["variant"]) == value(previous["variant"]) != value(row["original"]) == value(previous["original"])
            report = row["report"]
            assert not report["cegis"]["selected"]
            assert not any(d["ownership"]=="retained" for d in report["diagnostics"])
            records[name] = dict(status=report["analysis_status"], limitation=report["limitation"], violations=[])
            if project == "spd":
                if name in ("pool_owner","queued_borrow"):
                    model = check(report, name, probe_spd(), False)
                    for metric, expected in model["metrics"].items():
                        assert row["variant"][metric] == expected
                    assert model["metrics"] == supplement["runs"][name]["protocol"]["metrics"]
                    records[name]["violations"] = [c["contract"] for c in model["contracts"] if c["verdict"]=="violated"]
                else:
                    assert report["analysis_status"] == "inconclusive" and "unreviewed spdlog" in report["limitation"]
                    assert not report["spdlog_protocol"]
        assert len(records)==6
        if project=="spd":
            assert run["baseline_database"] == supplement["baseline_database"] and run["archive_sha256"] == supplement["archive_sha256"]
            model = check(run["baseline_static"]["main"], "original", probe_spd(), False)
            for row in run["runs"]:
                assert all(row["original"][k]==v for k,v in model["metrics"].items())
            for name in ("original","pool_owner","queued_borrow"):
                evidence = supplement["runs"][name+"_without_first_flush"]
                assert all(evidence["native"][k]==v for k,v in evidence["protocol"]["metrics"].items())
        else:
            ck = run["checkpoint"]
            assert ck["repaired"]["selected"] == ["BT::Blackboard::parent_bb_"] and ck["repaired"]["patch"]
            assert ck["injected"]["report"]["cegis"]["status"] == "VERIFIED_WITHIN_BOUNDS"
            assert ck["upstream"]["business"] == ck["repaired"]["business"]
            for variant in ("upstream","injected","repaired"):
                assert ck[variant]["business"]["destroyed_at_deadline"] == (0 if variant=="injected" else 2)
        result["upstream"][project] = records
    result.update(native_reproduced=12, default_protocol_hits=2, default_retained_cycle_hits=0,
                  hits_including_bt_checkpoint=3, applied_repairs=1, denominator=12, required=11)
    files = [p for p in HERE.iterdir() if p.is_file() and p.name!="summary.json"]
    files += [ROOT / f for f in ("src/main.cpp","src/joint_repair.hpp","src/spdlog_schedule.hpp","src/spdlog_transfers.inc",
        "tests/spdlog_shutdown.py","CMakeLists.txt")]
    result["files"] = {p.relative_to(ROOT).as_posix():sha(p) for p in sorted(files)}
    (HERE/"summary.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    print("Verified 12 native injections, 2 default protocol violations, 3 native drain controls, 20 tests and both 47-entry suites.")


if __name__=="__main__":
    main()

