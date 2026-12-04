"""Exercise default SMT, symbolic loop bounds, search orders and generic owning containers."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool=Path(sys.argv[1]).resolve()
src=Path(__file__).with_name("improvement_cases.cpp").resolve()
pair=src.with_name("smt_cases.cpp")
with tempfile.TemporaryDirectory() as t:
    work=Path(t)
    compiler=shutil.which("g++") or "clang++"
    db=[dict(directory=str(s.parent),file=str(s),arguments=[compiler,"-std=c++17","-c",str(s)]) for s in (src,pair)]
    (work/"compile_commands.json").write_text(json.dumps(db))
    def analyze(entry, *opts, file=src):
        return json.loads(subprocess.check_output([tool,"-p",work,"--entry",entry,"--format","json",*opts,file],timeout=35))
    for strategy in ("bfs","dfs","coverage"):
        for entry,count in (("exclusive_pair",0),("feasible_pair",1)):
            d=analyze(entry,"--search",strategy,file=pair)
            assert d["constraint_backend"]=="smt" and d["analysis_status"]=="complete" and len(d["diagnostics"])==count,d
    for entry,count in (("vector_cycle",1),("list_release",0),("keyed_cycle",1),("keyed_overwrite",0),("symbolic_bound",1)):
        d=analyze(entry)
        assert d["analysis_status"]=="complete" and d["boundary_reached"] and len(d["diagnostics"])==count,(entry,d)
        if entry=="symbolic_bound":
            assert d["diagnostics"][0]["witness"]["n"]==3,d
    assert "max_loop_iterations" in analyze("budgeted_loop")["cutoffs"]
    assert analyze("empty_read")["analysis_status"]=="inconclusive"
    native=work/"native.exe"
    subprocess.run([compiler,"-std=c++17","-DNATIVE_REPLAY",src,"-o",native],check=True)
    subprocess.run([native],check=True)
