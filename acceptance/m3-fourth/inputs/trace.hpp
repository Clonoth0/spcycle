#pragma once
#include <functional>
#include <memory>
#ifdef M3_NATIVE
#include <iostream>
inline int destroyed;
#endif

struct Endpoint {
    std::shared_ptr<Endpoint> link;
#ifdef M3_NATIVE
    ~Endpoint() { ++destroyed; }
#endif
};

#ifdef M3_NATIVE
inline std::weak_ptr<Endpoint> request_watch, service_watch;
inline void checkpoint() {
    std::cout << !request_watch.expired() << ' ' << !service_watch.expired()
              << ' ' << destroyed << ' ';
}
#define OBSERVE() do { request_watch = request; service_watch = service; } while (0)
#define SAMPLE() do { std::cout << rounds << ' ' << delivered << ' '; checkpoint(); } while (0)
#define DONE() checkpoint()
#else
#define OBSERVE()
#define SAMPLE()
#define DONE()
#endif
