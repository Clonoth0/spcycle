"""Independent positive and negative controls for active and exit scans."""
from pathlib import Path
import json, os, sys, subprocess, tempfile
src=r"""
#include <memory>
#include <cstdio>
#include <sanitizer/lsan_interface.h>
struct N { std::shared_ptr<N> next; };
__attribute__((noinline)) void link(bool keep) {
    auto p=std::make_shared<N>();
    p->next=p;
    if (!keep) p->next.reset();
}
int main(int argc,char**) {
    link(argc>1);
    std::printf("%d\n",__lsan_do_recoverable_leak_check());
    std::fflush(stdout);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    cpp=Path(tmp)/'control.cpp'
    cpp.write_text(src)
    exe=Path(tmp)/'control'
    subprocess.run(['clang++','-std=c++17','-O0','-g','-no-pie','-fsanitize=address',cpp,'-o',exe],check=True)
    results=[]
    for positive in (False,True):
        r=subprocess.run([exe]+['retain']*positive,capture_output=True,text=True,
                         env=dict(os.environ,ASAN_OPTIONS='detect_leaks=1',LSAN_OPTIONS='exitcode=23'))
        results.append(dict(positive=positive,active=int(r.stdout),exit=r.returncode,stderr=r.stderr))
        print(positive,r.stdout.strip(),r.returncode)
    with Path(sys.argv[1]).open('x') as f:
        json.dump(dict(src=src,runs=results),f,indent=2)
    assert [(r['active'],r['exit']) for r in results]==[(0,0),(1,23)]