"""Reissue the default verification runs, then compile the selected fields in the stress programs."""
import gzip
import json
import re
import shutil
import subprocess
from collections import defaultdict

from experiment import execute
from freeze import HERE, INPUT, WORK, verify, write


def build(source, mask):
    src = source.replace("#include <memory>", "#include <memory>\n#include <vector>\n#include <iostream>\n"
                         "#include <string>\nstruct S; std::vector<std::weak_ptr<S>> probes;")
    src = re.sub(r"(auto (\w+)=std::make_shared<S>\(\);)", r"\1 probes.emplace_back(\2);", src)
    for i in range(6):
        if mask & (1<<i):
            src = src.replace(f"std::shared_ptr<S> f{i};",f"std::weak_ptr<S> f{i};")
    driver = WORK/f"stress-probe-{mask}.cpp"
    driver.write_text(src,encoding="utf8")
    exe = driver.with_suffix(".exe")
    subprocess.run([shutil.which("g++"),"-std=c++17","-O1",driver,"-o",exe],check=True,timeout=120)
    return exe


def main():
    manifest=verify()
    tasks=[r for r in json.loads((INPUT/"truth.json").read_text(encoding="utf8")) if r["suite"]=="stress"]
    runs=[]
    requests=defaultdict(set)
    source=(INPUT/"stress.cpp").read_text(encoding="utf8")
    body=['int main(int argc,char**argv){ if(argc!=2)return 2; std::string entry=argv[1];']
    for t in tasks:
        e=t["entry"]
        width=t["level"] if t["family"]=="branch" else 0
        args=",".join(f"bool(bits & (1<<{i}))" for i in range(width))
        body.append(f'if(entry=="{e}"){{for(int bits=0;bits<{1<<width};++bits){{probes.clear();{e}({args});')
        body.append('bool live=false; for(auto w:probes)live |= !w.expired();std::cout<<live;')
        cleanup=" ".join(f"p->f{i}.reset();" for i in range(6))
        body.append('for(auto w:probes)if(auto p=w.lock()){'+cleanup+'}}return 0;}')
        requests[0].add(e)
    source += "\n"+"\n".join(body)+"return 3;}\n"
    with gzip.open(HERE/"performance.jsonl.gz","rt",encoding="utf8") as stream:
        measured={(r["entry"],r["mode"],r["repair"]) for r in map(json.loads,stream) if r["rep"]>0}
    for t in tasks:
        for mode in ("B4","B5"):
            raw=execute(manifest,t,mode,manifest["defaults"])
            assert raw["execution"]=="ok"
            d=raw["report"]; v=d["repair_verification" if mode=="B4" else "cegis"]
            e=t["entry"]
            assert (e,mode,v["status"]) in measured
            row=dict(entry=e,mode=mode,status=v["status"],mask=None)
            if v["status"]=="VERIFIED_WITHIN_BOUNDS":
                fields={f["field_id"]:f["field"] for f in d["joint_repair"]["fields"]}
                mask=sum(1<<int(fields[i].split("::f")[-1]) for i in v["selected"])
                requests[mask].add(e)
                row.update(mask=mask,fields=[fields[i] for i in v["selected"]])
            runs.append(row)
    observations={}
    for mask,entries in requests.items():
        exe=build(source,mask)
        for e in sorted(entries):
            observations[e,mask]=subprocess.check_output([exe,e],text=True,timeout=15).strip()
    for t in tasks:
        assert ("1" in observations[t["entry"],0])==t["positive"]
    for row in runs:
        if row["mask"] is not None:
            obs=observations[row["entry"],row["mask"]]
            row.update(inputs=len(obs),ok=bool(obs) and set(obs)=={"0"})
    write(HERE/"stress-audit.json",dict(runs=runs,native=[dict(entry=e,mask=m,domain_live=obs)
                for (e,m),obs in sorted(observations.items())]))
    assert all(r["ok"] for r in runs if r["mask"] is not None)
    print("Checked",len(tasks),"originals and",sum(r['mask'] is not None for r in runs),"verified selections")


if __name__=="__main__":
    main()
