#pragma once
#include "core/cursor.hpp"

// Each phase writes fixed values to fixed fields, provided the base slots
// independently own their dereferenced objects. Empty bases mean no summary.
struct OwnershipLoop {
    std::vector<unsigned> bases;
    bool split = false;  // One guard may change truth value once.
};
OwnershipLoop ownership_loop(Cursor loop);
