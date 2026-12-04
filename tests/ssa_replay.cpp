#define SPCYCLE_REPLAY
#include "ssa_cases.cpp"
#include <iostream>
#include <map>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::map<std::string,void(*)(int)> entries = {
        {"propagated",propagated}, {"separate_returns",separate_returns},
        {"return_witness",return_witness}, {"recursive_witness",recursive_witness},
        {"alias_witness",alias_witness}, {"short_call",short_call},
        {"mixed_square",mixed_square}, {"guarded_add",guarded_add},
        {"guarded_division",guarded_division}, {"modulo_cast",modulo_cast}, {"loop_updates",loop_updates}
    };
    auto it = entries.find(argv[1]);
    if (it == entries.end()) return 2;
    int n = std::stoi(argv[2]);
    // Never execute the undefined half of the mixed fixture in the replay binary.
    if (it->second == mixed_square && (n > 46340 || n < -46340)) return 2;
    it->second(n);
    auto p = probe.lock();
    bool retained = p && p->next == p;
    if (p) p->next.reset();
    std::cout << (retained ? "cycle" : "clear") << '\n';
}
