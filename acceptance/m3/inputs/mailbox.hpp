#pragma once
#include <functional>
namespace pulse {
class Mailbox {
    std::function<void()> job_;
public:
    void install(std::function<void()> f) { job_=std::move(f); }
    void cancel() { job_=nullptr; }
    void deliver() { if (job_) job_(); }
};
}
