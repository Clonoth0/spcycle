"""Final holdouts. Generate sources before running any analyzer configuration."""
from pathlib import Path
import random

SEED = 812736
HEADER = """#include <memory>
#include <utility>
#ifdef NATIVE
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
struct N;
std::vector<std::weak_ptr<N>> probes;
unsigned snapshot;
unsigned live(){unsigned bits=0; for(unsigned i=0;i<probes.size();++i) if(!probes[i].expired()) bits|=1u<<i; return bits;}
#define WATCH(x) probes.emplace_back(x)
#else
#define WATCH(x)
#endif
struct N {
#if MASK & 1
std::weak_ptr<N> a;
#else
std::shared_ptr<N> a;
#endif
#if MASK & 2
std::weak_ptr<N> b;
#else
std::shared_ptr<N> b;
#endif
#if MASK & 4
std::weak_ptr<N> c;
#else
std::shared_ptr<N> c;
#endif
std::weak_ptr<N> w;
};
void checkpoint(){
#ifdef NATIVE
snapshot=live();
#endif
}
"""

def native_main(entries, args):
    tests = "\n".join(f'if(e=="{e}") {e}({args}); else' for e in entries)
    return """
#ifdef NATIVE
int main(int argc,char** argv) {
if(argc<3) return 2;
std::string e=argv[1]; int x=std::atoi(argv[2]),y=argc>3?std::atoi(argv[3]):0;
""" + tests + """
return 3;
unsigned retained=live(), arcs=0;
for(unsigned i=0;i<probes.size();++i) if(auto p=probes[i].lock())
 for(unsigned j=0;j<probes.size();++j) if(auto q=probes[j].lock()){
 bool edge=false;
#if !(MASK & 1)
 edge |= p->a==q;
#endif
#if !(MASK & 2)
 edge |= p->b==q;
#endif
#if !(MASK & 4)
 edge |= p->c==q;
#endif
 if(edge) arcs |= 1u<<(4*i+j);
}
std::cout<<snapshot<<" "<<retained<<" "<<arcs<<"\\n";
for(auto& p:probes) if(auto n=p.lock()){n->a.reset(); n->b.reset(); n->c.reset();}
return live()!=0;
}
#endif
"""

def allocation(label):
    return f"auto {label}=std::make_shared<N>(); WATCH({label});"

def paths(out):
    rows = []
    lines = [HEADER, "int half(int x){return x/2;}", "int odd(int x){return (x & 1);}"]
    # First and second guards write opposite edges. Each pair differs in feasibility.
    groups = {
        "range":[("x < 3","x >= 3","x == 2"),("x == 5","x < 5","x > 4"),("x <= 1","x > 2","x < 1")],
        "relation":[("x < y","y <= x","y == x+1"),("x+y==7","x+y<7","y>x"),("x-y==2","y>=x","x>3")],
        "cast":[("static_cast<unsigned>(x-y)>8u","x>=y","x<y"),
                ("static_cast<unsigned char>(x-y)==255","x==y","y==x+1"),
                ("static_cast<int>(static_cast<unsigned char>(y+252))<4","y<4","y>4")],
        "bits":[("(x&3)==1","(x&1)==0","(x|2)==3"),("(x^y)==7","x==y","(x&y)==0"),
                ("(1u<<x)==8u","(x&1)==0","(x&2)==2")],
        "call":[("half(x)==2","x<4","x==5"),("odd(x)==1","half(x)*2==x","x>3"),
                ("half(x+y)==1","x+y>3","x==y")],
        "defined":[("x!=0 && 12/x==4","x==0","x>=3"),("y!=0 && x%y==2","x<2","x==5"),
                   ("x<=4 && (x<<2)==12","x>4","(x-1)==2")]}
    for kind, pairs in groups.items():
        for i,(first,no,yes) in enumerate(pairs):
            for suffix, second in [("clear",no),("ring",yes)]:
                e=f"path_{kind}_{i}_{suffix}"
                lines += [f"void {e}(int x,int y){{","if(x<0 || x>7 || y<0 || y>7) return;",
                          allocation("p"),allocation("q"),f"if({first}) p->a=q;",f"if({second}) q->b=p;","}"]
                rows.append(dict(entry=e,suite="paths",family=kind,positive=suffix=="ring",file="paths.cpp"))
    (out/"paths.cpp").write_text("\n".join(lines)+native_main([r["entry"] for r in rows],"x,y"),encoding="utf8")
    return rows

