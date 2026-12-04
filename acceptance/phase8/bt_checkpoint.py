"""Check the native observation before the probe releases its intentionally retained cycle."""
import json
import subprocess
import tarfile
import tempfile
from pathlib import Path

from injections import ARCH, HERE, ROOT, TOOL, REGISTRY, sha, PINS


def main():
    archive = ROOT/"build-acceptance"/ARCH["bt"]
    source = (HERE/"bt_injection_probe.cpp").read_text()
    lines = source.splitlines()
    parent = lines.index("    auto parent=Board::create();")+1
    child = lines.index("    auto child=Board::create(parent);")+1
    boundary = lines.index("    parent.reset();")+1
    assert sha(archive)==PINS["bt"]
    original = (HERE/"compile_commands-bt.json").read_text()
    frozen = json.loads((HERE/"injections-bt.json").read_text())
    assert sha(TOOL)==frozen["tool"]
    edits = next(r[-1] for r in REGISTRY if r[1]=="cycle_release")
    outcomes = []
    with tempfile.TemporaryDirectory(prefix="phase8-release-") as tmp:
        base = Path(tmp)
        # Take the probe's own build directory as the database relocation base.
        old_root = Path(frozen["compile_command"]["directory"]).parent
        database = original.replace(str(old_root),str(base))
        (base/"build").mkdir()
        (base/"build/compile_commands.json").write_text(database)
        with tarfile.open(archive) as a:
            a.extractall(base,filter="data")
        src = base/"BehaviorTree.CPP-4.6.2"
        probe = src/"final_probe.cpp"
        probe.write_text(source)
        rules=base/"release.rules"
        rules.write_text(f"parent_release cycle_release release_by {parent} after:{boundary}\n"
                         f"child_release cycle_release release_by {child} after:{boundary}\n")
        for variant in ("upstream","strong_parent"):
            if variant=="strong_parent":
                for p,before,after,count in edits:
                    path=src/p
                    text=path.read_text()
                    assert text.count(before)==count
                    path.write_text(text.replace(before,after))
            cmd=[TOOL,"-p",base/"build","--entry","cycle_release","--format","json",
                 "--constraint-engine","smt","--repair","maxsmt-cegis","--boundary-line",str(boundary),
                 "--contracts",rules,probe]
            result=json.loads(subprocess.check_output(cmd,timeout=90))
            outcomes.append(dict(variant=variant,declared_expectation="satisfied" if variant=="upstream" else "confirmed",
                                 native_parent_released=frozen["runs"][0]["original" if variant=="upstream" else "variant"],
                                 report=result))
    (HERE/"bt-checkpoint.json").write_text(json.dumps(dict(boundary=boundary,rules=rules.name,
                allocation_lines=[parent,child],runs=outcomes),indent=2)+"\n")
    for row in outcomes:
        d=row["report"]
        print(row["variant"],[(r["id"],r["verdict"]) for r in d["recovery_contracts"]],d["cegis"]["status"])


if __name__=="__main__":
    main()
