"""Independent Clang ASan-integrated LeakSanitizer check of the same source files."""
from pathlib import Path
import json, tempfile, subprocess, os, sys
base=Path(sys.argv[1])
rows=json.loads((base/"comparison.json").read_bytes())
with tempfile.TemporaryDirectory() as tmp:
    exe=Path(tmp)/"probe"
    for row in rows:
        src=base/(row["case"]+".cpp")
        subprocess.run(["clang++","-O0","-std=c++17","-g","-no-pie","-fsanitize=address",src,"-o",exe],check=True)
        flags=dict(os.environ,ASAN_OPTIONS="detect_leaks=1",LSAN_OPTIONS="exitcode=23")
        row["clang_lsan"]=[]
        for bit in (0,1):
            test=subprocess.run([exe,*(["yes"] if bit else [])],env=flags,capture_output=True,text=True)
            found="LeakSanitizer: detected memory leaks" in test.stderr
            assert test.returncode==(23 if found else 0),test.stderr
            row["clang_lsan"].append(dict(exit=test.returncode,detected=found,stderr=test.stderr))
        print(row["case"], [b["detected"] for b in row["clang_lsan"]],flush=True)
with (base/"clang-lsan.json").open("x") as f: json.dump(rows,f,indent=2)
