"""Compare exact blocking and certified liveness cores with eight editable declarations."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

p=argparse.ArgumentParser(description=__doc__)
p.add_argument("tool",type=Path)
p.add_argument("output",type=Path)
args=p.parse_args()
tool=args.tool.resolve()
compiler=shutil.which("g++") or "clang++"
names="abcdefgh"
declarations="\n".join(f"#if MASK & {1<<i}\nstd::weak_ptr<N> {n};\n#else\nstd::shared_ptr<N> {n};\n#endif" for i,n in enumerate(names))
source=("#include <memory>\nstruct N {\n"+declarations+"\n};\n"+"""
#ifdef NATIVE
#include <iostream>
std::weak_ptr<N> watch;
bool live;
void checkpoint() { live=!watch.expired(); }
#define WATCH(x) watch=x
#else
void checkpoint() {}
#define WATCH(x)
#endif
void fixture(bool drop) {
    auto h=std::make_shared<N>();
    auto t=std::make_shared<N>(); WATCH(t);
    h->a=t;
    t->b=h;
    if (drop) t.reset();
    checkpoint();
}
#ifdef NATIVE
int main(int argc,char** argv) { fixture(argv[1][0]=='1'); std::cout<<live<<" "<<watch.expired(); }
#endif
""")
with tempfile.TemporaryDirectory() as d:
    work=Path(d)
    src=work/"case.cpp"
    src.write_text(source)
    (work/"compile_commands.json").write_text(json.dumps([dict(directory=d,file=str(src),arguments=[compiler,"-std=c++17","-c",str(src)])]))
    row=lambda token:next(i for i,line in enumerate(source.splitlines(),1) if token in line)
    rules,costs=work/"behavior",work/"costs"
    rules.write_text(f"target fixture live_before {row('auto t=')} {row('    checkpoint();')}\n")
    costs.write_text("".join(f"allow N::{n} {4 if n=='b' else 1 if n=='a' else 2}\n" for n in names))
    def native(fields, drop):
        mask=sum(1<<names.index(f.split("::")[-1]) for f in fields)
        exe=work/f"native{mask}.exe"
        if not exe.exists():
            subprocess.run([compiler,"-std=c++17","-DNATIVE",f"-DMASK={mask}",src,"-o",exe],check=True)
        return subprocess.check_output([exe,str(int(drop))],text=True,timeout=10).strip()
    assert native([],True)=="1 0"
    assert native(["N::b"],True)==native(["N::b"],False)=="1 1"
    scores={}
    for mode,flags in (("point",["--point-blocking"]),("core",[])):
        cmd=[tool,"-p",work,"--entry","fixture","--format","json","--repair","maxsmt-cegis","--replay-stdio",
             "--repair-cost",costs,"--behavior-contracts",rules,*flags,src]
        with subprocess.Popen(cmd,stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True,encoding="utf8") as child:
            for line in child.stdout:
                report=json.loads(line)
                if report.get("type")=="replay_request":
                    failure=report["counterexample"]
                    confirm=(failure["kind"]=="live_before" and failure["contract"]=="target" and
                             native(report["fields"],failure["witness"]["drop"]).split()[0]=="0")
                    child.stdin.write("C" if confirm else "U")
                    child.stdin.flush()
            assert child.wait(timeout=80)==0
        s=report["cegis"]
        assert s["status"]=="VERIFIED_WITHIN_BOUNDS" and s["iterations"][-1]["fields"]==["N::b"] and s["minimum_verified_cost"]==4,s
        scores[mode]=dict(rounds=len(s["iterations"]), candidates=[i["fields"] for i in s["iterations"]],
                          cores=[i["conflict_core"] for i in s["iterations"] if i["conflict_core"]])
    assert scores["core"]["rounds"] <= .4*scores["point"]["rounds"],scores
args.output.write_text(json.dumps(scores,indent=2)+"\n",encoding="utf8")
print(scores)
