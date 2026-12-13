"""Fixed paired cases. No observations from the tested tools enter this module."""
SEEDS = [173, 571, 941]
BUDGET = 256
# First edge, return edge for a unique solution, mutually exclusive return edge.
RARE = [
    ('sum', 'x+y==137', 'x-y==23', 'x-y==24'),
    ('double', '2*x+y==386', 'x+2*y==367', 'x+2*y==368'),
    ('triple', '3*x+y==545', 'x-y==79', 'x-y==80'),
    ('offset', 'y==x+43', 'x+y==317', 'x+y==318'),
    ('scale', 'x==2*y+7', 'x+y==259', 'x+y==260'),
    ('mix', 'x+3*y==614', '2*x-y==115', '2*x-y==116'),
]
# (setup, how to release target at the deadline)
# Returned cache stored by caller in a process-wide owner. Static case uses its own slot.
CACHE = [
    ('field', ['cache->next=t;'], 'cache->next.reset();'),
    ('nested', ['cache->next=std::make_shared<Node>();', 'cache->next->next=t;'], 'cache->next->next.reset();'),
    ('copies', ['cache->next=t;', 'cache->alt=cache->next;', 'cache->next.reset();'], 'cache->alt.reset();'),
    ('static', ['static Ptr saved;', 'saved=t;'], 'saved.reset();'),
]
# (setup, release moved across the deadline, teardown)
PHASE = [
    ('lease', ['auto lease=t;'], 'lease.reset();', ''),
    ('slot', ['auto slot=std::make_shared<Node>();', 'slot->next=t;'], 'slot->next.reset();', 'slot.reset();'),
    ('cycle', ['auto peer=std::make_shared<Node>();','t->next=peer;', 'peer->next=t;'],
     'peer->next.reset();','peer.reset();'),
    ('unrooted', ['std::weak_ptr<Node> watch=t;', 't->next=t;'],
     'if(auto q=watch.lock()){ q->next.reset(); }','watch.reset();'),
]
HEADER = """#include <memory>
#ifdef ORACLE
#include <cstdio>
static int live=0, at_due=-1;
static const void* target;
static bool dead;
#endif
#ifdef SCAN
#include <sanitizer/lsan_interface.h>
#include <cstdio>
static int scan=-1;
#endif
struct Node {
    std::shared_ptr<Node> next,alt;
#ifdef ORACLE
    Node(){++live;}
    ~Node(){--live; if(this==target) dead=true;}
#endif
};
using Ptr=std::shared_ptr<Node>;
"""
DRIVER = r"""
#if defined(FUZZ)
#include <cstdio>
#include <cstdint>
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* p, size_t n) {
    int x=n?p[0]:0, y=n>1?p[1]:0;
    exercise(x,y);
    std::printf("%d\n",256*x+y);
    return 0;
}
#elif defined(DRIVER)
#include <cstdio>
int main(){
    int v;
    while(std::scanf("%d",&v)==1){
#ifdef ORACLE
        int old=live;
#endif
        exercise(v/256,v%256);
#ifdef ORACLE
        if(live!=old) std::printf("%d %d\n",v,live-old);
#endif
    }
    return 0;
}
#endif
"""
DUE = """#ifdef ORACLE
    at_due=!dead;
#endif
#ifdef SCAN
    scan=__lsan_do_recoverable_leak_check();
#endif"""
TAIL = """
#ifdef ORACLE
    std::printf("%d %d %d\\n",at_due,!dead,live);
#endif
#ifdef SCAN
    std::printf("%d\\n",scan);
#endif
    return 0;
}
#endif
"""

def cases():
    for name, first, yes, no in RARE:
        for pos,second in [(True,yes),(False,no)]:
            code=HEADER+f"""void exercise(int x,int y){{
    if(x<0 || y<0 || x>255 || y>255) return;
    auto p=std::make_shared<Node>();
    auto q=std::make_shared<Node>();
    if({first}) p->next=q;
    if({second}) q->next=p;
}}
"""+DRIVER
            yield item('rare',name,pos,code)
    for group,spec in [('cache',CACHE),('phase',PHASE)]:
        for name,setup,release,*cleanup in spec:
            for pos in [True,False]:
                cache=group=='cache'
                lines=[HEADER,('Ptr' if cache else 'void')+' exercise(){',
                       '    auto t=std::make_shared<Node>(); // TARGET',
                       '#ifdef ORACLE','    target=t.get();','#endif']
                if cache:
                    lines+=['    auto cache=std::make_shared<Node>();']
                lines+=['    '+s for s in setup]
                if not pos:
                    if name=='unrooted':
                        lines+=['    t->next.reset();']
                    else:
                        lines+=['    '+release]
                lines+=['    t.reset(); // DUE']
                if cache:
                    lines+=['    return cache;', '}', '#ifdef DRIVER', 'static Ptr server;',
                            'int main(){','    server=exercise();',DUE]
                else:
                    lines+=[DUE]
                    if pos:
                        lines+=['    '+release]
                    lines+=['    '+cleanup[0],'}','#ifdef DRIVER','int main(){','    exercise();']
                yield item(group,name,pos,'\n'.join(lines)+TAIL)

def item(group,name,pos,code):
    ident=group+'_'+name+('_late' if pos else '_ok')
    if group=='rare':
        ident=group+'_'+name+('_ring' if pos else '_clear')
    rule=''
    if group!='rare':
        markers={x:i for i,line in enumerate(code.splitlines(),1)
                 for x in ['TARGET','DUE'] if '// '+x in line}
        when='exit' if group=='cache' else 'after:'+str(markers['DUE'])
        rule=f"deadline exercise release_by {markers['TARGET']} {when}\n"
    return dict(id=ident,group=group,positive=pos,source=code,contract=rule)
