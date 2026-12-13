#pragma once

struct IntegerType {
    unsigned bits;
    bool is_signed;
    bool boolean() const { return bits == 1; }
};
inline std::optional<IntegerType> integer_type(CXType raw) {
    auto t = clang_getCanonicalType(raw);
    if (clang_isVolatileQualifiedType(t)) return {};
    if (t.kind==CXType_Enum && str(clang_getTypeSpelling(clang_getCursorType(clang_getTypeDeclaration(t))))=="spdlog::level::level_enum")
        t=clang_getEnumDeclIntegerType(clang_getTypeDeclaration(t));
    if (t.kind == CXType_Bool) return IntegerType{1,false};
    bool sign;
    switch (t.kind) {
    case CXType_Char_S: case CXType_SChar: case CXType_Short: case CXType_Int:
    case CXType_Long: case CXType_LongLong: sign = true; break;
    case CXType_Char_U: case CXType_UChar: case CXType_UShort: case CXType_UInt:
    case CXType_ULong: case CXType_ULongLong: sign = false; break;
    default: return {};
    }
    auto bytes = clang_Type_getSizeOf(t);
    if (bytes <= 0 || bytes > 8) return {};
    return IntegerType{static_cast<unsigned>(8 * bytes), sign};
}
inline std::optional<IntegerType> integer_type(Cursor c) { return integer_type(clang_getCursorType(c)); }

using ScalarEnv = std::map<unsigned,z3::expr>;
struct DefinedCheck { z3::expr safe; unsigned line; std::string reason; };
struct ScalarExpr { z3::expr value; std::vector<DefinedCheck> checks; };

inline z3::expr convert_integer(z3::expr v, IntegerType from, IntegerType to) {
    if (to.boolean()) return v.is_bool() ? v : v != 0;
    if (from.boolean()) return z3::ite(v,v.ctx().bv_val(1,to.bits),v.ctx().bv_val(0,to.bits));
    if (from.bits == to.bits) return v;
    if (to.bits < from.bits) return v.extract(to.bits-1,0);
    return from.is_signed ? z3::sext(v,to.bits-from.bits) : z3::zext(v,to.bits-from.bits);
}

// Clang places the usual arithmetic conversions on the two operands. Shifts
// are different: each operand undergoes its own promotion.
inline std::optional<ScalarExpr> binary_integer(CXBinaryOperatorKind op, ScalarExpr lhs,
        ScalarExpr rhs, IntegerType type, IntegerType right_type, unsigned line) {
    const auto a = lhs.value, b = rhs.value;
    bool conjunction = op == CXBinaryOperator_LAnd, disjunction = op == CXBinaryOperator_LOr;
    for (auto check : rhs.checks) {
        if (conjunction || disjunction)
            check.safe = z3::implies(conjunction ? a : !a, check.safe);
        lhs.checks.push_back(std::move(check));
    }
    auto require = [&](z3::expr safe, const char* why) { lhs.checks.push_back({safe,line,why}); };
    auto& v = lhs.value;
    if (conjunction) v = a && b;
    else if (disjunction) v = a || b;
    else if (op == CXBinaryOperator_EQ) v = a == b;
    else if (op == CXBinaryOperator_NE) v = a != b;
    else if (type.boolean()) return {};
    else switch (op) {
    case CXBinaryOperator_LT: v = type.is_signed ? a < b : z3::ult(a,b); break;
    case CXBinaryOperator_LE: v = type.is_signed ? a <= b : z3::ule(a,b); break;
    case CXBinaryOperator_GT: v = type.is_signed ? a > b : z3::ugt(a,b); break;
    case CXBinaryOperator_GE: v = type.is_signed ? a >= b : z3::uge(a,b); break;
    case CXBinaryOperator_Add:
        if (type.is_signed) require(z3::bvadd_no_overflow(a,b,true) && z3::bvadd_no_underflow(a,b),"signed_add_overflow");
        v = a + b; break;
    case CXBinaryOperator_Sub:
        if (type.is_signed) require(z3::bvsub_no_overflow(a,b) && z3::bvsub_no_underflow(a,b,true),"signed_sub_overflow");
        v = a - b; break;
    case CXBinaryOperator_Mul:
        if (type.is_signed) require(z3::bvmul_no_overflow(a,b,true) && z3::bvmul_no_underflow(a,b),"signed_mul_overflow");
        v = a * b; break;
    case CXBinaryOperator_Div: case CXBinaryOperator_Rem:
        require(b != 0,"division_by_zero");
        if (type.is_signed) require(z3::bvsdiv_no_overflow(a,b),"signed_div_overflow");
        if (op == CXBinaryOperator_Div) v = type.is_signed ? a / b : z3::udiv(a,b);
        else v = type.is_signed ? z3::srem(a,b) : z3::urem(a,b);
        break;
    case CXBinaryOperator_And: v = a & b; break;
    case CXBinaryOperator_Or: v = a | b; break;
    case CXBinaryOperator_Xor: v = a ^ b; break;
    case CXBinaryOperator_Shl: case CXBinaryOperator_Shr: {
        require(z3::ult(b,b.ctx().bv_val(type.bits,right_type.bits)),"invalid_shift_count");
        auto shift = convert_integer(b,right_type,type);
        if (op == CXBinaryOperator_Shl) {
            // C++17 permits a nonnegative signed value shifted into the sign bit
            // provided the result fits in the corresponding unsigned type.
            if (type.is_signed) require(a >= 0 && z3::lshr(z3::shl(a,shift),shift) == a,"invalid_signed_left_shift");
            v = z3::shl(a,shift);
        } else v = type.is_signed ? z3::ashr(a,shift) : z3::lshr(a,shift);
        break;
    }
    default: return {};
    }
    return lhs;
}
