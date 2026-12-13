#include <memory>
#include <functional>
struct Node { std::shared_ptr<Node> next; };
#if defined(TEST_BT)
#include <behaviortree_cpp/utils/signal.h>

void copied_bt_token() {
    BT::Signal<> signal;
    auto node=std::make_shared<Node>();
    std::function<void()> job=[node]{node->next=node;};
    auto first=signal.subscribe(job);
    auto second=first;
    first.reset();
    signal.notify();
}
void bt_last_copy_dropped() {
    BT::Signal<> signal;
    auto node=std::make_shared<Node>();
    std::function<void()> job=[node]{node->next=node;};
    auto first=signal.subscribe(job);
    { auto second=first; first.reset(); }
    signal.notify();
}
#elif defined(TEST_SIGNALS)
#include <boost/signals2.hpp>

void ordered_delivery() {
    boost::signals2::signal<void()> signal;
    int count=0;
    auto node=std::make_shared<Node>();
    std::function<void()> first=[&count]{count=2;};
    std::function<void()> second=[&count]{++count;};
    { auto token=signal.connect(first); }
    signal.connect(second);
    signal();
    if(count==3) node->next=node;
}
void independent_connections() {
    auto node=std::make_shared<Node>();
    boost::signals2::signal<void()> signal;
    std::function<void()> job=[node]{ node->next=node; };
    auto old=signal.connect(job);
    auto copied=old;
    signal.connect(job);
    copied.disconnect();
    signal();
}

void no_cross_receiver() {
    boost::signals2::signal<void()> one;
    boost::signals2::signal<void()> two;
    auto node=std::make_shared<Node>();
    std::function<void()> job=[node]{node->next=node;};
    auto token=one.connect(job);
    auto copy=token;
    two();
    copy.disconnect();
    one();
}
// The installer borrows the live function object, so reassignment before
// emission matters. A new connection is ineligible for the current emission.
void live_installer() {
    auto node=std::make_shared<Node>();
    boost::signals2::signal<void()> bus;
    int calls=0;
    std::function<void()> writer=[&calls]{ calls=99; };
    std::function<void()> installer=[&bus,&writer]{ bus.connect(writer); };
    bus.connect(installer);
    writer=[&calls]{ ++calls; };
    bus();
    if (calls!=0) return;
    bus();
    if (calls==1) node->next=node;
}

void cancel_before_writer() {
    auto node=std::make_shared<Node>();
    boost::signals2::signal<void()> bus;
    std::function<void()> stop=[&bus]{ bus.disconnect_all_slots(); };
    std::function<void()> writer=[node]{ node->next=node; };
    bus.connect(stop);
    bus.connect(writer);
    bus();
    bus();
}
#elif defined(TEST_SPD)
#include <spdlog/sinks/callback_sink.h>

void default_severity() {
    auto node=std::make_shared<Node>();
    std::function<void(const spdlog::details::log_msg&)> job=[node](const spdlog::details::log_msg& m){
        if(m.level==spdlog::level::info) node->next=node;
    };
    spdlog::sinks::callback_sink_st sink(job);
    sink.log(spdlog::details::log_msg{});
}

void severity_and_thread() {
    auto node=std::make_shared<Node>();
    int writes=0;
    std::function<void(const spdlog::details::log_msg&)> route=[&writes](const spdlog::details::log_msg& m){
        if (m.level==spdlog::level::warn) ++writes;
    };
    std::function<void(const spdlog::details::log_msg&)> local=[&writes](const spdlog::details::log_msg& m){
        if (m.thread_id==0) ++writes;
    };
    spdlog::sinks::callback_sink_st sink(route), second(local);
    sink.log(spdlog::details::log_msg{"events",spdlog::level::info,"first"});
    sink.log(spdlog::details::log_msg{"events",spdlog::level::warn,"second"});
    second.log(spdlog::details::log_msg{});
    if (writes==2) node->next=node;
}

void parameterized_thread() {
    auto node=std::make_shared<Node>();
    std::function<void(const spdlog::details::log_msg&)> route=[node](const spdlog::details::log_msg& m){
        if (m.thread_id!=0 && m.level==spdlog::level::warn) node->next=node;
    };
    spdlog::sinks::callback_sink_st sink(route);
    sink.log(spdlog::details::log_msg{"events",spdlog::level::warn,"warning"});
}

void payload_read() {
    auto node=std::make_shared<Node>();
    std::function<void(const spdlog::details::log_msg&)> route=[node](const spdlog::details::log_msg& m){
        if (m.payload.size()) node->next=node;
    };
    spdlog::sinks::callback_sink_st sink(route);
    sink.log(spdlog::details::log_msg{});
}
#endif
