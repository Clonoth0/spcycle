"""Offline integrity and metric checks for the archived fourth M3 experiment."""
import hashlib
from pathlib import Path
import zipfile

from experiment import HERE, ROOT, check, grader


def audit():
    read = grader.read
    digest = grader.digest
    seal = read(HERE / "freeze.json")
    reg = read(HERE / "registration.json")
    truth = read(HERE / "truth.json")
    scores = read(HERE / "scores.json")
    registry = read(HERE / "registry.json")
    with zipfile.ZipFile(HERE / "frozen-linux.zip") as archive:
        for name, expected in seal["source"].items():
            check(hashlib.sha256(archive.read("project/" + name)).hexdigest() == expected, name)
        check(hashlib.sha256(archive.read("spcycle")).hexdigest() == seal["binary"] == scores["binary"],
              "wrong executable")
    for name, expected in reg["files"].items():
        check(digest(ROOT / name) == expected, name)
    check(seal["utc"] < reg["utc"] < truth["utc"] < scores["utc"], "phase order")
    check(digest(HERE / "registration.json") == truth["registration"] == scores["registration"], "registration")
    check(digest(HERE / "truth.json") == scores["truth"], "truth")

    cases = registry["cases"]
    rows = scores["rows"]
    check([c["id"] for c in cases] == [r["id"] for r in rows] and len(set(truth["native"])) == len(cases),
          "case order or count")
    for case, row in zip(cases, rows):
        key = case["id"]
        check(case["positive"] == row["positive"] and case["family"] == row["family"], key)
        check(case["expected_original"] == truth["native"][key], key)
        check(case["required_after_edit"] == truth["native"][key][:-3] + [0, 0, 2], key)
        raw = HERE / "diagnostics" / key
        original = read(raw / "default.json")
        check(original["entry"] == "main" and grader.classify(original) == row["detection"], key)
        selected = False
        repaired = False
        if row["detection"] == "cycle":
            patch = read(raw / "candidate.json")
            selected = patch["status"] == "VERIFIED_WITHIN_BOUNDS"
            if selected:
                source = case["family"] + ".cpp"
                code = (HERE / "inputs" / source).read_bytes()
                check(patch["edits"] and patch["entry"] == "exercise", key)
                for edit in sorted(patch["edits"], key=lambda e: -e["byte_offset"]):
                    offset = edit["byte_offset"]
                    check(not edit["old"] and code[offset:offset + 1] == b"}", key)
                    code = code[:offset] + edit["new"].encode() + code[offset:]
                check(code == (raw / source).read_bytes(), key)
                post = read(raw / "post.json")
                check(post["entry"] == "main" and grader.classify(post) == row["post"], key)
                repaired = (case["positive"] and row["post"] == "clear" and
                            row.get("patched_native") == case["required_after_edit"])
        check(row["repair_selected"] == selected and row["actual_repair"] == repaired, key)
    for group, metrics in scores["groups"].items():
        subset = [r for r in rows if group == "all" or r["family"] == group]
        check(grader.counts(subset) == metrics, group)
    total = grader.counts(rows)
    gates = {k: 100 * total[k] >= registry["threshold_percent"] * total["positives"]
             for k in ("hits", "actual_repairs")}
    gates["negative_controls"] = total["confirmed_clear"] == total["negatives"]
    check(gates == scores["gates"], "gate mismatch")
    print(total, gates)


if __name__ == "__main__":
    audit()
