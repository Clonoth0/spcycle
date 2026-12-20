#pragma once
#include "core/cursor.hpp"

// Nonempty only for a counted loop whose writes are idempotent provided
// the returned base slots independently own their dereferenced objects.
std::vector<unsigned> idempotent_loop_bases(Cursor loop);
