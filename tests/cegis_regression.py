"""Compare CEGIS against compiled field subsets and replay exact path witnesses."""
import argparse
import hashlib
import json
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

tests = Path(__file__).resolve().parent
sys.path.insert(0, str(tests.parent))
from cegis_replay import run_session

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("tool", type=Path)
parser.add_argument("compiler")
parser.add_argument("--output", type=Path)
args = parser.parse_args()
tool = args.tool.resolve()
compiler = shutil.which(args.compiler) or args.compiler
spec = tests / "cegis_cases.txt"
cases = {}
for line in spec.read_text().splitlines():
    if line and not line.startswith("#"):
        entry, costs, edges, conditional, resets, target = line.split()
        cases[entry] = ([None if v == "X" else int(v) for v in costs.split(",")],
                        edges.split(","), [] if conditional == "-" else conditional.split(","),
                        [] if resets == "-" else list(resets), int(target))

def mask_of(fields):
    return sum(1 << "abc".index(f.split("::")[-1]) for f in fields)

def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def fixture():
    lines = ["#include <memory>", "struct N;"]
    for i,f in enumerate("abc"):
        lines += [f"#if MASK & {1<<i}", f"using {f}=std::weak_ptr<N>;", f"#define READ_{f}(x) ((x).lock())",
                  "#else", f"using {f}=std::shared_ptr<N>;", f"#define READ_{f}(x) (x)", "#endif"]
    lines += ["struct N { ::a a; ::b b; ::c c; };", "#ifdef NATIVE", "#include <iostream>",
              "#include <string>", "std::weak_ptr<N> probes[3];", "int access_bits;",
              "int live(){int r=0; for(int i=0;i<3;++i) if(!probes[i].expired()) r|=1<<i; return r;}",
              "#define WATCH(i,x) probes[i]=x", "#else", "#define WATCH(i,x)", "#endif",
              "void checkpoint(){", "#ifdef NATIVE", "access_bits=live();", "#endif", "}"]
    rules = []
    for name,(_,edges,conditional,resets,target) in cases.items():
        lines += [f"void {name}(bool drop) {{"]
        alloc = len(lines) + target + 1
        lines += [f"auto x{i}=std::make_shared<N>(); WATCH({i},x{i});" for i in range(3)]
        def writes(seq):
            return [f"x{src}->{field}=x{dst};" for src,field,dst in seq]
        lines += writes(edges)
        if name == "two_loops":
            lines += ["if (READ_a(x0->a)) x1->b=x1;"]
        lines += ["if(drop) {", *writes(conditional), *[f"x{i}.reset();" for i in resets], "}"]
        rules += [f"{name}_alive {name} live_before {alloc} {len(lines)+1}"]
        lines += ["checkpoint();", "}"]
    lines += ["#ifdef NATIVE", "int main(int argc,char** argv){if(argc!=3)return 2;",
              "std::string e=argv[1]; bool input=std::string(argv[2])==\"1\";"]
    lines += [f'if(e=="{name}") {name}(input); else' for name in cases]
    lines += ["return 3;", 'std::cout<<access_bits<<" "<<live()<<"\\n";',
              "for(auto& w:probes) if(auto p=w.lock()){p->a.reset();p->b.reset();p->c.reset();}",
              "return live()!=0;", "}", "#endif"]
    return "\n".join(lines), "\n".join(rules)

