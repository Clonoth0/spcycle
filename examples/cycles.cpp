#include <memory>

struct Node {
    std::shared_ptr<Node> next;
    std::weak_ptr<Node> parent;
    std::shared_ptr<Node> other;
};

auto make_node() { return std::make_shared<Node>(); }
auto wrap() { return make_node(); }

void direct() {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
}

void nested() {
    auto a = wrap();
    auto b = wrap();
    a->next = b;
}

void mutual() {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    b->next = a;
}

void weak_back() {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    b->parent = a;
}

void self_cycle() {
    auto a = make_node();
    a->next = a;
}

void cleared() {
    auto a = make_node();
    a->next = a;
    a->next.reset();
}

void branch_cycle(bool keep) {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    if (keep) b->next = a;
}

void exclusive(bool flag) {
    auto a = make_node();
    auto b = make_node();
    if (flag) a->next = b;
    else b->next = a;
}

void correlated(bool flag) {
    auto a = make_node();
    auto b = make_node();
    if (flag) a->next = b;
    if (!flag) b->next = a;
}

void overwritten(bool flag) {
    auto a = make_node();
    auto b = make_node();
    auto c = make_node();
    a->next = b;
    b->next = a;
    if (flag) a->next = c;
    else b->next.reset();
}

void scope_cleanup() {
    auto a = make_node();
    {
        auto b = make_node();
        a->next = b;
        b->next = a;
    } // rooted boundary
    a->next.reset();
}

void early(bool stop) {
    {
        auto a = make_node();
        a->next = a;
        if (stop) return;
        a->next.reset();
    } // early boundary
}

auto return_owner() {
    auto a = make_node();
    a->next = a;
    return a;
}

void scope_cascade() {
    auto root = make_node();
    {
        auto first = make_node();
        auto second = make_node();
        first->next = second;
        second->next = root;
    } // cascade boundary
}

void field_alias() {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    auto alias = a->next;
    alias->next = a;
    a->next = nullptr;
}

void sibling_field() {
    auto a = make_node();
    auto b = make_node();
    a->next = b;
    auto alias = a->next;
    alias->next = a;
    a->other = b;
    a->other.reset();
}

using Owner = std::shared_ptr<Node>;

void attach(const Owner& from, Owner to) { from->next = to; }
void detach(const Owner& from) { from->next.reset(); }
void reset_owner(Owner& slot) { slot.reset(); }
void reset_copy(Owner slot) { slot.reset(); }
void fresh(Owner& result) { result = make_node(); }

void linked_calls() {
    auto a = make_node();
    auto b = make_node();
    attach(a, b);
    attach(b, a);
}

void unlinked_calls() {
    auto a = make_node();
    auto b = make_node();
    attach(a, b);
    attach(b, a);
    detach(b);
}

void self_argument() {
    auto a = make_node();
    attach(a, a);
}

void reset_field_copy() {
    auto a = make_node();
    attach(a, a);
    reset_copy(a->next);
}

void reset_field_ref() {
    auto a = make_node();
    attach(a, a);
    reset_owner(a->next);
}

void replace_and_link(Owner& left, const Owner& right) {
    fresh(left);
    attach(left, right);
}

void aliased_slots() {
    auto a = make_node();
    auto& alias = a;
    replace_and_link(a, alias);
}

void copied_slots() {
    auto a = make_node();
    auto b = a;
    replace_and_link(a, b);
}

void allocated_in_helper() {
    Owner a;
    Owner b;
    fresh(a);
    fresh(b);
    attach(a, b);
}

void conditional_detach(Owner& p, bool remove) {
    if (!remove) return;
    detach(p);
}

void call_branch(bool remove) {
    auto a = make_node();
    attach(a, a);
    conditional_detach(a, remove);
}

void choose_owner(Owner& out, Owner selected) { out = selected; }

void forward_choice(Owner& out, Owner selected) {
    choose_owner(out, selected);
}

// Distinct allocation sites keep heap precision identical at all three depths.
// Only a late return of b to the FIRST continuation can create b->next = b.
void shared_exit_direct() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    Owner out;
    choose_owner(out, a);
    out->next = b;
    out.reset();
    a->next.reset();
    choose_owner(out, b);
}

void shared_exit_nested() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    Owner out;
    forward_choice(out, a);
    out->next = b;
    out.reset();
    a->next.reset();
    forward_choice(out, b);
}

