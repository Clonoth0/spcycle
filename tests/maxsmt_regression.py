"""Enumerate declaration edits using independent graph traversal and compiled C++17 variants."""
import argparse
import hashlib
import json
import random
from pathlib import Path
import shutil
import subprocess
import tempfile

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool",type=Path)
parser.add_argument("compiler",type=Path)
parser.add_argument("--output",type=Path)
args=parser.parse_args()
tool=args.tool.resolve()
compiler=shutil.which(str(args.compiler)) or str(args.compiler.resolve())
spec=Path(__file__).with_name("maxsmt_cases.txt")
letters="abc"

def reads(token):
    return [] if token=="-" else [(int(e[0]),letters.index(e[1]),int(e[2])) for e in token.split(",")]

cases={}
for row in spec.read_text().splitlines():
    if not row or row.startswith("#"):
        continue
    name,cost,common,yes,no=row.split()
    cases[name]=([None if w=="X" else int(w) for w in cost.split(",")],reads(common),reads(yes),reads(no))

def cost(mask,weights):
    return sum(w for i,w in enumerate(weights) if mask>>i&1)
def admissible(mask,weights):
    return all(w is not None or not (mask>>i&1) for i,w in enumerate(weights))
def residual_clear(writes,mask):
    slots={(src,field):dst for src,field,dst in writes}
    edges=[[] for _ in range(4)]
    for (src,field),dst in slots.items():
        if not mask>>field&1:
            edges[src].append(dst)
    def cycle(n,path):
        return n in path or any(cycle(dest,path|{n}) for dest in edges[n])
    return not any(cycle(n,set()) for n in range(4))

def stores(writes):
    return "\n".join(f"    n{src}->{letters[field]}=n{dst};" for src,field,dst in writes)

def body(name,common,yes,no):
    lines=[f"void {name}(bool flag) {{"]
    for n in range(4):
        lines.extend([f"    auto n{n}=std::make_shared<Node>();",f"    WATCH(n{n});"])
    if name=="guard_observer":
        lines+=["    n0->c=n2;", "    n2.reset();","#if MASK & 4","    if (n0->c.lock()) {","#else",
                "    if (n0->c) {","#endif",stores([(0,0,1),(1,1,0)]),"    }"]
    else:
        lines.append(stores(common))
        if yes: lines+=["    if (flag) {",stores(yes),"    }"]
        if no: lines+=["    if (!flag) {",stores(no),"    }"]
    return "\n".join(lines+["}"])

def fixture():
    lines=["#include <memory>","#ifndef MASK","#define MASK 0","#endif","struct Node;","#ifdef ORACLE",
           "#include <iostream>","#include <vector>","int destroyed=0;",
           "std::vector<std::weak_ptr<Node>> probes;","#define WATCH(n) probes.emplace_back(n)",
           "#else","#define WATCH(n)","#endif","struct Node {"]
    for i,field in enumerate(letters):
        lines.extend([f"#if MASK & {1<<i}",f"    std::weak_ptr<Node> {field};","#else",
                      f"    std::shared_ptr<Node> {field};","#endif"])
    lines+=["#ifdef ORACLE","    ~Node(){++destroyed;}","#endif","};"]
    lines.extend(body(k,*v[1:]) for k,v in cases.items())
    lines.extend([body("guard_observer",[],[],[]),"void sink(std::shared_ptr<Node>);",
                  "void opaque(){auto x=std::make_shared<Node>(); x->a=x; sink(x);}",
                  "auto returned(){auto n=std::make_shared<Node>(); n->a=n; return n;}",
                  "#ifdef ORACLE","void sink(std::shared_ptr<Node>) {}","int main(){"])
    for name in [*cases,"guard_observer"]:
        lines+=["    for (bool flag : {false,true}) {","        destroyed=0;",f"        {name}(flag);",
                "        unsigned alive=0;", "        for (auto& p:probes) alive+=!p.expired();",
                "        if (alive+destroyed!=4) return 2;",
                f'        std::cout<<"{name} "<<flag<<" "<<alive<<" "<<destroyed<<"\\n";',
                "        for (auto& p:probes) if(auto n=p.lock()){n->a.reset();n->b.reset();n->c.reset();}",
                "        probes.clear(); if(destroyed!=4) return 3;","    }"]
    return "\n".join(lines+["}","#endif",""])

