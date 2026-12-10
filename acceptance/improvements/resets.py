"""Physically apply exit-reset edits for the four frozen, weak-field-unsatisfiable tasks."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

p=argparse.ArgumentParser(description=__doc__)
p.add_argument("tool",type=Path)
p.add_argument("output",type=Path)
args=p.parse_args()
tool=args.tool.resolve()
inputs=Path(__file__).resolve().parents[1]/"phase8/inputs"
truth=json.loads((inputs/"truth.json").read_text(encoding="utf8"))
suite=[c for c in truth if c["suite"]=="repairs"]
cases=[c for c in suite if c["best"] is None]
assert len(cases)==4
original=(inputs/"repairs.cpp").read_bytes()
compiler=shutil.which("g++") or "clang++"
def native(exe,entry,drop):
    return list(map(int,subprocess.check_output([exe,entry,str(int(drop))],timeout=10).split()))
rows=[]
with tempfile.TemporaryDirectory() as tmp:
    work=Path(tmp)
    src=work/"repairs.cpp"
    (work/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(src),arguments=[compiler,"-std=c++17","-c",str(src)])]))
    src.write_bytes(original)
    pristine=work/"original.exe"
    subprocess.run([compiler,"-std=c++17","-DNATIVE",src,"-o",pristine],check=True)
    # Control runs for every neighboring function catch accidental edits outside the selected entry.
    observations={(c["entry"],drop):native(pristine,c["entry"],drop) for c in suite for drop in (False,True)}
    for c in cases:
        name=c["entry"]
        src.write_bytes(original)
        cmd=[tool,"-p",work,"--entry",name,"--format","json","--repair","exit-reset","--max-repair-iterations","64","--behavior-contracts",inputs/"business.rules",src]
        d=json.loads(subprocess.check_output(cmd,timeout=80))
        original_inputs=[observations[name,drop] for drop in (False,True)]
        if any(not state[0] & (1<<c["target"]) for state in original_inputs):
            # Every proposed edit runs after the checkpoint. Its target is already
            # dead in the original at that checkpoint for at least one input.
            assert d["status"]=="NO_REPAIR_IN_CURRENT_SPACE" and not d["edits"],(name,d["status"],d["reason"])
            rows.append(dict(entry=name,status=d["status"],rounds=len(d["attempts"]),original=original_inputs,
                             target_bit=c["target"],reason="target already dead at required checkpoint"))
            continue
        assert d["status"]=="VERIFIED_WITHIN_BOUNDS" and len(d["edits"])==1,(name,d["status"],d["reason"])
        edit=d["edits"][0]
        at=edit["byte_offset"]
        assert Path(edit["file"]).samefile(src) and edit["old"]=="" and original[at:at+1]==edit["before"].encode()==b"}"
        patch=original[:at]+edit["new"].encode()+original[at:]
        src.write_bytes(patch)
        post=json.loads(subprocess.check_output(cmd,timeout=80))
        assert post["status"]=="NOT_APPLICABLE" and not post["edits"],post
        exe=work/"patched.exe"
        subprocess.run([compiler,"-std=c++17","-DNATIVE",src,"-o",exe],check=True)
        confirmed=[]
        for other in suite:
            entry=other["entry"]
            for drop in (False,True):
                before,end,arcs=native(exe,entry,drop)
                reference=observations[entry,drop]
                if entry==name:
                    assert before==reference[0] and before & (1<<c["target"]) and reference[1] and end==arcs==0
                    confirmed.append(dict(drop=drop,original=reference,patched=[before,end,arcs]))
                else:
                    assert [before,end,arcs]==reference,(name,entry,drop)
        rows.append(dict(entry=name,edit=dict(offset=at,text=edit["new"]),rounds=len(d["attempts"]),
                         status=d["status"],post=post["status"],native=confirmed,unchanged_controls=58))
result=dict(analyzer_sha256=hashlib.sha256(tool.read_bytes()).hexdigest(),source_sha256=hashlib.sha256(original).hexdigest(),cases=rows)
args.output.write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
success=sum(row["status"]=="VERIFIED_WITHIN_BOUNDS" for row in rows)
assert len(rows)==4 and success==1
print(f"{success}/1 cleanup-feasible case physically repaired; {len(rows)-success} earlier liveness failures retained")
