"""Run a legacy cohort into phase21 while preserving both frozen result directories."""
import argparse
import importlib.util
from pathlib import Path

HERE=Path(__file__).resolve().parent
p=argparse.ArgumentParser()
p.add_argument("tool",type=Path)
p.add_argument("group",choices=["original","variants"])
p.add_argument("project",choices=["bt","spd"])
a=p.parse_args()
spec=importlib.util.spec_from_file_location("legacy",HERE.parent/"phase19/rerun.py")
legacy=importlib.util.module_from_spec(spec)
spec.loader.exec_module(legacy)
legacy.HERE=HERE
legacy.run(a.tool.resolve(),a.group,a.project)
