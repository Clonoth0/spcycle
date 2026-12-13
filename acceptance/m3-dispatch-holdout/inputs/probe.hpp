#pragma once
#include <functional>
#include <memory>
#ifdef M3_NATIVE
#include <iostream>
inline int destructions = 0;
#endif

struct Ticket {
    std::shared_ptr<Ticket> link;
#ifdef M3_NATIVE
    ~Ticket() { ++destructions; }
#endif
};

#ifdef M3_NATIVE
inline std::weak_ptr<Ticket> watch;
inline void snapshot(int visits, int writes) {
    std::cout << visits << ' ' << writes << ' ' << !watch.expired() << ' ' << destructions << ' ';
}
#define OBSERVE(object) (watch = object)
#define SAMPLE(visits, writes) snapshot(visits, writes)
#define AFTER_RETURN() (std::cout << !watch.expired() << ' ' << destructions << '\n')
#else
#define OBSERVE(object)
#define SAMPLE(visits, writes)
#define AFTER_RETURN()
#endif
