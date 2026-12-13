#include "watch.hpp"
#include <behaviortree_cpp/utils/signal.h>

void exercise() {
    auto session = std::make_shared<Session>();
    WATCH(session);
    int events = 0;
    int writes = 0;
    BT::Signal<> changes;
    std::function<void()> count = [&events] { ++events; };
    std::function<void()> persist = [session, &writes] {
        ++writes;
        if (writes == 2) session->pending = session;
    };
    auto audit = changes.subscribe(count);
    auto task = changes.subscribe(persist);
    changes.notify();
    SAMPLE();
    auto mirror = task;
    task.reset();
#ifdef CONTROL
    mirror.reset();
#else
    audit.reset();
#endif
    changes.notify();
    SAMPLE();
if (session) session->pending.reset(); }

int main() {
    exercise();
    FINISH();
}
