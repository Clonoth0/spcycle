"""Independently check frozen proposals, native outcomes, SMT dumps and regression identities."""
import gzip
import hashlib
import json
import shutil
import subprocess

from freeze import HERE, ROOT, INPUT, WORK, verify, write


def load(path):
    return json.loads(path.read_text(encoding="utf8"))


def field_mask(report, selected):
    fields = {f["field_id"]: f["field"] for f in report["joint_repair"]["fields"]}
    return sum(1 << "abc".index(fields[key].split("::")[-1]) for key in selected)


def check_paths(tasks):
    # Batch all domain inputs per entry. Each invocation starts with clean weak probes.
    results = []
    for mask in sorted({t["mask"] for t in tasks}):
        entries = sorted({t["entry"] for t in tasks if t["mask"] == mask})
        driver = WORK / f"audit-path-{mask}.cpp"
        exe = driver.with_suffix(".exe")
        driver.write_text('#define main original_dispatch\n#include "paths.cpp"\n#undef main\n'
            'int main(int argc,char** argv){if(argc!=2)return 2;std::string name=argv[1];\n'
            'for(int x=0;x<8;++x)for(int y=0;y<8;++y){ probes.clear();snapshot=0;\n' +
            ''.join(f'if(name=="{e}") {e}(x,y); else\n' for e in entries) +
            'return 3; if(live()){std::cerr<<x<<" "<<y;return 4;}}return 0;}\n', encoding="utf8")
        subprocess.run([shutil.which("g++"), "-std=c++17", "-O1", "-DNATIVE", f"-DMASK={mask}",
                        "-I", INPUT, driver, "-o", exe], check=True, timeout=120)
        for entry in entries:
            proc = subprocess.run([exe, entry], capture_output=True, text=True, timeout=15)
            results.append(dict(entry=entry, mask=mask, domain=64, ok=proc.returncode == 0,
                                failure=proc.stderr))
    return results


def main():
    manifest = verify()
    truth = {t["entry"]: t for t in load(INPUT/"truth.json")}
    with gzip.open(HERE/"functional.jsonl.gz", "rt", encoding="utf8") as f:
        reports = {(r["entry"], r["mode"]): r["report"] for r in map(json.loads, f) if not r.get("checkpoint")}
    paths, repairs, first = [], [], []
    for (entry, mode), report in reports.items():
        t = truth[entry]
        if mode == "B3" and t["suite"] == "repairs":
            a = report["joint_repair"]["selected"]
            b = reports[entry, "B4"]["repair_verification"]["selected"]
            c = reports[entry, "B5"]["cegis"]["iterations"][0]["selected"]
            first.append(dict(entry=entry, b3=a, b4=b, b5=c, equal=a == b == c))
        if mode not in ("B4", "B5"):
            continue
        v = report["cegis" if mode == "B5" else "repair_verification"]
        if v["status"] != "VERIFIED_WITHIN_BOUNDS":
            continue
        mask = field_mask(report, v["selected"])
        row = dict(entry=entry, mode=mode, mask=mask)
        if t["suite"] == "paths":
            paths.append(row)
        elif t["suite"] == "repairs":
            oracle = t["oracle"][str(mask)]
            row.update(safe=oracle["feasible"], release=all(end==0 for _,end in oracle["observations"]),
                       live=all(bool(before & (1<<t["target"])) for before,_ in oracle["observations"]),
                       cost=oracle["cost"], minimum=t["best"], optimal=oracle["cost"]==t["best"])
            repairs.append(row)
    controls = [dict(entry=t["entry"], mask=1) for t in truth.values()
                if t["suite"]=="paths" and t["positive"]]
    replay = check_paths(paths + controls)
    queries = []
    for path in sorted((HERE/"queries").rglob("*.smt2")):
        expected = path.read_text().splitlines()[0].split()[-1]
        actual = subprocess.check_output([ROOT/"build/z3-sdk/bin/z3.exe", path],
                                         text=True, timeout=20).strip()
        queries.append(dict(path=path.relative_to(HERE).as_posix(), expected=expected, actual=actual,
                            sha256=hashlib.sha256(path.read_bytes()).hexdigest(), ok=expected==actual))
    regressions = {}
    for mode in ("interval", "smt"):
        old = load(HERE.parent/f"phase7-{mode}.json")
        new = load(HERE/f"original47-{mode}.json")
        left = {r["entry"]:r for r in old["runs"]}
        differences = [r["entry"] for r in new["runs"] if
                       any(left[r["entry"]][k]!=r[k] for k in ("verdict","reason","truth","limits","suite"))]
        same_ids = sorted(left)==sorted(r["entry"] for r in new["runs"])
        regressions[mode] = dict(differences=differences, same_47=same_ids and len(left)==47,
                                 same_compilation=old["compile_commands"]==new["compile_commands"],
                                 same_inputs=old["input_sha256"]==new["input_sha256"],
                                 current_tool=new["analyzer_sha256"]==manifest["files"]["build/spcycle.exe"])
    result = dict(first=first, repair_tasks=repairs, verified_path_selections=paths,
                  path_positive_controls=controls, path_replays=replay, queries=queries, original=regressions)
    write(HERE/"audit.json", result)
    assert all(r["equal"] for r in first) and all(r["safe"] and r["optimal"] for r in repairs if r["mode"]=="B5")
    assert all(r["safe"] for r in repairs) and all(r["ok"] for r in replay+queries)
    assert all(not r["differences"] and all(v for k,v in r.items() if k!="differences") for r in regressions.values())
    print("Independent checks passed", len(first), len(repairs), len(replay), len(queries))


if __name__=="__main__":
    main()
