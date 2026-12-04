#include <memory>

struct PairNode { std::shared_ptr<PairNode> next; };

#ifdef SPCYCLE_REPLAY
static std::weak_ptr<PairNode> left_probe, right_probe;
#define OBSERVE(a,b) left_probe=a; right_probe=b
#else
#define OBSERVE(a,b)
#endif

void exclusive_pair(int x, int y) {
    auto a = std::make_shared<PairNode>(), b = std::make_shared<PairNode>();
    OBSERVE(a,b);
    if (x > y) a->next = b;
    if (y >= x) b->next = a;
}

void feasible_pair(int x, int y) {
    auto a = std::make_shared<PairNode>(), b = std::make_shared<PairNode>();
    OBSERVE(a,b);
    if (x > y) a->next = b;
    if (x < 0 && y < x) b->next = a;
}
