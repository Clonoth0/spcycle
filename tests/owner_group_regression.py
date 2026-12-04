"""Compare managed-object lifetimes at source boundaries with the native C++17 fixture."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("replay", type=Path)
parser.add_argument("--output", type=Path)
args = parser.parse_args()
tool, native = args.tool.resolve(), args.replay.resolve()
source = Path(__file__).with_name("owner_group_cases.cpp").resolve()
markers = {m[1]: i for i, line in enumerate(source.read_text().splitlines(),1)
           if (m := re.search(r"; POINT\((\w+)\)",line))}
# Each list gives the allocation ordinals whose managed objects are still alive.
expected = {
    "distinct_subobjects": {"other_slot":[1],"retained":[1],"exit":[1]},
    "break_through_lock": {"locked":[1],"broken":[1],"released":[],"exit":[]},
    "expired_before_lock": {"expired":[],"exit":[]},
    "held_until_scope_exit": {"held":[1],"after_scope":[],"exit":[]},
    "foreign_storage": {"foreign_field":[1,2],"cascade":[],"exit":[]},
    "same_address_two_groups": {"exit":[1,2]},
    "null_stored_owner": {"null_held":[1],"null_released":[],"exit":[]},
    "ownerless_address": {"ownerless":[],"exit":[]},
    "move_and_copy": {"moved":[1],"exit":[]},
}

def fingerprint(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()

records = {}
with tempfile.TemporaryDirectory() as tmp:
    flags = [shutil.which("g++") or "clang++","-std=c++17","-c",str(source)]
    Path(tmp,"compile_commands.json").write_text(json.dumps([dict(
        file=str(source),directory=str(source.parent),arguments=flags)]))

    def analyze(entry, mode, line=0):
        cmd = [str(tool),"-p",tmp,"--constraint-engine",mode,"--entry",entry,"--format","json"]
        if line:
            cmd += ["--boundary-line",str(line)]
        return json.loads(subprocess.check_output([*cmd,str(source)],encoding="utf-8",timeout=75))

    for entry, checkpoints in expected.items():
        observed = {}
        for row in subprocess.check_output([str(native),entry],text=True,timeout=10).splitlines():
            label,*ids = row.split()
            observed[label] = dict(live_instances=[int(v[1:]) for v in ids if v.startswith("+")],
                                   released_instances=[int(v[1:]) for v in ids if v.startswith("-")])
        assert {k:v["live_instances"] for k,v in observed.items()}==checkpoints, (entry,observed)
        records[entry] = {"native":observed}
        for mode in ("interval","smt"):
            samples = {}
            for label in checkpoints:
                r = analyze(entry,mode,0 if label=="exit" else markers[label])
                assert r["analysis_status"]=="complete" and r["boundary_reached"], (entry,mode,label,r["limitation"])
                snapshot, = r["lifetime_snapshots"]
                assert all(snapshot[k]==v for k,v in observed[label].items()), (entry,label,snapshot,observed[label])
                arcs = [dict(ownership=d["ownership"],objects=[o["instance"] for o in d["objects"]],
                             edges=d["edges"]) for d in r["diagnostics"]]
                if entry=="distinct_subobjects":
                    d, = r["diagnostics"]
                    edge, = d["edges"]
                    assert edge["from"]==edge["to"] and edge["source_subobject"]!=edge["stored_pointer"]["subobject"]
                    assert edge["stored_pointer"]["allocation_instance"]==1 and edge["stored_pointer"]["offset_bytes"]>0
                    assert d["ownership"]==("externally-held" if label=="other_slot" else "retained")
                    assert len(d["candidates"])==1 and d["candidates"][0]["coverage"]=="all"
                elif entry=="same_address_two_groups":
                    d, = r["diagnostics"]
                    assert d["ownership"]=="retained" and len(d["objects"])==len(d["edges"])==2
                    assert all(e["from"]!=e["to"] and e["stored_pointer"]["allocation_instance"]==2 for e in d["edges"])
                    assert len(d["candidates"])==1 and d["candidates"][0]["coverage"]=="all"
                elif entry=="break_through_lock" and label=="locked":
                    assert len(arcs)==1 and arcs[0]["ownership"]=="externally-held"
                else:
                    assert not arcs,(entry,label,arcs)
                samples[label] = dict(snapshot=snapshot,components=arcs)
            records[entry][mode] = samples
    unsupported = {}
    dangling = {}
    escape = {}
    for mode in ("interval","smt"):
        r=analyze("unsupported_address",mode)
        assert r["analysis_status"]=="inconclusive" and "unsupported_owner_aliasing" in r["limitation"], r
        unsupported[mode]=r["limitation"]
        r=analyze("dangling_address",mode)
        assert r["analysis_status"]=="inconclusive" and "dangling stored pointer" in r["limitation"], r
        dangling[mode]=r["limitation"]
        r=analyze("weak_escape",mode)
        d, = r["diagnostics"]
        assert r["analysis_status"]=="inconclusive" and d["ownership"]=="unknown-external"
        assert not d["candidates"] and d["roots"][0]["kind"]=="possible_external"
        escape[mode]=dict(reason=r["limitation"],roots=d["roots"])

if args.output:
    args.output.write_text(json.dumps(dict(analyzer_sha256=fingerprint(tool),source_sha256=fingerprint(source),
        replay_sha256=fingerprint(native),cases=records,unsupported_address=unsupported,dangling_address=dangling,weak_escape=escape),indent=2)+"\n",encoding="utf-8")
print(f"{len(records)} native lifetimes, {sum(map(len,expected.values()))} checkpoints in both modes, alias cutoff passed")
