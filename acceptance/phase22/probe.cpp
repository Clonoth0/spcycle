#include <boost/signals2.hpp>
#include <iostream>
#include <memory>
#include <string>

using Signal = boost::signals2::signal<void()>;
#ifdef TRACE_DESTRUCTOR
int phase, destroyed_in = -1, destructions;
#define PHASE(value) (phase = value)
#else
#define PHASE(value) ((void)0)
#endif

struct Target {
    int* writes;
    void write() { ++*writes; }
#ifdef TRACE_DESTRUCTOR
    ~Target() { destroyed_in = phase; ++destructions; }
#endif
};

struct CancelNext {
    boost::signals2::connection* next;
    bool cancel;
    void operator()() const { if (cancel) next->disconnect(); }
};

struct Capture_self_strong {
    std::shared_ptr<Target> target;
    boost::signals2::connection* own;
    void operator()() const {
        own->disconnect();
        if (auto p = target) p->write();
    }
};

int self_strong(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    boost::signals2::connection own;
    own = signal.connect(Capture_self_strong{target, &own});
    PHASE(1);
    if (flag) target.reset();
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

struct Capture_self_weak {
    std::weak_ptr<Target> target;
    boost::signals2::connection* own;
    void operator()() const {
        own->disconnect();
        if (auto p = target.lock()) p->write();
    }
};

int self_weak(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    boost::signals2::connection own;
    own = signal.connect(Capture_self_weak{target, &own});
    PHASE(1);
    if (flag) target.reset();
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

struct Capture_later_strong {
    std::shared_ptr<Target> target;
    void operator()() const { if (auto p = target) p->write(); }
};

int later_strong(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    boost::signals2::connection next;
    signal.connect(CancelNext{&next, flag});
    next = signal.connect(Capture_later_strong{target});
    PHASE(1);
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

struct Capture_later_weak {
    std::weak_ptr<Target> target;
    void operator()() const { if (auto p = target.lock()) p->write(); }
};

int later_weak(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    boost::signals2::connection next;
    signal.connect(CancelNext{&next, flag});
    next = signal.connect(Capture_later_weak{target});
    PHASE(1);
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

struct Capture_add_strong {
    std::shared_ptr<Target> target;
    void operator()() const { if (auto p = target) p->write(); }
};
struct Install_add_strong {
    Signal* signal;
    std::weak_ptr<Target> source;
    void operator()() const {
        if (auto p = source.lock()) signal->connect(Capture_add_strong{p});
    }
};

int add_strong(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    signal.connect(Install_add_strong{&signal, target});
    PHASE(1);
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    if (flag) target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

struct Capture_add_weak {
    std::weak_ptr<Target> target;
    void operator()() const { if (auto p = target.lock()) p->write(); }
};
struct Install_add_weak {
    Signal* signal;
    std::weak_ptr<Target> source;
    void operator()() const {
        if (auto p = source.lock()) signal->connect(Capture_add_weak{p});
    }
};

int add_weak(bool flag) {
    int writes = 0;
    Signal signal;
    auto target = std::make_shared<Target>();
    target->writes = &writes;
    std::weak_ptr<Target> observer = target;
    signal.connect(Install_add_weak{&signal, target});
    PHASE(1);
    bool before_first = observer.expired();
    PHASE(2);
    signal();
    int first = writes;
    bool after_first = observer.expired();
    PHASE(3);
    if (flag) target.reset();
    bool before_second = observer.expired();
    PHASE(4);
    signal();
    int second = writes - first;
    bool after_second = observer.expired();
    PHASE(5);
    target.reset();
    PHASE(6);
    signal.disconnect_all_slots();
    bool after_cleanup = observer.expired();
    PHASE(7);
    return before_first + 10*first + 100*after_first + 1000*before_second
           + 10000*second + 100000*after_second + 1000000*after_cleanup;
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::string id = argv[1];
    bool flag = std::string(argv[2]) == "1";
    int value;
    if (id == "self_strong") value = self_strong(flag);
    else if (id == "self_weak") value = self_weak(flag);
    else if (id == "later_strong") value = later_strong(flag);
    else if (id == "later_weak") value = later_weak(flag);
    else if (id == "add_strong") value = add_strong(flag);
    else if (id == "add_weak") value = add_weak(flag);
    else return 3;
    std::cout << value;
#ifdef TRACE_DESTRUCTOR
    std::cout << " " << destroyed_in << " " << destructions;
#endif
    std::cout << "\n";
}
