#include "watch.hpp"
#include <boost/signals2.hpp>

void exercise() {
    auto session = std::make_shared<Session>();
    WATCH(session);
    int events = 0;
    int writes = 0;
    boost::signals2::signal<void()> primary;
    boost::signals2::signal<void()> backup;
    std::function<void()> advance = [&events] { ++events; };
    std::function<void()> commit = [session, &events, &writes] {
        ++writes;
        if (events >= 2) session->pending = session;
    };
#if defined(ROUTE)
    primary.connect(advance);
    backup.connect(advance);
    primary.connect(commit);
    primary();
    SAMPLE();
#ifdef CONTROL
    backup();
#else
    primary();
#endif
#elif defined(RENEW)
    primary.connect(advance);
    auto original = primary.connect(commit);
    auto alias = original;
    primary();
    SAMPLE();
    alias.disconnect();
    auto renewed = primary.connect(commit);
#ifdef CONTROL
    renewed.disconnect();
#else
    original.disconnect();
#endif
    primary();
#elif defined(SWITCH)
    std::function<void()> redirect = [&backup, &commit] { backup.connect(commit); };
    primary.connect(advance);
    primary.connect(redirect);
    backup.connect(advance);
    primary();
    SAMPLE();
#ifdef CONTROL
    primary();
#else
    backup();
#endif
#endif
    SAMPLE();
if (session) session->pending.reset(); }

int main() {
    exercise();
    FINISH();
}
