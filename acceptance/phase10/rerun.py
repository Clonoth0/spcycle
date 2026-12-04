"""Run the unchanged 12-case native harness with the new binary and a separate output tree (Linux)."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("tool",type=Path)
    p.add_argument("project",choices=("bt","spd","all"),default="all",nargs="?")
    args=p.parse_args()
    with tempfile.TemporaryDirectory(prefix="spcycle-12-") as tmp:
        work=Path(tmp)
        harness=work/"acceptance/phase9"
        harness.mkdir(parents=True)
        for f in ("run_upstream.py","board_behavior.cpp"):
            shutil.copy2(HERE.parent/"phase9"/f,harness/f)
        (harness.parent/"phase8").symlink_to(HERE.parent/"phase8",target_is_directory=True)
        (work/"build-acceptance").symlink_to(ROOT/"build-acceptance",target_is_directory=True)
        for project in (("bt","spd") if args.project=="all" else (args.project,)):
            subprocess.run([sys.executable,harness/"run_upstream.py",project,"--tool",args.tool.resolve()],check=True)
            filename=f"upstream-{project}.json"
            shutil.copy2(harness/filename,HERE/filename)


if __name__=="__main__":
    main()
