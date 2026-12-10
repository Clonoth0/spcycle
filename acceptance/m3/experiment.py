"""Register native observations, freeze a tested analyzer, then score the sealed inputs once."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

here = Path(__file__).resolve().parent
root = here.parents[1]
inputs = here / "inputs"
reg = json.loads((here / "registry.json").read_text())
build = root / "build/m3-experiment"
build.mkdir(parents=True, exist_ok=True)
def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def hashes(files):
    return {str(p.relative_to(root)):sha(p) for p in sorted(files)}
def write_once(p, data):
    with p.open("x", encoding="utf8") as f:
        json.dump(data,f,indent=2)
        f.write("\n")
def manifest():
    return hashes([*inputs.glob("*"),here/"registry.json",Path(__file__).resolve()])
def run(cmd):
    return subprocess.check_output(cmd,timeout=120,text=True)
def arguments(case):
    libs=root/"build-acceptance"
    flags=["-std=c++17","-pthread","-I"+str(inputs)]
    fam=case["family"]
    if fam=="bt": flags+=["-I"+str(libs/"BehaviorTree.CPP-4.6.2/include")]
    if fam=="spd": flags+=["-I"+str(libs/"spdlog-1.14.1/include")]
    if fam=="signals":
        dest=build/"include"
        dest.mkdir(exist_ok=True)
        if not (dest/"boost").exists():
            (dest/"boost").symlink_to(Path(os.getenv("BOOST_SIGNALS_INCLUDE","/mnt/e/anaconda3/Library/include/boost")),target_is_directory=True)
        flags+=["-I"+str(dest)]
    return flags
def native(source, flags, work):
    exe=work/"native"
    run(["g++",*flags,"-DM3_NATIVE",str(source),"-o",str(exe)])
    return list(map(int,run([str(exe)]).split()))
def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("phase",choices=["truth","freeze","score"])
    parser.add_argument("--tool",type=Path)
    a=parser.parse_args()
    if a.phase=="truth":
        data={}
        with tempfile.TemporaryDirectory() as tmp:
            for c in reg["cases"]:
                data[c["id"]]=native(inputs/(c["id"]+".cpp"),arguments(c),Path(tmp))
                assert data[c["id"]]==c["original"],c
        write_once(here/"truth.json",dict(manifest=manifest(),native=data,compiler=run(["g++","-dumpfullversion"]).strip()))
        print(data)
        return
    truth=json.loads((here/"truth.json").read_text())
    assert truth["manifest"]==manifest(),"sealed inputs or evaluator changed"
    frozen=build/"frozen-spcycle"
    if a.phase=="freeze":
        assert a.tool and a.tool.is_file() and not (here/"freeze.json").exists()
        shutil.copy2(a.tool,frozen)
        write_once(here/"freeze.json",dict(binary=sha(frozen),truth=sha(here/"truth.json"),source=hashes([root/"CMakeLists.txt",*[p for p in (root/"src").rglob("*") if p.is_file()]])))
        return
    seal=json.loads((here/"freeze.json").read_text())
    assert sha(frozen)==seal["binary"] and sha(here/"truth.json")==seal["truth"]
    assert not (here/"scores.json").exists()
    rows=[]
    for c in reg["cases"]:
        with tempfile.TemporaryDirectory() as tmp:
            work=Path(tmp)
            src=work/(c["id"]+".cpp")
            shutil.copyfile(inputs/src.name,src)
            flags=arguments(c)
            db=[dict(directory=tmp,file=str(src),arguments=["g++",*flags,"-c",str(src)])]
            (work/"compile_commands.json").write_text(json.dumps(db))
            cmd=[str(frozen),"-p",tmp,"--entry",reg["entry"],"--format","json"]
            if c["family"]=="pulse": cmd+=["--library-summaries",str(inputs/"pulse.json")]
            row=dict(id=c["id"],positive=c["positive"],detection="unknown",repair=False)
            try:
                def report(*options):
                    return json.loads(run([*cmd,*options,str(src)]))
                def classification(d):
                    if d["analysis_status"]!="complete" or not d["boundary_reached"]: return "unknown"
                    return "cycle" if any(x["ownership"]=="retained" for x in d["diagnostics"]) else "clear"
                d=report()
                row.update(detection=classification(d),reason=d["limitation"])
                if row["detection"]=="cycle":
                    candidate=report("--repair","exit-reset")
                    row.update(repair_status=candidate["status"],repair_reason=candidate["reason"])
                    if candidate["status"]=="VERIFIED_WITHIN_BOUNDS":
                        data=src.read_bytes()
                        for e in sorted(candidate["edits"],key=lambda e:-e["byte_offset"]):
                            at=e["byte_offset"]
                            assert Path(e["file"]).samefile(src) and e["old"]=="" and data[at:at+1]==b"}"
                            data=data[:at]+e["new"].encode()+data[at:]
                        src.write_bytes(data)
                        row["edits"]=[e["new"] for e in candidate["edits"]]
                        row["post"]=classification(report())
                        row["native"]=native(src,flags,work)
                        row["repair"]=row["post"]=="clear" and row["native"]==c["goal"]
            except (ValueError,subprocess.SubprocessError,OSError) as e:
                row["error"]=str(e)
            rows.append(row)
    write_once(here/"scores.json",dict(freeze=sha(here/"freeze.json"),rows=rows))
    print(rows)
if __name__=="__main__":
    main()
