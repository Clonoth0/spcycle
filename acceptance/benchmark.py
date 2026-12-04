"""Windows acceptance benchmark. Paths: executable, compile DB dir, source, raw JSONL."""
import ctypes
from ctypes import wintypes
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import sys
import time


class MemoryCounters(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD)] + [
        (n, ctypes.c_size_t) for n in (
            "PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage",
            "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage",
            "PagefileUsage", "PeakPagefileUsage")]


def peak_working_set(process):
    counters = MemoryCounters()
    counters.cb = ctypes.sizeof(counters)
    ok = ctypes.windll.psapi.GetProcessMemoryInfo(
        wintypes.HANDLE(int(process._handle)), ctypes.byref(counters), counters.cb)
    if not ok:
        raise ctypes.WinError()
    return counters.PeakWorkingSetSize


def normalize(ring):
    return ",".join(min(ring[i:] + ring[:i] for i in range(len(ring))))


def cycles(report):
    found = {}
    for diag in report["diagnostics"]:
        if diag["ownership"] != "retained":
            continue
        fields = {c["field_id"]: c["field"] for c in diag["candidates"]}
        graph = {}
        for e in diag["edges"]:
            graph.setdefault(e["from"], set()).add((e["to"], fields[e["field_id"]]))
        def visit(start, node, seen, path):
            for to, field in graph[node]:
                if to == start:
                    key = normalize(path + [field])
                    if found.get(key) != "strong":
                        found[key] = diag["confidence"]
                elif to > start and to not in seen:
                    visit(start, to, seen | {to}, path + [field])
        for start in graph:
            visit(start, start, {start}, [])
    return found


def main():
    exe, db, src, destination = map(Path, sys.argv[1:])
    oracle = Path(__file__).with_name("oracle.txt")
    cases = []
    for line in oracle.read_text(encoding="utf-8-sig").splitlines():
        if line and not line.startswith("#"):
            group, entry, *rings = line.split()
            expected = [] if rings == ["-"] else [
                normalize([f if "::" in f else "Node::" + f for f in r.split(",")]) for r in rings]
            cases.append((group, entry, expected))
    meta = {"type": "environment", "platform": platform.platform(),
            "cpu": platform.processor(), "python": platform.python_version(),
            "sha256": {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in (exe, src, oracle, db / "compile_commands.json")}}
    with destination.open("w", encoding="utf-8") as out:
        print(json.dumps(meta), file=out)
        for trial in range(3):
            for group, entry, expected in cases:
                for max_call_depth in [(8,16,32)[(trial + i) % 3] for i in range(3)]:
                    cmd = [str(exe.resolve()), "-p", str(db.resolve()), "--entry", entry,
                           "--max-call-depth", str(max_call_depth), "--format", "json", str(src.resolve())]
                    start = time.perf_counter()
                    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    try:
                        stdout, stderr = p.communicate(timeout=90)
                        status = "ok" if p.returncode == 0 else "error"
                    except subprocess.TimeoutExpired:
                        p.kill()
                        stdout, stderr = p.communicate()
                        status = "timeout"
                    row = dict(group=group, entry=entry, expected=expected, max_call_depth=max_call_depth, trial=trial,
                               seconds=time.perf_counter()-start, peak_bytes=peak_working_set(p),
                               status=status, stderr=stderr.decode("utf-8", errors="replace").strip())
                    if status == "ok":
                        report = json.loads(stdout)
                        if report["analysis_status"] != "complete":
                            row["status"] = "inconclusive"
                            row["limitation"] = report["limitation"]
                        elif not report["boundary_reached"]:
                            row["status"] = "no_exit"
                        row.update(observed=cycles(report), objects=report["objects"],
                                   peak_depth=report["peak_call_depth"],
                                   degradations=report.get("degradations", []),
                                   reasons=sorted({s for d in report["diagnostics"] for s in d["uncertainty"]}))
                    print(json.dumps(row), file=out, flush=True)


if __name__ == "__main__":
    main()
