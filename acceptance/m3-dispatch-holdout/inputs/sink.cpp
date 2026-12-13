#include "probe.hpp"
#include <spdlog/sinks/callback_sink.h>

void exercise() {
    auto ticket = std::make_shared<Ticket>();
    OBSERVE(ticket);
    int visits = 0;
    int writes = 0;
    std::function<void(const spdlog::details::log_msg&)> route =
        [ticket, &visits, &writes](const spdlog::details::log_msg& record) {
            ++visits;
#ifdef READ_THREAD
#ifdef ACCEPT_ZERO
            if (record.thread_id == 0) {
#else
            if (record.thread_id != 0) {
#endif
#else
            if (record.level == spdlog::level::warn) {
#endif
                ++writes;
                ticket->link = ticket;
            }
        };
    spdlog::sinks::callback_sink_st sink(route);
#ifdef READ_THREAD
    sink.log(spdlog::details::log_msg{});
#else
    sink.log(spdlog::details::log_msg{"audit", spdlog::level::info, "opened"});
#endif
    SAMPLE(visits, writes);
#ifdef READ_THREAD
    sink.log(spdlog::details::log_msg{});
#elif defined(WARN_SECOND)
    sink.log(spdlog::details::log_msg{"audit", spdlog::level::warn, "closed"});
#else
    sink.log(spdlog::details::log_msg{"audit", spdlog::level::debug, "closed"});
#endif
    SAMPLE(visits, writes);
}

int main() {
    exercise();
    AFTER_RETURN();
}
