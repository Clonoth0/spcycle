#include <behaviortree_cpp/blackboard.h>
#include <iostream>

using BT::Blackboard;

// A retained child can discover the root while the root has an external owner.
// Values in the blackboard own their stored payload until the entry is erased.
void ownership_case()
{
    auto parent = Blackboard::create();
    auto child = Blackboard::create(parent);
    parent->set("number", 17);
    parent->set("child", child);
    std::weak_ptr<Blackboard> parent_probe = parent;
    std::weak_ptr<Blackboard> child_probe = child;
    const bool lookup = child->get<int>("@number") == 17;
    child.reset();
    const bool stored_alive = !child_probe.expired();
    auto reader = parent->get<Blackboard::Ptr>("child");
    parent.reset();
    const bool released_parent = parent_probe.expired();
    const bool new_root = reader->rootBlackboard() == reader.get();
    int result = 0;
    const bool inherited = reader->get("@number", result);
    reader.reset();
    const bool released_child = child_probe.expired();
    std::cout << "{\"lookup\":" << lookup << ",\"stored_alive\":" << stored_alive
              << ",\"parent_released\":" << released_parent << ",\"child_is_root\":" << new_root
              << ",\"old_value_visible\":" << inherited << ",\"child_released\":" << released_child << "}\n";

    // Cleanup only after both observations in the strong counterfactual.
    if (auto retained = parent_probe.lock()) retained->unset("child");
}

int main() { ownership_case(); }
