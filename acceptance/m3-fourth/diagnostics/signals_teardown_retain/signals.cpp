#include "trace.hpp"
#include <boost/signals2.hpp>

void exercise() {
    auto request = std::make_shared<Endpoint>();
    auto service = std::make_shared<Endpoint>();
    OBSERVE();
    int rounds = 0;
    int delivered = 0;
    boost::signals2::signal<void()> start;
    boost::signals2::signal<void()> complete;
    std::function<void()> prepare = [request, service, &rounds] {
        request->link = service;
        ++rounds;
    };
    std::function<void()> send = [request, service, &rounds, &delivered] {
        ++delivered;
        if (rounds == 2) service->link = request;
    };
#if defined(PAIR)
    start.connect(prepare);
    start.connect(send);
    start();
    SAMPLE();
#ifdef CONTROL
    start.disconnect_all_slots();
    start.connect(send);
#else
    start.disconnect_all_slots();
    start.connect(prepare);
    start.connect(send);
#endif
    start();
#elif defined(TEARDOWN)
    std::function<void()> stop = [&complete] { complete.disconnect_all_slots(); };
    start.connect(prepare);
    start.connect(prepare);
#ifdef CONTROL
    start.connect(stop);
#else
    complete.connect(send);
    complete.connect(stop);
#endif
#ifdef CONTROL
    complete.connect(send);
#endif
    start();
    SAMPLE();
    complete();
#elif defined(REATTACH)
    start.connect(prepare);
    auto handle = start.connect(send);
    start();
    SAMPLE();
    handle.disconnect();
    {
        auto again = start.connect(send);
#ifdef CONTROL
        again.disconnect();
#endif
    }
    start();
#endif
    SAMPLE();
if (service) service->link.reset(); }

int main() {
    exercise();
    DONE();
}
