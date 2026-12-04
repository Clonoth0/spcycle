// Compile the same fixture bodies with weak observation at their shared factory.
#define SPCYCLE_RUNTIME_ORACLE
#include "../examples/symbolic_cases.cpp"
#include <iostream>

void opaque_sink(std::shared_ptr<void>) {}

template<class F>
bool check(const char* label, bool expected, F run) {
    run();
    std::vector<std::shared_ptr<Item>> live;
    for (auto& probe : probes)
        if (auto item=probe.lock()) live.push_back(item);
    bool ok=(!live.empty())==expected;
    if (!ok) std::cerr << label << ": unexpected lifetime\n";
    for (auto& item : live) item->next.reset();
    probes.clear();
    return ok;
}

int main() {
    bool ok=true;
    ok &= check("two allocations",false,two_allocations);
    ok &= check("two-object ring",true,two_allocations_ring);
    ok &= check("rolling chain",false,rolling_chain);
    ok &= check("last self",true,last_self);
    ok &= check("helper returns",false,different_returns);
    ok &= check("distinct",false,impossible_alias);
    ok &= check("reset",false,clear_before_exit);
    for (bool a : {false,true}) {
        ok &= check("alias",a,[&]{alias_guard(a);});
        for (bool b : {false,true}) {
            ok &= check("exclusive",false,[&]{incompatible_guards(a,b);});
            ok &= check("compatible",a && b,[&]{compatible_guards(a,b);});
        }
    }
    for (int n=2;n<=8;++n) {
        ok &= check("threshold",n>3,[&]{integer_guard(n);});
        ok &= check("range contradiction",false,[&]{impossible_range(n);});
        ok &= check("nonconvex range",n==4 || n==6,[&]{narrow_range(n);});
    }
    return ok ? 0 : 1;
}
