"""Validate evidence for this release against the sealed phase-eight results."""
from pathlib import Path
import hashlib
import json
import xml.etree.ElementTree as ET
import zipfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
BASE=HERE.parent/"phase8"


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    seal=read(BASE/"manifest.json")
    assert sha(BASE/"frozen.zip")==seal["archive_sha256"]
    with zipfile.ZipFile(BASE/"frozen.zip") as archive:
        for name,h in seal["files"].items():
            assert hashlib.sha256(archive.read(name)).hexdigest()==h,name
    for file,h in read(BASE/"results-manifest.json")["sha256"].items():
        assert sha(BASE/file)==h,file
    linux=sha(ROOT/"build-acceptance/spcycle-phase9-linux")
    windows=sha(ROOT/"build-acceptance/spcycle-phase9.exe")
    result=dict(phase8_archive=seal["archive_sha256"],tool_sha256=dict(linux=linux,windows=windows),
                original47={},upstream={})
    suite=ET.parse(HERE/"ctest.xml").getroot()
    assert int(suite.get("tests"))==18 and all(int(suite.get(k,"0"))==0 for k in ("failures","errors","skipped","disabled"))
    assert suite.find("testcase[@name='factory_contract_regression']") is not None
    result["ctest"]=18
    for mode in ("interval","smt"):
        old=read(BASE/f"original47-{mode}.json")
        new=read(HERE/f"original47-{mode}.json")
        assert new["analyzer_sha256"]==windows and new["input_sha256"]==old["input_sha256"]
        def classify(d):
            return {r["entry"]:tuple(r[k] for k in ("verdict","reason","truth","limits","suite")) for r in d["runs"]}
        assert classify(new)==classify(old) and len(new["runs"])==47
        result["original47"][mode]=dict(entries=47,changed=0)
    for project in ("bt","spd"):
        current=read(HERE/f"upstream-{project}.json")
        old=read(BASE/f"injections-{project}.json")
        assert current["tool_sha256"]==linux and current["archive_sha256"]==old["archive"]
        assert current["baseline_database"]==old["database_sha256"]
        rows={r["id"]:r for r in current["runs"]}
        assert set(rows)=={r["id"] for r in old["runs"]} and len(rows)==6
        for prior in old["runs"]:
            r=rows[prior["id"]]
            assert r["reproduced"] and r["metric"]==prior["metric"]
            assert r["original"]==r["restored"]==prior["original"]
            assert r["variant"]==prior["variant"]
        hits=[r["id"] for r in rows.values() if any(d["ownership"]=="retained" for d in r["report"]["diagnostics"])]
        selections=[r["id"] for r in rows.values() if r["report"]["cegis"]["selected"]]
        assert not hits and not selections
        result["upstream"][project]=dict(ids=list(rows),reproduced=6,default_hits=hits,
                default_inconclusive=sum(r["report"]["analysis_status"]=="inconclusive" for r in rows.values()))
        if project=="spd":
            continue
        ck=current["checkpoint"]
        assert ck["repaired"]["selected"]==["BT::Blackboard::parent_bb_"] and ck["repaired"]["patch"]
        for label in ("upstream","injected","repaired"):
            data=ck[label]; report=data["report"]; strong=label=="injected"
            assert report["analysis_status"]=="complete"
            assert all(r["verdict"]==("confirmed" if strong else "satisfied") for r in report["recovery_contracts"])
            snapshot,=[s for s in report["release_boundaries"] if s["event"]=="after" and s["line"]==13]
            assert len(snapshot["objects"])==2 and len(snapshot["checks"])==2
            for obj in snapshot["objects"]:
                assert obj["allocation"]["file"].endswith("/include/behaviortree_cpp/blackboard.h")
                assert obj["allocation"]["line"]==65 and obj["factory_call"]["line"]==7+obj["instance"]
            for check in snapshot["checks"]:
                expected={"parent":[1],"child":[2]}[check["id"]]
                assert check["live_at_deadline" if strong else "released"]==expected
            assert snapshot["cycle_cores"]==([[1,2]] if strong else [])
            business=data["business"]
            assert business["destroyed_at_deadline"]==(0 if strong else 2)
            assert all(business[k]==1 for k in ("reads","alive_before","cleanup_ok","live_lookup","local_lookup"))
            assert business["expired_parent_fallback"]==business["released_before_cleanup"]==data["native"]==int(not strong)
        assert ck["upstream"]["business"]==ck["repaired"]["business"]
        d=ck["injected"]["report"]
        assert d["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
        v=d["cegis"]["iterations"][-1]["verification"]
        assert v["status"]=="VERIFIED_WITHIN_BOUNDS" and not v["counterexamples"] and v["behavior_contracts"]==["released_before_cleanup"]
        result["checkpoint"]=dict(entry="cycle_release",field=ck["repaired"]["selected"][0],status=v["status"],
                                  matched_instances=[1,2],native_repair_hits=1)
    files=[p for p in HERE.iterdir() if p.is_file() and p.name!="summary.json"]
    files += [ROOT/p for p in ("src/main.cpp","src/recovery_contracts.hpp","src/diagnostics.hpp","src/repair_trace.hpp",
                              "CMakeLists.txt","tests/factory_contract_regression.py")]
    result["sha256"]={p.relative_to(ROOT).as_posix():sha(p) for p in sorted(files)}
    (HERE/"summary.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    print("Verified frozen snapshot, 18 tests, both 47-entry runs, 12 injected defects and one applied upstream repair.")


if __name__=="__main__":
    main()
