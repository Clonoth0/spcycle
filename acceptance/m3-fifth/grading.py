"""Shared byte-level patch grammar and scoring. No compiler or analyzer imports."""
import hashlib
import json
import re
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
INPUT = HERE / "inputs"


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def digest(path):
    return sha(path.read_bytes())


def read(path):
    return json.loads(path.read_bytes())


def inventory(folder):
    return {p.relative_to(folder).as_posix(): digest(p)
            for p in sorted(folder.rglob("*")) if p.is_file()}


def registration():
    files = [HERE / n for n in ("freeze.json", "frozen-linux.zip", "registry.json",
                                "experiment.py", "grading.py", "audit.py")]
    files.extend([ROOT / "cegis_replay.py", *sorted(INPUT.iterdir())])
    return {p.relative_to(ROOT).as_posix(): digest(p) for p in files}


def classify(d):
    if (d.get("analysis_status") != "complete" or not d["boundary_reached"]
            or d.get("degradations") or d.get("cutoffs")):
        return "unknown"
    if not d["diagnostics"]:
        return "clear"
    if any(g["ownership"] == "retained" and not g["roots"] for g in d["diagnostics"]):
        return "cycle"
    return "unknown"


def weak_edit(src, fields):
    """Only declarations with a unique, explicitly permitted spelling can change."""
    for key in fields:
        owner, field = key.split("::")
        record, = re.findall(rb"struct " + owner.encode() + rb"\s*\{([^{}]*)", src)
        decl, = re.findall(rb"std::shared_ptr<\w+> " + field.encode() + rb";", record)
        require(src.count(decl) == 1, key)
        src = src.replace(decl, decl.replace(b"shared_ptr", b"weak_ptr"))
        if key == "Task::worker":
            require(src.count(b"auto receiver = waiting->worker;") == 1, key)
            src = src.replace(b"auto receiver = waiting->worker;", b"auto receiver = waiting->worker.lock();")
    return src


def apply(src, case, candidate):
    if case["repair_mode"] == "exit-reset":
        edit, = candidate["edits"]
        at = edit["byte_offset"]
        require(Path(edit["file"]).name == case["source"] and edit["old"] == ""
                and edit["before"] == "}" and src[at:at+1] == b"}", edit)
        require(re.fullmatch(r"(?:if \((\w+)\) \1->\w+\.reset\(\); )+", edit["new"]), edit)
        return src[:at] + edit["new"].encode() + src[at:]
    trace = candidate["cegis"]
    last = trace["iterations"][-1]
    require(trace["selected"] and trace["selected"] == last["selected"], trace["status"])
    return weak_edit(src, last["fields"])


def counts(rows):
    pos = [r for r in rows if r["positive"]]
    neg = [r for r in rows if not r["positive"]]
    return dict(positive=len(pos), negative=len(neg),
                tp=sum(r["detection"] == "cycle" for r in pos),
                tn=sum(r["detection"] == "clear" for r in neg),
                fp=sum(r["detection"] == "cycle" for r in neg),
                fn=sum(r["detection"] == "clear" for r in pos),
                unknown=sum(r["detection"] == "unknown" for r in rows),
                repaired=sum(r["actual_repair"] for r in pos))


def gates(t):
    return dict(detection=t["tp"] * 10 >= 7 * t["positive"],
                repair=t["repaired"] * 10 >= 7 * t["positive"],
                false_alarms=t["fp"] == 0)
