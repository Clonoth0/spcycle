#pragma once
#include "core/types.hpp"
#include <deque>

struct ContainerSlots {
    std::deque<Value> sequence;
    std::map<long long,Value> integers;
    void retain(std::set<OwnerGroup>& roots) const {
        for (const auto& v:sequence) if (v.group) roots.insert(*v.group);
        for (const auto& item:integers) if (item.second.group) roots.insert(*item.second.group);
    }
};
// Only locally declared, default-constructed standard containers with shared_ptr
// elements are admitted. An unsupported operation on one must stop that path.
enum class ContainerKind { Other, Sequence, IntegerMap };
ContainerKind container_kind(CXType type);
