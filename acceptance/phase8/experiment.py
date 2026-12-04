"""Run the sealed study. Preserve every measured run including cutoffs and watchdogs."""
import argparse
import ctypes
from ctypes import wintypes
from collections import Counter
import gzip
import json
import math
from pathlib import Path
import statistics
import subprocess
import threading
from time import perf_counter
from freeze import HERE, ROOT, WORK, INPUT, verify, native, write

class Counters(ctypes.Structure):
    _fields_=[("cb",wintypes.DWORD),("faults",wintypes.DWORD)]+[(k,ctypes.c_size_t) for k in
                ("peak_working_set","working_set","peak_paged","paged","peak_nonpaged","nonpaged","pagefile","peak_pagefile")]

def peak_memory(proc):
    m=Counters();m.cb=ctypes.sizeof(m)
    if not ctypes.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(proc._handle)),ctypes.byref(m),m.cb):
        raise ctypes.WinError()
    return m.peak_working_set

def bits(ids):
    return sum(1<<(i-1) for i in ids)

def replay_request(case,q):
    f=q["counterexample"]; bit=f["witness"].get("drop")
    if case["suite"]!="repairs" or not isinstance(bit,bool):return "U",{}
    mask=sum(1<<"abc".index(name.split("::")[-1]) for name in q["fields"])
    before,end=native(case["entry"],"repairs",mask,int(bit))
    if f["kind"]=="live_before":
        failed=f["contract"]==case["entry"]+"_live" and not before&(1<<case["target"])
    elif f["kind"]=="release_by":
        instance=int(f["detail"].split()[1]);failed=bool(end&(1<<(instance-1)))
    elif f["kind"]=="residual_cycle":failed=bool(end)
    else:return "U",dict(before=before,end=end)
    return ("C" if failed else "M"),dict(before=before,end=end,mask=mask,drop=bit)

def execute(manifest,case,config,budget,*,boundary=None,dump=None):
    args=[str(ROOT/"build/spcycle.exe"),"-p",str(INPUT),"--entry",case["entry"],"--format","json",
          *manifest["configs"][config]]
    for k,value in budget.items():args.extend(["--"+k.replace("_","-"),str(value)])
    if case["suite"]=="repairs" and config in ("B3","B4","B5"):
        args.extend(["--repair-cost",str(INPUT/(case["entry"]+".costs"))])
        if config!="B3":args.extend(["--behavior-contracts",str(INPUT/"business.rules")])
    if boundary:args.extend(["--boundary-line",str(boundary)])
    if dump:args.extend(["--dump-smt",str(dump)])
    args.append(str(INPUT/case["file"]))
    start=perf_counter(); feedback=[];expired=threading.Event()
    with subprocess.Popen(args,stdout=subprocess.PIPE,stdin=subprocess.PIPE,stderr=subprocess.PIPE) as proc:
        def stop():
            if proc.poll() is None:
                expired.set();proc.kill()
        timer=threading.Timer(budget["analysis_timeout_s"]+manifest["watchdog_grace_s"],stop);timer.start()
        result=None; error=None
        try:
            for line in proc.stdout:
                message=json.loads(line)
                if message.get("type")!="replay_request":
                    result=message;continue
                reply,observation=replay_request(case,message)
                feedback.append(dict(request=message,reply=reply,observation=observation))
                proc.stdin.write(reply.encode());proc.stdin.flush()
            proc.wait()
        except (ValueError,OSError) as ex:
            error=str(ex);proc.kill();proc.wait()
        finally:timer.cancel()
        runtime=round((perf_counter()-start)*1000,3)
        ram=peak_memory(proc)
        if proc.returncode or not result:error=error or proc.stderr.read().decode(errors="replace") or "invalid/missing JSON"
    status="watchdog" if expired.is_set() else "tool_error" if error else "ok"
    return dict(report=result or {},feedback=feedback,wall_ms=runtime,peak_bytes=ram,execution=status,error=error)

