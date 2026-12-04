#pragma once
#include "core/limits.hpp"

void analyze_entry(const std::string& source, const std::string& db, const std::string& entry,
                   Limits limits, unsigned boundary, bool json, Clock::time_point start);
