"""Run the original M3 grader and native probes against a new executable in an isolated workspace."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool",type=Path)
    parser.add_argument("output",type=Path)
    args=parser.parse_args()
    tool=args.tool.resolve(strict=True)
    root=Path(__file__).resolve().parents[2]
    baseline=root/"acceptance/m3"
    # Check the exact public headers used by the registered protocol probes.
    libraries=root/"build-acceptance"
    boost=Path(os.environ.get("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost"))
    headers=[libraries/"BehaviorTree.CPP-4.6.2/include/behaviortree_cpp/utils/signal.h",
             libraries/"spdlog-1.14.1/include/spdlog/sinks/callback_sink.h",
             boost/"signals2.hpp",boost/"version.hpp"]
    pins=json.loads((baseline/"dependencies.json").read_bytes())["sha256"]
    header_hashes={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in headers}
    for name,digest in header_hashes.items():
        if digest!=pins[name]:
            raise ValueError(f"Upstream header differs from the M3 registration: {name}")
    with tempfile.TemporaryDirectory() as tmp:
        work=Path(tmp)
        suite=work/"acceptance/m3"
        shutil.copytree(baseline/"inputs",suite/"inputs")
        for name in ("experiment.py","registry.json"):
            shutil.copyfile(baseline/name,suite/name)
        for directory in ("src","build-acceptance"):
            (work/directory).symlink_to(root/directory,target_is_directory=True)
        shutil.copyfile(root/"CMakeLists.txt",work/"CMakeLists.txt")
        driver=[sys.executable,"-B",str(suite/"experiment.py")]
        subprocess.run([*driver,"truth"],check=True,stdout=subprocess.DEVNULL)
        truth=json.loads((suite/"truth.json").read_text())
        registered=json.loads((baseline/"truth.json").read_text())
        assert truth["manifest"]==registered["manifest"] and truth["native"]==registered["native"]
        subprocess.run([*driver,"freeze","--tool",tool],check=True)
        subprocess.run([*driver,"score"],check=True,stdout=subprocess.DEVNULL)
        score=json.loads((suite/"scores.json").read_text())
        shutil.copy2(baseline/"metrics.py",suite/"metrics.py")
        metrics=json.loads(subprocess.check_output([sys.executable,"-B",str(suite/"metrics.py")]))
        rows=score["rows"]
        assert len(rows)==8
        result=dict(sample="known M3 cases after protocol development",baseline_score_sha256=hashlib.sha256((baseline/"scores.json").read_bytes()).hexdigest(),
                    upstream_headers=header_hashes,build=json.loads((suite/"freeze.json").read_text()),original_native=truth["native"],
                    metrics=metrics,rows=rows)
        args.output.write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
        for row in rows:
            print(row["id"],row["detection"],row["repair"],row.get("reason") or row.get("repair_reason") or row.get("error") or "")
if __name__=="__main__":
    main()
