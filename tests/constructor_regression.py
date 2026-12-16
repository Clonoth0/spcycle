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
// Isolate the conversion check from rejection of Derived's base classes.
void member_conversion() {std::shared_ptr<Derived> a; auto g=std::make_shared<Adjust>(a);}
struct Effect {
    static void retain(std::shared_ptr<Node>);
    Effect(std::shared_ptr<Node> p){retain(p);}
};
void unknown() {auto p=std::make_shared<Node>(); auto q=std::make_shared<Effect>(p);}
struct Ambiguous {Ambiguous(int x){} Ambiguous(long x){}};
void overloaded() {auto a=std::make_shared<Ambiguous>(1);}

struct Maker {
    Maker() {auto p=std::make_shared<Node>(); p->next=p;}
};
struct Guard {
    std::shared_ptr<Node> n;
    ~Guard() {n->next.reset();}
};
void hidden_cycle() {auto m=std::make_shared<Maker>();}
std::shared_ptr<Maker> make_maker() {return std::make_shared<Maker>();}
void factory_cycle() {auto m=make_maker();}
void hidden_cleanup() {
    auto p=std::make_shared<Node>();
    auto g=std::make_shared<Guard>();
    g->n=p; p->next=p;
}
struct Embedded {Maker member;};
struct Initializer {std::shared_ptr<Node> child=std::make_shared<Node>();};
struct EffectfulInit {std::shared_ptr<Node> child{(hidden_cycle(),nullptr)};};
struct DefaultArg {DefaultArg(int x=(hidden_cycle(),0)) {}};
void embedded() {auto p=std::make_shared<Embedded>();}
void initialized() {auto p=std::make_shared<Initializer>();}
void effectful_init() {auto p=std::make_shared<EffectfulInit>();}
void default_argument() {auto p=std::make_shared<DefaultArg>();}
struct Safe {
    Safe()=default;
    ~Safe()=default;
    int count=0;
    std::shared_ptr<Safe> next;
};
struct Empty {Empty() {} Safe member;};
struct Braced {
    int count{0};
    std::weak_ptr<Braced> observer{};
    std::shared_ptr<Braced> unused=nullptr;
    std::shared_ptr<Braced> next{};
};
void braced_cycle() {auto p=std::make_shared<Braced>(); p->next=p;}
void safe_cycle() {auto p=std::make_shared<Safe>(); p->next=p;}
void safe_cleanup() {auto p=std::make_shared<Safe>(); p->next=p; p->next.reset();}
void safe_empty() {auto p=std::make_shared<Empty>();}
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
            for e in ("unknown","overloaded"):
                r=analyze(e,mode)
                assert r["analysis_status"]=="inconclusive" and "constructor" in r["limitation"]
            for e,reason in (("hidden_cycle","constructor"),("factory_cycle","constructor"),
                             ("adjustment","base class"),("member_conversion","member pointer conversion"),
                             ("hidden_cleanup","destructor"),("embedded","constructor"),
                             ("effectful_init","member initializer"),
                             ("initialized","member initializer"),("default_argument","constructor")):
                r=analyze(e,mode)
                # C++11 may expose an extra copy of the factory return before
                # resolution. That expression is already conservatively rejected.
                factory_copy=(standard=="c++11" and e=="factory_cycle" and
                              (r["limitation"] or "").startswith("unsupported pointer expression"))
                assert r["analysis_status"]=="inconclusive" and (factory_copy or reason in r["limitation"]), (e,standard,mode,r)
                assert not r["diagnostics"], (e,standard,mode,r)
            for e,count in (("safe_cycle",1),("safe_cleanup",0),("safe_empty",0),("braced_cycle",1)):
                r=analyze(e,mode)
                assert r["analysis_status"]=="complete" and len(r["diagnostics"])==count, (e,standard,mode,r)
print("Mixed constructor arguments, move/copy, shared/weak fields, aliases, unsupported effects and overloads passed.")

