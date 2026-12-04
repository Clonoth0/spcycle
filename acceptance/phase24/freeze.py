"""Archive the already tested stage-23 build and its evidence before holdout registration."""
import hashlib
import json
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
PREV = HERE.parent / "phase23"
BINARY = "build-acceptance/linux-phase23/spcycle"
ARCHIVE = "build-acceptance/phase23-baseline.zip"

def sha(data):
    return hashlib.sha256(data).hexdigest()

def digest(path):
    return sha(path.read_bytes())

def read(path):
    return json.loads(path.read_bytes())

def record(path, obj):
    data = (json.dumps(obj, indent=2, ensure_ascii=False) + "\n").encode()
    if path.exists():
        if path.read_bytes() != data:
            raise ValueError(f"published record differs: {path}")
    else:
        with path.open("xb") as out:
            out.write(data)

def check():
    seal = read(HERE / "baseline.json")
    assert digest(ROOT / seal["archive"]) == seal["archive_sha256"]
    with zipfile.ZipFile(ROOT / seal["archive"]) as archive:
        assert set(archive.namelist()) == set(seal["files"])
        assert all(sha(archive.read(name)) == h for name,h in seal["files"].items())
    assert seal["files"][BINARY] == read(PREV/"scorecard.json")["binary"]
    return seal

def freeze():
    if (HERE/"baseline.json").exists():
        return check()
    score = read(PREV/"scorecard.json")
    assert digest(ROOT/BINARY) == score["binary"]
    assert all(digest(PREV/k)==h for k,h in score["evidence"].items())
    assert score["tests"] == {"linux":27,"windows":20}
    paths = {p for directory in ("src","tests","examples","acceptance/phase21","acceptance/phase22","acceptance/phase23")
             for p in (ROOT/directory).rglob("*") if p.is_file() and "__pycache__" not in p.parts}
    paths.update(ROOT/k for k in (BINARY,"build-acceptance/windows-phase23/spcycle.exe",
                 "CMakeLists.txt","acceptance/验收报告.md","cegis_replay.py",
                 "acceptance/phase20/new-freeze.json","acceptance/phase20/registration.json",
                 "acceptance/phase20/signals.cpp","acceptance/phase20/signals-truth.json"))
    files = {}
    with zipfile.ZipFile(ROOT/ARCHIVE,"x",zipfile.ZIP_DEFLATED) as archive:
        for p in sorted(paths):
            name = p.relative_to(ROOT).as_posix()
            data = p.read_bytes()
            archive.writestr(name,data)
            files[name] = sha(data)
    record(HERE/"baseline.json",dict(archive=ARCHIVE,archive_sha256=digest(ROOT/ARCHIVE),
                                     analyzer=BINARY,analyzer_sha256=score["binary"],files=files))
    return check()

if __name__=="__main__":
    print(freeze()["analyzer_sha256"])