def classify(case,mode,raw):
    d=raw["report"]; cycles=[c for c in d.get("diagnostics",[]) if c["ownership"]=="retained"]
    pos=d.get("experimental_retained",bool(cycles))
    complete=d.get("analysis_status")=="complete" and d.get("boundary_reached") and raw["execution"]=="ok"
    truth=case["positive"]
    cell=("TP" if pos else "FN") if truth else ("FP" if pos else "TN")
    if not complete:cell="U+" if truth else "U-"
    j=d.get("joint_repair") or {}; v=d.get("repair_verification") or {}; c=d.get("cegis") or {}
    fields={f["field_id"]:f["field"] for f in j.get("fields",[])}
    selected=c.get("selected",v.get("selected",j.get("selected",[])))
    mask=None
    if case["suite"]=="repairs" and selected:mask=sum(1<<"abc".index(fields[k].split("::")[-1]) for k in selected)
    repair=c.get("status",v.get("status",j.get("status")))
    ok=None
    if mask is not None:ok=case["oracle"][str(mask)]["feasible"]
    rows=c.get("iterations",[])
    profile=d.get("solver_profile",{})
    states=d.get("explored_states",0)+(sum(r["verification"]["states"] for r in rows) if c else v.get("states",0))
    queries=d.get("predicate_queries",0)+(sum(r["verification"]["predicate_queries"] for r in rows) if c else v.get("predicate_queries",0))
    return dict(entry=case["entry"],suite=case["suite"],mode=mode,cell=cell,states=states,predicates=queries,
        solver_queries=profile.get("path_queries",0)+profile.get("optimization_queries",0),solver_us=profile.get("solver_us",0),
        candidates=len(rows) if c else int(bool(j.get("selected"))),verifications=sum(r["verification"]["states"]>0 for r in rows) if c else int(v.get("states",0)>0),
        repair=repair,mask=mask,accepted=ok,reason=d.get("limitation") or c.get("reason") or v.get("reason"),
        wall_ms=raw["wall_ms"],peak_bytes=raw["peak_bytes"],execution=raw["execution"])

def save_lines(name,rows):
    with gzip.open(HERE/(name+".jsonl.gz"),"wt",encoding="utf8") as out:
        for row in rows:out.write(json.dumps(row,separators=(",",":"))+"\n")

