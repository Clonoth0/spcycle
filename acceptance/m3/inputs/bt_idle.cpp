#include <functional>
#include <memory>
#include <behaviortree_cpp/utils/signal.h>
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
    BT::Signal<> bus;
    std::function<void()> job=[item,&count]() {
        item->link=item;
        ++count;
    };
    auto token=bus.subscribe(job);
    token.reset();
    bus.notify();
    SNAP(count);
}
#ifdef M3_NATIVE
int main() {
    scenario();
    std::cout << before << ' ' << delivered << ' ' << !witness.expired() << '\n';
}
#endif