void recursive_link(Owner p, bool stop) {
    if (stop) {
        p->next = p;
        return;
    }
    recursive_link(p, true);
}

void recursive_exit() {
    auto a = std::make_shared<Node>();
    recursive_link(a, false);
}

void never_returns() { never_returns(); }

Owner recursive_factory() { return recursive_factory(); }
void no_factory_exit() { auto a = recursive_factory(); }

struct Leaf;
struct Hub {
    std::shared_ptr<Leaf> link;
    std::shared_ptr<Leaf> alternate;
};
struct Leaf {
    std::shared_ptr<Hub> link;
};

void shared_return_field() {
    auto hub = std::make_shared<Hub>();
    auto first = std::make_shared<Leaf>();
    auto second = std::make_shared<Leaf>();
    hub->link = first;
    hub->alternate = second;
    first->link = hub;
    second->link = hub;
}

void no_single_cut() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    a->next = a;
    b->other = b;
    a->other = b;
    b->next = a;
}

void separate_components() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    a->next = a;
    b->other = b;
    a->other = b;
}

void weak_self() {
    auto a = make_node();
    a->parent = a;
}

void no_field_write() {
    auto a = make_node();
    auto b = make_node();
}

void three_cycle() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    auto c = std::make_shared<Node>();
    a->next = b;
    b->next = c;
    c->next = a;
}

void three_chain() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    auto c = std::make_shared<Node>();
    a->next = b;
    b->next = c;
}

void nested_mutual() {
    auto a = wrap();
    auto b = wrap();
    a->next = b;
    b->next = a;
}

void repeated_site() {
    Owner head;
    for (int i = 0; i < 3; ++i) {
        auto n = make_node();
        n->next = head;
        head = n;
    }
}

void hold_external(std::shared_ptr<void>);

void opaque_escape() {
    auto a = make_node();
    a->next = a;
    hold_external(a);
}

int main() {
    std::weak_ptr<Node> probe;
    {
        auto a = make_node();
        auto b = make_node();
        a->next = b;
        b->parent = a;
        probe = a;
    }
    if (!probe.expired()) return 1;
    {
        auto a = make_node();
        a->next = a;
        probe = a;
    }
    auto held = probe.lock();
    if (!held) return 2;
    held->next.reset();
    held.reset();
    if (!probe.expired()) return 3;
    {
        auto a = make_node();
        replace_and_link(a, a);
        if (a->next != a) return 4;
        probe = a;
        reset_copy(a->next);
    }
    held = probe.lock();
    if (!held) return 5;
    reset_owner(held->next);
    held.reset();
    if (!probe.expired()) return 6;
    {
        auto a = make_node();
        a->next = a;
        hold_external(a);
        probe = a;
    }
    held = probe.lock();
    if (!held) return 7;
    held->next.reset();
    held.reset();
    if (probe.expired()) return 8;
    hold_external(nullptr);
    return probe.expired() ? 0 : 9;
}

void zero_trips() {
    auto a = make_node();
    for (int i = 4; i < 4; i++) a->next = a;
}

void loop_retained() {
    Owner last;
    for (int i = 0; i < 2; ++i) {
        last = make_node();
        last->next = last;
    }
}

void multiple_summary_targets() {
    auto first = make_node();
    auto second = make_node();
    auto x = std::make_shared<Node>();
    auto y = std::make_shared<Node>();
    first->next = x;
    second->next = y;
    auto selected = first->next;
    selected->other = selected;
}

void escape_helper(Owner p) { hold_external(p); }

void opaque_without_cycle() {
    auto a = make_node();
    escape_helper(a);
}

void opaque_child() {
    auto a = std::make_shared<Node>();
    auto b = std::make_shared<Node>();
    a->next = b;
    b->next = b;
    escape_helper(a);
    a->next.reset();
}

// A bounded path and a terminating sibling at the same loop head.
void while_or_cycle(bool spin) {
    auto p = std::make_shared<Node>();
    while (spin) {}
    p->next = p;
}

void six_iterations() {
    auto p = std::make_shared<Node>();
    for (int i = 0; i < 6; ++i) p->next = p;
}

void five_iterations() {
    auto p = std::make_shared<Node>();
    for (int i = 0; i < 5; ++i) p->next = p;
}
