"""Exercise boolean entry paths, actual upstream rewrites and a rejected business contract."""
import argparse
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"acceptance/phase18"))
import study
from bt_cache_repair import apply_selected

PROBE='''#include <behaviortree_cpp/blackboard.h>
#include <iostream>
using Board=BT::Blackboard;
int retention(bool keep) {
    auto board=Board::create();
    if (keep) {
        board->set("held",17);
        std::weak_ptr<Board::Entry> watched=board->getEntry("held");
        board.reset();
        return watched.expired();
    }
    board->set("free",17);
    std::weak_ptr<Board::Entry> watched=board->getEntry("free");
    board.reset();
    return watched.expired();
}
int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::cout<<retention(argv[1][0]=='1')<<"\\n";
}
'''
def run(args):
    return subprocess.check_output(args,text=True,timeout=180)
def analyze(tool,db,source,entry,extra=()):
    report=json.loads(run([tool,"-p",db,"--entry",entry,"--constraint-engine","smt","--format","json",*extra,source]))
    print(entry,report["analysis_status"],report["limitation"],flush=True)
    assert report["analysis_status"]=="complete",report["limitation"]
    return report

def guarded(tool,work,native):
    src,build,probe,_=study.prepare("bt",work)
    probe.write_text(PROBE)
    p=src/"src/blackboard.cpp"
    anchor="storage_.insert({ key, entry });"
    original=p.read_text()
    assert original.count(anchor)==1
    p.write_text(original.replace(anchor,anchor+'''
  static thread_local std::shared_ptr<Entry> history[2];
  const bool keep = key == "held";
  if (keep) {
    history[1] = history[0];
    history[0] = entry;
  } else {
    history[0].reset();
  }'''))
    def check(expected):
        r=analyze(tool,build,probe,"retention",["--repair","maxsmt-cegis"])
        traces=r["blackboard_protocol"]
        assert len(traces)==2
        outcomes={t["input"]["keep"]:t["return_value"] for t in traces}
        assert outcomes=={False:1,True:expected},outcomes
        for t in traces:
            keep=t["input"]["keep"]
            assert [d["taken"] for d in t["cache_decisions"]]==[keep,keep,not keep]
            contract,=t["contracts"]
            assert contract["verdict"]==("satisfied" if t["return_value"] else "violated")
        values=[]
        if native:
            study.compile_native(build)
            values=[[int(run([build/"final_probe",str(int(bit))])) for bit in [False,True]] for _ in range(3)]
            assert values==[[1,expected]]*3
        return dict(report=r,native=values)
    before=check(0)
    patch=apply_selected(src,before["report"])
    after=check(1)
    assert not after["report"]["cegis"]["selected"]
    return dict(before=before,patch=patch,after=after)

def business(tool,work):
    source=ROOT/"tests/guarded_cases.cpp"
    compiler=shutil.which("g++")
    (work/"compile_commands.json").write_text(json.dumps([dict(directory=str(work),file=str(source),
        arguments=[compiler,"-std=c++17","-c",str(source)])]))
    rules=work/"contracts"
    rules.write_text("completed guarded_commit return_in 1\n")
    policy=work/"policy"
    policy.write_text("allow Task::cached 1\n")
    failed=analyze(tool,work,source,"guarded_commit",["--repair","maxsmt","--verify-repair","--repair-cost",policy,"--behavior-contracts",rules])
    proof=failed["repair_verification"]
    assert proof["status"]=="REJECTED" and any(c["witness"]["keep"] is True and c["kind"]=="return_in" for c in proof["counterexamples"]),proof
    single=analyze(tool,work,source,"exclusive",["--repair","maxsmt-cegis"])
    assert not single["cegis"]["selected"] and not any(d["ownership"]=="retained" for d in single["diagnostics"])
    native={}
    for mode,switch in [("original",[]),("trial",["-DWEAK_CACHE"])]:
        exe=work/"native"
        run([compiler,"-std=c++17","-DNATIVE",*switch,source,"-o",exe])
        native[mode]={entry:[list(map(int,run([exe,entry,str(b)]).split())) for b in (0,1)]
                      for entry in ("exclusive","guarded_commit")}
        assert native[mode]["exclusive"]==[[0,2],[0,2]]
    assert native["original"]["guarded_commit"]==[[1,2],[1,0]]
    assert native["trial"]["guarded_commit"]==[[1,2],[0,2]]
    return dict(rejection=failed,exclusive=single,native=native)
if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("tool",type=Path)
    p.add_argument("--output",type=Path)
    a=p.parse_args()
    if not (ROOT/"build-acceptance"/study.ARCH["bt"]).is_file(): sys.exit(77)
    with tempfile.TemporaryDirectory(prefix="conditional-") as d:
        work=Path(d)
        result=dict(business=business(a.tool.resolve(),work),retention=guarded(a.tool.resolve(),work,bool(a.output)))
        if a.output: a.output.write_text(json.dumps(result,indent=2)+"\n")
