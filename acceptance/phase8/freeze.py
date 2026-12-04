"""Build native oracles and seal inputs. Re-running on a sealed directory verifies it."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import zipfile
from corpus import SEED, paths, repairs, lifetime, stress

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
WORK=ROOT/"build/phase8"
INPUT=HERE/"inputs"
MANIFEST=HERE/"manifest.json"
ARCHIVE=HERE/"frozen.zip"
DEFAULT=dict(max_call_depth=16,max_loop_iterations=5,max_states=10000,solver_timeout_ms=1000,analysis_timeout_s=60)
GRID=dict(max_call_depth=[2,8,16,32],max_loop_iterations=[0,1,5,10],max_states=[100,1000,10000,50000],
          solver_timeout_ms=[100,1000,5000],analysis_timeout_s=[10,60,120])
CONFIG=dict(B0=["--constraint-engine","smt","--experiment-independent-guards"],B1=["--constraint-engine","interval"],
            B2=["--constraint-engine","smt"],B3=["--constraint-engine","smt","--repair","maxsmt","--propose-only"],
            B4=["--constraint-engine","smt","--repair","maxsmt","--verify-repair"],
            B5=["--constraint-engine","smt","--repair","maxsmt-cegis","--replay-stdio"])

def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def rel(p):
    return Path(p).relative_to(ROOT).as_posix()

def write(p,d):
    p.write_text(json.dumps(d,ensure_ascii=False,indent=2)+"\n",encoding="utf8")

def native(entry,group,mask,x,y=0,detail=False):
    p=subprocess.run([WORK/f"{group}-{mask}.exe",entry,str(x),str(y)],capture_output=True,text=True,timeout=8,check=True)
    values=list(map(int,p.stdout.split()))
    return values if detail else values[:2]

def verify():
    d=json.loads(MANIFEST.read_text(encoding="utf8"))
    for p,h in d["files"].items():
        if sha(ROOT/p)!=h: raise ValueError(f"freeze mismatch: {p}")
    for p,h in d["dependencies"].items():
        if sha(p)!=h: raise ValueError(f"dependency mismatch: {p}")
    if sha(ARCHIVE)!=d["archive_sha256"]: raise ValueError("snapshot archive mismatch")
    return d

def main():
    if MANIFEST.exists():
        verify();print("frozen inputs verified");return
    INPUT.mkdir(exist_ok=True); WORK.mkdir(parents=True,exist_ok=True)
    compiler=Path(shutil.which("g++")).resolve()
    rows=paths(INPUT)+repairs(INPUT)+lifetime(INPUT)+stress(INPUT)
    db=[dict(directory=str(INPUT),file=str(f),arguments=[str(compiler),"-std=c++17","-c",str(f)])
        for f in sorted(INPUT.glob("*.cpp"))]
    write(INPUT/"compile_commands.json",db)
    for group in ("paths","lifetime","repairs"):
        for mask in (range(8) if group=="repairs" else [0]):
            subprocess.run([compiler,"-std=c++17","-O1","-DNATIVE",f"-DMASK={mask}",INPUT/(group+".cpp"),
                            "-o",WORK/f"{group}-{mask}.exe"],check=True,timeout=180)
    for case in rows:
        g,e=case["suite"],case["entry"]
        if g=="paths":
            truth=[native(e,g,0,x,y)[1] for x in range(8) for y in range(8)]
            assert any(truth)==case["positive"],(e,truth)
            case["native_exit_bits_x_major"]=truth
        elif g=="repairs":
            legal={}
            for mask in range(8):
                if any(w is None and mask>>i&1 for i,w in enumerate(case["costs"])):continue
                obs=[native(e,g,mask,x) for x in (0,1)]
                feasible=all((before&(1<<case["target"])) and not end for before,end in obs)
                legal[str(mask)]=dict(feasible=feasible,observations=obs,cost=sum(w for i,w in enumerate(case["costs"]) if mask>>i&1))
            case.update(oracle=legal,positive=any(end for _,end in legal["0"]["observations"]),
                        best=min((r["cost"] for r in legal.values() if r["feasible"]),default=None))
            (INPUT/(e+".costs")).write_text("\n".join(f"forbid N::{f}" if c is None else f"allow N::{f} {c}"
                                                   for f,c in zip("abc",case["costs"]))+"\n")
        elif g=="lifetime":
            case["snapshot"],case["exit_bits"]=native(e,g,0,0)
            case["positive"]=bool(case["exit_bits"])
    write(INPUT/"truth.json",rows)
    # Runtime and the exact source/test snapshot remain available even after future edits.
    files=[ROOT/"CMakeLists.txt",ROOT/"cegis_replay.py",ROOT/"实施方案.md",ROOT/"build/spcycle.exe",
           ROOT/"build-acceptance/spcycle-phase8-linux",*sorted((ROOT/"src").glob("*.*")),
           *sorted((ROOT/"tests").glob("*.*")),*sorted((ROOT/"examples").glob("*.cpp")),
           *sorted(INPUT.glob("*.*")),*[HERE/f for f in ("corpus.py","freeze.py","experiment.py")],
           *sorted(HERE.glob("*.json.in")),*sorted(WORK.glob("*.exe")),
           *[ROOT/"acceptance"/f for f in ["oracle.txt","evaluate_b.py","b_oracle.json","b_cases.cpp",
             "blackboard_holdout.cpp","spdlog_lifetime.cpp","blackboard_oracle.json","phase7-interval.json","phase7-smt.json"]]]
    files=[p for p in files if p.is_file()]
    libs=[compiler,ROOT/"build/libz3.dll",Path(shutil.which("libclang.dll"))]
    with zipfile.ZipFile(ARCHIVE,"w",compression=zipfile.ZIP_DEFLATED,compresslevel=5) as archive:
        for f in files:archive.write(f,rel(f))
    out=dict(version=1,seed=SEED,host=platform.platform(),processor=platform.processor(),
       python=platform.python_version(),compiler=subprocess.check_output([compiler,"--version"],text=True).splitlines()[0],
       defaults=DEFAULT,grid=GRID,configs=CONFIG,warmups=1,repetitions=5,parallelism=1,watchdog_grace_s=30,
       domains={"paths":"x,y in [0,7]; source returns immediately outside", "repairs":"drop=false,true", "lifetime":"no input"},
       origins={"held_out":"new constructions authored after phase 7; no rule tuning on their outputs",
                "development":"47 original entries, phases 1–7 and both upstream projects"},
       dependencies={str(p):sha(p) for p in libs},files={rel(f):sha(f) for f in files},
       archives={p.name:sha(p) for p in (ROOT/"build-acceptance").glob("*.tar.gz")},
       archive_sha256=sha(ARCHIVE))
    write(MANIFEST,out);print("sealed",len(rows),"cases",len(files),"files")

if __name__=="__main__":main()

