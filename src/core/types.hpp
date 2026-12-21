#pragma once
#include "core/limits.hpp"
#include <map>
#include <set>
#include <tuple>

// A dynamic instance distinguishes allocations at a shared expansion site.
struct OwnerGroup {
    unsigned allocation;
    std::vector<unsigned> context;
    std::string allocation_file; // empty for main-file offsets
    size_t instance = 0; // path-local dynamic allocation ordinal
    std::optional<unsigned> factory_call; // originating summarized static factory invocation in the entry TU
    bool operator<(const OwnerGroup& rhs) const {
        return std::tie(allocation_file, allocation, context, instance) < std::tie(rhs.allocation_file, rhs.allocation, rhs.context, rhs.instance);
    }
};
// Allocation identity is stable after the managed object dies. An address
// names storage in an allocation; an owning handle can protect another group.
struct StoredAddress {
    OwnerGroup allocation;
    long long offset = 0;
    std::vector<std::string> path;
    bool operator==(const StoredAddress& b) const {
        return !(allocation < b.allocation) && !(b.allocation < allocation) && offset==b.offset;
    }
};
struct Value {
    std::optional<OwnerGroup> group;
    std::optional<StoredAddress> stored;
    Value() = default;
    Value(OwnerGroup allocation) : group(allocation), stored(StoredAddress{allocation}) {}
    Value(std::optional<OwnerGroup> owner, std::optional<StoredAddress> address)
        : group(std::move(owner)), stored(std::move(address)) {}
};
struct Edge {
    OwnerGroup target;
    std::string field;
    unsigned line;
    Context calls;
    Cursor declaration;
    CXSourceLocation write_location;
    std::optional<StoredAddress> stored;
    std::vector<std::string> source_path;
};
using Slots = std::map<unsigned, Value>;
using Fields = std::map<std::string, std::vector<Edge>>;
using Escapes = std::map<unsigned, std::set<OwnerGroup>>;
// A reference names storage; it contributes no additional owning root.
struct Location {
    unsigned local;
    std::optional<OwnerGroup> owner;
    Cursor field;
    std::vector<std::string> path;
};

// For a parameter, value is its entry value XOR flipped. For a literal
// the base is false, so flipped is the literal value.
struct Predicate {
    std::optional<unsigned> parameter;
    std::string name;
    bool flipped;
};
struct NoNormalReturn {};
struct EmptyOwner : std::runtime_error {
    unsigned line;
    explicit EmptyOwner(unsigned at=0) : std::runtime_error("field access through empty owner"),line(at) {}
};
