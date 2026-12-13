#include "watch.hpp"
#include <vector>

// Local synchronous event bus. A publication invokes the listeners in order.
void exercise() {
    auto session = std::make_shared<Session>();
    WATCH(session);
    int events = 0;
    int writes = 0;
    using EventBus = std::vector<std::function<void()>>;
    EventBus listeners;
    auto publish = [&listeners] {
        for (const auto& on_event : listeners) on_event();
    };
    std::function<void()> tick = [&events] { ++events; };
    std::function<void()> submit = [session, &events, &writes] {
        ++writes;
        if (events == 2) session->pending = session;
    };
#if defined(ROUNDS)
    listeners.push_back(tick);
    listeners.emplace_back(submit);
    publish();
    SAMPLE();
#ifdef CONTROL
    listeners.pop_back();
#endif
    publish();
#elif defined(ARCHIVE)
    listeners.push_back(tick);
    publish();
    SAMPLE();
#ifdef CONTROL
    EventBus saved = listeners;
    listeners.push_back(submit);
#else
    listeners.push_back(submit);
    EventBus saved = listeners;
#endif
    listeners.clear();
    for (auto action : saved) action();
#elif defined(REPLACE)
    listeners.emplace_back(tick);
    listeners.emplace_back(submit);
    publish();
    SAMPLE();
#ifdef CONTROL
    listeners.at(1) = tick;
#else
    listeners.at(0) = tick;
#endif
    publish();
#elif defined(ORDER)
    listeners.emplace_back(tick);
    publish();
    SAMPLE();
    listeners.clear();
#ifdef CONTROL
    listeners.emplace_back(submit);
    listeners.emplace_back(tick);
#else
    listeners.emplace_back(tick);
    listeners.emplace_back(submit);
#endif
    publish();
#endif
    SAMPLE();
if (session) session->pending.reset(); }

int main() {
    exercise();
    FINISH();
}
