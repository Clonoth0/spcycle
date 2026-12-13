#include "trace_multi.hpp"

struct AsyncPool;
struct Worker {
    std::shared_ptr<AsyncPool> pool;
    COUNT(Worker)
};
struct Task {
    std::weak_ptr<Worker> worker;
    COUNT(Task)
};
struct AsyncPool {
    std::shared_ptr<Task> front;
    COUNT(AsyncPool)
};

// A one-slot delayed queue retains its last job for retry until shutdown.
void drain(std::shared_ptr<AsyncPool> pool) {
    STEP();
    auto waiting = pool->front;
    auto receiver = waiting->worker.lock();
    if (receiver) {
        HIT();
#ifdef CLEAR
        receiver->pool.reset();
#endif
    }
}
void checkpoint() { SAMPLE(); }
void exercise() {
    auto pool = std::make_shared<AsyncPool>(); WATCH(pool);
    auto task = std::make_shared<Task>(); WATCH(task);
    auto worker = std::make_shared<Worker>(); WATCH(worker);
    task->worker = worker;
    pool->front = task;
    worker->pool = pool;
    task.reset();
    worker.reset();
    checkpoint();
    drain(pool);
}

int main() {
    exercise();
    FINISH();
}
