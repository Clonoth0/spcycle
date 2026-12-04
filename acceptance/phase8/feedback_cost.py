"""Post-hoc timing on a first-choice success, a native rejection with an alternative, and finite UNSAT."""
import json
import statistics
from collections import defaultdict
from experiment import execute, classify
from freeze import HERE, INPUT, verify, write


def main():
    manifest=verify()
    cases={r["entry"]:r for r in json.loads((INPUT/"truth.json").read_text(encoding="utf8"))}
    modes=["B3","B4","B5"]
    rows=[]
    for rep in range(6):
        for entry in ("edit_00_0","edit_00_1","edit_02_0"):
            for mode in modes[rep%3:]+modes[:rep%3]:
                raw=execute(manifest,cases[entry],mode,manifest["defaults"])
                row=classify(cases[entry],mode,raw)
                assert row["execution"]=="ok"
                rows.append(dict(rep=rep, **row))
    groups=defaultdict(list)
    for r in rows:
        if r["rep"]:
            groups[r["entry"],r["mode"]].append(r)
    summary=[]
    for (entry,mode),data in groups.items():
        statuses={r["repair"] for r in data}
        assert len(statuses)==1
        summary.append(dict(entry=entry,mode=mode,repair=statuses.pop(),runs=len(data),
                            median_wall_ms=statistics.median(r["wall_ms"] for r in data),
                            candidates=statistics.median(r["candidates"] for r in data),
                            verifications=statistics.median(r["verifications"] for r in data)))
    write(HERE/"feedback-cost.json",dict(rows=rows,summary=summary))


if __name__=="__main__":
    main()
