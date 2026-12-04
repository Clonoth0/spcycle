#include <deque>
#include <list>
#include <map>
#include <memory>
#include <vector>
#include <unordered_map>

struct Node { std::shared_ptr<Node> next; };

void vector_cycle() {
    auto a=std::make_shared<Node>();
    std::vector<std::shared_ptr<Node>> queue;
    queue.push_back(a);
    a.reset();
    auto x=queue.front();
    x->next=x;
}
void list_release() {
    auto a=std::make_shared<Node>();
    std::list<std::shared_ptr<Node>> slots;
    slots.emplace_back(a);
    a.reset();
    slots.pop_front();
}
void keyed_cycle() {
    std::unordered_map<int,std::shared_ptr<Node>> map;
    auto a=std::make_shared<Node>();
    map[4]=a;
    a.reset();
    auto value=map.at(4);
    value->next=value;
}
void keyed_overwrite() {
    std::map<int,std::shared_ptr<Node>> map;
    auto a=std::make_shared<Node>();
    auto b=std::make_shared<Node>();
    map[1]=a;
    map[1]=b;
    map.erase(1);
}
void empty_read() {
    std::deque<std::shared_ptr<Node>> queue;
    auto x=queue.front();
}
void symbolic_bound(int n) {
    if (n<0 || n>3) return;
    auto a=std::make_shared<Node>();
    for(int i=0;i<n;++i) if (i==2) a->next=a;
}
void budgeted_loop(int n) {
    for(int i=0;i<n;++i) {}
}
#ifdef NATIVE_REPLAY
#include <iostream>
int main() {
    // Separate executable uses real weak probes to check the sample operations.
    std::weak_ptr<Node> watch;
    std::unordered_map<int,std::shared_ptr<Node>> map;
    auto a=std::make_shared<Node>();
    watch=a;
    map[4]=a;
    a.reset();
    if (watch.expired()) return 1;
    auto x=map.at(4);
    x->next=x;
    x.reset();
    map.clear();
    if (watch.expired()) return 2;
    watch.lock()->next.reset();
    return !watch.expired();
}
#endif
