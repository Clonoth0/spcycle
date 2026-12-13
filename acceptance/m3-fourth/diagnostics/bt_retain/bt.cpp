#include "trace.hpp"
#include <behaviortree_cpp/utils/signal.h>

void exercise() {
    auto request = std::make_shared<Endpoint>();
    auto service = std::make_shared<Endpoint>();
    OBSERVE();
    int rounds = 0;
    int delivered = 0;
    BT::Signal<> update;
    BT::Signal<> finish;
    std::function<void()> step = [request, service, &rounds] {
        ++rounds;
        service->link = request;
    };
    std::function<void()> publish = [request, service, &delivered] {
        ++delivered;
        request->link = service;
    };
    auto hold = update.subscribe(step);
    auto send = finish.subscribe(publish);
    update.notify();
    SAMPLE();
    {
        auto temp = send;
        send.reset();
#ifndef CONTROL
        finish.notify();
#endif
    }
    finish.notify();
    SAMPLE();
if (service) service->link.reset(); }

int main() {
    exercise();
    DONE();
}
