#include <functional>
#include <memory>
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
