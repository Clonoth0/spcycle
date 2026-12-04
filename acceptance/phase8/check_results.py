"""Check the final evidence, publish a checksum index, and verify it on subsequent runs."""
import argparse
import gzip
import json
from collections import Counter
import xml.etree.ElementTree as ET

from freeze import HERE, sha, verify, write


def read(name):
    return json.loads((HERE/name).read_text(encoding="utf8"))


def checks():
    freeze = verify()
    truth = read("inputs/truth.json")
    scores = read("scores.json")
    audit = read("audit.json")
    boundary = read("boundary-audit.json")
    timing = read("timing-summary.json")
    stress = read("stress-audit.json")
    assert len(truth)==len({t["entry"] for t in truth})==132
    cases={t["entry"]:t for t in truth}
    stages = {k:Counter(r["cell"] for r in scores["rows"] if r["suite"]=="paths" and r["mode"]==k)
              for k in freeze["configs"]}
    assert all(sum(c.values())==36 for c in stages.values())
    assert all(r["execution"]=="ok" for r in scores["rows"]) and len(scores["rows"])==468
    with gzip.open(HERE/"functional.jsonl.gz","rt",encoding="utf8") as f:
        complete_runs = [json.loads(line)["execution"] for line in f]
    assert len(complete_runs)==540 and set(complete_runs)=={"ok"}
    suite=ET.parse(HERE/"ctest.xml").getroot()
    assert all(suite.get(k)=="0" for k in ("failures","disabled","skipped")) and suite.get("tests")=="17"
    assert all(r["same_47"] and r["same_compilation"] and r["same_inputs"] and r["current_tool"] and
               not r["differences"] for r in audit["original"].values())
    assert len(audit["queries"])==20 and all(q["ok"] for q in audit["queries"])
    assert len(audit["first"])==30 and all(q["equal"] for q in audit["first"])
    fixes = [r for r in audit["repair_tasks"] if r["mode"]=="B5"]
    solvable = sum(t.get("best") is not None for t in truth)
    lifetime=Counter(cases[r["entry"]]["family"] for r in scores["rows"]
                     if r["mode"]=="B2" and r.get("lifetime_match"))
    retained = scores["witnesses"]+[r for r in boundary["checkpoint_diagnostics"] if r["ownership"]=="retained"]
    assert all(r["ok"] for r in retained+boundary["positive_exit_observations"]+boundary["explicit_deadlines"])
    assert all(r["reply"]=="C" for r in scores["rejected"])
    assert len(audit["path_replays"])>=18 and all(r["ok"] for r in audit["path_replays"])
    for mode,s in timing["modes"].items():
        assert s["runs"]==155 and not s["tool_errors"] and not s["watchdogs"]
        if mode in ("B4","B5"):
            verified=sum(r["mode"]==mode and r["status"]=="VERIFIED_WITHIN_BOUNDS" and r["ok"]
                         for r in stress["runs"])
            # The measured panel adds the successful edit_00_0 case to the 30 stress entries.
            assert s["repair_status"]["VERIFIED_WITHIN_BOUNDS"]==(verified+1)*5
    assert all(s["runs"]==30 for levels in timing["grid"].values() for s in levels.values())
    upstream={}
    for proj in ("bt","spd"):
        result=read(f"injections-{proj}.json")
        assert result["tool"]==freeze["files"]["build-acceptance/spcycle-phase8-linux"]
        assert sha(HERE/f"compile_commands-{proj}.json")==result["database_sha256"]
        assert all(r["original"]==r["control_after_restore"] for r in result["runs"])
        assert len(result["runs"])==6 and all(r["reproduced"] for r in result["runs"])
        upstream[proj]=dict(reproduced=len(result["runs"]), verified=sum(r["native_verified_repair"] for r in result["runs"]),
                            positive_diagnostics=sum(any(d.get("ownership")=="retained" for d in r["report"]["diagnostics"])
                                                     for r in result["runs"]))
    assert len(read("feedback-cost.json")["rows"])==54
    checkpoint=read("bt-checkpoint.json")
    assert [r["variant"] for r in checkpoint["runs"]]==["upstream","strong_parent"]
    return dict(paths=stages,lifetime_matches=lifetime,cegis=dict(solvable=solvable,verified=len(fixes),
                safe=sum(r["safe"] for r in fixes),optimal=sum(r["optimal"] for r in fixes)),
                witnessed=len(retained),rejected=len(scores["rejected"]),upstream=upstream)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--record",action="store_true",help="write an index for this particular run")
    args=p.parse_args()
    summary=checks()
    files=list(HERE.glob("*.py"))+list(HERE.glob("*.gz"))+list(HERE.glob("*.json"))
    files += [HERE/n for n in ("ctest.xml","budget-scan.png","性能与预算.md","bt_injection_probe.cpp")]
    files += list((HERE/"queries").rglob("*.smt2"))
    result=dict(formal_summary=summary,sha256={p.relative_to(HERE).as_posix():sha(p)
                for p in sorted(files) if p.name!="results-manifest.json"})
    if args.record:
        write(HERE/"results-manifest.json",result)
    else:
        assert read("results-manifest.json")==result, "evidence or summary differs from the archived run"
    print(json.dumps(summary, ensure_ascii=True))


if __name__=="__main__":
    main()
