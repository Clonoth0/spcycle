#include "trace_multi.hpp"
#include <deque>
#include <functional>
#include <vector>

namespace deferred {
using Job = std::function<void()>;
struct WorkQueue {
    std::deque<Job> pending;
    void enqueue(Job f) { pending.push_back(f); }
    void drain() { STEP(); for (const auto& f : pending) f(); }
    void retire() { pending.pop_front(); }
    void shutdown() { pending.clear(); }
};
}
struct Item {
    std::shared_ptr<Item> link;
    COUNT(Item)
};

void exercise() {
    auto worker = std::make_shared<Item>(); WATCH(worker);
    auto job = std::make_shared<Item>(); WATCH(job);
    deferred::WorkQueue queue;
#ifdef REENTER
    // Publish to a distinct second batch, never mutate the active range.
    std::vector<deferred::Job> later;
    queue.enqueue([worker,job,&later] {
        worker->link = job;
        HIT();
        later.push_back([worker,job] { job->link = worker; HIT(); });
    });
#else
    queue.enqueue([worker,job] { worker->link = job; HIT(); });
    queue.enqueue([job,worker] { job->link = worker; HIT(); });
#endif
    SAMPLE();
    queue.drain();
    queue.retire();
#ifdef REENTER
#ifdef CLEAR
    queue.shutdown();
    later.clear();
#endif
    STEP();
    for (const auto& task : later) task();
    later.clear();
#elif defined(CLEAR)
    job->link.reset();
#endif
    queue.shutdown();
if (worker) worker->link.reset(); }
int main() {
    exercise();
    FINISH();
}
