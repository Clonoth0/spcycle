#include "engine/path_state.hpp"

ContainerSlots* PathState::local_container(Cursor call) {
    if (call.kind!=CXCursor_CallExpr) return nullptr;
    auto method=clang_getCursorReferenced(call);
    if (!in_std(method) || method.kind!=CXCursor_CXXMethod) return nullptr;
    Cursor base;
    if (name(method)=="operator[]") base=clang_Cursor_getArgument(call,0);
    else {
        auto parts=children(call);
        if (parts.empty() || parts.front().kind!=CXCursor_MemberRefExpr) return nullptr;
        auto receiver_parts=children(parts.front());
        if (receiver_parts.empty()) return nullptr;
        base=receiver_parts.back();
    }
    base=expression_call(base);
    if (base.kind!=CXCursor_DeclRefExpr) return nullptr;
    auto it=containers.find(position(clang_getCursorReferenced(base)));
    return it==containers.end()?nullptr:&it->second;
}

Value* PathState::element_slot(Cursor expression) {
    auto call=expression_call(expression);
    auto slots=local_container(call);
    if (!slots) return nullptr;
    const auto op=name(clang_getCursorReferenced(call));
    if (op=="front" || op=="back") {
        if (slots->sequence.empty()) throw std::runtime_error("empty sequence access");
        return op=="front"?&slots->sequence.front():&slots->sequence.back();
    }
    if (op!="at" && op!="operator[]") return nullptr;
    const auto subscript=op=="operator[]";
    auto base=subscript?clang_Cursor_getArgument(call,0):method_base(call);
    auto key=constant_container_key(clang_Cursor_getArgument(call,subscript?1:0));
    if (container_kind(clang_getCursorType(base))==ContainerKind::IntegerMap) {
        if (subscript) return &slots->integers[key];
        auto it=slots->integers.find(key);
        if (it==slots->integers.end()) throw std::runtime_error("map::at missing key");
        return &it->second;
    }
    if (key<0 || static_cast<size_t>(key)>=slots->sequence.size()) throw std::runtime_error("sequence index out of range");
    return &slots->sequence[static_cast<size_t>(key)];
}

long long PathState::constant_container_key(Cursor key) {
    auto value=clang_Cursor_Evaluate(key);
    if (!value || clang_EvalResult_getKind(value)!=CXEval_Int) {
        if (value) clang_EvalResult_dispose(value);
        throw std::runtime_error("symbolic container index on line "+std::to_string(position(key,true)));
    }
    auto n=clang_EvalResult_getAsLongLong(value);
    clang_EvalResult_dispose(value);
    return n;
}

bool PathState::container_statement(Cursor stmt) {
    if (stmt.kind!=CXCursor_CallExpr) return false;
    auto fn=clang_getCursorReferenced(stmt);
    auto op=name(fn);
    if (auto slots=local_container(stmt)) {
        int argc=clang_Cursor_getNumArguments(stmt);
        if (op=="clear" && argc==0) { slots->sequence.clear(); slots->integers.clear(); }
        else if ((op=="pop_back" || op=="pop_front") && argc==0) {
            if (slots->sequence.empty()) throw std::runtime_error("pop from empty sequence");
            if (op=="pop_back") slots->sequence.pop_back();
            else slots->sequence.pop_front();
        } else if ((op=="push_back" || op=="emplace_back") && argc==1) {
            auto arg=clang_Cursor_getArgument(stmt,0);
            if (pointer_kind(arg)!="shared_ptr") throw std::runtime_error("unsupported sequence insertion");
            slots->sequence.push_back(consume(arg,fn,locals));
        } else if (op=="erase" && argc==1 && container_kind(clang_getCursorType(method_base(stmt)))==ContainerKind::IntegerMap) {
            slots->integers.erase(constant_container_key(clang_Cursor_getArgument(stmt,0)));
        } else throw std::runtime_error("unsupported container operation "+op+" on line "+std::to_string(position(stmt,true)));
        return true;
    }
    if (op=="operator=" && in_std(fn) && clang_Cursor_getNumArguments(stmt)==2) {
        auto lhs=clang_Cursor_getArgument(stmt,0);
        if (auto slot=element_slot(lhs)) {
            *slot=consume(clang_Cursor_getArgument(stmt,1),fn,locals);
            return true;
        }
    }
    if (op=="reset" && in_std(fn) && clang_Cursor_getNumArguments(stmt)==0) {
        if (auto slot=element_slot(method_base(stmt))) { *slot={}; return true; }
    }
    return false;
}
