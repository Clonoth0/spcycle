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
void exercise(bool flag) {
    auto a=std::make_shared<Node>();
    auto b=std::make_shared<Node>();
    auto c=std::make_shared<Node>();
    a->next=b; b->next=c; c->next=a; if(!flag) cut(b);
}
int main(int argc,char**) {
    exercise(argc>1);
#ifdef WATCH
    std::printf("%d\n", 3-freed);
#endif
}
