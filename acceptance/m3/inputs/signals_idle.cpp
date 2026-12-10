#include <functional>
#include <memory>
#include <boost/signals2.hpp>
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
    boost::signals2::signal<void()> bus;
    std::function<void()> job=[item,&count]() {
        item->link=item;
        ++count;
    };
    auto token=bus.connect(job);
    token.disconnect();
    bus();
    SNAP(count);
}
#ifdef M3_NATIVE
int main() {
    scenario();
    std::cout << before << ' ' << delivered << ' ' << !witness.expired() << '\n';
}
#endif
