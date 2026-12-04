"""Reconcile default reports with the 12 frozen native mutation oracles and this release's controls."""
import hashlib
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = HERE.parent / "phase8"
PRIOR = HERE.parent / "phase11"
sys.path.insert(0,str(ROOT / "tests"))
from spdlog_caches import CACHE, check_cache, protocol
from spdlog_shutdown import check, probe_spd, sha


def read(path):
    return json.loads(path.read_text(encoding="utf8"))


def previous_release():
    previous=read(PRIOR/"summary.json")
    with zipfile.ZipFile(ROOT/"build-acceptance/phase11-source.zip") as archive:
        for name,digest in previous["files"].items():
            data=archive.read(name) if name in archive.namelist() else (ROOT/name).read_bytes()
            assert hashlib.sha256(data).hexdigest()==digest, name
    for name,suffix in (("windows",".exe"),("linux","-linux")):
        assert sha(ROOT/("build-acceptance/spcycle-phase11"+suffix))==previous["tool_sha256"][name]
    seal=read(BASE/"manifest.json")
    assert sha(BASE/"frozen.zip")==seal["archive_sha256"]
    for path,digest in read(BASE/"results-manifest.json")["sha256"].items():
        assert sha(BASE/path)==digest, path
    return seal["archive_sha256"]


def main():
    linux=sha(ROOT/"build-acceptance/spcycle-phase12-linux")
    win=sha(ROOT/"build-acceptance/spcycle-phase12.exe")
    result=dict(tool_sha256=dict(linux=linux,windows=win),stage8_archive=previous_release(),
                ctest={},original47={},upstream={})
    for platform,count,xml in (("linux",21,"ctest-linux.xml"),("windows",19,"ctest.xml")):
        suite=ET.parse(HERE/xml).getroot()
        assert int(suite.get("tests"))==count and all(int(suite.get(k,"0"))==0 for k in ("failures","errors","skipped","disabled"))
        if platform=="linux": assert suite.find("testcase[@name='spdlog_cache_regression']") is not None
        result["ctest"][platform]=count
    for mode in ("interval","smt"):
        old=read(BASE/f"original47-{mode}.json")
        new=read(HERE/f"original47-{mode}.json")
        def labels(data):
            return {r["entry"]:tuple(r[k] for k in ("truth","verdict","reason","limits","suite")) for r in data["runs"]}
        assert len(labels(old))==47 and new["analyzer_sha256"]==win
        assert labels(old)==labels(new) and old["input_sha256"]==new["input_sha256"]
        result["original47"][mode]={k:sum(s[k] for s in new["summary"]) for k in ("TP","TN","FP","FN","unknown")}
    controls=read(HERE/"cache-controls.json")
    assert controls["tool_sha256"]==linux and len(controls["runs"])==10
    assert "unreviewed" in controls["runs"]["unreviewed"]["limitation"]
    for case in ("weak_producer","worker_tls","renamed","two_caches","dispatch_in_destructor"):
        control=controls["runs"][case]
        assert all(control["native"][k]==v for k,v in control["protocol"]["metrics"].items())
    for project in ("bt","spd"):
        data=read(HERE/f"upstream-{project}.json")
        old=read(BASE/f"injections-{project}.json")
        assert data["tool_sha256"]==linux and data["archive_sha256"]==old["archive"]
        assert data["baseline_database"]==old["database_sha256"]==sha(BASE/f"compile_commands-{project}.json")
        rows={}
        for r in data["runs"]:
            case=r["id"]
            prev,=[p for p in old["runs"] if p["id"]==case]
            metric=r["metric"]
            assert r["reproduced"] and r["original"]==r["restored"] and metric==prev["metric"]
            val=lambda d:d[metric] if project=="spd" else d
            assert val(r["variant"])==val(prev["variant"])!=val(r["original"])==val(prev["original"])
            rep=r["report"]
            assert not rep["cegis"]["selected"] and not any(d["ownership"]=="retained" for d in rep["diagnostics"])
            rows[case]=dict(status=rep["analysis_status"],reason=rep["limitation"])
            if project=="spd":
                trace=check_cache(rep,case) if case in CACHE else check(rep,case,probe_spd(),False)
                mismatches={k:[v,r["variant"][k]] for k,v in trace["metrics"].items() if r["variant"][k]!=v}
                assert not mismatches or (case=="pool_owner" and set(mismatches)=={"sink_released"})
                assert next(c["verdict"] for c in trace["contracts"] if c["contract"]==metric)=="violated"
                violations=[c for c in trace["contracts"] if c["verdict"]=="violated"]
                rows[case].update(primary=metric,violations=violations,native_differences=mismatches)
                if case in CACHE:
                    assert trace["metrics"]==controls["runs"][case]["protocol"]["metrics"]
        assert len(rows)==6
        if project=="spd":
            baseline=protocol(data["baseline_static"]["main"])
            assert all(c["verdict"]=="satisfied" for c in baseline["contracts"])
            for r in data["runs"]: assert all(r["original"][k]==v for k,v in baseline["metrics"].items())
            assert controls["archive"]==data["archive_sha256"] and controls["database"]==data["baseline_database"]
        else:
            ck=data["checkpoint"]
            assert ck["injected"]["report"]["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS"
            assert ck["repaired"]["selected"]==["BT::Blackboard::parent_bb_"] and ck["repaired"]["patch"]
            assert ck["upstream"]["business"]==ck["repaired"]["business"]
            assert ck["injected"]["business"]["destroyed_at_deadline"]==0 and ck["repaired"]["business"]["destroyed_at_deadline"]==2
        result["upstream"][project]=rows
    result.update(default_protocol_hits=6,default_retained_cycle_hits=0,including_bt_checkpoint=7,
                  applied_repairs=1,denominator=12,required=11)
    files=[p for p in HERE.iterdir() if p.is_file() and p.name!="summary.json"]
    files += [ROOT/p for p in ("src/main.cpp","src/spdlog_schedule.hpp","src/spdlog_cache_sites.hpp",
              "src/spdlog_transfers.inc","src/spdlog_cache_state.inc","CMakeLists.txt","tests/spdlog_shutdown.py","tests/spdlog_caches.py")]
    result["files"]={p.relative_to(ROOT).as_posix():sha(p) for p in sorted(files)}
    (HERE/"summary.json").write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    print("Verified 12 native injections, four attributed caches, five additional native controls and both regression suites.")


if __name__=="__main__":
    main()

