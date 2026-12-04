#include "engine/path_state.hpp"

class SmtBackend final : public ConstraintBackend {
public:
    std::optional<bool> assume(PathState& next, Cursor expr, bool truth, Clock::time_point deadline) const override {
        auto formula = next.smt->translate(expr,next.scalars,next.call_results);
        if (formula && formula->value.is_bool()) {
            auto condition = next.checked(*formula);
            // B0 keeps SSA definitions and definedness constraints but forgets
            // this branch decision before exploring the next program point.
            auto isolated=next.smt_path;
            auto& checked_path=next.smt->independent_guards ? isolated : next.smt_path;
            return next.smt->check(checked_path, truth ? condition : !condition, position(expr,true), deadline);
        }
        return std::nullopt;
    }
};

class IntervalBackend final : public ConstraintBackend {
public:
    std::optional<bool> assume(PathState& next, Cursor expr, bool truth, Clock::time_point) const override {
        expr=expression_call(expr);
        auto parts=children(expr);
        auto op=clang_getCursorBinaryOperatorKind(expr);
        if (parts.size()==2 && (op==CXBinaryOperator_LT || op==CXBinaryOperator_LE ||
            op==CXBinaryOperator_EQ || op==CXBinaryOperator_NE ||
            op==CXBinaryOperator_GT || op==CXBinaryOperator_GE)) {
            auto lhs=expression_call(parts[0]), rhs=expression_call(parts[1]);
            auto param=clang_getCursorReferenced(lhs);
            if (lhs.kind==CXCursor_DeclRefExpr && param.kind==CXCursor_ParmDecl &&
                clang_equalCursors(clang_getCursorSemanticParent(param),next.entry_function) &&
                next.call_lines.empty() && clang_getCanonicalType(clang_getCursorType(param)).kind==CXType_Int &&
                clang_Type_getSizeOf(clang_getCursorType(param))==4 &&
                clang_getCanonicalType(clang_getCursorType(parts[1])).kind==CXType_Int &&
                rhs.kind==CXCursor_IntegerLiteral) {
                auto v=clang_Cursor_Evaluate(rhs);
                if (!v) throw std::runtime_error("unsupported integer literal");
                auto n=clang_EvalResult_getAsLongLong(v);
                clang_EvalResult_dispose(v);
                auto& domain=next.integer_inputs[position(param)];
                domain.name=name(param);
                return domain.restrict_to(op,n,truth);
            }
        }
        return std::nullopt;
    }
};

const ConstraintBackend& constraint_backend(bool smt) {
    static const IntervalBackend intervals;
    static const SmtBackend solver;
    if (smt) return solver;
    return intervals;
}
