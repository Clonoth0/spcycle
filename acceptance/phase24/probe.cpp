#include <boost/signals2.hpp>
#include <iostream>
#include <memory>
#include <string>
using Signal = boost::signals2::signal<void()>;
/* TRACE_SUPPORT */

struct Target {
    int* writes;
    void write() { ++*writes; /* TRACE_TARGET */ }
    /* TRACE_DESTRUCTOR */
};
struct Meter {
    int* marks;
    void mark() { ++*marks; /* TRACE_MARKER */ }
};
struct Marker {
    std::shared_ptr<Meter> meter;
    void operator()() const { meter->mark(); }
};

// A disconnected later slot stays disconnected when the signal is reentered.
struct CancelAndReenter {
    boost::signals2::connection* later;
    Signal* bus;
    void operator()() const {
        if (later->connected()) {
            later->disconnect();
            /* TRACE_ENTER */
            (*bus)();
            /* TRACE_LEAVE */
        }
    }
};

struct Slot_self_strong {
    std::shared_ptr<Target> target;
    boost::signals2::connection* own;
    Signal* bus;
    void operator()() const {
        own->disconnect();
        /* TRACE_ENTER */
        (*bus)();
        /* TRACE_LEAVE */
        if (auto p = target) p->write();
    }
};

int self_strong(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    boost::signals2::connection own;
    own=signal.connect(Slot_self_strong{target,&own,&signal});
    signal.connect(Marker{meter});
    /* TRACE_RESET_BEFORE */
    if (drop) target.reset();
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

struct Slot_self_weak {
    std::weak_ptr<Target> target;
    boost::signals2::connection* own;
    Signal* bus;
    void operator()() const {
        own->disconnect();
        /* TRACE_ENTER */
        (*bus)();
        /* TRACE_LEAVE */
        if (auto p = target.lock()) p->write();
    }
};

int self_weak(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    boost::signals2::connection own;
    own=signal.connect(Slot_self_weak{target,&own,&signal});
    signal.connect(Marker{meter});
    /* TRACE_RESET_BEFORE */
    if (drop) target.reset();
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

struct Slot_later_strong {
    std::shared_ptr<Target> target;
    void operator()() const {
        if (auto p = target) p->write();
    }
};

int later_strong(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    boost::signals2::connection later;
    signal.connect(CancelAndReenter{&later,&signal});
    signal.connect(Marker{meter});
    later=signal.connect(Slot_later_strong{target});
    /* TRACE_RESET_BEFORE */
    if (drop) target.reset();
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

struct Slot_later_weak {
    std::weak_ptr<Target> target;
    void operator()() const {
        if (auto p = target.lock()) p->write();
    }
};

int later_weak(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    boost::signals2::connection later;
    signal.connect(CancelAndReenter{&later,&signal});
    signal.connect(Marker{meter});
    later=signal.connect(Slot_later_weak{target});
    /* TRACE_RESET_BEFORE */
    if (drop) target.reset();
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

struct Slot_add_strong {
    std::shared_ptr<Target> target;
    void operator()() const {
        if (auto p = target) p->write();
    }
};
struct Enroll_add_strong {
    Signal* bus;
    std::weak_ptr<Target> source;
    void operator()() const {
        if (bus->num_slots() == 2) {
            if (auto p = source.lock()) bus->connect(Slot_add_strong{p});
            /* TRACE_ENTER */
            (*bus)();
            /* TRACE_LEAVE */
        }
    }
};

int add_strong(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    signal.connect(Enroll_add_strong{&signal,target});
    signal.connect(Marker{meter});
    /* TRACE_RESET_BEFORE */
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    if (drop) target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

struct Slot_add_weak {
    std::weak_ptr<Target> target;
    void operator()() const {
        if (auto p = target.lock()) p->write();
    }
};
struct Enroll_add_weak {
    Signal* bus;
    std::weak_ptr<Target> source;
    void operator()() const {
        if (bus->num_slots() == 2) {
            if (auto p = source.lock()) bus->connect(Slot_add_weak{p});
            /* TRACE_ENTER */
            (*bus)();
            /* TRACE_LEAVE */
        }
    }
};

int add_weak(bool drop) {
    int writes=0, marks=0;
    Signal signal;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    auto meter=std::make_shared<Meter>();
    meter->marks=&marks;
    signal.connect(Enroll_add_weak{&signal,target});
    signal.connect(Marker{meter});
    /* TRACE_RESET_BEFORE */
    bool before=observer.expired();
    /* TRACE_OUTER */
    signal();
    /* TRACE_RETURNED */
    bool after=observer.expired();
    /* TRACE_RESET_BETWEEN */
    if (drop) target.reset();
    bool deadline=observer.expired();
    /* TRACE_FINAL_RESET */
    target.reset();
    /* TRACE_CLEANUP */
    signal.disconnect_all_slots();
    bool clean=observer.expired();
    /* TRACE_EXIT */
    return before + 10*writes + 100*marks + 1000*after + 10000*deadline + 100000*clean;
}

int main(int argc,char** argv) {
    if(argc!=3) return 2;
    std::string id=argv[1];
    bool drop=std::string(argv[2])=="1";
    int result;
    if(id=="self_strong") result=self_strong(drop);
    else if(id=="self_weak") result=self_weak(drop);
    else if(id=="later_strong") result=later_strong(drop);
    else if(id=="later_weak") result=later_weak(drop);
    else if(id=="add_strong") result=add_strong(drop);
    else if(id=="add_weak") result=add_weak(drop);
    else return 3;
    std::cout << result;
    /* TRACE_PRINT */
    std::cout << "\n";
}
