#include <deque>
#include <list>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

struct Node { std::shared_ptr<Node> next; };
using P = std::shared_ptr<Node>;

#ifdef NATIVE_REPLAY
#include <cstdio>
std::weak_ptr<Node> watch;
#define OBSERVE(p) watch = p
#else
#define OBSERVE(p)
#endif

void vector_reference() {
    std::vector<P> v;
    v.push_back(std::make_shared<Node>());
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    const auto& r = v[0];
    v[0].reset();
    if (!r) b->next = b;
}

void vector_value() {
    std::vector<P> v;
    v.push_back(std::make_shared<Node>());
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    const auto r = v[0];
    v[0].reset();
    if (!r) b->next = b;
}

void move_reference() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    const P& r = std::move(a);
    if (!a) return; // Binding the reference must not consume a.
    a.reset();
    if (!r) b->next = b;
}

void reference_lifetime() {
    std::vector<P> v;
    v.push_back(std::make_shared<Node>());
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    const auto& r = v.front();
    std::weak_ptr<Node> observer = r;
    v.clear();
    // r is now dangling. Its existence must not keep the element alive.
    if (observer.expired()) b->next = b;
}

void branch_reference(bool replace) {
    std::vector<P> v;
    v.push_back(std::make_shared<Node>());
    auto b = std::make_shared<Node>();
    const auto& r = v[0];
    if (replace) v[0] = b;
    if (r == b) b->next = b;
}

void direct_reference() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    const P& r = a;
    a.reset();
    if (!r) b->next = b;
}

void vector_copy_construct() {
    std::vector<P> v;
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    v.push_back(a);
    std::vector<P> other(v);
    v.front().reset();
    a->next = other.front();
}

void reset_one(P& p, const P& q, P b) {
    p.reset();
    if (!q) b->next = b;
}

void reference_arguments() {
    std::vector<P> v;
    v.push_back(std::make_shared<Node>());
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    reset_one(v.front(), std::move(v.at(0)), b);
    if (v.back()) b->next.reset();
}

void observe_move(const P& source, P destination) {
    if (!source) destination->next = destination;
}

void moved_argument() {
    std::vector<P> v;
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    v.push_back(a);
    // The reference sees the moved-from element whichever argument binds first.
    observe_move(v.front(), std::move(v.front()));
}

void const_forwarding() {
    std::vector<P> v, copy;
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    v.push_back(a);
    const auto& r = v.front();
    copy.emplace_back(std::move(r));
    if (r) a->next = copy.back();
}

void link(const P& p) {
    if (p) p->next = p;
}

void range_const_argument() {
    std::vector<P> v;
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    v.push_back(a);
    for (const auto& r : v) link(r);
}

void reset_second(const P& observed, P& target, P a) {
    target.reset();
    if (!observed) a->next = a;
}

void alias_writeback() {
    std::vector<P> v;
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    v.push_back(a);
    // A const first parameter must not hide a later mutable alias.
    reset_second(v.front(), v.front(), a);
    if (v.front()) a->next.reset();
}

void deque_reference() {
    std::deque<P> q;
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    q.push_back(b);
    q.push_back(b);
    auto copy = q;
    auto& r = q.back();
    q.pop_front();
    r.reset();
    if (!q.front()) b->next = copy.at(1);
}

void list_reference() {
    std::list<P> q;
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    q.push_back(b);
    auto copy = q;
    const auto& r = q.front();
    copy.clear();
    if (!r) b->next = b;
}

void map_reference() {
    std::map<int,P> m;
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    m[2] = b;
    auto copy = m;
    const auto& r = m.at(2);
    m[2].reset();
    if (!r) b->next = copy.at(2);
}

void unordered_copy() {
    std::unordered_map<int,P> m;
    auto b = std::make_shared<Node>();
    OBSERVE(b);
    m[3] = b;
    auto copy = m;
    copy.erase(3);
    b->next = m.at(3);
}

void temporary_owner() {
    auto a = std::make_shared<Node>();
    OBSERVE(a);
    const P& r = std::make_shared<Node>();
    if (r) a->next = a;
}

// Analyzer-only cases. Never dereference invalidated references in native tests.
void destroyed_field() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    const auto& r = std::move(a->next);
    a.reset();
    if (!r) b->next = b;
}

void erased_reference() {
    std::map<int,P> m;
    auto b = std::make_shared<Node>();
    const auto& r = m[1];
    m.erase(1);
    m[1] = b;
    if (r) b->next = b;
}

void growing_vector() {
    std::vector<P> v;
    auto a = std::make_shared<Node>();
    v.push_back(a);
    const auto& r = v[0];
    v.push_back(a);
    if (r) a->next = a;
}

void conditional_reference(bool first) {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    const P& r = first ? a : b;
    a.reset();
    if (!r) b->next = b;
}

#ifdef NATIVE_REPLAY
void check(const char* name, void (*fn)()) {
    watch.reset();
    fn();
    auto p = watch.lock();
    std::printf("%s %d\n", name, p && p->next == p);
    if (p) p->next.reset();
}
int main() {
    check("vector_reference", vector_reference);
    check("vector_value", vector_value);
    check("move_reference", move_reference);
    check("reference_lifetime", reference_lifetime);
    check("direct_reference", direct_reference);
    check("vector_copy_construct", vector_copy_construct);
    check("reference_arguments", reference_arguments);
    check("moved_argument", moved_argument);
    check("const_forwarding", const_forwarding);
    check("range_const_argument", range_const_argument);
    check("alias_writeback", alias_writeback);
    check("deque_reference", deque_reference);
    check("list_reference", list_reference);
    check("map_reference", map_reference);
    check("unordered_copy", unordered_copy);
    check("temporary_owner", temporary_owner);
}
#endif
