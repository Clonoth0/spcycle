"""Reuse the frozen experiment protocols with a new binary and a separate evidence directory."""
import argparse
import importlib.util
import json
import tempfile
import zipfile
from pathlib import Path

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
def module(path):
    spec=importlib.util.spec_from_file_location(path.parent.name+"_"+path.stem,path)
    mod=importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod

def run(tool,group,project):
    frozen=module(HERE.parent/"phase18/study.py")
    assert frozen.truth_lock()==frozen.load(frozen.HERE/"truth-lock.json")
    manifest=frozen.load(frozen.FREEZE)
    archive=ROOT/manifest["zip"]
    assert frozen.digest(archive)==manifest["sha256"]
    with zipfile.ZipFile(archive) as z:
        assert set(z.namelist())==set(manifest["files"])
    baseline=frozen.load(HERE.parent/"phase18/scorecard.json")
    assert all(frozen.digest(frozen.HERE/p)==h for p,h in baseline["evidence_sha256"].items())
    if group=="original":
        legacy=module(HERE.parent/"phase17/rerun.py")
        legacy.HERE=HERE
        with tempfile.TemporaryDirectory(prefix=f"phase19-original-{project}-") as work:
            legacy.study(project,tool,Path(work))
    else:
        # Study inputs and truth still come from phase18. Redirect only the result writer.
        frozen.TOOL=tool
        frozen.save=lambda filename,data:(HERE/filename).write_text(json.dumps(data,indent=2)+"\n",encoding="utf8")
        frozen.collect(project,"evaluate")

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("tool",type=Path)
    p.add_argument("group",choices=["original","variants"])
    p.add_argument("project",choices=["bt","spd"])
    args=p.parse_args()
    run(args.tool.resolve(),args.group,args.project)
