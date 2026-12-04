#include <behaviortree_cpp/blackboard.h>
#include <iostream>
#include <memory>

using Board = BT::Blackboard;

struct LifetimeMarker {
    int& count;
    explicit LifetimeMarker(int& count) : count(count) {}
    ~LifetimeMarker() { ++count; }
};

int main() {
    int destroyed = 0;
    auto parent = Board::create();
    auto child = Board::create(parent);
    std::weak_ptr<Board> p = parent, c = child;
    parent->set("lifetime", std::make_shared<LifetimeMarker>(destroyed));
    child->set("lifetime", std::make_shared<LifetimeMarker>(destroyed));
    parent->set("child", child);
    bool reads = parent->get<Board::Ptr>("child") == child &&
                 child->parent() == parent && child->rootBlackboard() == parent.get();
    child.reset();
    bool before = !p.expired() && !c.expired() && destroyed == 0;
    parent.reset();
    bool released = p.expired() && c.expired();
    int at_deadline = destroyed;
    if (auto retained = p.lock()) retained->unset("child");
    bool cleaned = p.expired() && c.expired() && destroyed == 2;

    auto ancestor = Board::create();
    auto leaf = Board::create(ancestor);
    ancestor->set("ticket", 17);
    bool live_lookup = leaf->get<int>("@ticket") == 17;
    ancestor.reset();
    bool fallback = !leaf->parent() && leaf->rootBlackboard() == leaf.get();
    leaf->set("ticket", 23);
    bool local_lookup = leaf->get<int>("ticket") == 23;
    std::cout << "{\"reads\":" << reads << ",\"alive_before\":" << before
              << ",\"released_before_cleanup\":" << released << ",\"destroyed_at_deadline\":" << at_deadline
              << ",\"cleanup_ok\":" << cleaned << ",\"live_lookup\":" << live_lookup
              << ",\"expired_parent_fallback\":" << fallback << ",\"local_lookup\":" << local_lookup << "}\n";
}