def functional(manifest,cases):
    outputs=[]; rows=[]; witnesses=[]; rejected=[]
    for case in cases:
        if case["suite"]=="stress":continue
        for mode in (["B1","B2"] if case["suite"]=="lifetime" else manifest["configs"]):
            dump=HERE/"queries"/case["entry"] if mode=="B2" and case["entry"] in ("path_relation_0_clear","path_relation_0_ring") else None
            run=execute(manifest,case,mode,manifest["defaults"],dump=dump)
            r=classify(case,mode,run);rows.append(r)
            outputs.append(dict(entry=case["entry"],mode=mode,**run))
            d=run["report"]
            joint=d.get("joint_repair") or {}
            names={f["field_id"]:f["field"] for f in joint.get("fields",[])}
            vs=[d.get("repair_verification")] if mode=="B4" else [i["verification"] for i in (d.get("cegis") or {}).get("iterations",[])]
            for v in vs:
                if not v or v["status"]!="REJECTED": continue
                for fail in v["counterexamples"]:
                    q=dict(fields=[names[k] for k in v["selected"]],counterexample=fail)
                    reply,obs=replay_request(case,q)
                    rejected.append(dict(entry=r["entry"],mode=mode,request=q,reply=reply,observation=obs))
            for c in d.get("diagnostics",[]):
                if c["ownership"]!="retained":continue
                # Interval diagnostics expose a witness at the release boundary.
                inputs=c.get("witness")
                if inputs is None:
                    choices=[b["witness"] for b in d["release_boundaries"] if b["event"]=="exit" and b["cycle_cores"]]
                    inputs=next((w for w in choices if dict(w)==dict(c.get("witness") or {})),None)
                    if inputs is None:
                        for w in choices:
                            conditions=c["conditions"]
                            if all(k["parameter"] in w and (w[k["parameter"]]==k["value"] if "value" in k else
                                any(lo<=w[k["parameter"]]<=hi for lo,hi in k.get("ranges",[]))) for k in conditions):
                                inputs=w;break
                if inputs is None:
                    witnesses.append(dict(entry=r["entry"],mode=mode,ok=False,reason="missing coherent input"));continue
                x=inputs.get("x",inputs.get("drop",0));y=inputs.get("y",0)
                before,end,arcs=native(r["entry"],case["suite"],0,int(x),int(y),detail=True)
                ids=[o["instance"] for o in c["objects"]]
                object_ids={o["id"]:o["instance"] for o in c["objects"]}
                edges=[(object_ids[a["from"]],object_ids[a["to"]]) for a in c["edges"]]
                ok=bool(ids) and (bits(ids)&end)==bits(ids) and all(arcs&(1<<(4*(a-1)+b-1)) for a,b in edges)
                witnesses.append(dict(entry=r["entry"],mode=mode,input=inputs,instances=ids,edges=edges,end=end,native_arcs=arcs,ok=ok))
            if case["suite"]=="lifetime":
                mid=execute(manifest,case,mode,manifest["defaults"],boundary=case["boundary"])
                outputs.append(dict(entry=r["entry"],mode=mode,checkpoint=True,**mid))
                def compare(obs,expected):
                    d=obs["report"]
                    return (d.get("analysis_status")=="complete" and d.get("boundary_reached") and
                            {bits(s["live_instances"]) for s in d.get("lifetime_snapshots",[])}=={expected})
                r["lifetime_match"]=compare(mid,case["snapshot"]) and compare(run,case["exit_bits"])
    save_lines("functional",outputs);write(HERE/"scores.json",dict(rows=rows,witnesses=witnesses,rejected=rejected))

def measured(manifest,cases,scan):
    stress=[c for c in cases if c["suite"]=="stress"]
    byname={c["entry"]:c for c in cases}
    panel=["stress_depth_12","stress_loop_6","stress_branch_6","stress_scc_9","stress_fields_5","edit_00_0"]
    if scan:
        levels=[("default",0)]+[(k,v) for k,vs in manifest["grid"].items() for v in vs if v!=manifest["defaults"][k]]
        jobs=[(byname[name],"B5" if name in ("edit_00_0","stress_fields_5") else "B2",k,v)
              for name in panel for k,v in levels]
    else:
        jobs=[(c,m,"default",0) for c in stress+[byname["edit_00_0"]] for m in manifest["configs"]]
    raw=[]
    for iteration in range(manifest["warmups"]+manifest["repetitions"]):
        # Rotate the order within each entry, interleaving the compared configurations.
        group_size=len(levels) if scan else len(manifest["configs"])
        for start in range(0,len(jobs),group_size):
            group=jobs[start:start+group_size]; offset=iteration%group_size
            for case,mode,k,v in group[offset:]+group[:offset]:
                budget=dict(manifest["defaults"])
                if k!="default":budget[k]=v
                run=execute(manifest,case,mode,budget)
                row=classify(case,mode,run)
                row.update(sweep=k,value=v,rep=iteration,budget=budget)
                raw.append(row)
        print("scan" if scan else "performance","round",iteration,"complete",flush=True)
    save_lines("budgets" if scan else "performance",raw)

if __name__=="__main__":
    p=argparse.ArgumentParser();p.add_argument("part",choices=["functional","performance","budgets"]);a=p.parse_args()
    manifest=verify();cases=json.loads((INPUT/"truth.json").read_text())
    if a.part=="functional":functional(manifest,cases)
    else:measured(manifest,cases,a.part=="budgets")

