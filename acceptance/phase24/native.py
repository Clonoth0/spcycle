"""Instrument a temporary copy for chronological events, never the analyzed translation unit."""
import json
import shlex
import subprocess
from pathlib import Path
from freeze import HERE, digest, read

PIN=HERE.parent/"phase20/signals-truth.json"
def run(command):
    return subprocess.check_output(command,text=True,timeout=180)

def instrument(source):
    support = """
namespace trace {
std::string phase="setup", events;
int depth=0;
void emit(const std::string& event) {
    if (!events.empty()) events+=",";
    events+=event;
}
void write(char what) { emit(std::to_string(depth)+what); }
}
"""
    code={"SUPPORT":support,"TARGET":"trace::write('T');","MARKER":"trace::write('M');",
          "DESTRUCTOR":'~Target(){trace::emit("D@"+trace::phase);}',
          "ENTER":'trace::emit(">"); ++trace::depth; trace::phase="inner";',
          "LEAVE":'trace::emit("<"); --trace::depth; trace::phase="outer";',
          "OUTER":'trace::depth=1; trace::phase="outer";',
          "RETURNED":'trace::depth=0; trace::phase="returned";',
          "PRINT":'std::cout << " " << trace::events;'}
    for phase in ("RESET_BEFORE","RESET_BETWEEN","FINAL_RESET","CLEANUP","EXIT"):
        code[phase]=f'trace::phase="{phase.lower()}";'
    for key,value in code.items():
        marker=f"/* TRACE_{key} */"
        assert marker in source,marker
        source=source.replace(marker,value)
    assert "/* TRACE_" not in source
    return source

class Probe:
    def __init__(self,work,boost,reg):
        self.work=work
        self.reg=reg
        self.src=work/"probe.cpp"
        self.src.write_bytes((HERE/"probe.cpp").read_bytes())
        self.include=work/"include"
        self.include.mkdir()
        (self.include/"boost").symlink_to(boost.resolve(),target_is_directory=True)
        self.cli=["g++","-std=c++17","-pthread","-I",str(self.include)]
        (work/"compile_commands.json").write_text(json.dumps([dict(directory=str(work),file=str(self.src),
                                                 arguments=[*self.cli,"-c",str(self.src)])]))
    def matrix(self):
        traced=self.work/"traced.cpp"
        traced.write_text(instrument(self.src.read_text()))
        for name,unit in (("ordinary",self.src),("traced",traced)):
            dep=self.work/(name+".d")
            run([*self.cli,"-MMD","-MF",dep,unit,"-o",self.work/name])
            deps=shlex.split(dep.read_text().replace(chr(92)+"\n"," "))[1:]
            actual={p.relative_to(self.include).as_posix():digest(p) for d in deps if (p:=Path(d)).is_relative_to(self.include)}
            assert actual==read(PIN)["headers"]
        result={}
        for entry in self.reg["cases"]:
            trials=[]
            for _ in range(self.reg["repetitions"]):
                pair=[]
                for drop in self.reg["inputs"]:
                    args=[entry,str(int(drop))]
                    plain=run([self.work/"ordinary",*args]).strip()
                    number,stream=run([self.work/"traced",*args]).split()
                    assert number==plain and 0<=int(number)<10**6
                    digits=[int(number)//10**i%10 for i in range(6)]
                    events=stream.split(",")
                    writes=[ev for ev in events if ev in ("1T","2T","1M","2M")]
                    deaths=[ev[2:] for ev in events if ev.startswith("D@")]
                    assert len(deaths)==1 and events.count(">")==events.count("<")==1
                    enter,leave=events.index(">"),events.index("<")
                    assert enter<leave and all(ev[0]==("2" if enter<i<leave else "1")
                        for i,ev in enumerate(events) if ev in writes)
                    assert digits[1]==sum(w.endswith("T") for w in writes) and digits[2]==sum(w.endswith("M") for w in writes)
                    pair.append(dict(digits=digits,events=events,writes=writes,
                                     inner=sum(w.startswith("2") for w in writes),
                                     outer=sum(w.startswith("1") for w in writes),destructor=deaths[0],destructions=len(deaths)))
                trials.append(pair)
            result[entry]=trials
        return result
