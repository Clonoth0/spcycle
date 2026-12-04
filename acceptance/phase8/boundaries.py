"""Replay positive boundary snapshots and check explicit per-object deadlines on the sealed lifetime cases."""
import gzip
import json
import shutil
import subprocess
from functools import lru_cache

from freeze import HERE, INPUT, ROOT, WORK, native, verify, write


def checkpoint_probe():
    # Sample the same strong arcs as the existing exit probe, at checkpoint() as well.
    source = (INPUT/"lifetime.cpp").read_text(encoding="utf8")
    arcs = source.split("unsigned retained=live(), arcs=0;")[1].split("std::cout")[0]
    source = source.replace("unsigned snapshot;", "unsigned snapshot, checkpoint_arcs;")
    source = source.replace("snapshot=live();", "snapshot=live(); unsigned arcs=0;"+arcs+"checkpoint_arcs=arcs;")
    source = source.replace('<<retained<<" "<<arcs', '<<retained<<" "<<checkpoint_arcs')
    driver = WORK/"checkpoint-audit.cpp"
    driver.write_text(source, encoding="utf8")
    exe = driver.with_suffix(".exe")
    subprocess.run([shutil.which("g++"), "-std=c++17", "-O1", "-DNATIVE", "-DMASK=0",
                    driver, "-o", exe], check=True, timeout=120)
    return exe


def main():
    verify()
    cases = {r["entry"]:r for r in json.loads((INPUT/"truth.json").read_text(encoding="utf8"))}
    raw = gzip.open(HERE/"functional.jsonl.gz", "rt", encoding="utf8")
    exe = checkpoint_probe()
    mid, deadlines, explicit = [], [], []
    run = lru_cache(None)(native)
    with raw:
        for rec in map(json.loads, raw):
            entry, mode, report = rec["entry"], rec["mode"], rec["report"]
            checkpoint = rec.get("checkpoint", False)
            if checkpoint:
                alive, _, arcs = map(int,subprocess.check_output([exe, entry, "0"], text=True, timeout=8).split())
                for diag in report.get("diagnostics", []):
                    ids = {o["id"]:o["instance"] for o in diag["objects"]}
                    edges = [(ids[e["from"]], ids[e["to"]]) for e in diag["edges"]]
                    ok = (all(alive & (1<<(i-1)) for i in ids.values()) and
                          all(arcs & (1<<(4*(a-1)+b-1)) for a,b in edges))
                    mid.append(dict(entry=entry, mode=mode, ownership=diag["ownership"], edges=edges,
                                    ids=list(ids.values()), alive=alive, arcs=arcs, ok=ok))
            for b in report.get("release_boundaries", []):
                witness = b["witness"]
                for check in b["checks"]:
                    ids = check["live_at_deadline"]
                    if not ids:
                        continue
                    assert b["event"]=="exit"
                    before, end = run(entry, cases[entry]["suite"], 0,
                                      int(witness.get("x",witness.get("drop",0))), int(witness.get("y",0)))
                    expected = sum(1<<(i-1) for i in ids)
                    deadlines.append(dict(entry=entry, mode=mode, checkpoint_run=checkpoint, witness=witness,
                                          contract=check["id"], instances=ids, native_exit=end, ok=end&expected==expected))
    source = INPUT/"lifetime.cpp"
    lines = source.read_text(encoding="utf8").splitlines()
    rules = []
    for t in cases.values():
        if t["suite"]=="lifetime":
            start = lines.index("void "+t["entry"]+"(){")
            for index in (0,1):
                alloc = start+2+index
                assert "make_shared" in lines[alloc-1]
                rules.append(f'{t["entry"]}_{index} {t["entry"]} release_by {alloc} exit')
    rules_path = WORK/"lifetime-deadlines.rules"
    rules_path.write_text("\n".join(rules)+"\n")
    for t in cases.values():
        if t["suite"]!="lifetime":
            continue
        entry = t["entry"]
        report = json.loads(subprocess.check_output([ROOT/"build/spcycle.exe","-p",INPUT,"--entry",entry,
                    "--constraint-engine","smt","--format","json","--contracts",rules_path,source], timeout=90))
        for rule in report["recovery_contracts"]:
            index = int(rule["id"].rsplit("_",1)[1])
            expected = "confirmed" if t["exit_bits"] & (1<<index) else "satisfied"
            explicit.append(dict(entry=entry,rule=rule,expected=expected,ok=rule["verdict"]==expected))
    result = dict(checkpoint_diagnostics=mid, positive_exit_observations=deadlines,
                  explicit_deadlines=explicit, rules=rules)
    write(HERE/"boundary-audit.json", result)
    assert len(explicit)==72 and all(r["ok"] for r in mid+deadlines+explicit)
    print("Checked checkpoint graphs, exit observations and explicit deadlines:", len(mid),len(deadlines),len(explicit))


if __name__=="__main__":
    main()
