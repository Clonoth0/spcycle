#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

static int serial;
static std::set<int> live, destroyed;
int track_allocation() { live.insert(++serial); return serial; }
void track_destruction(int id) { live.erase(id); destroyed.insert(id); }
void point(const char* label) {
    std::cout << label;
    for (int id : live) std::cout << " +" << id;
    for (int id : destroyed) std::cout << " -" << id;
    std::cout << '\n';
}
struct Bundle;
static std::vector<std::weak_ptr<Bundle>> probes;
#define SPCYCLE_REPLAY
#define OBSERVE(owner) probes.emplace_back(owner)
#define POINT(tag) point(#tag);
#define REQUIRE(test) do { if (!(test)) std::abort(); } while(false)
#include "owner_group_cases.cpp"
void external_observer(const std::weak_ptr<Part>&) {}

int main(int argc,char** argv) {
    const std::map<std::string,void(*)()> entries = {
        {"distinct_subobjects",distinct_subobjects}, {"break_through_lock",break_through_lock},
        {"expired_before_lock",expired_before_lock}, {"held_until_scope_exit",held_until_scope_exit},
        {"foreign_storage",foreign_storage}, {"same_address_two_groups",same_address_two_groups},
        {"null_stored_owner",null_stored_owner}, {"ownerless_address",ownerless_address},
        {"move_and_copy",move_and_copy}
    };
    if (argc!=2 || !entries.count(argv[1])) return 2;
    entries.at(argv[1])();
    point("exit");
    // The intentional cycles are broken after the last observation.
    for (auto& w : probes) if (auto root=w.lock()) {
        root->left.link.reset();
        root->right.link.reset();
    }
    return live.empty() ? 0 : 3;
}
