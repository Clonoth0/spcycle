"""Frontend regression through a real two-file TU and public CLI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    header = directory / "model.hpp"
    header.write_text("""
#include <memory>
struct Board {
    using Ptr = std::shared_ptr<Board>;
    Ptr parent, child;
    Board(Ptr p) : parent(p) {}
    static Ptr build(Ptr p = {}) { return Ptr(new Board(p)); }
};
struct Effect {
    using Ptr = std::shared_ptr<Effect>;
    Effect(Ptr p, int side_effect) {}
    static int retain(Ptr);
    static Ptr build(Ptr p) { return Ptr(new Effect(p, retain(p))); }
};
struct Weak {
    using Ptr = std::shared_ptr<Weak>;
    Ptr child;
    std::weak_ptr<Weak> parent;
    Weak(Ptr p) : parent(p) {}
    static Ptr build(Ptr p = {}) { return Ptr(new Weak(p)); }
};
""")
    src = directory / "cases.cpp"
    src.write_text("""
#include "model.hpp"
struct Tag {};
struct Background { Background(); void touch(); };
int unrelated() { Background context; context.touch(); return 0; }
void attach(int n, Board::Ptr& slot, const Tag& tag, const Board::Ptr& value) { slot = value; }
void test(const Tag& tag) {
    auto a = Board::build();
    auto b = Board::build(a);
    for(int i=5; i<=5; ++i) attach(i, a->child, tag, b);
}
void skipped(const Tag& tag) {
    auto a = Board::build();
    auto b = Board::build(a);
    for(int i=6; i<=5; ++i) attach(i, a->child, tag, b);
}
void weak() {
    auto a = Weak::build();
    auto b = Weak::build(a);
    a->child = b;
}
void several() {
    for(int i=0; i<=1; ++i) { auto a = Board::build(); a->child = a; }
}
void hidden_effect() { auto obj = Effect::build(nullptr); }
void unsafe_loop() { for (int i=0; i<=1; ++i) { --i; } }
void overflow() { for (int i=2147483647; i<=2147483647; ++i) {} }
""")
    db = [dict(directory=tmp, file=str(src), arguments=[shutil.which("g++") or "clang++",
                                                        "-std=c++17", "-c", str(src)])]
    (directory / "compile_commands.json").write_text(json.dumps(db))
    def analyze(entry, error=None):
        p = subprocess.run([str(tool), "-p",tmp,"--format","json","--entry", entry,str(src)],capture_output=True,text=True)
        if error:
            assert p.returncode == 0, (entry,p.stderr)
            data = json.loads(p.stdout)
            assert data["analysis_status"] == "inconclusive" and error in data["limitation"], data
            return
        assert p.returncode == 0, (entry,p.stderr)
        data = json.loads(p.stdout)
        assert data["boundary_reached"]
        return data
    d, = analyze("test")["diagnostics"]
    assert {c["field"] for c in d["candidates"]} == {"Board::parent","Board::child"}
    assert all(Path(o["allocation"]["file"]).samefile(header) for o in d["objects"])
    assert any(Path(e["write"]["file"]).samefile(header) for e in d["edges"])
    assert len(d["objects"]) == 2
    assert not analyze("skipped")["diagnostics"]
    assert not analyze("weak")["diagnostics"]
    repeated = analyze("several")
    assert repeated["objects"] == 2 and len(repeated["diagnostics"]) == 2
    assert all(d["confidence"] == "strong" for d in repeated["diagnostics"])
    limited = analyze("unrelated")
    assert limited["degradations"] and not limited["diagnostics"]
    analyze("unsafe_loop","induction variable")
    analyze("overflow","overflow")
    analyze("hidden_effect","forwarded directly")
    # Generate a large query independently of the entry deadline. The loop
    # has cheap queries but enough iterations to exercise the entry deadline.
    names = [f"v{i}" for i in range(180)]
    params = ", ".join("bool " + name for name in names)
    guard = " || ".join(names)
    src.write_text(f"void slow_query({params}) {{ if ({guard}) return; }}\n"
                   "void long_run() { for (int i=0;i<100000000;++i) {} }\n")
    def timeout_report(entry, *options):
        data = subprocess.check_output([str(tool), "--constraint-engine", "interval", "-p",tmp, "--entry",entry,
                                        "--format","json", *options, str(src)],timeout=15)
        return json.loads(data)
    slow = timeout_report("slow_query", "--solver-timeout-ms","1")
    assert slow["analysis_status"] == "inconclusive" and slow["cutoffs"] == ["solver_timeout"],slow
    long_run = timeout_report("long_run", "--analysis-timeout-s","1",
                              "--max-states","300000000", "--max-loop-iterations","100000000")
    assert long_run["analysis_status"] == "inconclusive" and long_run["cutoffs"] == ["analysis_timeout"],long_run

print("Inclusive loops, mixed parameter binding and header factory summaries passed")


