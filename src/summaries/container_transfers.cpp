#include "engine/path_state.hpp"

unsigned PathState::container_receiver(Cursor call) const {
    call=expression_call(call);
    if (call.kind!=CXCursor_CallExpr) return 0;
    auto method=clang_getCursorReferenced(call);
    if (!in_std(method) || method.kind!=CXCursor_CXXMethod) return 0;
    Cursor base;
    if (name(method)=="operator[]") base=clang_Cursor_getArgument(call,0);
    else {
        auto parts=children(call);
        if (parts.empty() || parts.front().kind!=CXCursor_MemberRefExpr) return 0;
        auto receiver_parts=children(parts.front());
        if (receiver_parts.empty()) return 0;
        base=receiver_parts.back();
    }
    return sequence_source(base);
}

unsigned PathState::sequence_source(Cursor expr) const {
    auto base=expression_call(expr);
    if (base.kind==CXCursor_DeclRefExpr) return position(clang_getCursorReferenced(base));
    if (base.kind!=CXCursor_MemberRefExpr || member_sequences.empty()) return 0;
    auto parts=children(base);
    if (parts.size()!=1) return 0;
    auto instance=expression_call(parts.front());
    if (instance.kind!=CXCursor_DeclRefExpr) return 0;
    auto record=member_sequences.find(position(clang_getCursorReferenced(instance)));
    if (record==member_sequences.end()) return 0;
    auto field=record->second.find(field_id(clang_getCursorReferenced(base)));
    return field==record->second.end()?0:field->second;
}

ContainerSlots* PathState::local_container(Cursor call) {
    auto it=containers.find(container_receiver(call));
    return it==containers.end()?nullptr:&it->second;
}

namespace {
std::string string_key(Cursor c) {
    c=expression_call(c);
    if (c.kind==CXCursor_CallExpr && clang_getCursorReferenced(c).kind==CXCursor_Constructor &&
        pointer_kind(c)=="basic_string") {
        int argc=clang_Cursor_getNumArguments(c);
        if (argc>=1 && argc<=2) {
            if (argc==2) {
                Cursor default_arg=clang_Cursor_getArgument(c,1);
                if (!clang_equalLocations(clang_getCursorLocation(default_arg),clang_getNullLocation()))
                    throw std::runtime_error("unsupported explicit string constructor argument");
            }
            c=expression_call(clang_Cursor_getArgument(c,0));
        }
    }
    auto spelling=name(c);
    if (c.kind!=CXCursor_StringLiteral || spelling.size()<2 || spelling.front()!='"' ||
        spelling.back()!='"' || spelling.find('\\')!=std::string::npos)
        throw std::runtime_error("expected a plain string literal container key on line "+std::to_string(position(c,true)));
    return spelling.substr(1,spelling.size()-2);
}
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
    auto index=clang_Cursor_getArgument(call,subscript?1:0);
    const auto kind=container_kind(clang_getCursorType(base));
    if (kind==ContainerKind::IntegerMap || kind==ContainerKind::StringMap) {
        ContainerSlots::Key key=kind==ContainerKind::StringMap ? ContainerSlots::Key(string_key(index)) : ContainerSlots::Key(constant_container_key(index));
        if (subscript) return &slots->keyed[key];
        auto it=slots->keyed.find(key);
        if (it==slots->keyed.end()) throw std::runtime_error("map::at missing key");
        return &it->second;
    }
    const auto key=constant_container_key(index);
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
        require_stable_range(container_receiver(stmt),stmt);
        int argc=clang_Cursor_getNumArguments(stmt);
        if (op=="clear" && argc==0) { slots->sequence.clear(); slots->keyed.clear(); }
        else if ((op=="pop_back" || op=="pop_front") && argc==0) {
            if (slots->sequence.empty()) throw std::runtime_error("pop from empty sequence");
            if (op=="pop_back") slots->sequence.pop_back();
            else slots->sequence.pop_front();
        } else if ((op=="push_back" || op=="emplace_back") && argc==1) {
            auto arg=clang_Cursor_getArgument(stmt,0);
            if (pointer_kind(arg)!="shared_ptr") throw std::runtime_error("unsupported sequence insertion");
            slots->sequence.push_back(consume(arg,fn,locals));
        } else if (op=="erase" && argc==1) {
            auto kind=container_kind(clang_getCursorType(method_base(stmt)));
            auto arg=clang_Cursor_getArgument(stmt,0);
            if (kind==ContainerKind::IntegerMap) slots->keyed.erase(constant_container_key(arg));
            else if (kind==ContainerKind::StringMap) slots->keyed.erase(string_key(arg));
            else throw std::runtime_error("unsupported sequence iterator erase");
        } else throw std::runtime_error("unsupported container operation "+op+" on line "+std::to_string(position(stmt,true)));
        return true;
    }
    if (op=="operator=" && in_std(fn) && clang_Cursor_getNumArguments(stmt)==2) {
        auto lhs=clang_Cursor_getArgument(stmt,0);
        if (auto slot=element_slot(lhs)) {
            require_stable_range(container_receiver(lhs),stmt);
            *slot=consume(clang_Cursor_getArgument(stmt,1),fn,locals);
            return true;
        }
    }
    if (op=="reset" && in_std(fn) && clang_Cursor_getNumArguments(stmt)==0) {
        if (auto slot=element_slot(method_base(stmt))) {
            require_stable_range(container_receiver(method_base(stmt)),stmt);
            *slot={};
            return true;
        }
    }
    return false;
}
