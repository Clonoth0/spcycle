#include <memory>
#ifdef SPCYCLE_RUNTIME_ORACLE
#include <vector>
#endif

namespace {
struct Item { std::shared_ptr<Item> next; };
#ifdef SPCYCLE_RUNTIME_ORACLE
std::vector<std::weak_ptr<Item>> probes;
auto fresh() {
    auto item = std::make_shared<Item>();
    probes.push_back(item);
    return item;
}
#else
auto fresh() { return std::make_shared<Item>(); }
#endif
void link(const std::shared_ptr<Item>& a, const std::shared_ptr<Item>& b) { a->next=b; }
}
void two_allocations() {
    auto a=fresh(), b=fresh();
    a->next=b;
}
void two_allocations_ring() {
    auto a=fresh(), b=fresh();
    a->next=b;
    b->next=a;
}
void rolling_chain() {
    auto previous=fresh();
    for (int i=0; i<4; ++i) {
        auto current=fresh();
        current->next=previous;
        previous=current;
    }
}
void last_self() {
    auto p=fresh();
    for (int i=0; i<3; ++i) { p=fresh(); }
    p->next=p;
}
void different_returns() {
    auto a=fresh(), b=fresh(), c=fresh();
    link(a,b);
    link(b,c);
}
void alias_guard(bool keep) {
    auto a=fresh(), b=fresh();
    if (keep) b=a;
    if (a==b) b->next=a;
}
void impossible_alias() {
    auto a=fresh(), b=fresh();
    if (a==b) a->next=a;
}
void incompatible_guards(bool paint, bool valid) {
    auto a=fresh(), b=fresh();
    if (paint && valid) a->next=b;
    if (!paint || !valid) b->next=a;
}
void compatible_guards(bool paint, bool valid) {
    auto a=fresh(), b=fresh();
    if (paint && valid) a->next=b;
    if (paint || valid) b->next=a;
}
void clear_before_exit() {
    auto a=fresh(), b=fresh();
    a->next=b;
    b->next=a;
    b->next.reset();
}
void opaque_sink(std::shared_ptr<void>);
void escapes() {
    auto a=fresh();
    a->next=a;
    opaque_sink(a);
}
void integer_guard(int n) {
    auto a=fresh();
    if (n>3) a->next=a;
}

void impossible_range(int n) {
    auto a=fresh(), b=fresh();
    if (n<4) a->next=b;
    if (n>=4) b->next=a;
}
void narrow_range(int n) {
    auto a=fresh();
    if (n>=4 && n<=6 && n!=5) a->next=a;
}
void nonlinear(int n) {
    auto a=fresh();
    if (n*n>3) a->next=a;
}


