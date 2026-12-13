#include "trace.hpp"
#include <vector>

using Handler = std::function<void()>;
using Pipeline = std::vector<Handler>;
struct Board { Pipeline accept; Pipeline retry; };

void fire(Handler h) { h(); }
void broadcast(const Pipeline& pipeline) {
    for (const auto& h : pipeline) fire(h);
}

void exercise() {
    auto request = std::make_shared<Endpoint>();
    auto service = std::make_shared<Endpoint>();
    OBSERVE();
    int rounds = 0;
    int delivered = 0;
    Board board;
    Handler open = [request, service, &rounds] {
        ++rounds;
        request->link = service;
    };
    Handler respond = [request, service, &delivered, &rounds] {
        ++delivered;
        if (rounds == 1) service->link = request;
    };
    board.accept.push_back(open);
    board.retry.emplace_back(respond);
#if defined(FORWARD)
    broadcast(board.accept);
    SAMPLE();
#ifdef CONTROL
    broadcast(board.accept);
#endif
    broadcast(board.retry);
#elif defined(SECOND_COPY)
    board.retry.push_back(open);
    broadcast(board.retry);
    SAMPLE();
#ifdef CONTROL
    board.retry.erase(board.retry.begin());
#endif
    broadcast(board.retry);
#elif defined(REVOKE)
    broadcast(board.accept);
    SAMPLE();
    Board fallback;
    fallback.accept.emplace_back(respond);
    board.retry.clear();
#ifdef CONTROL
    fallback.accept.clear();
#endif
    broadcast(board.retry);
    broadcast(fallback.accept);
#elif defined(EARLY_DROP)
    broadcast(board.accept);
    SAMPLE();
    broadcast(board.retry);
    board.accept.clear();
    board.retry.clear();
    open = nullptr;
    respond = nullptr;
#ifdef CONTROL
    request->link.reset();
#endif
    service.reset();
#endif
    SAMPLE();
if (request) request->link.reset(); }

int main() {
    exercise();
    DONE();
}
