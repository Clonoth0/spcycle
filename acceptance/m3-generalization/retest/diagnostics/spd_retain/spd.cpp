#include "watch.hpp"
#include <spdlog/sinks/callback_sink.h>

void exercise() {
    auto session = std::make_shared<Session>();
    WATCH(session);
    int events = 0;
    int writes = 0;
    std::function<void(const spdlog::details::log_msg&)> log_event =
        [&events, &writes, session](const spdlog::details::log_msg& entry) {
            ++events;
            if (entry.level >= spdlog::level::err) ++writes;
            if (writes == 2) session->pending = session;
        };
    spdlog::sinks::callback_sink_st audit(log_event);
    audit.log(spdlog::details::log_msg{"queue", spdlog::level::critical, "offline"});
    audit.flush();
    SAMPLE();
#ifdef CONTROL
    audit.log(spdlog::details::log_msg{"queue", spdlog::level::warn, "retry"});
#else
    audit.log(spdlog::details::log_msg{"queue", spdlog::level::err, "failed"});
#endif
    SAMPLE();
if (session) session->pending.reset(); }

int main() {
    exercise();
    FINISH();
}
