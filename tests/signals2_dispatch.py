"""Exercise the six registered dispatch traces plus a reordered by-value capture."""
import os
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"acceptance/phase23"))
from dispatch import OLD, frozen, read, run, trace_matrix

boost=Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost"))
if not (boost/"signals2.hpp").is_file():
    sys.exit(77)
tool=Path(sys.argv[1]).resolve()
reg=read(frozen.PLAN)
rows=run(tool,boost,False)
for entry,case in reg["cases"].items():
    row=rows[entry]
    assert row["verdict"]==("hit" if case["positive"] else "legal"),(entry,row["reason"])
    if case["positive"]:
        assert row["simulation"]==case["correct"]
    else:
        assert not row["report"]["cegis"]["selected"]

# Both the field declaration order and the source parameter change. The
# callback must use the Boolean value copied before the later assignment.
with tempfile.TemporaryDirectory() as tmp:
    probe=frozen.Probe(Path(tmp),boost,reg)
    text=probe.src.read_text()
    old="boost::signals2::connection* next;\n    bool cancel;"
    assert text.count(old)==1
    text=text.replace(old,"bool cancel;\n    boost::signals2::connection* next;")
    text=text.replace("CancelNext{&next, flag}","CancelNext{flag, &next}")
    old="next = signal.connect(Capture_later_strong{target});"
    assert text.count(old)==1
    text=text.replace(old,old+" flag = !flag;")
    probe.src.write_text(text)
    result=frozen.analyze(tool,probe,"later_strong")
    assert result["analysis_status"]=="complete",result["limitation"]
    case=reg["cases"]["later_strong"]
    assert trace_matrix(result["signals2_protocol"],case,text)==case["original"]
    verify=result["cegis"]["iterations"][-1]["verification"]
    assert trace_matrix(verify["signals2_reexecution"],case,text)==case["correct"]
