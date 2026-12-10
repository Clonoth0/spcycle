"""Reproduce the first M3 scorecard in an isolated Linux working directory."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

here=Path(__file__).resolve().parent
root=here.parents[1]
with tempfile.TemporaryDirectory() as tmp:
    work=Path(tmp)
    suite=work/"acceptance/m3"
    shutil.copytree(here/"inputs",suite/"inputs")
    for name in ("freeze.json","registry.json","experiment.py"):
        shutil.copy2(here/name,suite/name)
    (work/"build-acceptance").symlink_to(root/"build-acceptance",target_is_directory=True)
    # Build all eight original programs before using the recorded truth for scoring.
    driver=[sys.executable,"-B",str(suite/"experiment.py")]
    subprocess.run([*driver,"truth"],check=True,stdout=subprocess.DEVNULL)
    observed=json.loads((suite/"truth.json").read_text())
    registered=json.loads((here/"truth.json").read_text())
    for key in ("manifest","native"):
        if observed[key]!=registered[key]:
            raise RuntimeError(f"Original native replay differs in {key}")
    shutil.copy2(here/"truth.json",suite/"truth.json")
    exe=work/"build/m3-experiment/frozen-spcycle"
    exe.parent.mkdir(parents=True,exist_ok=True)
    with zipfile.ZipFile(here/"frozen-linux.zip") as archive:
        exe.write_bytes(archive.read("spcycle"))
    seal=json.loads((here/"freeze.json").read_text())
    assert hashlib.sha256(exe.read_bytes()).hexdigest()==seal["binary"]
    exe.chmod(0o755)
    subprocess.run([*driver,"score"],check=True,stdout=subprocess.DEVNULL)
    expected=json.loads((here/"scores.json").read_text())
    actual=json.loads((suite/"scores.json").read_text())
    assert actual==expected,(actual,expected)
    print(f"{len(actual['rows'])} original native probes, sealed decisions and selected edits reproduced")

