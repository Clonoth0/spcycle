#include <functional>
#include <memory>
#include <vector>
#include <deque>
#include <list>
struct Unit { std::shared_ptr<Unit> next; };
namespace training {
class Receiver {
    std::function<void()> saved;
public:
    void keep(std::function<void()> f) { saved=std::move(f); }
    void forget() { saved=nullptr; }
    void notify() { if(saved) saved(); }
};
}
namespace training {
struct Queue {
    std::deque<std::function<void()>> slots;
    void add(std::function<void()> f) { slots.push_back(std::move(f)); }
    void remove() { slots.pop_front(); }
    void send() { for(auto& f:slots) f(); }
    void close() { slots.clear(); }
};
}
struct Channels {
    std::vector<std::function<void()>> on;
    std::vector<std::function<void()>> off;
};
struct Owners { std::list<std::shared_ptr<Unit>> items; };
void invoke_once(const std::function<void()>& f) { f(); }
void relay(std::function<void()> f) { invoke_once(f); }
void dispatch(const std::vector<std::function<void()>>& callbacks) {
    for (const auto& next:callbacks) next();
}
void helper_callback() {
    auto u=std::make_shared<Unit>();
    int calls=0;
    std::function<void()> cb=[&calls]{ ++calls; };
    relay(cb);
    if (calls==1) u->next=u;
}
void helper_reset() {
    auto u=std::make_shared<Unit>();
    std::weak_ptr<Unit> obs=u;
    std::function<void()> cb=[&u]{ u.reset(); };
    invoke_once(cb);
    if (auto p=obs.lock()) p->next=p;
}
void separate_members() {
    auto u=std::make_shared<Unit>();
    Channels a;
    Channels b;
    a.on.emplace_back([u]{u->next=u;});
    b.off.emplace_back([u]{u->next=u;});
    a.on.clear();
    dispatch(b.on);
    dispatch(a.off);
    dispatch(a.on);
}
void publish_member() {
    auto u=std::make_shared<Unit>();
    int count=0;
    Channels c;
    c.on.emplace_back([&count]{ ++count; });
    c.on.emplace_back([&count,u]{ if (count==1) u->next=u; });
    dispatch(c.on);
}
void member_owner_scope() {
    auto x=std::make_shared<Unit>();
    std::weak_ptr<Unit> obs=x;
    {
        Owners local;
        local.items.push_back(x);
        x.reset();
    }
    if (auto p=obs.lock()) p->next=p;
}
void member_owner_live() {
    auto x=std::make_shared<Unit>();
    Owners local;
    local.items.push_back(x);
    x.reset();
    for (const auto& p:local.items) p->next=p;
}
void multi_summary() {
    auto x=std::make_shared<Unit>();
    int counter=0;
    training::Queue q;
    q.add([&counter]{ counter=5; });
    q.add([&counter]{ ++counter; });
    q.send();
    q.remove();
    q.send();
    q.close();
    q.send();
    if(counter==7) x->next=x;
}
void queue_release() {
    auto x=std::make_shared<Unit>();
    std::weak_ptr<Unit> w=x;
    training::Queue q;
    q.add([x]{});
    q.add([]{});
    x.reset();
    q.remove();
    if(auto p=w.lock()) p->next=p;
}
void empty_pop() {
    training::Queue q;
    q.remove();
}
void direct(bool trigger) {
    auto n=std::make_shared<Unit>();
    int hits=0;
    auto f=[n,&hits] { ++hits; n->next=n; };
    std::function<void()> copy=f;
    if(trigger) copy();
}
void weak_lock() {
    auto p=std::make_shared<Unit>();
    std::function<void()> f=[watch=std::weak_ptr<Unit>(p)] {
        if(auto live=watch.lock()) live->next=live;
    };
    p.reset();
    f();
}
void relayed() {
    auto x=std::make_shared<Unit>();
    training::Receiver sink;
    sink.keep([x]{x->next=x;});
    sink.notify();
}
void canceled() {
    auto x=std::make_shared<Unit>();
    training::Receiver sink;
    sink.keep([x]{x->next=x;});
    sink.forget();
    sink.notify();
}
void dangling() {
    std::function<void()> f;
    {
        auto x=std::make_shared<Unit>();
        f=[&x]{x->next=x;};
    }
    f();
}
void copied_owner() {
    auto x=std::make_shared<Unit>();
    std::weak_ptr<Unit> w=x;
    std::function<void()> f=[x]{};
    auto g=f;
    f=nullptr;
    x.reset();
    if(auto live=w.lock()) live->next=live;
}
void cleared_owner() {
    auto x=std::make_shared<Unit>();
    std::weak_ptr<Unit> w=x;
    std::function<void()> f=[x]{};
    f=nullptr;
    x.reset();
    if(auto live=w.lock()) live->next=live;
}

