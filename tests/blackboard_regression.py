"""Regression for BehaviorTree.CPP ownership summaries through the CLI."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    h = root / "blackboard.h"
    header = """
#pragma once
#include <memory>
#include <string>
namespace BT {
struct Blackboard {
    using Ptr=std::shared_ptr<Blackboard>;
    PARENT parent_bb_;
    Blackboard(Ptr parent): parent_bb_(parent) {}
    static Ptr create(Ptr parent={}) { return Ptr(new Blackboard(parent)); }
    template<class T> void set(const std::string&,const T&);
    template<class T> T get(const std::string&) const;
    template<class T> bool get(const std::string&,T&) const;
    Blackboard* rootBlackboard();
    void unset(const std::string&);
};
struct Tree { Blackboard::Ptr rootBlackboard(); };
struct BehaviorTreeFactory { Tree createTree(const std::string&, Blackboard::Ptr p=Blackboard::create()); };
}
"""
    src = root / "case.cpp"
    src.write_text("""
#include "blackboard.h"
using BT::Blackboard;
void retained() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    p->set("child",c);
}
void removed() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    p->set("child",c);
    p->unset("child");
}
void separate_keys() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    auto other=Blackboard::create();
    p->set("child",c);
    other->set("child",c);
    other->unset("child");
    p->unset("unused");
}
void missing_out() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    p->get("missing",c);
    c->set("self",c);
}
void dynamic_key(const std::string& key) {
    auto p=Blackboard::create();
    p->set(key,p);
}
void overwritten() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    auto replacement=Blackboard::create();
    p->set("child",c);
    p->set("child",replacement);
}
void recovered() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    p->set("child",c);
    p->set("other",p);
    c.reset();
    auto r=p->get<Blackboard::Ptr>("child");
    p->unset("child");
    p->unset("other");
    r->set("again",p);
    p->set("back",r);
}
void tree_owner(BT::BehaviorTreeFactory& f) {
    auto p=Blackboard::create();
    {
        auto tree=f.createTree("main",p);
        p.reset();
    }
}
void moved(BT::BehaviorTreeFactory& f) {
    auto board=Blackboard::create();
    auto first=f.createTree("main", board);
    auto second=std::move(first);
    board.reset();
    auto recovered_board=second.rootBlackboard();
    recovered_board->set("self",recovered_board);
}
void output_get() {
    auto p=Blackboard::create();
    auto c=Blackboard::create(p);
    p->set("child",c);
    c.reset();
    p->get("child",c);
    p->unset("child");
    c->set("self",c);
}
""")
    probe = Path(__file__).resolve().parents[1] / "acceptance" / "blackboard_holdout.cpp"
    with src.open("a") as f:
        f.write(probe.read_text(encoding="utf-8-sig").replace("<behaviortree_cpp/blackboard.h>", '"blackboard.h"'))
    resource = []
    if sys.platform == "win32":
        resource = ["-resource-dir", subprocess.check_output(["clang++","-print-resource-dir"],text=True).strip()]
    (root / "compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(src),
        arguments=[shutil.which("g++") or "clang++","-std=c++17",*resource,"-c",str(src)])]))
    def analyze(entry,line=None,error=None):
        cmd = [str(tool),"-p",tmp,"--entry",entry,"--format","json"]
        if line: cmd += ["--boundary-line",str(line)]
        proc = subprocess.run(cmd+[str(src)],text=True,capture_output=True)
        if error:
            report=json.loads(proc.stdout)
            assert report["analysis_status"]=="inconclusive" and error in report["limitation"], report
            return
        assert proc.returncode == 0,(entry,proc.stderr)
        return json.loads(proc.stdout)
    for parent in ("std::shared_ptr<Blackboard>","std::weak_ptr<Blackboard>"):
        h.write_text(header.replace("PARENT",parent))
        positive = parent.startswith("std::shared")
        ds=analyze("retained")["diagnostics"]
        assert bool(ds)==positive,(parent,ds)
        if positive:
            assert [c["field"] for c in ds[0]["candidates"]]==["BT::Blackboard::parent_bb_"]
        at = src.read_text().splitlines().index("    reader.reset();")+1
        before = analyze("ownership_case",at)
        assert bool(before["diagnostics"]) == positive, before
        assert not analyze("ownership_case")["diagnostics"]
        assert bool(analyze("separate_keys")["diagnostics"]) == positive
        analyze("dynamic_key",error="literal Blackboard key")
        for entry in ("removed","overwritten"):
            assert not analyze(entry)["diagnostics"]
        for entry in ("recovered","output_get","moved","missing_out"):
            assert analyze(entry)["diagnostics"]
        line=src.read_text().splitlines().index("        p.reset();")+1
        assert analyze("tree_owner",line)["live_groups"]==[1]
        assert analyze("tree_owner")["live_groups"]==[0]
print("Blackboard key ownership and Tree aggregate lifetime passed")





