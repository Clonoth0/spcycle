"""Check that field-held addresses update the correct live SSA cell."""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

tool = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    src = root / "borrow.cpp"
    body = """
    int x=0, y=0;
    auto h=std::make_shared<Holder>();
    h->p=&x;
    ++*h->p;
    h->p=&y;
    *h->p=4;
    ++*h->p;
"""
    src.write_text("#include <memory>\nstruct Holder { int* p; std::shared_ptr<Holder> self; };\n"
                   + "void reached() {" + body + "if(x==1 && y==5) h->self=h;}\n"
                   + "void impossible() {" + body + "if(x==5 || y==1) h->self=h;}\n"
                   + "void expired() {auto h=std::make_shared<Holder>();"
                     "{int x=0; h->p=&x;} ++*h->p;}\n"
                   + "void cleared() {int x=0; auto h=std::make_shared<Holder>();"
                     "h->p=&x; h->p=nullptr; ++*h->p;}\n")
    (root/"compile_commands.json").write_text(json.dumps([dict(directory=temp, file=str(src),
        arguments=[shutil.which("g++") or "clang++", "-std=c++17", "-c", str(src)])]))
    for entry in ("reached", "impossible", "expired", "cleared"):
        cmd = [tool, "-p", root, "--constraint-engine", "smt", "--format", "json", "--entry", entry, src]
        report = json.loads(subprocess.check_output(cmd, timeout=60))
        if entry in ("expired", "cleared"):
            assert report["analysis_status"] == "inconclusive" and "expired scalar borrow" in (report["limitation"] or ""), (entry, report)
        else:
            assert report["analysis_status"] == "complete", (entry, report)
            retained = any(d["ownership"] == "retained" for d in report["diagnostics"])
            assert retained == (entry == "reached"), (entry, report)
