"""Seal the tested analyzer and both preregistered inputs before the first Signals2 analysis."""
import hashlib
import json
import shutil
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()
def read(p): return json.loads(p.read_bytes())

def seal():
    f=read(HERE/"baseline.json")
    assert sha(ROOT/f["archive"])==f["sha256"]
    assert f["files"]["acceptance/phase19/scorecard.json"]==sha(HERE.parent/"phase19/scorecard.json")
    old=read(HERE/"registration.json")
    assert sha(HERE/"signals.cpp")==old["source_sha256"]
    truth=read(HERE/"signals-truth.json")
    assert truth["plan"]==sha(HERE/"registration.json")
    assert all(truth["native"][k]==[c["original"]]*3 for k,c in old["cases"].items())
    for name,n in [("linux",24),("windows",19)]:
        suite=ET.parse(HERE/f"ctest-{name}.xml").getroot()
        assert int(suite.get("tests"))==n and all(int(suite.get(k,"0"))==0 for k in ("errors","failures","skipped","disabled"))
    built=ROOT/"build-acceptance/linux-phase20/spcycle"
    for project in ("bt","spd"):
        retained=read(HERE/f"upstream-{project}.json")
        variants=read(HERE/f"evaluate-{project}.json")
        assert retained["tool_sha256"]==variants["binary"]==sha(built)
        prior=read(HERE.parent/"phase19"/f"upstream-{project}.json")
        assert {r["id"] for r in retained["runs"]}=={r["id"] for r in prior["runs"]}
        assert set(variants["cases"])==set(read(HERE.parent/"phase19"/f"evaluate-{project}.json")["cases"])
    binary=ROOT/"build-acceptance/spcycle-phase20-sealed-linux"
    archive=ROOT/"build-acceptance/phase20-source.zip"
    if (HERE/"new-freeze.json").exists():
        previous=read(HERE/"new-freeze.json")
        assert sha(binary)==sha(built)==previous["sha256"] and sha(archive)==previous["archive_sha256"]
        return
    shutil.copy2(built,binary)
    files=[*sorted((ROOT/"src").glob("*")),*sorted((ROOT/"tests").glob("*.py")),ROOT/"tests/guarded_cases.cpp",
           ROOT/"CMakeLists.txt",HERE/"signals.cpp",HERE/"registration.json",HERE/"holdout.py",HERE/"rerun.py",HERE/"seal.py"]
    with zipfile.ZipFile(archive,"x",zipfile.ZIP_DEFLATED) as z:
        for p in files: z.write(p,p.relative_to(ROOT).as_posix())
    data=dict(binary=binary.relative_to(ROOT).as_posix(),sha256=sha(binary),source_archive=archive.relative_to(ROOT).as_posix(),
        archive_sha256=sha(archive),registration=sha(HERE/"registration.json"),truth=sha(HERE/"signals-truth.json"),
        evidence={p.name:sha(p) for p in HERE.glob("*.json") if p.name not in ("new-freeze.json","signals-results.json","scorecard.json")},
        ctest={p.name:sha(p) for p in HERE.glob("ctest-*.xml")})
    (HERE/"new-freeze.json").write_bytes((json.dumps(data,indent=2)+"\n").encode())

if __name__=="__main__": seal()
