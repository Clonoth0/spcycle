#pragma once
#include "core/limits.hpp"

void synthesize_exit_reset(CXIndex index, Cursor entry, Cursor body, const std::string& file,
                           const std::vector<const char*>& flags, const Limits& limits,
                           Clock::time_point start);
