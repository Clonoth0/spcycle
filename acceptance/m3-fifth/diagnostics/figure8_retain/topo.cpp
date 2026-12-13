#include "trace_multi.hpp"
#include <functional>
#include <vector>

struct Node {
    std::shared_ptr<Node> next;
    std::shared_ptr<Node> other;
    COUNT(Node)
};
using Bus = std::vector<std::function<void()>>;
void publish(const Bus& bus) {
    STEP();
    for (const auto& listener : bus) listener();
}

void exercise() {
    auto a = std::make_shared<Node>(); WATCH(a);
    auto h = std::make_shared<Node>(); WATCH(h);
    auto b = std::make_shared<Node>(); WATCH(b);
    Bus open;
    Bus close;
    open.push_back([a,h] { a->next = h; HIT(); });
    open.push_back([h,b] { h->next = b; HIT(); });
#ifdef DOUBLE
    close.push_back([h,a] { h->other = a; HIT(); });
    close.push_back([b,h] { b->next = h; HIT(); });
#else
    close.push_back([b,a] { b->next = a; HIT(); });
#endif
    publish(open);
    publish(close);
    SAMPLE();
#ifdef CLEAR
    b->next.reset();
#ifdef DOUBLE
    h->other.reset();
#endif
#endif
    open.clear();
    close.clear();
if (b) b->next.reset(); if (h) h->other.reset(); }

int main() {
    exercise();
    FINISH();
}
