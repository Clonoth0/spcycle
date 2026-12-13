"""Reproduce VKarpick/checkers at a pinned commit and test the mapped edit on the full header."""
import argparse
import base64
import difflib
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
REPO = "VKarpick/checkers"
FILE = "checkers/src/tree/node.h"
PINS = json.loads((HERE/"history/native.json").read_bytes())


def upstream(headers, label):
    expected = PINS["blobs"][label]
    if headers:
        data = (headers/label/"node.h").read_bytes()
    else:
        url = f"https://api.github.com/repos/{REPO}/git/blobs/{expected}"
        with urllib.request.urlopen(url, timeout=30) as response:
            data = base64.b64decode(json.load(response)["content"])
    if hashlib.sha1(b"blob "+str(len(data)).encode()+b"\0"+data).hexdigest() != expected:
        raise ValueError(f"Bad Git blob for {label}")
    return data


def map_edit(code, result):
    # Manual correspondence for a single child: TreeNode::parent -> Node<T>::parent_.
    # A local lock keeps the old parent live through removeChild.
    if result["status"] != "VERIFIED_WITHIN_BOUNDS" or result["iterations"][-1]["fields"] != ["TreeNode::parent"]:
        raise ValueError("The analyzer did not select parent")
    for old,new in [
        ("std::shared_ptr<Node<T>> parent_{ nullptr };","std::weak_ptr<Node<T>> parent_;"),
        ("return parent_;","return parent_.lock();"),
        ("if (parent_ != nullptr) parent_->removeChild(", "if (auto old = parent_.lock()) old->removeChild(")
    ]:
        if code.count(old) != 1:
            raise ValueError("Unexpected source layout")
        code = code.replace(old,new)
    return code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tool",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--headers",type=Path,help="local before/node.h and after/node.h; omit to fetch Git blobs")
    args = parser.parse_args()
    out = args.output.resolve()
    tool = args.tool.resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp:
        w = Path(tmp)
        sources = {label:upstream(args.headers,label) for label in ("before","after")}
        for label,content in sources.items():
            (w/label).mkdir()
            (w/label/"node.h").write_bytes(content)
        subprocess.run([sys.executable,"-B",HERE/"history.py",tool,w,out],check=True)
        projection = json.loads((out/"projection.json").read_bytes())["cegis"]
        edited = map_edit(sources["before"].decode(),projection)
        # Record a small zero-context patch, not a copy of the upstream headers.
        diff = difflib.unified_diff(sources["before"].decode().splitlines(True),edited.splitlines(True),
                                    fromfile="a/"+FILE,tofile="b/"+FILE,n=0)
        (out/"mapped.diff").write_text("".join(diff))
        (w/"node.h").write_text(edited)
        binary = w/"native"
        subprocess.run(["g++","-std=c++17","-DWATCH","-I"+tmp,HERE/"upstream.cpp","-o",binary],check=True)
        replay = [list(map(int,subprocess.check_output([binary],timeout=10).split())) for _ in range(2)]
        if replay != PINS["native"]["after"] or replay != [[2,1,0,0]]*2:
            raise ValueError(replay)
        record = dict(repo=REPO, commit_url=f"https://github.com/{REPO}/commit/{PINS['commit']}",
                      path=FILE, blobs=PINS["blobs"], field="TreeNode::parent", mapped="Node<T>::parent_",
                      method="manual field mapping and scripted source edit", native=replay,
                      sha256=hashlib.sha256(edited.encode()).hexdigest())
        (out/"mapped.json").write_text(json.dumps(record,indent=2)+"\n")
        print("Full header, mapped patch:",replay)


if __name__ == "__main__":
    main()