def lifetime(out):
    # Each case observes live control blocks both before and after the exit.
    core=[
      "p.reset();", "p=q; q.reset();", "auto k=p; p.reset(); q.reset();",
      "q=std::move(p);", "auto k=std::move(q); p=k; k.reset();",
      "p->a=q; q.reset();", "p->a=q; p.reset();", "p->a=q; p->a=p; q.reset();",
      "q->b=p; p->a=q; p.reset(); q.reset();", "p->a=q; q->b=p; p->a.reset();",
      "p->a=q; q->a=q; q.reset();", "p->a=p; p->b=q; p.reset(); q.reset();",
      "q->a=p; q->b=p; p.reset(); q->a.reset();", "p->a=q; auto k=p->a; p.reset(); q.reset();",
      "p->a=q; auto k=p->a; p->a.reset(); q=k; k.reset();", "p->a=q; q->a=p; {auto k=q; q.reset(); k->a.reset();}",
      "{auto k=p; p.reset(); k->b=q; q.reset();}", "{auto k=q; q.reset(); k->a=k;}",
      "std::shared_ptr<N> k(p,p.get()); p.reset(); q.reset();", "std::shared_ptr<N> k(p,q.get()); p.reset();",
      "std::shared_ptr<N> k(q,nullptr); q.reset(); p.reset();", "std::shared_ptr<N> k(p,p.get()); k->b=q; q.reset(); p.reset();",
      "p->a=q; auto k=std::move(p); q.reset(); k->a.reset();","p->a=q; q->b=p; auto k=std::move(q); k->b.reset(); p.reset();"]
    weak=[
      "std::weak_ptr<N> w=p; p.reset(); auto k=w.lock();",
      "std::weak_ptr<N> w=q; auto k=w.lock(); q.reset();",
      "std::weak_ptr<N> w=q; {auto k=w.lock(); q.reset();}",
      "p->w=q; q.reset(); if(auto k=p->w.lock()){k->a=k;}",
      "p->w=q; if(auto k=p->w.lock()){q.reset(); k->a=k;}",
      "std::weak_ptr<N> w=q; bool was=w.expired(); q.reset(); if(!was){auto k=w.lock(); if(k) k->a=k;}",
      "p->w=q; auto w=p->w; p.reset(); auto k=w.lock(); q.reset();",
      "p->w=q; p->w=p; q.reset(); auto k=p->w.lock(); p.reset();",
      "p->a=q; q->w=p; auto k=q->w.lock(); p.reset(); q.reset();",
      "p->w=q; auto k=p->w.lock(); p->w.reset(); q.reset(); p.reset();",
      "std::weak_ptr<N> w=p; w=q; p.reset(); q.reset(); auto k=w.lock();",
      "p->w=q; auto k=p->w.lock(); q.reset(); k.reset(); if(p->w.expired()) p->a=p;"]
    rows=[]; lines=HEADER.splitlines()
    for family,ops in [("core",core),("weak",weak)]:
        for i,op in enumerate(ops):
            e=f"{family}_{i:02d}"
            lines += [f"void {e}(){{",allocation("p"),allocation("q"),op,"checkpoint();","}"]
            rows.append(dict(entry=e,suite="lifetime",family=family,file="lifetime.cpp",boundary=len(lines)-1))
    (out/"lifetime.cpp").write_text("\n".join(lines)+native_main([r["entry"] for r in rows],""),encoding="utf8")
    return rows