records = {}
controls = {}
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    src = root / "generated.cpp"
    behavior = root / "rules"
    source_text, rule_text = fixture()
    src.write_text(source_text)
    generated_digest=digest(src)
    behavior.write_text(rule_text)
    required = tests / "variant_cases.cpp"
    hard = root / "hard.cpp"
    rng = random.Random(502)
    pairs = [(i,j) for i in range(48) for j in range(i) if rng.random()<0.14]
    hard.write_text("#include <memory>\nstruct H{std::shared_ptr<H> "+",".join(f"f{i}" for i in range(48))+";};\nvoid hard(){\n"+
                    "\n".join(f"{{auto x=std::make_shared<H>(),y=std::make_shared<H>(); x->f{i}=y;y->f{j}=x;}}" for i,j in pairs)+"\n}")
    db=[dict(directory=tmp,file=str(f),arguments=[compiler,"-std=c++17","-c",str(f)]) for f in (src,required,hard)]
    (root/"compile_commands.json").write_text(json.dumps(db))
    binaries = {}
    for mask in range(8):
        exe = root/f"native-{mask}.exe"
        subprocess.run([compiler,"-std=c++17","-DNATIVE",f"-DMASK={mask}",str(src),"-o",str(exe)],check=True)
        binaries[mask] = exe
    required_bins = {}
    for mask in range(4):
        copy = root/f"required-{mask}.cpp"
        code = required.read_text()
        assert code.count("std::shared_ptr<Node> b;")==1
        if mask & 2:
            code = code.replace("std::shared_ptr<Node> b;", "std::weak_ptr<Node> b;")
        copy.write_text(code)
        exe = copy.with_suffix(".exe")
        defines = ["-DWEAK_A"] if mask & 1 else []
        subprocess.run([compiler,"-std=c++17","-DNATIVE_REPLAY",*defines,str(copy),"-o",str(exe)],check=True)
        required_bins[mask] = exe

    def native(entry, mask, bit):
        exe = required_bins[mask] if entry=="required_live" else binaries[mask]
        raw = subprocess.check_output([str(exe),entry,str(int(bit))],text=True,timeout=8)
        vals = list(map(int,raw.split()))
        if entry=="required_live":
            return dict(alive_at_access=bool(vals[4]),exit_live=vals[2],destroyed=vals[3])
        return dict(alive_at_access=bool(vals[0] & (1<<cases[entry][-1])),exit_live=vals[1])

    def oracle(request):
        e=request["entry"]
        failure=request["counterexample"]
        bit=failure["witness"]["drop"]
        assert isinstance(bit,bool)
        mask=mask_of(request["fields"])
        observation=native(e,mask,bit)
        kind=failure["kind"]
        if kind=="live_before":
            failed=not observation["alive_at_access"]
        elif kind=="residual_cycle":
            failed=observation["exit_live"]!=0
        elif kind=="release_by":
            instance=int(failure["detail"].split()[1])
            failed=bool(observation["exit_live"] & (1<<(instance-1)))
        else:
            raise AssertionError(failure)
        return dict(request=request,verdict="confirmed" if failed else "mismatch",observation=observation)

    def analyze(entry, extra=(), adapter=oracle, weights=None):
        original=entry=="required_live"
        file=required if original else src
        costs=weights or ([1,5,None] if original else cases[entry][0])
        policy=root/"edits"
        typ="Node" if original else "N"
        policy.write_text("\n".join((f"forbid {typ}::{f}" if c is None else f"allow {typ}::{f} {c}")
                                    for f,c in zip("abc",costs)))
        cmd=[str(tool),"-p",tmp,"--entry",entry,"--constraint-engine","smt","--format","json",
             "--repair","maxsmt-cegis","--repair-cost",str(policy),"--behavior-contracts",
             str(tests/"variant.behavior" if original else behavior),"--replay-stdio",*extra,str(file)]
        if original and adapter==oracle and not extra:
            bridge=tests.parent/"cegis_replay.py"
            native_adapter=tests.parent/"acceptance/required_live_oracle.py"
            cli=[sys.executable,str(bridge),"--oracle",sys.executable,
                 "--oracle-arg",str(native_adapter),"--oracle-arg",str(required_bins[0]),
                 "--oracle-arg",str(required_bins[1]),"--",*cmd]
            report=json.loads(subprocess.check_output(cli,timeout=90))
        elif adapter is None:
            cmd.remove("--replay-stdio")
            report=json.loads(subprocess.check_output(cmd,timeout=90))
            report["native_replays"]=[]
        else:
            report=run_session(cmd,adapter)
        return dict(search=report["cegis"],native_replays=report["native_replays"])

    for entry in ["required_live",*cases]:
        weights=[1,5,None] if entry=="required_live" else cases[entry][0]
        space={}
        for mask in range(8):
            if any(mask&(1<<i) and w is None for i,w in enumerate(weights)): continue
            obs=[native(entry,mask,b) for b in (False,True)]
            space[mask]=dict(cost=sum(w for i,w in enumerate(weights) if mask&(1<<i)),
                             feasible=all(o["alive_at_access"] and o["exit_live"]==0 for o in obs),inputs=obs)
        result=analyze(entry)
        search=result["search"]
        feasible=[v["cost"] for v in space.values() if v["feasible"]]
        if feasible:
            assert search["status"]=="VERIFIED_WITHIN_BOUNDS" and search["minimum_verified_cost"]==min(feasible),(entry,search)
            assert space[mask_of(search["iterations"][-1]["fields"])]["feasible"]
        else:
            assert search["status"]=="NO_REPAIR_IN_CURRENT_SPACE" and not search["selected"],(entry,search)
        rows=search["iterations"]
        masks=[mask_of(r["fields"]) for r in rows]
        assert len(masks)==len(set(masks)) and any(r["blocked"] for r in rows),entry
        for r in rows:
            if r["blocked"]:
                assert not space[mask_of(r["fields"])]["feasible"] and r["feedback"][-1]["reply"]=="confirmed"
        if entry=="required_live": assert masks==[1,2] and rows[0]["verification"]["counterexamples"][0]["witness"]["drop"] is True
        if entry=="two_loops": assert masks==[1,2,3],masks
        records[entry]=dict(oracle=space,**result)

    for tag,opts,handler,expected in [
            ("limit",["--max-repair-iterations","1"],oracle,"ITERATION_LIMIT"),
            ("no_oracle",[],None,"UNVERIFIED"),
            ("mismatch",[],lambda r:dict(request=r,verdict="mismatch",observation={"control":True}),"UNVERIFIED"),
            ("unavailable",[],lambda r:dict(request=r,verdict="unknown"),"UNVERIFIED"),
            ("stale_receipt",[],lambda r:dict(request={},verdict="confirmed",observation={"control":True}),"UNVERIFIED")]:
        result=analyze("required_live",opts,handler)
        assert result["search"]["status"]==expected
        assert result["search"]["blocking_clauses"]==int(tag=="limit") and not result["search"]["selected"]
        controls[tag]=result
    # Exercise point blocking here so a second superset reaches the previous-input oracle.
    reused=analyze("fixed_back",["--point-blocking","--reuse-counterexamples"])
    assert reused["search"]["status"]=="NO_REPAIR_IN_CURRENT_SPACE"
    assert any(r["blocked"] and not r["verification"]["states"] for r in reused["search"]["iterations"])
    controls["reuse"]=reused
    p=subprocess.check_output([str(tool),"-p",tmp,"--entry","hard","--repair","maxsmt-cegis",
        "--constraint-engine","smt","--solver-timeout-ms","1","--format","json",str(hard)],timeout=90)
    report=json.loads(p)
    search=report["cegis"]
    assert report["analysis_status"]=="complete" and report["predicate_queries"]==0
    assert search["status"]=="UNVERIFIED" and search["solver_checks"][0]["status"]=="inconclusive" and not search["iterations"]
    assert report["joint_repair"]["graph_obligations"]==len(pairs)
    controls["solver_unknown"]=dict(graph_obligations=len(pairs),solver_timeout_ms=1,search=search)

if args.output:
    args.output.write_text(json.dumps(dict(analyzer_sha256=digest(tool),fixture_sha256=digest(spec),
        required_source_sha256=digest(required),generated_sha256=generated_digest,
        cases=records,controls=controls),indent=2)+"\n",encoding="utf-8")
print(f"{len(records)} native-oracle CEGIS tasks and {len(controls)} termination/feedback controls passed")
