"""Seal and run six independent source mutations in each pinned production library (Linux)."""
from pathlib import Path
import argparse
import difflib
import hashlib
import json
import shutil
import subprocess
import tarfile
import tempfile
import time

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
TOOL=ROOT/"build-acceptance/spcycle-phase8-linux"
ARCH={"bt":"behaviortree-4.6.2.tar.gz","spd":"spdlog-v1.14.1.tar.gz"}
PINS={"bt":"b0e7e53b27feae894e2df3f3faadfdd49f2108ebccfb1bd7cc0d405ffc56cecd",
      "spd":"1586508029a7d0670dfcb2d97575dcdc242d3868a259742b69f100801ab4e16b"}
BC="src/blackboard.cpp"; BH="include/behaviortree_cpp/blackboard.h"
L="include/spdlog/async_logger-inl.h"; H="include/spdlog/async_logger.h"
P="include/spdlog/details/thread_pool-inl.h"; PH="include/spdlog/details/thread_pool.h"
# Each replacement has a pinned occurrence count. Two historical positive controls
# and ten new mutations have independent clean builds and predeclared observations.
REGISTRY=[
 ("bt","cycle_release","cycle_release",1,[(BH,"std::weak_ptr<Blackboard> parent_bb_;","std::shared_ptr<Blackboard> parent_bb_;",1),
    (BC,"parent_bb_.lock()","parent_bb_",6)]),
 ("bt","navigation_release","navigation_release",1,[(BC,"    return parent;","    static thread_local Ptr last_navigation; last_navigation=parent;\n    return parent;",1)]),
 ("bt","root_release","root_release",1,[(BC,"Blackboard::Ptr prev = parent_bb_.lock();","Blackboard::Ptr prev = parent_bb_.lock();\n  static thread_local Ptr last_anchor; last_anchor=prev;",1)]),
 ("bt","lookup_release","lookup_release",1,[(BC,"    return it->second;\n  }\n  // not found.","    static thread_local std::shared_ptr<Entry> last_lookup; last_lookup=it->second;\n    return it->second;\n  }\n  // not found.",1)]),
 ("bt","locked_release","locked_release",1,[(BC,"AnyPtrLocked Blackboard::getAnyLocked(const std::string& key)\n{\n  if(auto entry = getEntry(key))\n  {","AnyPtrLocked Blackboard::getAnyLocked(const std::string& key)\n{\n  if(auto entry = getEntry(key))\n  {\n    static thread_local std::shared_ptr<Entry> last_lock; last_lock=entry;",1)]),
 ("bt","creation_release","creation_release",1,[(BC,"storage_.insert({ key, entry });","storage_.insert({ key, entry });\n  static thread_local std::shared_ptr<Entry> last_created; last_created=entry;",1)]),
 ("spd","pool_owner","pool_expired_at_release",1,[(H,"std::weak_ptr<details::thread_pool> thread_pool_;","std::shared_ptr<details::thread_pool> thread_pool_;",1),(L,"thread_pool_.lock()","thread_pool_",2)]),
 ("spd","queued_borrow","queued_logger_alive",1,[(PH,"async_logger_ptr worker_ptr;","std::weak_ptr<async_logger> worker_ptr;",1),
    (P,"incoming_async_msg.worker_ptr->","if(auto worker=incoming_async_msg.worker_ptr.lock()) worker->",2)]),
 ("spd","producer_cache","queued_logger_expired_final",1,[(P,"    async_msg async_m(std::move(worker_ptr),","    static thread_local async_logger_ptr last_sender; last_sender=worker_ptr;\n    async_msg async_m(std::move(worker_ptr),",1)]),
 ("spd","worker_cache","released_after_drain",1,[(PH,"    q_type q_;","    async_logger_ptr last_delivered_;\n    q_type q_;",1),
    (P,"            incoming_async_msg.worker_ptr->backend_sink_it_","            last_delivered_=incoming_async_msg.worker_ptr;\n            incoming_async_msg.worker_ptr->backend_sink_it_",1)]),
 ("spd","flush_cache","pool_expired_at_release",1,[(L,"std::future<void> future = pool_ptr->post_flush","static thread_local std::shared_ptr<details::thread_pool> last_flushed; last_flushed=pool_ptr;\nstd::future<void> future = pool_ptr->post_flush",1)]),
 ("spd","sink_cache","sink_released",1,[(L,"        if (sink->should_log(msg.level)) {","        static spdlog::sink_ptr last_sink; last_sink=sink;\n        if (sink->should_log(msg.level)) {",1)])]

def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def save(path,d):path.write_text(json.dumps(d,indent=2)+"\n")
def readrun(cmd,**kwargs):return subprocess.check_output(cmd,text=True,timeout=kwargs.pop("timeout",90),**kwargs)
def probe_spd():
    s=(ROOT/"acceptance/spdlog_lifetime.cpp").read_text()
    # Ownership-injection variants can outlive the original stack callback.
    return (s.replace("std::atomic<int> stopped{0};","auto stopped=std::make_shared<std::atomic<int>>(0);")
            .replace("[&]{ ++stopped; }","[stopped]{ ++*stopped; }")
            .replace("stopped.load()","stopped->load()").replace('<< stopped\n','<< stopped->load()\n')
            .replace("    fence.reset();","    bool released_after_drain=pending_logger.expired();\n    fence.reset();")
            .replace("    std::istringstream lines", "    std::weak_ptr<spdlog::sinks::sink> sink_probe=sink; sink.reset();\n    std::istringstream lines")
            .replace('std::cout << "{',r'std::cout << "{\"released_after_drain\":"<<released_after_drain<<",\"sink_released\":"<<sink_probe.expired()<<",'+ '" << "'))

