#pragma once
#include "core/types.hpp"

struct OwnershipArc {
    size_t from, to;
    std::string field;
    const Edge& edge;
};

// Tarjan on a multigraph. Skipping a declaration drops all its edges,
// including parallel edges between the same pair of objects.
std::vector<std::vector<size_t>> cyclic_components(
        size_t count, const std::vector<OwnershipArc>& arcs, const std::string& skip = {});
