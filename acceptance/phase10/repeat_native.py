"""Repeat the three spdlog controls, retaining every observation including process failures."""
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BASE = HERE.parent / "phase8"
sys.path.insert(0, str(BASE))
from injections import ARCH, PINS, REGISTRY, probe_spd, readrun, sha


def main():
    baseline = json.loads((BASE / "injections-spd.json").read_text())
    archive = ROOT / "build-acceptance" / ARCH["spd"]
    assert sha(archive) == PINS["spd"]
    db = BASE / "compile_commands-spd.json"
    assert sha(db) == baseline["database_sha256"]
    cases = [("original", [])] + [(r[1], r[-1]) for r in REGISTRY if r[1] in ("pool_owner", "queued_borrow")]
    runs = {}
    with tempfile.TemporaryDirectory(prefix="spdlog-repeat-") as directory:
        work = Path(directory)
        with tarfile.open(archive) as tar:
            tar.extractall(work, filter="data")
        src = work / "spdlog-1.14.1"
        build = work / "build"
        (src / "final_probe.cpp").write_text(probe_spd())
        with (src / "CMakeLists.txt").open("a") as cm:
            cm.write("\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE spdlog::spdlog_header_only)\n")
        readrun(["cmake", "-S", src, "-B", build, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", "-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0", "-DSPDLOG_BUILD_EXAMPLE=OFF"])
        old_work = Path(baseline["compile_command"]["directory"]).parent
        assert (build / "compile_commands.json").read_bytes().replace(bytes(work), bytes(old_work)) == db.read_bytes()
        for case, edits in cases:
            originals = {p: (src / p).read_text() for p, *_ in edits}
            for p, old, new, count in edits:
                file = src / p
                text = file.read_text()
                assert text.count(old) == count
                file.write_text(text.replace(old, new))
            readrun(["cmake", "--build", build, "--target", "final_probe", "--parallel", "4"], timeout=300)
            runs[case] = []
            for _ in range(30):
                try:
                    run = subprocess.run([build / "final_probe"], capture_output=True, text=True, timeout=30, cwd=work)
                    row = dict(exit=run.returncode, stdout=run.stdout, stderr=run.stderr)
                    if run.returncode == 0:
                        row["metrics"] = json.loads(run.stdout)
                except subprocess.TimeoutExpired:
                    row = dict(exit="timeout")
                runs[case].append(row)
            for p, old in originals.items():
                (src / p).write_text(old)
    (HERE / "repeat-native.json").write_text(json.dumps(dict(archive_sha256=sha(archive), database_sha256=sha(db),
        runs=runs), indent=2) + "\n")
    for case, rows in runs.items():
        print(case, sum("metrics" in r for r in rows), "completed of", len(rows))


if __name__ == "__main__":
    main()
