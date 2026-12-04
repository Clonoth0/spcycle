#include <memory>

struct Node;
#if defined(WEAK_A)
using A = std::weak_ptr<Node>;
#define READ_A(field) ((field).lock())
#else
using A = std::shared_ptr<Node>;
#define READ_A(field) (field)
#endif
#if defined(WEAK_C)
using C = std::weak_ptr<Node>;
#define READ_C(field) ((field).lock())
#else
using C = std::shared_ptr<Node>;
#define READ_C(field) (field)
#endif

#ifdef NATIVE_REPLAY
#include <iostream>
#include <string>
#include <vector>
int destroyed = 0;
int events = 0;
int observed_alive = -1;
std::vector<std::weak_ptr<Node>> probes;
#define WATCH(x) probes.emplace_back(x)
#define RECORD(bit) events |= bit
#define CHECK_LIVE() observed_alive = !probes.at(1).expired()
#else
#define WATCH(x)
#define RECORD(bit)
#define CHECK_LIVE()
#endif

struct Node {
    A a;
    std::shared_ptr<Node> b;
    C c;
#ifdef NATIVE_REPLAY
    ~Node() { ++destroyed; }
#endif
};

void refresh() { RECORD(1); }
void report_expired() { RECORD(2); }
void commit(int& written) { written = 1; RECORD(4); }
void checkpoint() { CHECK_LIVE(); }

int optional_refresh(bool drop) {
    auto h = std::make_shared<Node>(); WATCH(h);
    auto t = std::make_shared<Node>(); WATCH(t);
    h->a = t;
    t->b = h;
    if (drop) t.reset();
    auto current = READ_A(h->a);
    if (current) {
        refresh(); // refreshed
        return 1;
    }
    return 0; // skipped
}

int explicit_error(bool drop) {
    auto h = std::make_shared<Node>(); WATCH(h);
    auto t = std::make_shared<Node>(); WATCH(t);
    h->a = t;
    t->b = h;
    if (drop) t.reset();
    if (READ_A(h->a)) {
        refresh(); // delivered
        return 1;
    }
    report_expired(); // error_event
    return -1;
}

int must_write(bool drop) {
    int written = 0;
    auto h = std::make_shared<Node>(); WATCH(h);
    auto t = std::make_shared<Node>(); WATCH(t);
    h->a = t;
    t->b = h;
    if (drop) t.reset();
    auto current = READ_A(h->a);
    if (current) {
        commit(written); // committed
    }
    return written;
}

int required_live(bool drop) {
    auto h = std::make_shared<Node>(); WATCH(h);
    auto t = std::make_shared<Node>(); WATCH(t); // must_live_alloc
    h->a = t;
    t->b = h;
    if (drop) t.reset();
    checkpoint(); // must_live_point
    return 0;
}

int guard_observer(bool flag) {
    auto n0 = std::make_shared<Node>(); WATCH(n0);
    auto n1 = std::make_shared<Node>(); WATCH(n1);
    auto n2 = std::make_shared<Node>(); WATCH(n2);
    auto n3 = std::make_shared<Node>(); WATCH(n3);
    n0->c = n2;
    n2.reset();
    if (READ_C(n0->c)) {
        n0->a = n1;
        n1->b = n0;
    }
    return 0;
}

int pinned(bool drop) {
    auto h = std::make_shared<Node>(); WATCH(h);
    auto t = std::make_shared<Node>(); WATCH(t); // pin_alloc
    h->a = t;
    t->b = h;
    {
        auto pin = READ_A(h->a);
        t.reset();
        checkpoint(); // pinned_live
    } // pin_deadline
#ifdef NATIVE_REPLAY
    if (probes.at(1).expired()) RECORD(8);
#endif
    return 0;
}

void drop_argument(std::shared_ptr<Node> pin, std::shared_ptr<Node>& last,
                   std::shared_ptr<Node> holder, int& saw_live) {
    last.reset();
    pin.reset();
    if (READ_A(holder->a)) saw_live = 1;
}

void hold_argument(const std::shared_ptr<Node>& pin, std::shared_ptr<Node>& last,
                   std::shared_ptr<Node> holder, int& saw_live) {
    last.reset();
    if (READ_A(holder->a)) saw_live = 1;
}

int argument_lifetime(bool by_value) {
    auto holder = std::make_shared<Node>(); WATCH(holder);
    auto last = std::make_shared<Node>(); WATCH(last);
    holder->a = last;
    last->b = holder;
    int saw_live = 0;
    if (by_value) {
        drop_argument(READ_A(holder->a), last, holder, saw_live); // by_value_call
        return saw_live;
    }
    hold_argument(READ_A(holder->a), last, holder, saw_live); // by_ref_call
    return saw_live;
}

void external_effect(std::shared_ptr<Node>);
#ifdef NATIVE_REPLAY
void external_effect(std::shared_ptr<Node>) {}
#endif

int variant_opaque() {
    auto h = std::make_shared<Node>();
    auto t = std::make_shared<Node>();
    h->a = t;
    t->b = h;
    t.reset();
    if (READ_A(h->a)) return 1;
    external_effect(h);
    return 0;
}

int variant_overflow(int n) {
    auto h = std::make_shared<Node>();
    auto t = std::make_shared<Node>();
    h->a = t;
    t->b = h;
    t.reset();
    if (READ_A(h->a)) return 1;
    return n + 1;
}

#ifdef NATIVE_REPLAY
int main(int argc,char** argv) {
    if (argc != 3) return 2;
    std::string entry=argv[1];
    bool drop=std::string(argv[2])=="1";
    int result=0;
    if (entry=="optional_refresh") result=optional_refresh(drop);
    else if (entry=="explicit_error") result=explicit_error(drop);
    else if (entry=="must_write") result=must_write(drop);
    else if (entry=="required_live") result=required_live(drop);
    else if (entry=="guard_observer") result=guard_observer(drop);
    else if (entry=="pinned") result=pinned(drop);
    else if (entry=="argument_lifetime") result=argument_lifetime(drop);
    else return 3;
    unsigned live=0;
    for (auto& w:probes) live+=!w.expired();
    std::cout << result << " " << events << " " << live << " " << destroyed << " " << observed_alive << "\n";
    for (auto& w:probes) if (auto p=w.lock()) {p->a.reset(); p->b.reset(); p->c.reset();}
    return destroyed==static_cast<int>(probes.size()) ? 0 : 4;
}
#endif
