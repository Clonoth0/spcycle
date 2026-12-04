#include <memory>
#include <utility>

struct Part {
    std::shared_ptr<Part> link;
    std::weak_ptr<Part> watch;
};
struct Bundle {
    Part left, right;
#ifdef SPCYCLE_REPLAY
    int id = track_allocation();
    ~Bundle() { track_destruction(id); }
#endif
};
using View = std::shared_ptr<Part>;

#ifndef SPCYCLE_REPLAY
#define POINT(tag)
#define OBSERVE(owner)
#define REQUIRE(test)
#endif

// A strong field in either embedded Part belongs to the containing Bundle.
void distinct_subobjects() {
    auto root = std::make_shared<Bundle>();
    OBSERVE(root);
    auto right_address = &root->right;
    View left(root, &root->left), right(root, right_address);
    REQUIRE(!left.owner_before(right) && !right.owner_before(left) && left.get()!=right.get());
    if (left != right) left->link = right;
    right->link.reset(); POINT(other_slot)
    left.reset();
    right.reset();
    root.reset(); POINT(retained)
}

void break_through_lock() {
    auto root = std::make_shared<Bundle>();
    View left(root, &root->left), right(root, &root->right);
    root->right.watch = left;
    left->link = right;
    auto held = right->watch.lock();
    REQUIRE(held == left);
    left.reset();
    right.reset();
    root.reset(); POINT(locked)
    held->link.reset(); POINT(broken)
    held.reset(); POINT(released)
}

void expired_before_lock() {
    auto root = std::make_shared<Bundle>();
    View view(root, &root->right);
    std::weak_ptr<Part> observer = view;
    bool was_live = !observer.expired();
    view.reset();
    root.reset();
    auto sentinel = std::make_shared<Bundle>();
    if (was_live) sentinel.reset();
    auto held = observer.lock(); POINT(expired)
    REQUIRE(!held && observer.expired());
    if (held) held->link = held;
}

void held_until_scope_exit() {
    auto root = std::make_shared<Bundle>();
    View view(root, &root->right);
    std::weak_ptr<Part> observer = view;
    view.reset();
    if (auto held = observer.lock()) {
        REQUIRE(held.get()==&root->right);
        root.reset(); POINT(held)
    } else {
        root->left.link = View(root, &root->left);
    }
    auto late = observer.lock(); POINT(after_scope)
    if (late) late->link = late;
}

void foreign_storage() {
    auto owner = std::make_shared<Bundle>();
    auto storage = std::make_shared<Bundle>();
    View alias(owner, &storage->right);
    alias->link = alias;
    alias.reset();
    owner.reset(); POINT(foreign_field)
    storage.reset(); POINT(cascade)
}

void same_address_two_groups() {
    auto a = std::make_shared<Bundle>(), b = std::make_shared<Bundle>();
    OBSERVE(a);
    OBSERVE(b);
    View from_a(a, &b->left), from_b(b, &b->left);
    REQUIRE(from_a.owner_before(from_b) || from_b.owner_before(from_a));
    if (from_a.get()==from_b.get()) {
        a->left.link = from_b;
        from_b->link = from_a;
    }
}

void null_stored_owner() {
    auto a = std::make_shared<Bundle>();
    View nil(a, nullptr);
    std::weak_ptr<Part> observer(nil);
    a.reset();
    auto held = observer.lock();
    nil.reset(); POINT(null_held)
    REQUIRE(!held && !observer.expired() && held.use_count()==1);
    if (held) held->link = held;
    held.reset(); POINT(null_released)
}

void ownerless_address() {
    auto storage = std::make_shared<Bundle>();
    View empty;
    View borrow(empty, &storage->left);
    storage->right.link = borrow;
    auto copy = storage->right.link;
    std::weak_ptr<Part> observer(copy);
    REQUIRE(copy && !copy.use_count() && observer.expired());
    if (copy) copy->link = View(storage, &storage->right);
    if (!observer.lock()) storage->left.link.reset();
    storage.reset(); POINT(ownerless)
}

void move_and_copy() {
    auto root = std::make_shared<Bundle>();
    View first(root, &root->right);
    View copy = first;
    View moved = std::move(first);
    root.reset();
    copy.reset(); POINT(moved)
    REQUIRE(!first && moved);
    if (!first) moved.reset();
}

void unsupported_address() {
    auto owner = std::make_shared<Bundle>();
    int local=0;
    std::shared_ptr<int> unsupported(owner, &local);
}

void dangling_address() {
    auto owner = std::make_shared<Bundle>();
    auto storage = std::make_shared<Bundle>();
    View view(owner, &storage->right);
    std::weak_ptr<Part> observer = view;
    storage.reset();
    auto held = observer.lock();
    held->link.reset();
}

void external_observer(const std::weak_ptr<Part>&);
void weak_escape() {
    auto root = std::make_shared<Bundle>();
    View view(root, &root->left);
    view->link = view;
    std::weak_ptr<Part> observe(view);
    external_observer(observe);
}
