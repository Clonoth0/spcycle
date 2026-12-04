"""Release targets must preserve source file identity and distinguish factory invocations."""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

tool=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    header='''#pragma once
#include <memory>
struct TYPE {
    using Ptr=std::shared_ptr<TYPE>;
    Ptr parent, child;
    ~TYPE()=default;
    TYPE(Ptr p): parent(p) {}
    static Ptr build(Ptr p={}) {return Ptr(new TYPE(p));}
};
'''
    for name,kind in [("one dir","Board"),("two","Other"),("effect","Effect")]:
        directory=root/name
        directory.mkdir()
        text=header.replace("TYPE",kind)
        if kind=="Effect":
            text=text.replace("~Effect()=default;", "static void notify(); ~Effect(){notify();}")
        (directory/"model.hpp").write_text(text)
    source=root/"entry.cpp"
    source.write_text('''#include "one dir/model.hpp"
#include "two/model.hpp"
void entry(){
    auto a=Board::build(); auto b=Board::build(a);
    auto independent=Other::build();
    a->child=b;
    b.reset();
    a.reset();
    independent.reset();
}
void repeated(){
    for(int i=0;i<2;++i){auto a=Board::build(); a->child=a;}
}
''')
    with source.open("a") as out:
        out.write('#include "effect/model.hpp"\nvoid custom(){auto a=Effect::build(); a->child=a;}\n')
    db=[dict(directory=tmp,file=str(source),arguments=[shutil.which("g++") or "clang++","-std=c++17","-c",str(source)])]
    (root/"compile_commands.json").write_text(json.dumps(db))
    def analyze(entry,*options):
        return json.loads(subprocess.check_output([tool,"-p",root,"--format","json","--entry",entry,*options,source],timeout=60))
    def contracts(lines):
        f=root/"release.rules"
        f.write_text("\n".join(lines)+"\n")
        return ("--contracts",f)
    r=analyze("entry")
    objects=r["release_boundaries"][0]["objects"]
    first,second,other=sorted(objects,key=lambda o:o["instance"])
    assert first["allocation"]==second["allocation"] and first["factory_call"]["line"]==second["factory_call"]["line"]==4
    ca,cb=[o["factory_call"]["column"] for o in (first,second)]
    assert ca<cb and other["factory_call"]["line"]==5
    row=first["allocation"]["line"]
    col=first["allocation"]["column"]
    rules=[f'a entry release_by factory-call:4:{ca} exit',f'b entry release_by factory-call:4:{cb} exit',
           'both entry release_by factory-call:4 exit',f'site entry release_by "file:one dir/model.hpp@{row}:{col}" exit',
           f'other entry release_by file:two/model.hpp@{row} exit',f'main entry release_by {row} exit',
           f'miss entry release_by "file:one dir/model.hpp@{row}:{col+1}" exit',
           'absent entry release_by factory-call:9 exit']
    for mode in ("interval","smt"):
        r=analyze("entry","--constraint-engine",mode,*contracts(rules))
        checks={c["id"]:c for c in r["release_boundaries"][0]["checks"]}
        for key,ids in (("a",[1]),("b",[2]),("both",[1,2]),("site",[1,2])):
            assert sorted(checks[key]["live_at_deadline"])==ids
        assert checks["other"]["released"]==[3]
        verdicts={c["id"]:c["verdict"] for c in r["recovery_contracts"]}
        assert [verdicts[k] for k in ("main","miss","absent")]==["no_target"]*3
        rules2=["loop repeated release_by factory-call:12 exit"]
        r=analyze("repeated","--constraint-engine",mode,*contracts(rules2))
        assert sorted(r["release_boundaries"][0]["checks"][0]["live_at_deadline"])==[1,2]
        limited=analyze("repeated","--constraint-engine",mode,"--max-loop-iterations","1",*contracts(rules2))
        assert limited["recovery_contracts"][0]["verdict"]=="inconclusive"
    r=analyze("entry","--constraint-engine","smt","--repair","maxsmt-cegis",*contracts(rules[:2]))
    assert r["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS", (r["cegis"]["reason"], [(i["fields"],i["verification"]["reason"],i["verification"]["counterexamples"]) for i in r["cegis"]["iterations"]])
    r=analyze("custom","--constraint-engine","smt","--repair","maxsmt-cegis")
    assert r["cegis"]["status"]=="UNVERIFIED"
    assert "custom factory product destructor" in r["cegis"]["reason"]
    for rule in ("zero entry release_by factory-call:0 exit","bad entry release_by file:@7 exit"):
        proc=subprocess.run([tool,"-p",root,"--entry","entry",*contracts([rule]),source],capture_output=True)
        assert proc.returncode!=0
print("File-qualified and factory call targets passed, including same-line calls, repeated allocations and repair re-execution.")