def main():
    parser=argparse.ArgumentParser();parser.add_argument("mode",choices=["seal","bt","spd"]);a=parser.parse_args()
    manifest=HERE/"injection-manifest.json"
    archives={p:ROOT/"build-acceptance"/f for p,f in ARCH.items()}
    frozen=dict(archive_sha256={p:sha(f) for p,f in archives.items()},tool=sha(TOOL),script=sha(Path(__file__)),
                bt_probe=sha(HERE/"bt_injection_probe.cpp"),spd_probe=hashlib.sha256(probe_spd().encode()).hexdigest(),
                mutations=REGISTRY,require_clean=1,timeout_s=90)
    assert frozen["archive_sha256"]==PINS
    if a.mode=="seal":
        if manifest.exists():assert json.loads(manifest.read_text())==json.loads(json.dumps(frozen))
        else:save(manifest,frozen)
        return
    assert json.loads(manifest.read_text())==json.loads(json.dumps(frozen))
    proj=a.mode;rows=[]
    with tempfile.TemporaryDirectory(prefix="phase8-"+proj+"-") as tmp:
        work=Path(tmp);build=work/"build"
        with tarfile.open(archives[proj]) as archive:archive.extractall(work,filter="data")
        src=work/("BehaviorTree.CPP-4.6.2" if proj=="bt" else "spdlog-1.14.1")
        probe=src/"final_probe.cpp"
        probe.write_text((HERE/"bt_injection_probe.cpp").read_text() if proj=="bt" else probe_spd())
        target="behaviortree_cpp" if proj=="bt" else "spdlog::spdlog_header_only"
        with (src/"CMakeLists.txt").open("a") as cm:cm.write(f"\nadd_executable(final_probe final_probe.cpp)\ntarget_link_libraries(final_probe PRIVATE {target})\n")
        options=["-DBTCPP_GROOT_INTERFACE=OFF","-DBTCPP_SQLITE_LOGGING=OFF","-DBTCPP_UNIT_TESTS=OFF",
                 "-DBTCPP_BUILD_TOOLS=OFF","-DBTCPP_EXAMPLES=OFF"] if proj=="bt" else ["-DSPDLOG_BUILD_EXAMPLE=OFF"]
        readrun(["cmake","-S",src,"-B",build,"-DCMAKE_EXPORT_COMPILE_COMMANDS=ON","-DCMAKE_BUILD_TYPE=Release",
                 "-DCMAKE_CXX_FLAGS_RELEASE=-O0 -g0",*options])
        def compile_probe():
            readrun(["cmake","--build",build,"--target","final_probe","--parallel","5"],timeout=900)
        def native(case):
            obs=readrun([build/"final_probe",case] if proj=="bt" else [build/"final_probe"],timeout=30)
            return int(obs) if proj=="bt" else json.loads(obs)
        def analyze(case):
            return json.loads(readrun([TOOL,"-p",build,"--entry",case if proj=="bt" else "main",
                    "--constraint-engine","smt","--repair","maxsmt-cegis","--format","json",probe]))
        compile_probe()
        db=json.loads((build/"compile_commands.json").read_text())
        command,=[x for x in db if Path(x["file"])==probe]
        cases=[r for r in REGISTRY if r[0]==proj]
        clean={case:native(case) for _,case,_,_,_ in cases}
        clean_static={case:analyze(case) for case in (clean if proj=="bt" else ["main"])}
        for _,case,metric,expected,edits in cases:
            old={p:(src/p).read_text() for p,_,_,_ in edits}
            row=dict(id=case,metric=metric,original=clean[case],expected=expected,patch=[],entry=case if proj=="bt" else "main")
            try:
                for p,before,after,count in edits:
                    f=src/p;s=f.read_text();assert s.count(before)==count,(case,p,before,s.count(before))
                    f.write_text(s.replace(before,after))
                for p,s in old.items():
                    row["patch"]+=list(difflib.unified_diff(s.splitlines(),(src/p).read_text().splitlines(),fromfile="a/"+p,tofile="b/"+p,lineterm=""))
                compile_probe()
                obs=native(case)
                row["variant"]=obs
                baseline=clean[case] if proj=="bt" else clean[case][metric]
                actual=obs if proj=="bt" else obs[metric]
                row["reproduced"]=baseline==expected and actual!=expected
                row["report"]=analyze(case)
                row["verified_candidate"]=row["report"]["cegis"]["selected"]
                # A generated edit must be independently applied before counting a repair hit.
                row["native_verified_repair"]=False
                if row["verified_candidate"]:raise RuntimeError("generated candidate requires native adjudication")
            finally:
                for p,s in old.items():(src/p).write_text(s)
            rows.append(row);print(proj,case,row["reproduced"],row["report"]["cegis"]["status"],flush=True)
        compile_probe()
        for row in rows:
            row["control_after_restore"]=native(row["id"])
            assert row["control_after_restore"]==row["original"]
        save(HERE/("injections-"+proj+".json"),dict(tool=sha(TOOL),archive=PINS[proj],compile_command=command,
             database_sha256=sha(build/"compile_commands.json"),baseline_static=clean_static,runs=rows))
if __name__=="__main__":main()

