"""Exercise make_shared argument evaluation and ownership initialization through the public CLI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool=Path(sys.argv[1]).resolve()
source='''#include <memory>
#include <utility>
struct Node {
    std::shared_ptr<Node> next;
};
struct Group {
    std::shared_ptr<Node> kept;
    std::weak_ptr<Node> watched;
    int tag;
    Group(int n, std::shared_ptr<Node> owner, const std::shared_ptr<Node>& observer)
        : kept(std::move(owner)), watched(observer), tag(n) {}
};
struct Twice {
    std::shared_ptr<Node> first, second;
    Twice(std::shared_ptr<Node> p): first(std::move(p)), second(p) {}
};
struct Watch {
    std::weak_ptr<Node> seen;
    Watch(const std::shared_ptr<Node>& n): seen(n) {}
};
void copied() {
    auto a=std::make_shared<Node>(); auto b=std::make_shared<Node>();
    auto g=std::make_shared<Group>(7,a,b);
    a.reset();
    b.reset();
    auto p=g->watched.lock();

}
void moved() {
    auto a=std::make_shared<Node>();
    auto g=std::make_shared<Twice>(std::move(a));
    g->first.reset();
}
void aliased() {
    auto a=std::make_shared<Node>();
    auto g=std::make_shared<Group>(7,a,a);
    a.reset();
    auto lock=g->watched.lock();
    g->kept.reset();
}
void weak_only() {
    auto a=std::make_shared<Node>();
    auto w=std::make_shared<Watch>(a);
    a.reset();
}
void const_move() {
    const auto a=std::make_shared<Node>();
    auto g=std::make_shared<Twice>(std::move(a));
    g.reset();
}
struct FromWeak {
    std::weak_ptr<Node> observed;
    FromWeak(std::weak_ptr<Node> n): observed(std::move(n)) {}
};
void converting_move() {
    auto a=std::make_shared<Node>();
    auto g=std::make_shared<FromWeak>(std::move(a));
    g.reset();
}
struct Left {int l;};
struct Right {int r;};
struct Derived: Left,Right {};
struct Adjust {
    std::shared_ptr<Right> field;
    Adjust(std::shared_ptr<Derived> owner): field(owner) {}
};
void adjustment() {auto a=std::make_shared<Derived>(); auto g=std::make_shared<Adjust>(a);}
struct Effect {
    static void retain(std::shared_ptr<Node>);
    Effect(std::shared_ptr<Node> p){retain(p);}
};
void unknown() {auto p=std::make_shared<Node>(); auto q=std::make_shared<Effect>(p);}
struct Ambiguous {Ambiguous(int x){} Ambiguous(long x){}};
void overloaded() {auto a=std::make_shared<Ambiguous>(1);}
'''
with tempfile.TemporaryDirectory() as tmp:
    base=Path(tmp)
    file=base/"construct.cpp"
    file.write_text(source)
    def analyze(entry, mode, *opts):
        return json.loads(subprocess.check_output([tool,"-p",base,"--entry",entry,"--constraint-engine",mode,
                                                   "--format","json",*opts,file],timeout=60))
    def snapshot(entry,stmt,mode):
        line=source.splitlines().index(stmt,source.splitlines().index(next(s for s in source.splitlines() if f" {entry}()" in s)))+1
        r=analyze(entry,mode,"--boundary-line",str(line))
        assert r["analysis_status"]=="complete" and r["boundary_reached"],(entry,standard,mode,r["limitation"])
        b,=[b for b in r["release_boundaries"] if b["event"]=="after" and b["line"]==line]
        return b
    for standard in ("c++17","c++11"):
        (base/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(file),
            arguments=[shutil.which("g++") or "clang++","-std="+standard,"-c",str(file)])]))
        for mode in ("smt","interval"):
            b=snapshot("copied","    b.reset();",mode)
            assert next(o for o in b["objects"] if o["instance"]==2)["ownership"]=="released"
            assert any(e["field"]=="kept" and e["to"]==1 for e in b["strong_edges"])
            assert not any(e["field"]=="watched" for e in b["strong_edges"])
            for entry,last,alive in (("moved","    g->first.reset();",False),("aliased","    g->kept.reset();",True),
                                     ("weak_only","    a.reset();",False),("const_move","    g.reset();",True),
                                     ("converting_move","    g.reset();",True)):
                b=snapshot(entry,last,mode)
                obj,=[o for o in b["objects"] if o["instance"]==1]
                assert (obj["ownership"]!="released")==alive,(entry,b)
            for e in ("unknown","overloaded","adjustment"):
                r=analyze(e,mode)
                assert r["analysis_status"]=="inconclusive" and "constructor" in r["limitation"]
print("Mixed constructor arguments, move/copy, shared/weak fields, aliases, unsupported effects and overloads passed.")

