#include "trace_multi.hpp"

struct Tail { COUNT(Tail) };
struct Hub;
struct Target {
    std::shared_ptr<Hub> b;
    std::shared_ptr<Tail> c;
    COUNT(Target)
};
struct Hub {
    std::shared_ptr<Target> a;
    COUNT(Hub)
};
void checkpoint() { SAMPLE(); }
void exercise(bool drop) {
    auto h = std::make_shared<Hub>(); WATCH(h);
    auto t = std::make_shared<Target>(); WATCH(t);
    auto leaf = std::make_shared<Tail>(); WATCH(leaf);
    h->a = t;
    t->b = h;
    t->c = leaf;
    leaf.reset();
    if (drop) t.reset();
    checkpoint();
#ifdef CLEAR
    h->a.reset();
#endif
}

#ifdef M5_NATIVE
int main(int argc, char** argv) {
    exercise(argv[1][0] == '1');
    FINISH();
}
#else
int main() {
    exercise(true);
}
#endif