def repairs(out):
    # Each third task adds an independent self-loop, a conditional overwrite,
    # or a parallel retaining edge. Field names are permuted before evaluation.
    rng=random.Random(SEED)
    shapes=["0a1 1b0","0a1 1b2 2c0","0a1 0c1 1b0","0a1 1b0 0b2 2c0",
            "0a1 1b2 2a1","0b1 1a2 2c1 2b0","0a1 1b0 2c2",
            "0a1 1b0 1c2 2b3 3a2","0a1 1b2 2c3 3b0","0a1 1c0 1a2 2c0"]
    rows=[]; lines=HEADER.splitlines(); rules=[]
    for i,shape in enumerate(shapes):
        for j in range(3):
            e=f"edit_{i:02d}_{j}"; perm=list("abc"); rng.shuffle(perm)
            allowed=[1,3,5]; rng.shuffle(allowed)
            if i in (4,7) and j==0: allowed[perm.index("a")]=None
            target=1 if i%3!=2 else 2
            lines.append(f"void {e}(bool drop){{")
            alloc=len(lines)+target+1
            lines += [allocation("n"+str(n)) for n in range(4)]
            for a,f,b in shape.split():
                lines.append(f"n{a}->{perm['abc'.index(f)]}=n{b};")
            if j==0: lines.append(f"n3->{perm[2]}=n3;")
            if j==1: lines.append(f"if(!drop) n1->{perm[0]}.reset();")
            if j==2: lines.append(f"n2->{perm[1]}=n1;")
            lines += [f"if(drop) n{target}.reset();","checkpoint();","}"]
            rule=f"{e}_live {e} live_before {alloc} {len(lines)-1}"
            rules.append(rule)
            rows.append(dict(entry=e,suite="repairs",file="repairs.cpp",family="repair",costs=allowed,target=target,rule=rule))
    (out/"repairs.cpp").write_text("\n".join(lines)+native_main([r["entry"] for r in rows],"x!=0"),encoding="utf8")
    (out/"business.rules").write_text("\n".join(rules)+"\n")
    return rows

def stress(out):
    lines=["#include <memory>","struct S{"+" ".join(f"std::shared_ptr<S> f{i};" for i in range(6))+"};"]
    rows=[]
    for family,levels in {"branch":[1,2,3,4,5,6],"loop":[0,1,3,5,6,9],"depth":[2,4,8,12,16,20],
                          "scc":[2,3,5,7,9,12],"fields":[1,2,3,4,5,6]}.items():
        for n in levels:
            e=f"stress_{family}_{n}"
            params=", ".join(f"bool b{i}" for i in range(n)) if family=="branch" else ""
            body=["auto x=std::make_shared<S>();"]
            if family=="branch":
                body += [f"if(b{i}) x->f{i}=x;" for i in range(n)]
            if family=="loop": body.append(f"for(int i=0;i<{n};++i) x->f0=x;")
            if family=="depth":
                for i in range(1,n):
                    op=f"{e}_{i-1}(p);" if i>1 else "p->f0=p;"
                    lines.append(f"void {e}_{i}(std::shared_ptr<S> p){{{op}}}")
                body.append(f"{e}_{n-1}(x);")
            if family=="scc":
                body += [f"auto p{i}=std::make_shared<S>();" for i in range(1,n)]
                owners=["x"]+[f"p{i}" for i in range(1,n)]
                body += [f"{p}->f0={owners[(i+1)%n]};" for i,p in enumerate(owners)]
            if family=="fields": body.extend(f"x->f{i}=x;" for i in range(n))
            lines += [f"void {e}({params}){{",*body,"}"]
            rows.append(dict(entry=e,suite="stress",file="stress.cpp",family=family,level=n,positive=family!="loop" or n>0))
    (out/"stress.cpp").write_text("\n".join(lines))
    return rows

