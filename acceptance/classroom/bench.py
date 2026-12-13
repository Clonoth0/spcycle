"""Run the classroom comparison on Linux. Only the Python standard library is required."""
import hashlib, json, os, shutil, statistics, subprocess, sys, tempfile, time
from pathlib import Path

tool, out = [Path(a).resolve() for a in sys.argv[1:]]
out.mkdir(parents=True, exist_ok=False)
compiler = shutil.which("g++")
clang = shutil.which("clang++")
def run(cmd, allowed=(0,), env=None):
    r = subprocess.run(cmd, text=True, capture_output=True, timeout=100, env=env)
    if r.returncode not in allowed:
        raise RuntimeError((cmd, r.returncode, r.stdout[-600:], r.stderr[-900:]))
    return r
def save(name, data):
    (out/name).write_text(json.dumps(data, indent=2)+"\n")
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

# True if at least one allocation survives return, in order false, true.
cases = [
    ("self", "a->next=a;", "11"),
    ("self_clear", "a->next=a; a->next.reset();", "00"),
    ("pair", "a->next=b; b->next=a;", "11"),
    ("overwrite", "a->next=b; b->next=a; b->next=c;", "00"),
    ("trigger", "a->next=b; if(flag) b->next=a;", "01"),
    ("exclusive", "if(flag) a->next=b; if(!flag) b->next=a;", "00"),
    ("reverse", "if(!flag) a->next=b; b->next=a;", "10"),
    ("weak", "a->next=b; b->back=a;", "00"),
    ("helper", "wire(a,b); if(flag) wire(b,a);", "01"),
    ("detach", "wire(a,b); wire(b,a); cut(a);", "00"),
    ("alias", "if(flag) wire(a,a);", "01"),
    ("alias_clear", "wire(a,a); auto d=a; cut(d);", "00"),
    ("ring3", "a->next=b; b->next=c; c->next=a; if(!flag) cut(b);", "01"),
    ("ring3_clear", "a->next=b; b->next=c; c->next=a; c->next.reset();", "00")
]
head = """#include <memory>
#ifdef WATCH
#include <cstdio>
static int freed;
#endif
struct Node {
    std::shared_ptr<Node> next;
    std::weak_ptr<Node> back;
#ifdef WATCH
    ~Node(){ ++freed; }
#endif
};
using Ptr=std::shared_ptr<Node>;
void wire(Ptr p, Ptr q){ p->next=q; }
void cut(Ptr p){ p->next.reset(); }
void exercise(bool flag) {
    auto a=std::make_shared<Node>();
    auto b=std::make_shared<Node>();
    auto c=std::make_shared<Node>();
"""
tail = """
}
int main(int argc,char**) {
    exercise(argc>1);
#ifdef WATCH
    std::printf("%d\\n", 3-freed);
#endif
}
"""
def analyze(src, args=()):
    (work/"compile_commands.json").write_text(json.dumps([dict(
        directory=str(work),file=str(src),arguments=[compiler,"-std=c++17","-c",str(src)])]))
    start=time.perf_counter()
    d=json.loads(run([tool,"-p",work,"--format","json","--entry","exercise",*args,src]).stdout)
    elapsed=round((time.perf_counter()-start)*1000,2)
    result=None
    if d["analysis_status"]=="complete" and d["boundary_reached"]:
        result=any(g["ownership"]=="retained" for g in d["diagnostics"])
    return d,result,elapsed

def sanitize(src, inputs):
    exe=work/"lsan"
    run([compiler,"-std=c++17","-O0","-g","-no-pie","-fsanitize=leak",src,"-o",exe])
    outcomes=[]
    for bit in inputs:
        r=run([exe, *(["yes"] if bit else [])],(0,23),dict(os.environ,LSAN_OPTIONS="exitcode=23"))
        if (r.returncode==23)!=("LeakSanitizer: detected memory leaks" in r.stderr):
            raise RuntimeError(r.stderr)
        outcomes.append(dict(exit=r.returncode, report=r.stderr))
    return outcomes

def static(src):
    r=run([clang,"-std=c++17","--analyze","-Xanalyzer","-analyzer-output=text",src])
    return r.stderr
with tempfile.TemporaryDirectory() as wd:
    work=Path(wd)
    save("env.json",dict(sha256=sha(tool),script=sha(Path(__file__)),
         compilers=[run([c,"--version"]).stdout.splitlines()[0] for c in (compiler,clang)]))
    ctrl=work/"control.cpp"
    ctrl.write_text("void leak(){ auto p=new int(42); }\nint main(){leak();}\n")
    csa=static(ctrl)
    sanity=sanitize(ctrl,[False])[0]
    save("sanity.json",dict(csa=csa,lsan=sanity))
    assert "leak" in csa.lower() and "warning:" in csa and sanity["exit"]==23
    rows=[]
    for name,body,bits in cases:
        src=work/(name+".cpp")
        src.write_text(head+"    "+body+tail)
        (out/src.name).write_bytes(src.read_bytes())
        exe=work/"native"
        run([compiler,"-std=c++17","-DWATCH",src,"-o",exe])
        alive=[int(run([exe,*a]).stdout) for a in ([],["yes"])]
        truth=[v>0 for v in alive]
        assert truth==[b=="1" for b in bits]
        warnings=static(src)
        lsan=sanitize(src,[0,1])
        d,hit,_=analyze(src)
        row=dict(case=name,alive=alive,positive=any(truth),spcycle=hit,
                 csa_warnings=warnings.count("warning:"),lsan=[v["exit"]==23 for v in lsan])
        save(name+".json",dict(row=row,clang=warnings,lsan=lsan,analysis=d))
        print(row,flush=True)
        rows.append(row)
    save("comparison.json",rows)
    # n independent symbolic choices, plus a repeated predicate at each level.
    # Only the last true branch can close the two-node cycle.
    modes={"off":["--no-conflict-learning","--no-model-reuse"],"cores":["--no-model-reuse"],"both":[]}
    results=[]
    for n in range(1,10):
        src=work/f"branch{n}.cpp"
        code=head[:head.index("void exercise")]+"void exercise("+",".join(f"bool f{i}" for i in range(n))+"){\n"
        code+="auto a=std::make_shared<Node>(); auto b=std::make_shared<Node>();\n"
        for i in range(n):
            code+=f"if(f{i}) a->next=b; else a->next.reset();\nif(f{i}) b->next=a; else b->next.reset();\n"
        src.write_text(code+"}\n")
        (out/src.name).write_bytes(src.read_bytes())
        for trial in range(3):
            keys=list(modes)
            for mode in keys[trial:]+keys[:trial]:
                d,hit,ms=analyze(src,modes[mode])
                results.append(dict(n=n,mode=mode,trial=trial,ms=ms,hit=hit,states=d["explored_states"],
                         queries=d["solver_profile"]["path_queries"],solver_us=d["solver_profile"]["solver_us"],
                         cutoffs=d["cutoffs"],reason=d["limitation"]))
        save("scale.json",results)
        print(n,[(r["mode"],r["states"],r["queries"],r["ms"],r["cutoffs"]) for r in results[-3:]],flush=True)
        if any(r["hit"] is None for r in results[-9:]): break
    print("done")
