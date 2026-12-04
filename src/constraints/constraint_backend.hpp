#pragma once
#include "core/limits.hpp"

class PathState;
// nullopt delegates a non-scalar or unsupported guard to the language evaluator.
// A successful call commits the constraint to the supplied fork only.
struct ConstraintBackend {
    virtual ~ConstraintBackend() = default;
    virtual std::optional<bool> assume(PathState&, Cursor, bool, Clock::time_point) const = 0;
};
const ConstraintBackend& constraint_backend(bool smt);
