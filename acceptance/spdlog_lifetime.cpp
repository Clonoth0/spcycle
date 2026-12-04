// Run against the pinned spdlog headers; variant expectations live in the runner.
#include <spdlog/async_logger.h>
#include <spdlog/details/thread_pool.h>
#include <spdlog/sinks/ostream_sink.h>
#include <atomic>
#include <future>
#include <iostream>
#include <sstream>

using Pool = spdlog::details::thread_pool;
using Logger = spdlog::async_logger;
int main() {
    std::ostringstream out;
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(out);
    std::atomic<int> stopped{0};
    int errors = 0;
    auto pool = std::make_shared<Pool>(8, 1, []{}, [&]{ ++stopped; });
    auto logger = std::make_shared<Logger>("service", sink, pool);
    logger->set_pattern("%v");
    logger->set_error_handler([&](const std::string& message) {
        if (message.find("thread pool doesn't exist anymore") != std::string::npos) ++errors;
    });
    logger->info("accepted");
    logger->flush();
    std::weak_ptr<Pool> probe = pool;
    pool.reset();
    bool expired = probe.expired();
    int stopped_at_release = stopped.load();
    auto cleanup = probe.lock(); // keep final destruction on main in the strong variant
    logger->info("late");
    if (cleanup) logger->flush();
    logger.reset();
    cleanup.reset();

    // Pause the sole worker until the producer drops its last logger reference.
    std::promise<void> gate;
    auto ready = gate.get_future();
    auto queue = std::make_shared<Pool>(8, 1, [&]{ ready.wait(); });
    auto sender = std::make_shared<Logger>("sender", sink, queue);
    sender->set_pattern("%v");
    auto fence = std::make_shared<Logger>("fence", sink, queue);
    std::weak_ptr<Logger> pending_logger = sender;
    sender->info("queued");
    sender.reset();
    bool retained = !pending_logger.expired();
    gate.set_value();
    fence->flush();
    fence.reset();
    queue.reset();
    // ostream_sink formats using platform line endings.
    std::istringstream lines(out.str());
    std::string line;
    int accepted = 0, late = 0, queued = 0;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        accepted += line == "accepted";
        late += line == "late";
        queued += line == "queued";
    }
    std::cout << "{\"pool_expired_at_release\":" << expired
              << ",\"worker_stopped_at_release\":" << stopped_at_release
              << ",\"worker_stopped_final\":" << stopped
              << ",\"accepted\":" << accepted << ",\"late\":" << late
              << ",\"shutdown_errors\":" << errors << ",\"queued_logger_alive\":" << retained
              << ",\"queued_delivered\":" << queued
              << ",\"queued_logger_expired_final\":" << pending_logger.expired() << "}\n";
}

