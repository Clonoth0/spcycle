"""Compare static owner cells with independent C++ destructor counters, per process."""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

tool = Path(sys.argv[1]).resolve()
compiler = shutil.which("g++") or "clang++"
code = r"""
#include <memory>
#include <cstdio>
#ifdef NATIVE
int destroyed=0;
#endif
struct Node {
    std::shared_ptr<Node> child;
#ifdef NATIVE
    ~Node() { ++destroyed; }
#endif
};
using Ptr = std::shared_ptr<Node>;
void held(bool clear) {
    auto x=std::make_shared<Node>(); // heldTarget
    {
        static Ptr saved; // heldRoot
        saved=x;
        if(clear) saved.reset();
    }
    x.reset();
}
void clear_ref(Ptr& ref) { ref.reset(); }
void reference() {
    auto x=std::make_shared<Node>(); // refTarget
    static Ptr share;
    share=x;
    auto& alias=share;
    x.reset();
    clear_ref(alias);
}
void replace() {
    static Ptr saved;
    auto a=std::make_shared<Node>(); // oldTarget
    auto b=std::make_shared<Node>(); // newTarget
    saved=a;
    a.reset();
    saved=b;
}
void remember(Ptr item, bool update) {
    static Ptr slot; // nestedRoot
    if(update) slot=item;
}
void repeated(bool clear) {
    auto a=std::make_shared<Node>(); // repeatTarget
    remember(a,true);
    a.reset();
    remember(a,clear);
}
void two_slots() {
    auto x=std::make_shared<Node>(); // pairTarget
    static Ptr first;
    first=x;
    { static Ptr first; // secondRoot
      first=x;
    }
    first.reset();
}
void rooted_cycle() {
    auto x=std::make_shared<Node>(); // cycleTarget
    x->child=x;
    static Ptr owner; // cycleRoot
    owner=x;
}
void copied() {
    auto x=std::make_shared<Node>(); // copiedTarget
    static Ptr holder;
    holder=x;
    auto copy=holder;
    holder.reset();
    x.reset(); // beforeDrop
    copy.reset();
}
void dynamic_init() {
    static Ptr saved=std::make_shared<Node>();
}
void tls_only() {
    thread_local Ptr saved;
}
void tls() {
    static thread_local Ptr saved;
}
#ifdef NATIVE
int main(int argc,char** argv) {
    switch (argv[1][0]) {
    case 'h': held(argc>2); break;
    case 'r': reference(); break;
    case 'o': replace(); break;
    case 'a': repeated(argc>2); break;
    case 't': two_slots(); break;
    case 'c': rooted_cycle(); break;
    case 'p': copied(); break;
    }
    std::printf("%d\n",destroyed);
}
#endif
"""
def line(tag):
    return next(i for i,s in enumerate(code.splitlines(),1) if s.endswith('// '+tag))

with tempfile.TemporaryDirectory() as tmp:
    root=Path(tmp)
    source=root/'static.cpp'
    source.write_text(code)
    args=[compiler,'-std=c++17',str(source)]
    (root/'compile_commands.json').write_text(json.dumps([dict(directory=tmp,file=str(source),arguments=args)]))
    exe=root/'native.exe'
    subprocess.run(args+['-DNATIVE','-o',str(exe)],check=True,timeout=45)
    for label,expected in [('h',0),('h 1',1),('r',1),('o',1),('a',0),('a 1',1),('t',0),('c',0),('p',1)]:
        out=subprocess.check_output([str(exe),*label.split()],timeout=10)
        assert int(out)==expected,(label,out)

    def analyze(entry,*targets):
        cmd=[str(tool),'-p',tmp,'--format','json','--entry',entry,'--constraint-engine',mode]
        if targets:
            rules=root/'rules'
            rules.write_text(''.join(f'{tag} {entry} release_by {line(tag)} {when}\n' for tag,when in targets))
            cmd+=['--contracts',str(rules)]
        d=json.loads(subprocess.check_output([*cmd,str(source)],timeout=60))
        if entry not in ('dynamic_init','tls','tls_only'):
            assert d['analysis_status']=='complete' and d['boundary_reached'], (entry,d['limitation'])
        return d

    def roots(d,tag,expected):
        obj=next(o for o in d['objects'] if o['allocation']['line']==line(tag))
        assert obj['ownership']==('rooted' if expected else 'released'), (tag,obj)
        if expected:
            root,=obj['roots']
            assert root['kind']=='static_local' and root['location']['line']==line(expected),root

    for mode in ('interval','smt'):
        for entry,tag,origin in [('held','heldTarget','heldRoot'),('repeated','repeatTarget','nestedRoot')]:
            d=analyze(entry,(tag,'exit'))
            assert d['recovery_contracts'][0]['verdict']=='confirmed'
            paths={s['witness']['clear']:s for s in d['release_boundaries'] if s['event']=='exit'}
            assert set(paths)=={True,False}, paths
            roots(paths[False],tag,origin)
            roots(paths[True],tag,None)
        d=analyze('replace',('oldTarget','exit'),('newTarget','exit'))
        roots(d['release_boundaries'][0],'oldTarget',None)
        assert [r['verdict'] for r in d['recovery_contracts']]==['satisfied','confirmed']
        roots(analyze('two_slots',('pairTarget','exit'))['release_boundaries'][0],'pairTarget','secondRoot')
        assert analyze('reference',('refTarget','exit'))['recovery_contracts'][0]['verdict']=='satisfied'
        d=analyze('rooted_cycle')
        assert d['recovery_contracts'][0]['verdict']=='exempt'
        roots(d['release_boundaries'][0],'cycleTarget','cycleRoot')
        assert d['diagnostics'][0]['roots'][0]['kind']=='static_local'
        d=analyze('copied',('copiedTarget','after:'+str(line('beforeDrop'))))
        assert d['recovery_contracts'][0]['verdict']=='confirmed'
        assert analyze('copied',('copiedTarget','exit'))['recovery_contracts'][0]['verdict']=='satisfied'
        for bad in ('dynamic_init','tls','tls_only'):
            d=analyze(bad)
            assert d['analysis_status']=='inconclusive' and 'static local' in d['limitation'],d
print('PASS: static locals in two backends, branches, overwrite, reference, copy, calls, cycle and unsupported cases')
