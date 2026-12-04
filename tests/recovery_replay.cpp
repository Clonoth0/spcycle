#include <algorithm>
#include <iostream>
#include <string>
#include <vector>
#include <memory>

static int serial;
static std::vector<int> destroyed;
struct Cell;
static std::vector<std::weak_ptr<Cell>> probes;
static void point(const char* label);
#define SPCYCLE_REPLAY
#define WATCH(x) probes.emplace_back(x)
#define POINT(tag) point(#tag);
#include "recovery_cases.cpp"
void opaque_sink(Owner) {}

static void point(const char* label) {
    std::cout << label;
    for (size_t i=0;i<probes.size();++i)
        if (!probes[i].expired()) std::cout<<" +"<<i+1;
    for (int id:destroyed) std::cout<<" -"<<id;
    std::cout<<"\n";
}
int main(int argc,char** argv) {
    if (argc!=3) return 2;
    std::string entry=argv[1], input=argv[2];
    if (input!="0" && input!="1") return 2;
    Owner returned;
    if (entry=="cleanup_pair") cleanup_pair(input=="1");
    else if (entry=="shared_tail") shared_tail();
    else if (entry=="scope_cleanup") scope_cleanup();
    else if (entry=="transfer") returned=transfer();
    else if (entry=="repeated_site") repeated_site();
    else if (entry=="columns") columns();
    else if (entry=="absent") absent(input=="1");
    else return 2;
    point("exit");
    returned.reset();
    for (auto& w:probes) if (auto p=w.lock()) {
        p->next.reset(); p->child.reset();
    }
    return static_cast<size_t>(serial)==destroyed.size() ? 0 : 3;
}