def policy(weights):
    return "\n".join(f"forbid Node::{f}" if w is None else f"allow Node::{f} {w}" for f,w in zip(letters,weights))+"\n"

records={}
with tempfile.TemporaryDirectory() as tmp:
    work=Path(tmp)
    src=work/"joint.cpp"
    src.write_text(fixture())
    (work/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(src),
        arguments=[compiler,"-std=c++17","-c",str(src)])]))
    native={name:{} for name in [*cases,"guard_observer"]}
    for mask in range(8):
        exe=work/f"oracle-{mask}.exe"
        subprocess.run([compiler,"-std=c++17","-DORACLE",f"-DMASK={mask}",str(src),"-o",str(exe)],check=True,timeout=120)
        for line in subprocess.check_output([str(exe)],text=True,timeout=20).splitlines():
            name,bit,live,dead=line.split()
            native[name].setdefault(mask,[]).append(dict(flag=int(bit),live=int(live),destroyed=int(dead)))
        for samples in native.values():
            assert [r["flag"] for r in samples[mask]]==[0,1]

    rules=work/"costs.txt"
    def evaluate(name,weights,*options,mode="smt",custom=None):
        rules.write_text(policy(weights) if custom is None else custom)
        cmd=[str(tool),"-p",tmp,"--entry",name,"--constraint-engine",mode,"--repair","maxsmt","--repair-cost",
             str(rules),"--format","json",*options,str(src)]
        return json.loads(subprocess.check_output(cmd,encoding="utf-8",timeout=80))

    for name,(weights,common,yes,no) in cases.items():
        legal=[m for m in range(8) if admissible(m,weights)]
        solutions=[]
        for m in range(8):
            for bit,extra in enumerate((no,yes)):
                assert residual_clear(common+extra,m)==(native[name][m][bit]["live"]==0),(name,m,bit)
            if m in legal and all(r["live"]==0 for r in native[name][m]): solutions.append(m)
        optimum=min((cost(m,weights) for m in solutions),default=None)
        best=[m for m in solutions if cost(m,weights)==optimum]
        report=evaluate(name,weights)
        r=report["joint_repair"]
        assert report["analysis_status"]=="complete" and r["fixed_trace"],(name,r["trace_limitation"],report["limitation"])
        expected="no_structural_solution" if not best else "no_observed_cycles" if 0 in best else "structural_optimum"
        assert r["status"]==expected and r["minimum_cost"]==optimum,(name,expected,optimum,r)
        ids={f["field_id"]:f["field"][-1] for f in r["fields"]}
        selected=sum(1<<letters.index(ids[k]) for k in r["selected"])
        if best:
            preferred=max(best,key=lambda m:tuple((m>>i)&1 for i in range(3)))
            assert selected==preferred,(name,selected,best,r["selected"])
        else: assert not r["selected"]
        if name=="path_union":
            assert sorted(e["witness"]["flag"] for e in r["evidence"])==[False,True] and selected==3
        if name=="exclusive_clear": assert not r["evidence"]
        records[name]=dict(weights=weights,legal_masks=legal,feasible_masks=solutions,optimal_masks=best,
                           oracle_cost=optimum,native=native[name],joint_repair=r)

    guard=evaluate("guard_observer",[None,None,1])["joint_repair"]
    assert guard["status"]=="requires_reexecution" and guard["minimum_cost"] is None and not guard["selected"]
    obs,=[f for f in guard["fields"] if f["field"]=="Node::c"]
    assert obs["allowed"] and all(e["field_id"]!=obs["field_id"] for g in guard["evidence"] for e in g["edges"])
    assert all(x["live"]==0 for x in native["guard_observer"][4]) and all(x["live"]>0 for x in native["guard_observer"][0])
    controls={"guard_observer":dict(native=native["guard_observer"],joint_repair=guard)}
    for name,entry,extra in [("budget","two_fields",["--max-states","1"]),("opaque","opaque",[])]:
        r=evaluate(entry,[1,2,3],*extra)
        assert r["joint_repair"]["status"]=="inconclusive" and r["joint_repair"]["minimum_cost"] is None,r
        controls[name]=r["joint_repair"]
    derived=evaluate("shared_field",[],custom="sites Node::a 1 1\nallow Node::b 2\nallow Node::c 2")["joint_repair"]
    assert derived["minimum_cost"]==4 and next(f["cost"] for f in derived["fields"] if f["field"]=="Node::a")==7
    closed=evaluate("two_fields",[],custom="allow Node::a 1")["joint_repair"]
    assert closed["status"]=="no_structural_solution" and not closed["selected"]
    allowed_return=evaluate("returned",[1,None,None])
    all_cycles=evaluate("returned",[1,None,None],"--repair-scope","all")
    assert allowed_return["joint_repair"]["status"]=="no_observed_cycles"
    assert all_cycles["joint_repair"]["minimum_cost"]==1 and all_cycles["joint_repair"]["evidence"][0]["rooted"]
    assert allowed_return["recovery_contracts"]==all_cycles["recovery_contracts"] and all_cycles["recovery_contracts"][0]["verdict"]=="exempt"
    controls.update(derived_cost=derived,implicit_forbid=closed,returned_all=all_cycles["joint_repair"],
                    returned_default=allowed_return["joint_repair"])
    for malformed in ["allow Node::missing 1","allow Node::a 0","sites Node::a 0 4294967295","allow Node::a 1\nforbid Node::a"]:
        rules.write_text(malformed)
        p=subprocess.run([str(tool),"-p",tmp,"--entry","tie","--repair","maxsmt","--repair-cost",str(rules),str(src)],capture_output=True)
        assert p.returncode!=0,malformed
    src_hash=hashlib.sha256(src.read_bytes()).hexdigest()
    # Each separate two-node SCC requires one endpoint of a vertex-cover edge.
    # There are no path predicates: the 1 ms native budget applies to Optimize itself.
    hard=work/"hard.cpp"
    rng=random.Random(502)
    pairs=[(a,b) for a in range(48) for b in range(a) if rng.random()<0.14]
    hard.write_text("#include <memory>\nstruct H { std::shared_ptr<H> "+
        ",".join(f"f{i}" for i in range(48))+"; };\nvoid hard(){\n"+
        "\n".join(f"{{auto x=std::make_shared<H>(),y=std::make_shared<H>(); x->f{a}=y; y->f{b}=x;}}" for a,b in pairs)+"\n}")
    (work/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(hard),
        arguments=[compiler,"-std=c++17","-c",str(hard)])]))
    timed=json.loads(subprocess.check_output([str(tool),"-p",tmp,"--entry","hard","--constraint-engine","smt",
        "--repair","maxsmt","--solver-timeout-ms","1","--format","json",str(hard)],encoding="utf-8",timeout=90))
    joint=timed["joint_repair"]
    assert timed["analysis_status"]=="complete" and timed["predicate_queries"]==0
    assert joint["fixed_trace"] and joint["graph_obligations"]==len(pairs) and joint["status"]=="inconclusive"
    assert joint["reason"] and joint["minimum_cost"] is None and not joint["selected"]
    controls["optimizer_timeout"]=dict(status=joint["status"],reason=joint["reason"],native_budget_ms=1,
        obligations=joint["graph_obligations"],predicate_queries=timed["predicate_queries"])

if args.output:
    args.output.write_text(json.dumps(dict(tool_sha256=hashlib.sha256(tool.read_bytes()).hexdigest(),
        cases_sha256=hashlib.sha256(spec.read_bytes()).hexdigest(),source_sha256=src_hash,compiler=compiler,
        cases=records,controls=controls),indent=2)+"\n",encoding="utf-8")
print(f"{len(records)} fixed-trace optima/UNSAT/empty cases checked with all 8 native variants; guarded and incomplete controls passed")
