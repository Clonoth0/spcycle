"""Repeat native shutdown observations on the original spdlog pool_owner injection."""
import sys
import json
import tempfile
from pathlib import Path
HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent/"phase18"))
import study
from injections import REGISTRY
with tempfile.TemporaryDirectory(prefix="pool-repeat-") as tmp:
    src,build,_,_=study.prepare("spd",Path(tmp))
    case,=[r for r in REGISTRY if r[0:2]==("spd","pool_owner")]
    study.apply_injection(src,case[-1])
    study.compile_native(build)
    runs=[study.observe("spd",build,"main") for _ in range(12)]
    assert all(v["pool_expired_at_release"]==0 and v["worker_stopped_at_release"]==0 for v in runs)
    (HERE/"pool-repeat.json").write_text(json.dumps(runs,indent=2)+"\n")
