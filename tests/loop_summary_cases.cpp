#include <memory>
#include <utility>

struct Link {
    std::shared_ptr<Link> next, back;
};

void many_copies() {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 1000000; ++i) p->next = p;
}

void conditional_copies(int n) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < n; ++i) p->next = p;
}

void guarded_pair(int n) {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    for (int i = 0; i < n; ++i) p->next = q;
    if (n > 100) q->back = p;
}

void no_copies() {
    auto p = std::make_shared<Link>();
    for (int i = 3; i < 3; ++i) p->next = p;
}

void clear_cycle() {
    auto p = std::make_shared<Link>();
    p->next = p;
    for (int i = 1; i <= 8; i++) p->next.reset();
}

void pair_copies() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i) {
        p->next = q;
        q->back = p;
    }
}

void same_target() {
    auto p = std::make_shared<Link>();
    auto q = p;
    for (int i = 0; i < 8; ++i) {
        p->next = p;
        q->next.reset();
    }
}

void last_iteration() {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i)
        if (i == 7) p->next = p;
}

void allocations() {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i) p->next = std::make_shared<Link>();
}

void dependent_read() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i) {
        p->next = q->next;
        q->next = p;
    }
}

void alias_base() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    std::shared_ptr<Link> alias(p, q.get());
    for (int i = 0; i < 8; ++i) alias->next = q;
}

void changing_bound(int n) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < n; ++i) {
        p->next = p;
        --n;
    }
}

void inclusive_bound(int n) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i <= n; ++i) p->next = p;
}

void repeated_check() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>(); // checked allocation
    p->next = q;
    q.reset();
    for (int i = 0; i < 3; ++i) {
        p->next.reset(); // checked access
    }
}

void moved_source() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    q->back = p;
    // A single move creates a cycle. The second move clears it again.
    for (int i = 0; i < 2; ++i) p->next = std::move(q);
}

void referenced_source() {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    auto& source = q->next;
    for (int i = 0; i < 2; ++i) {
        p->next = source;
        q->next = p;
    }
}

void sequential_summaries(int n) {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    for (int i = 0; i < n; ++i) {
        p->next = q;
        q->back = p;
    }
    for (int i = 0; i < n; ++i) q->back.reset();
}

void overflow_at_increment(int n) {
    auto p = std::make_shared<Link>();
    for (int i = 2147483646; i <= n; ++i) p->next = p;
}

void invariant_choice(int n, bool keep) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < n; ++i) {
        if (!keep) p->next.reset();
        else p->next = p;
    }
}

void separate_phases(int cut) {
    auto p = std::make_shared<Link>();
    auto q = std::make_shared<Link>();
    // Only a path visiting both arms creates a cycle.
    for (int i = 3; i <= 10; ++i) {
        if (cut > i) p->next = q;
        else q->back = p;
    }
}

void phase_overwrite(int cut) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 1000000; ++i) {
        if (i < cut) p->next = p;
        else p->next.reset();
    }
    if (cut >= 1000000) p->next.reset();
}

void middle_only() {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i) {
        if (i >= 2) {
            if (i < 5) p->next = p;
        }
    }
}

void changing_choice(int cut) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < 8; ++i) {
        if (cut-- > 1) p->next = p;
        else p->next.reset();
    }
}

void symbolic_end(int n) {
    auto p = std::make_shared<Link>();
    for (int i = 0; i < n; ++i)
        if (i >= 6) p->next = p;
}
