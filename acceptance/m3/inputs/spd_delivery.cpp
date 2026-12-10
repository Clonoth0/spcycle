#include <functional>
#include <memory>
#include <spdlog/sinks/callback_sink.h>
struct Resource { std::shared_ptr<Resource> link; };
#ifdef M3_NATIVE
#include <iostream>
static std::weak_ptr<Resource> witness;
static int before, delivered;
#define WATCH(x) witness=x
#define SNAP(x) before=!witness.expired(); delivered=x
#else
#define WATCH(x)
#define SNAP(x)
#endif
void scenario() {
    auto item=std::make_shared<Resource>();
    WATCH(item);
    int count=0;
    
    std::function<void(const spdlog::details::log_msg&)> job=[item,&count](const spdlog::details::log_msg&) {
        item->link=item;
        ++count;
    };
    spdlog::sinks::callback_sink_st sink(job);
    sink.log(spdlog::details::log_msg{});
    SNAP(count);
}
#ifdef M3_NATIVE
int main() {
    scenario();
    std::cout << before << ' ' << delivered << ' ' << !witness.expired() << '\n';
}
#endif
