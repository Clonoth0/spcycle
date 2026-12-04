#include "engine/ownership_graph.hpp"

std::vector<std::vector<size_t>> cyclic_components(
        size_t count, const std::vector<OwnershipArc>& arcs, const std::string& skip) {
    std::vector<std::vector<size_t>> successors(count), components;
    std::vector<bool> self(count), stacked(count);
    for (const auto& a : arcs) if (a.field != skip) {
        successors[a.from].push_back(a.to);
        if (a.from == a.to) self[a.from] = true;
    }
    std::vector<size_t> index(count), low(count), stack;
    size_t serial = 0;
    auto visit = [&](auto&& recurse, size_t v) -> void {
        low[v] = index[v] = ++serial;
        stack.push_back(v);
        stacked[v] = true;
        for (auto w : successors[v]) {
            if (!index[w]) {
                recurse(recurse, w);
                low[v] = std::min(low[v], low[w]);
            } else if (stacked[w]) low[v] = std::min(low[v], index[w]);
        }
        if (low[v] != index[v]) return;
        std::vector<size_t> group;
        do {
            group.push_back(stack.back());
            stacked[stack.back()] = false;
            stack.pop_back();
        } while (group.back() != v);
        if (group.size() > 1 || self[v]) {
            std::sort(group.begin(), group.end());
            components.push_back(std::move(group));
        }
    };
    for (size_t v = 0; v < count; ++v) if (!index[v]) visit(visit, v);
    return components;
}
