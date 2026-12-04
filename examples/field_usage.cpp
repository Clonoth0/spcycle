#include <memory>

// Contracts document what the application permits for an expired target.
#ifdef __clang__
#define CONTRACT(s) [[clang::annotate(s)]]
#else
#define CONTRACT(s)
#endif

namespace {
struct Refresh;
struct Write;
#ifdef SPCYCLE_TRIAL_WEAK
template<class T> using Link = std::weak_ptr<T>;
#else
template<class T> using Link = std::shared_ptr<T>;
#endif
struct Refresh { Link<Refresh> peer; int count = 0; };
struct Write { Link<Write> peer; int count = 0; };
struct Returned { std::shared_ptr<Returned> peer; };
struct Escaped { std::shared_ptr<Escaped> peer; int count = 0; };
struct Indirect { std::shared_ptr<Indirect> peer; int count = 0; };
struct Forward { std::shared_ptr<Forward> peer; };
int completed_writes = 0;

CONTRACT("spcycle:skip_if_expired")
void paint(std::shared_ptr<Refresh> target) {
    ++target->count;
}

void refresh(const std::shared_ptr<Refresh>& job) {
#ifdef SPCYCLE_TRIAL_WEAK
    auto copy = job->peer.lock();
    if (!copy) return;
#else
    auto copy = job->peer;
#endif
    paint(copy);
}

CONTRACT("spcycle:must_complete")
void commit_write(std::shared_ptr<Write> target) {
    ++target->count;
    ++completed_writes;
}

void finish(const std::shared_ptr<Write>& job) {
#ifdef SPCYCLE_TRIAL_WEAK
    auto copy = job->peer.lock();
    if (!copy) return;
#else
    auto copy = job->peer;
#endif
    commit_write(copy);
}

std::shared_ptr<Returned> export_owner(const std::shared_ptr<Returned>& job) {
    auto copy = job->peer;
    return copy;
}
}
void hold_external(std::shared_ptr<void>);

namespace {
CONTRACT("spcycle:skip_if_expired")
void ambiguous(const std::shared_ptr<Escaped>& job) {
    auto copy = job->peer;
    ++copy->count;
    hold_external(copy);
}
CONTRACT("spcycle:skip_if_expired")
void optional_work(const std::shared_ptr<Indirect>& job) {
    auto target = job->peer;
    ++target->count;
}
void retain_job(const std::shared_ptr<Indirect>& job) { hold_external(job); }
std::shared_ptr<Forward> get_peer(const std::shared_ptr<Forward>& job) { return job->peer; }
void forward_return(const std::shared_ptr<Forward>& job) {
    std::shared_ptr<Forward> copy;
    copy = get_peer(job);
    hold_external(copy);
}
}

void refresh_cycle() {
    auto a = std::make_shared<Refresh>();
    auto b = std::make_shared<Refresh>();
    a->peer = b;
    b->peer = a;
}
void write_cycle() {
    auto a = std::make_shared<Write>();
    auto b = std::make_shared<Write>();
    a->peer = b;
    b->peer = a;
}
void return_cycle() {
    auto a = std::make_shared<Returned>();
    a->peer = a;
}
void escape_cycle() {
    auto a = std::make_shared<Escaped>();
    a->peer = a;
}
void indirect_escape_cycle() {
    auto a = std::make_shared<Indirect>();
    a->peer = a;
}
void returned_escape_cycle() {
    auto a = std::make_shared<Forward>();
    a->peer = a;
}

int main() {
    auto view = std::make_shared<Refresh>();
    auto display = std::make_shared<Refresh>();
    view->peer = display;
    display->peer = view;
    refresh(view);
    if (display->count != 1) return 1;
    std::weak_ptr<Refresh> screen = display;
    display.reset();
    refresh(view);

    auto job = std::make_shared<Write>();
    auto sink = std::make_shared<Write>();
    job->peer = sink;
    sink->peer = job;
    finish(job);
    if (sink->count != 1) return 2;
    std::weak_ptr<Write> log = sink;
    sink.reset();
    finish(job);
#ifdef SPCYCLE_TRIAL_WEAK
    // Optional refresh can be skipped. Mandatory delivery has lost its target.
    if (!screen.expired() || !log.expired() || completed_writes != 1) return 3;
#else
    auto live_screen = screen.lock();
    auto live_log = log.lock();
    if (!live_screen || live_screen->count != 2) return 4;
    if (!live_log || live_log->count != 2 || completed_writes != 2) return 5;
    live_screen->peer = nullptr;
    live_log->peer = nullptr;
#endif
    return 0;
}
