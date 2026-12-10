"""Count frozen M3 outcomes with explicit denominators."""
import json
from pathlib import Path

here=Path(__file__).resolve().parent
registry=json.loads((here/"registry.json").read_text())["cases"]
rows=json.loads((here/"scores.json").read_text())["rows"]
assert [r["id"] for r in rows]==[c["id"] for c in registry]
def counts(group):
    positives=[r for r in group if r["positive"]]
    negatives=[r for r in group if not r["positive"]]
    return dict(positives=len(positives),negatives=len(negatives),
                hits=sum(r["detection"]=="cycle" for r in positives),
                native_repairs=sum(r["repair"] for r in positives),
                false_positives=sum(r["detection"]=="cycle" for r in negatives),
                false_negatives=sum(r["detection"]=="clear" for r in positives),
                confirmed_clear=sum(r["detection"]=="clear" for r in negatives),
                unknown_positive=sum(r["detection"]=="unknown" for r in positives),
                unknown_negative=sum(r["detection"]=="unknown" for r in negatives))
by_family={f:counts([r for c,r in zip(registry,rows) if c["family"]==f])
           for f in sorted({c["family"] for c in registry})}
print(json.dumps(dict(all=counts(rows),by_family=by_family),indent=2))
