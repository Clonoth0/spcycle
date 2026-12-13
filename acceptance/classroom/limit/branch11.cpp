#include <memory>
#ifdef WATCH
#include <cstdio>
static int freed;
#endif
struct Node {
    std::shared_ptr<Node> next;
    std::weak_ptr<Node> back;
#ifdef WATCH
    ~Node(){ ++freed; }
#endif
};
using Ptr=std::shared_ptr<Node>;
void wire(Ptr p, Ptr q){ p->next=q; }
void cut(Ptr p){ p->next.reset(); }
void exercise(bool f0,bool f1,bool f2,bool f3,bool f4,bool f5,bool f6,bool f7,bool f8,bool f9,bool f10){
auto a=std::make_shared<Node>(); auto b=std::make_shared<Node>();
if(f0) a->next=b; else a->next.reset();
if(f0) b->next=a; else b->next.reset();
if(f1) a->next=b; else a->next.reset();
if(f1) b->next=a; else b->next.reset();
if(f2) a->next=b; else a->next.reset();
if(f2) b->next=a; else b->next.reset();
if(f3) a->next=b; else a->next.reset();
if(f3) b->next=a; else b->next.reset();
if(f4) a->next=b; else a->next.reset();
if(f4) b->next=a; else b->next.reset();
if(f5) a->next=b; else a->next.reset();
if(f5) b->next=a; else b->next.reset();
if(f6) a->next=b; else a->next.reset();
if(f6) b->next=a; else b->next.reset();
if(f7) a->next=b; else a->next.reset();
if(f7) b->next=a; else b->next.reset();
if(f8) a->next=b; else a->next.reset();
if(f8) b->next=a; else b->next.reset();
if(f9) a->next=b; else a->next.reset();
if(f9) b->next=a; else b->next.reset();
if(f10) a->next=b; else a->next.reset();
if(f10) b->next=a; else b->next.reset();
}
