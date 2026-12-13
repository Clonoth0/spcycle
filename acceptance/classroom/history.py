"""Compile two exact Git blobs and compare the full API with a one-child projection."""
import hashlib, json, subprocess, sys, tempfile
from pathlib import Path
here=Path(__file__).resolve().parent
tool,headers,out=[Path(p).resolve() for p in sys.argv[1:]]
out.mkdir(parents=True,exist_ok=False)
commit="26431bc405daca6eebdf3b2266775df98baa9cc6"
blobs={"before":"dca5e6dca0cfa3e8aab2da59047e3067ff6bf350","after":"aa4fa074dea4c8b99c5e97173e52914109dfde76"}
def run(args):
    return subprocess.check_output(args,text=True,timeout=85)
with tempfile.TemporaryDirectory() as tmp:
    w=Path(tmp)
    def analyze(p,label,opts=()):
        (w/"compile_commands.json").write_text(json.dumps([dict(directory=tmp,file=str(p),
                    arguments=["g++","-std=c++17","-I"+tmp,"-c",str(p)])]))
        cmd=[tool,"-p",tmp,"--format","json","--entry","exercise",*opts,p]
        d=run_session(cmd,confirm) if opts else json.loads(run(cmd))
        (out/(label+".json")).write_text(json.dumps(d,indent=2)+"\n")
        print(label,d.get("analysis_status"),d.get("limitation"),(d.get("cegis") or {}).get("selected"),flush=True)
        return d
    sys.path.insert(0,str(here.parents[1]))
    from cegis_replay import run_session
    native={}
    def variant(field):
        code=(here/"projection.cpp").read_text()
        if field:
            code=code.replace("shared_ptr<TreeNode> "+field+";","weak_ptr<TreeNode> "+field+";")
        trace=code.replace("void checkpoint() {}", """#include <cstdio>
std::weak_ptr<TreeNode> r, l;
void checkpoint() { std::printf("%d ", !l.expired()); }
""").replace("leaf->parent=root;","r=root; l=leaf; leaf->parent=root;")
        trace=trace.replace("exercise(); }",'exercise(); std::printf("%d %d",!r.expired(),!l.expired()); }')
        (w/"replay.cpp").write_text(trace)
        run(["g++","-std=c++17",w/"replay.cpp","-o",w/"replay"])
        return list(map(int,run([w/"replay"]).split()))
    original=variant(None)
    def confirm(req):
        fail=req["counterexample"]
        if req["fields"]!=["TreeNode::child"] or fail["contract"]!="leaf_live" or fail["kind"]!="live_before":
            return dict(request=req,verdict="unknown")
        edit=variant("child")
        return dict(request=req,verdict="confirmed" if original[0]==1 and edit[0]==0 else "mismatch",
                    observation=dict(original=original,edit=edit))
    for label,blob in blobs.items():
        data=(headers/label/"node.h").read_bytes()
        assert hashlib.sha1(b"blob "+str(len(data)).encode()+b"\0"+data).hexdigest()==blob
        (w/"node.h").write_bytes(data)
        p=here/"upstream.cpp"
        run(["g++","-std=c++17","-DWATCH","-I"+tmp,p,"-o",w/"native"])
        native[label]=[list(map(int,run([w/"native"]).split())) for _ in range(2)]
        print(label,native[label],flush=True)
        assert native[label]==[[2,1,*([1,1] if label=="before" else [0,0])]]*2
        analyze(p,label)
    (out/"native.json").write_text(json.dumps(dict(commit=commit,blobs=blobs,native=native,
            tool=hashlib.sha256(tool.read_bytes()).hexdigest()),indent=2)+"\n")
    p=here/"projection.cpp"
    (w/"costs").write_text("allow TreeNode::child 1\nallow TreeNode::parent 1\n")
    (w/"contract").write_text("leaf_live exercise live_before 10 14\n")
    d=analyze(p,"projection",["--replay-stdio","--repair","maxsmt-cegis","--repair-cost",w/"costs","--behavior-contracts",w/"contract"])
    if d["cegis"]["status"]=="VERIFIED_WITHIN_BOUNDS" and d["cegis"]["iterations"][-1]["fields"]==["TreeNode::parent"]:
        selected=variant("parent")
        assert selected==[1,0,0] and original==[1,1,1]
        (out/"replay.json").write_text(json.dumps(dict(original=original,selected=selected))+"\n")
        code=p.read_text().replace("shared_ptr<TreeNode> parent","weak_ptr<TreeNode> parent")
        p=out/"patched.cpp"
        p.write_text(code)
        post=analyze(p,"post")
        assert post["analysis_status"]=="complete" and not post["diagnostics"]
    else: raise RuntimeError("no verified parent edit")
