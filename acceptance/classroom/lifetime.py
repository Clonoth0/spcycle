"""Compare the two required_live repairs under Clang ASan + leak detection."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(__file__).resolve().parents[2] / "tests/variant_cases.cpp"
# Keep the original function, checkpoint and weak observers. Do not run the
# general test harness, whose final cleanup intentionally breaks any cycle.
prefix = source.read_text().split("int guard_observer(", 1)[0]
if prefix.count("int required_live(") != 1 or prefix.count("std::shared_ptr<Node> b;") != 1:
    raise ValueError("Unexpected variant_cases.cpp layout")
driver = """
int main(int argc, char**) {
    int value = required_live(argc > 1);
    std::cout << value << " " << observed_alive << " " << destroyed << std::endl;
    probes.clear();
}
"""
report = dict(prefix_sha256=hashlib.sha256(prefix.encode()).hexdigest(),
              compiler=subprocess.check_output(["clang++","--version"],text=True).splitlines()[0], rows=[])
env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1", LSAN_OPTIONS="exitcode=23")
with tempfile.TemporaryDirectory() as tmp:
    code, exe = Path(tmp)/"probe.cpp", Path(tmp)/"probe"
    for edit in ("original", "a", "b"):
        body = prefix.replace("std::shared_ptr<Node> b;", "std::weak_ptr<Node> b;") if edit=="b" else prefix
        code.write_text(body+driver)
        subprocess.run(["clang++","-std=c++17","-O0","-g","-no-pie","-fsanitize=address",
                        "-DNATIVE_REPLAY", *(["-DWEAK_A"] if edit=="a" else []),
                        code,"-o",exe],check=True,timeout=60)
        for drop in (False,True):
            r = subprocess.run([exe,*(["yes"] if drop else [])],capture_output=True,text=True,env=env,timeout=15)
            found = "LeakSanitizer: detected memory leaks" in r.stderr
            if r.returncode != (23 if found else 0):
                raise RuntimeError(r.stderr)
            value, live, destroyed = map(int,r.stdout.split())
            row = dict(edit=edit,drop=drop,value=value,live=live,destroyed=destroyed,leak=found,exit=r.returncode)
            print(row,flush=True)
            report["rows"].append(dict(row,stderr=r.stderr))
with Path(sys.argv[1]).open("x") as f:
    json.dump(report,f,indent=2)
