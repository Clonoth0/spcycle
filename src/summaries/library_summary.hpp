#pragma once
#include "core/cursor.hpp"
#include <filesystem>
#include <map>
#include <set>
#include <string>

struct CallbackEffect {
    enum Operation { Replace, Clear, Invoke, Append, InvokeAll, PopFront } operation;
    std::string slot;
};
class LibrarySummaries {
    std::map<std::string,CallbackEffect> methods;
    std::set<std::string> receivers;
public:
    explicit LibrarySummaries(const std::filesystem::path&);
    const CallbackEffect* lookup(Cursor method) const;
    bool receiver(CXType type) const;
};
