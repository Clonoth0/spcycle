#pragma once
#include <functional>
#include <memory>
#ifdef M3_NATIVE
#include <iostream>
inline int destroyed = 0;
#endif

struct Session {
    std::shared_ptr<Session> pending;
#ifdef M3_NATIVE
    ~Session() { ++destroyed; }
#endif
};

#ifdef M3_NATIVE
inline std::weak_ptr<Session> observer;
inline void snapshot(int events, int writes) {
    std::cout << events << ' ' << writes << ' ' << !observer.expired() << ' ' << destroyed << ' ';
}
#define WATCH(session) (observer = session)
#define SAMPLE() snapshot(events, writes)
#define FINISH() (std::cout << !observer.expired() << ' ' << destroyed << '\n')
#else
#define WATCH(session)
#define SAMPLE()
#define FINISH()
#endif
