#define SPCYCLE_REPLAY
#include "smt_cases.cpp"
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    const int x = std::stoi(argv[2]), y = std::stoi(argv[3]);
    if (std::string(argv[1]) == "exclusive_pair") exclusive_pair(x,y);
    else if (std::string(argv[1]) == "feasible_pair") feasible_pair(x,y);
    else return 2;
    auto a = left_probe.lock(), b = right_probe.lock();
    bool cycle = a && b && a->next == b && b->next == a;
    if (a) a->next.reset();
    if (b) b->next.reset();
    std::cout << (cycle ? "cycle" : "clear") << '\n';
}
