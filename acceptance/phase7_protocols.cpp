#include <memory>

// Bounded protocol corresponding to one queued message before the worker gate opens.
struct Pool;
struct Logger { std::shared_ptr<Pool> pool; };
struct Message { std::shared_ptr<Logger> worker; };
struct Pool { std::shared_ptr<Message> pending; };
void before_dequeue() {}

void queued_owner() {
    auto logger = std::make_shared<Logger>();
    auto pool = std::make_shared<Pool>();
    auto message = std::make_shared<Message>();
    logger->pool = pool;
    pool->pending = message;
    message->worker = logger;
    logger.reset();
    before_dequeue();
}

// One owning store entry ("child") and its child's parent navigation link.
struct Board {
    std::shared_ptr<Board> stored_child;
    std::shared_ptr<Board> parent_bb_;
};
int root_after_parent_release() {
    auto parent = std::make_shared<Board>();
    auto child = std::make_shared<Board>();
    parent->stored_child = child;
    child->parent_bb_ = parent;
    parent.reset();
    auto inherited = child->parent_bb_;
    if (inherited) return 1;
    return 0;
}
