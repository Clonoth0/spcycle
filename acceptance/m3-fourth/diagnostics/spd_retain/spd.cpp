#include "trace.hpp"
#include <spdlog/sinks/callback_sink.h>

void exercise() {
    auto request = std::make_shared<Endpoint>();
    auto service = std::make_shared<Endpoint>();
    OBSERVE();
    int rounds = 0;
    int delivered = 0;
    std::function<void(const spdlog::details::log_msg&)> handler =
        [request, service, &rounds, &delivered](const spdlog::details::log_msg& m) {
            ++rounds;
            if (m.level == spdlog::level::info) request->link = service;
            if (m.level == spdlog::level::critical) {
                ++delivered;
                service->link = request;
            }
        };
    spdlog::sinks::callback_sink_st audit(handler);
#ifdef CONTROL
    audit.log(spdlog::details::log_msg{"task", spdlog::level::debug, "dry run"});
#else
    audit.log(spdlog::details::log_msg{"task", spdlog::level::info, "accepted"});
#endif
    SAMPLE();
    audit.log(spdlog::details::log_msg{"task", spdlog::level::critical, "failure"});
    audit.flush();
    SAMPLE();
if (service) service->link.reset(); }

int main() {
    exercise();
    DONE();
}
