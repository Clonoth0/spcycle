#pragma once
#include "core/types.hpp"
#include <deque>
#include <variant>

// Stable synthetic cell ids survive path forks and deque/list index shifts.
// Copy construction allocates new cells, never new shared_ptr control blocks.
struct ContainerCell {
    unsigned container;
    Value value;
};
struct ContainerSlots {
    std::deque<unsigned> sequence;
    using Key=std::variant<long long,std::string>;
    std::map<Key,unsigned> keyed;
};
// Only standard containers with shared_ptr elements are admitted here.
enum class ContainerKind { Other, Sequence, IntegerMap, StringMap };
ContainerKind container_kind(CXType type);
