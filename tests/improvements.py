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
    for entry,count in (("vector_cycle",1),("list_release",0),("keyed_cycle",1),("keyed_overwrite",0),("string_map_cycle",1),("symbolic_bound",1)):
        d=analyze(entry)
        assert d["analysis_status"]=="complete" and d["boundary_reached"] and len(d["diagnostics"])==count,(entry,d)
        if entry=="symbolic_bound":
            assert d["diagnostics"][0]["witness"]["n"]==3,d
    regular=analyze("redundant_guard")
    merged=analyze("redundant_guard","--state-merge")
    assert merged["merged_branches"]==2 and merged["explored_states"]<regular["explored_states"],merged
    assert regular["analysis_status"]==merged["analysis_status"]=="complete"
    assert all(any(x["ownership"]=="retained" for x in d["diagnostics"]) for d in (regular,merged))
    assert "max_loop_iterations" in analyze("budgeted_loop")["cutoffs"]
    for entry in ("empty_read","symbolic_key","unknown_container_user"):
        assert analyze(entry)["analysis_status"]=="inconclusive",entry
    for entry,status in (("exclusive_pair","NOT_APPLICABLE"),("feasible_pair","VERIFIED_WITHIN_BOUNDS")):
        d=analyze(entry,"--repair","exit-reset",file=pair)
        assert d["status"]==status and bool(d["edits"])==(entry=="feasible_pair"),(entry,d)
    usage=src.parents[1]/"examples/field_usage.cpp"
    db.append(dict(directory=str(usage.parent),file=str(usage),arguments=[compiler,"-std=c++17","-c",str(usage)]))
    (work/"compile_commands.json").write_text(json.dumps(db))
    for opts,allowed in (([],False),(["--ignore-static-usage"],True)):
        d=analyze("write_cycle","--repair","maxsmt",*opts,file=usage)
        fields=[f for f in d["joint_repair"]["fields"] if f["field"].endswith("Write::peer")]
        assert len(fields)==1 and fields[0]["allowed"]==allowed,(opts,d)
    native=work/"native.exe"
    subprocess.run([compiler,"-std=c++17","-DNATIVE_REPLAY",src,"-o",native],check=True)
    subprocess.run([native],check=True)