void borrow_live_slot() {
    auto selected=std::make_shared<Unit>();
    auto replacement=std::make_shared<Unit>();
    auto f=[&selected]{ selected->next=selected; };
    selected=replacement;
    f();
    replacement->next.reset();
}
void store_snapshot() {
    auto selected=std::make_shared<Unit>();
    auto replacement=std::make_shared<Unit>();
    auto f=[selected]{ selected->next=selected; };
    selected=replacement;
    f();
    replacement->next.reset();
}
void distinct_receivers() {
    training::Receiver first;
    training::Receiver second;
    auto value=std::make_shared<Unit>();
    first.keep([value]{value->next=value;});
    second.notify();
}
void overwrite_callback() {
    training::Receiver slot;
    auto value=std::make_shared<Unit>();
    slot.keep([value]{value->next=value;});
    slot.keep([]{});
    slot.notify();
}
void callback_argument(bool emit) {
    auto x=std::make_shared<Unit>();
    std::function<void(bool)> f=[x](bool enabled){ if (enabled) x->next=x; };
    f(emit);
}
void false_callback_argument() {
    auto x=std::make_shared<Unit>();
    std::function<void(int)> f=[x](int code){ if (code==7) x->next=x; };
    f(2);
}
void empty_function() {
    std::function<void()> f;
    f();
}

void delivered_increment() {
    auto target=std::make_shared<Unit>();
    int count=0;
    std::function<void()> f=[&count]{ ++count; };
    f();
    if(count==1) target->next=target;
}
void sequence_publisher() {
    auto target=std::make_shared<Unit>();
    int total=0;
    std::vector<std::function<void()>> hooks;
    auto publish=[&hooks] {
        for (const auto& action:hooks) action();
    };
    hooks.emplace_back([&total]{ total=3; });
    hooks.push_back([&total]{ ++total; });
    publish();
    if (total==4) target->next=target;
}

void local_aliases() {
    typedef std::function<void()> Hook;
    using List=std::vector<Hook>;
    auto owner=std::make_shared<Unit>();
    List queue;
    Hook task=[owner]{ owner->next=owner; };
    queue.push_back(task);
    for (auto action:queue) action();
}

void sequence_copy() {
    auto target=std::make_shared<Unit>();
    std::deque<std::function<void()>> source;
    source.emplace_back([target]{ target->next=target; });
    auto saved=source;
    source.clear();
    saved.front()();
}

void sequence_erase() {
    auto target=std::make_shared<Unit>();
    std::list<std::function<void()>> tasks;
    tasks.push_back([target]{ target->next=target; });
    tasks.emplace_back([]{});
    tasks.erase(tasks.begin());
    for (auto& run:tasks) run();
}

void sequence_replace() {
    auto target=std::make_shared<Unit>();
    std::vector<std::function<void()>> jobs;
    jobs.push_back([target]{ target->next=target; });
    jobs[0]=[]{};
    jobs[0]();
}

void range_mutation() {
    std::vector<std::function<void()>> jobs;
    jobs.emplace_back([&jobs]{ jobs.clear(); });
    for (auto& job:jobs) job();
}

void range_dangling() {
    std::vector<std::function<void()>> jobs;
    {
        int total=0;
        jobs.emplace_back([&total]{ ++total; });
    }
    for (auto job:jobs) job();
}

void owner_range() {
    std::vector<std::shared_ptr<Unit>> list;
    auto node=std::make_shared<Unit>();
    list.push_back(node);
    node.reset();
    for (const auto& entry:list) entry->next=entry;
}

void no_duplicate_delivery() {
    auto target=std::make_shared<Unit>();
    int count=0;
    training::Receiver dispatcher;
    dispatcher.keep([&count]{ ++count; });
    dispatcher.notify();
    dispatcher.forget();
    dispatcher.notify();
    if(count!=1) target->next=target;
}
