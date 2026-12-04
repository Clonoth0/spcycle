#include <memory>

namespace {
struct Board;
#ifdef TRIAL_PARENT
using Parent = std::weak_ptr<Board>;
#else
using Parent = std::shared_ptr<Board>;
#endif
struct Observer { Parent parent; };
#ifdef TRIAL_CHILD
using Child = std::weak_ptr<Observer>;
#else
using Child = std::shared_ptr<Observer>;
#endif
struct Board { Child child; int refreshes = 0; };
#ifdef __clang__
[[clang::annotate("spcycle:skip_if_expired")]]
#endif
void repaint(const std::shared_ptr<Observer>& observer) {
#ifdef TRIAL_PARENT
    auto board = observer->parent.lock();
    if (!board) return;
#else
    auto board = observer->parent;
#endif
    ++board->refreshes;
}

// One pending spdlog record. A shared field represents the queue's value ownership.
struct Logger;
struct Message { std::shared_ptr<Logger> worker; };
struct Pool { std::shared_ptr<Message> pending; };
struct Logger { std::shared_ptr<Pool> pool; int delivered = 0; };

// Successful submission stores a record; a worker consumes it exactly once.
// In the weak-pool variant, an expired pool must report a submission error.
bool submit(const std::shared_ptr<Logger>& logger, const std::shared_ptr<Message>& msg) {
    auto pool = logger->pool;
    if (!pool) return false;
    pool->pending = msg;
    return true;
}
void drain(const std::shared_ptr<Pool>& pool) {
    auto msg = pool->pending;
    pool->pending.reset();
    if (msg) {
        auto worker = msg->worker;
        ++worker->delivered;
    }
}
}
void observer_cycle() {
    auto board = std::make_shared<Board>();
    auto observer = std::make_shared<Observer>();
    board->child = observer;
    observer->parent = board;
}
void spdlog_pending() {
    auto logger = std::make_shared<Logger>();
    auto pool = std::make_shared<Pool>();
    auto message = std::make_shared<Message>();
    logger->pool = pool;
    pool->pending = message;
    message->worker = logger;
}

#ifdef OBSERVER_RUNTIME
int main() {
    auto board = std::make_shared<Board>();
    auto observer = std::make_shared<Observer>();
    std::weak_ptr<Board> board_probe = board;
    std::weak_ptr<Observer> observer_probe = observer;
    board->child = observer;
    observer->parent = board;
    repaint(observer);
    if (board->refreshes != 1) return 1;
    observer.reset();
#ifdef TRIAL_CHILD
    return observer_probe.expired() ? 0 : 2;  // owner lost a registered child
#else
    observer = observer_probe.lock();
    if (!observer) return 3;
    board.reset();
    repaint(observer);
#ifdef TRIAL_PARENT
    if (!board_probe.expired()) return 4;
#else
    board = board_probe.lock();
    if (!board || board->refreshes != 2) return 5;
    observer->parent.reset();
    board.reset();
#endif
    observer.reset();
    return board_probe.expired() && observer_probe.expired() ? 0 : 6;
#endif
}
#endif

