#include <memory>

struct Cell {
    std::shared_ptr<Cell> next, child;
#ifdef SPCYCLE_REPLAY
    int id=++serial;
    ~Cell() { destroyed.push_back(id); }
#endif
};
using Owner=std::shared_ptr<Cell>;
#ifndef SPCYCLE_REPLAY
#define WATCH(x)
#define POINT(tag)
#endif

void detach(Owner& a) { a->next.reset(); }
void cleanup_pair(bool clean) {
    auto a=std::make_shared<Cell>(); // @alloc A
    auto b=std::make_shared<Cell>(); // @alloc B
    auto t=std::make_shared<Cell>(); // @alloc T
    auto u=std::make_shared<Cell>(); // @alloc U
    WATCH(a); WATCH(b); WATCH(t); WATCH(u);
    a->next=b;
    b->next=a;
    b->child=t;
    t->next=u;
    b.reset();
    t.reset();
    u.reset(); POINT(before)
    if (clean) {
        detach(a); POINT(detached)
    }
    a.reset(); POINT(deadline)
}

void shared_tail() {
    auto a=std::make_shared<Cell>(); // @alloc P
    auto b=std::make_shared<Cell>(); // @alloc Q
    auto t=std::make_shared<Cell>(); // @alloc V
    WATCH(a); WATCH(b); WATCH(t);
    a->next=a;
    b->next=b;
    a->child=t;
    b->child=t;
    a.reset();
    b.reset(); POINT(independent)
    t.reset(); POINT(joined)
}

Owner transfer() {
    auto p=std::make_shared<Cell>(); // @alloc R
    auto q=std::make_shared<Cell>(); // @alloc S
    WATCH(p); WATCH(q);
    p->next=p;
    p->child=q;
    return p;
}

void scope_cleanup() {
    {
        auto a=std::make_shared<Cell>(); // @alloc L
        auto b=std::make_shared<Cell>(); // @alloc M
        WATCH(a); WATCH(b);
        a->child=b;
        b.reset(); POINT(scope_live)
    } POINT(scope_end)
}

Owner fresh_cell() { return std::make_shared<Cell>(); } // @alloc F
void repeated_site() {
    auto kept=fresh_cell();
    auto dropped=fresh_cell();
    WATCH(kept); WATCH(dropped);
    kept->next=kept;
    dropped.reset(); POINT(one_dead)
}

void columns() {
    auto a=std::make_shared<Cell>(), b=std::make_shared<Cell>(); // @alloc C
    WATCH(a); WATCH(b);
    b->next=b;
}

void opaque_sink(Owner);
void unknown_root() {
    auto o=std::make_shared<Cell>(); // @alloc O
    WATCH(o);
    o->next=o;
    opaque_sink(o);
}
void absent(bool create) {
    if (create) return;
    if (create) {
        auto x=std::make_shared<Cell>(); // @alloc X
        x.reset(); POINT(never)
    }
}

void cutoff_sibling(bool spin) {
    auto a=std::make_shared<Cell>();
    a->next=a;
    if (spin) while (spin) {}
}
