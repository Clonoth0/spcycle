"""Pins outlive an inner frame, each traversal has its own end, and recursion is bounded."""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"acceptance/phase25"))
from reentrant import OLD, Probe, read, run

tool=Path(sys.argv[1]).resolve()
boost=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost"))
if not (boost/"signals2.hpp").is_file(): sys.exit(77)
reg=read(OLD/"registration.json")
rows=run(tool,boost)
for name,c in reg["cases"].items():
    row=rows[name]
    r=row["report"]
    assert row["verdict"]==("hit" if c["positive"] else "legal"),(name,row["reason"])
    assert r["peak_call_depth"]>=3
    assert r["cegis"]["status"]==("VERIFIED_WITHIN_BOUNDS" if c["positive"] else "NOT_APPLICABLE")

with tempfile.TemporaryDirectory() as tmp:
    probe=Probe(Path(tmp),boost,reg)
    cmd=[tool,"-p",probe.work,"--entry","self_strong","--constraint-engine","smt","--repair","maxsmt-cegis",
         "--format","json","--max-call-depth","2",probe.src]
    limited=json.loads(subprocess.check_output(cmd,timeout=90))
    assert limited["analysis_status"]=="inconclusive" and "max_call_depth" in limited["cutoffs"] and not limited["cegis"]["selected"]

    # An ordinary connected slot can call the same signal without first
    # removing itself. Stop this unbounded case via the explicit stack budget.
    source=probe.src.read_text()
    source=source.replace("own->disconnect();","").replace("boost::signals2::connection* own;","")
    source=source.replace("{target,&own,&signal}","{target,&signal}")
    probe.src.write_text(source)
    cmd[cmd.index("2")]="5"
    limited=json.loads(subprocess.check_output(cmd,timeout=90))
    assert limited["analysis_status"]=="inconclusive" and "max_call_depth" in limited["cutoffs"]
    assert limited["peak_call_depth"]==5 and not limited["cegis"]["selected"]
