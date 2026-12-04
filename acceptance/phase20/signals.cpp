#include <boost/signals2.hpp>
#include <memory>
#include <iostream>
#include <string>

struct Target {
    boost::signals2::signal<void()> changed;
    int* writes;
    void write() { ++*writes; }
};
struct Refresh {
    std::shared_ptr<Target> target;
    void operator()() const { if (auto p = target) p->write(); }
};
struct Subscription {
    std::shared_ptr<Target> target;
    void operator()() const { if (auto p = target) p->write(); }
};

struct Job {
    std::shared_ptr<Target> target;
    void operator()() const { target->write(); }
};

// Units digit: expired at deadline. Tens digit: observed writes.
int idle_refresh(bool keep) {
    int writes=0;
    boost::signals2::signal<void()> update;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    if (keep) update.connect(Refresh{target});
    target.reset();
    bool expired=observer.expired();
    update();
    return expired + 10*writes;
}
int recursive_subscription(bool keep) {
    int writes=0;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    if (keep) target->changed.connect(Subscription{target});
    target->changed();
    target.reset();
    bool expired=observer.expired();
    if (auto live=observer.lock()) live->changed.disconnect_all_slots();
    return expired + 10*writes;
}
int disconnected(bool keep) {
    int writes=0;
    boost::signals2::signal<void()> update;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    boost::signals2::connection c;
    if (keep) c=update.connect(Refresh{target});
    c.disconnect();
    target.reset();
    update();
    return observer.expired() + 10*writes;
}
int required_delivery(bool keep) {
    int writes=0;
    boost::signals2::signal<void()> dispatch;
    auto target=std::make_shared<Target>();
    target->writes=&writes;
    std::weak_ptr<Target> observer=target;
    if (keep) dispatch.connect(Job{target});
    target.reset();
    dispatch();
    dispatch.disconnect_all_slots();
    return observer.expired() + 10*writes;
}
int main(int argc,char** argv) {
    if (argc!=3) return 2;
    std::string id=argv[1]; bool keep=std::string(argv[2])=="1";
    int value;
    if (id=="idle_refresh") value=idle_refresh(keep);
    else if (id=="recursive_subscription") value=recursive_subscription(keep);
    else if (id=="disconnected") value=disconnected(keep);
    else if (id=="required_delivery") value=required_delivery(keep);
    else return 3;
    std::cout<<value<<"\n";
}
