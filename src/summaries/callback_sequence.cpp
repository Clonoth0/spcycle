#include "engine/path_state.hpp"

namespace {
std::runtime_error sequence_error(Cursor c,const std::string& detail) {
    return std::runtime_error(detail+" on line "+std::to_string(position(c,true)));
}
}

void PathState::require_stable_range(unsigned id,Cursor site) const {
    for (const auto& [variable,source]:range_sources)
        if (source==id) throw sequence_error(site,"mutation during range traversal");
}

bool PathState::bind_sequence_element(Cursor loop,size_t index) {
    auto parts=children(loop);
    auto source=sequence_source(parts[1]);
    auto id=position(parts[0]);
    auto type=clang_getCanonicalType(clang_getCursorType(parts[0]));
    const bool reference=type.kind==CXType_LValueReference;
    if (reference) type=clang_getPointeeType(type);
    if (auto it=callback_sequences.find(source);it!=callback_sequences.end() && pointer_kind(type)=="function") {
        if (index>=it->second.size()) return false;
        callbacks.emplace(id,it->second[index]);
    } else if (auto seq=containers.find(source);seq!=containers.end() &&
               container_kind(clang_getCursorType(parts[1]))==ContainerKind::Sequence &&
               pointer_kind(type)=="shared_ptr" && (!reference || clang_isConstQualifiedType(type))) {
        if (index>=seq->second.sequence.size()) return false;
        auto cell=seq->second.sequence[index];
        if (reference) references.emplace(id,Location{cell,{},clang_getNullCursor()});
        else locals.emplace(id,elements.at(cell).value);
    } else throw sequence_error(loop,"unsupported range source or binding");
    range_sources[id]=source;
    return true;
}

std::optional<PathState::SequenceIndex> PathState::sequence_index(Cursor expr) const {
    auto call=expression_call(expr);
    if (callback_sequences.empty() || call.kind!=CXCursor_CallExpr) return {};
    auto method=clang_getCursorReferenced(call);
    auto op=name(method);
    if (!in_std(method) || (op!="operator[]" && op!="at" && op!="front" && op!="back")) return {};
    const bool subscript=op=="operator[]";
    auto it=callback_sequences.find(container_receiver(call));
    if (it==callback_sequences.end()) return {};
    auto& slots=it->second;
    if (slots.empty()) throw sequence_error(call,"empty callback sequence");
    if (op=="back") return SequenceIndex{it->first,slots.size()-1};
    if (op=="front") return SequenceIndex{it->first,0};
    auto index=constant_container_key(clang_Cursor_getArgument(call,subscript?1:0));
    if (index<0 || static_cast<size_t>(index)>=slots.size())
        throw sequence_error(call,"callback index out of range");
    return SequenceIndex{it->first,static_cast<size_t>(index)};
}

const PathState::Closure* PathState::sequence_element(Cursor expr) const {
    auto slot=sequence_index(expr);
    return slot ? &callback_sequences.at(slot->source)[slot->index] : nullptr;
}

bool PathState::sequence_statement(Cursor call) {
    auto method=clang_getCursorReferenced(call);
    if (callback_sequences.empty() || method.kind!=CXCursor_CXXMethod || !in_std(method)) return false;
    auto op=name(method);
    int argc=clang_Cursor_getNumArguments(call);
    if (op=="operator=" && argc==2) {
        auto lhs=expression_call(clang_Cursor_getArgument(call,0));
        auto slot=sequence_index(lhs);
        if (!slot) return false;
        require_stable_range(slot->source,call);
        callback_sequences.at(slot->source)[slot->index]=make_closure(clang_Cursor_getArgument(call,1));
        return true;
    }
    if (op!="push_back" && op!="emplace_back" && op!="pop_back" && op!="pop_front" &&
        op!="clear" && op!="erase") return false;
    auto id=container_receiver(call);
    auto found=callback_sequences.find(id);
    if (found==callback_sequences.end()) return false;
    require_stable_range(id,call);
    auto& slots=found->second;
    if ((op=="push_back" || op=="emplace_back") && argc==1) {
        auto value=make_closure(clang_Cursor_getArgument(call,0));
        if (!clang_Cursor_isNull(value.parameter)) throw sequence_error(call,"non-nullary sequence target");
        slots.push_back(std::move(value));
    } else if (op=="clear" && argc==0) slots.clear();
    else if ((op=="pop_back" || op=="pop_front") && argc==0) {
        if (slots.empty()) throw sequence_error(call,"pop from empty callback sequence");
        if (op=="pop_back") slots.pop_back();
        else slots.pop_front();
    } else if (op=="erase" && argc==1) {
        auto iter=expression_call(clang_Cursor_getArgument(call,0));
        if (iter.kind==CXCursor_CallExpr && clang_getCursorReferenced(iter).kind==CXCursor_Constructor &&
            clang_Cursor_getNumArguments(iter)==1) iter=expression_call(clang_Cursor_getArgument(iter,0));
        auto fn=clang_getCursorReferenced(iter);
        if (slots.empty() || iter.kind!=CXCursor_CallExpr || !in_std(fn) ||
            (name(fn)!="begin" && name(fn)!="cbegin") || container_receiver(iter)!=id)
            throw sequence_error(call,"expected a live begin iterator of the same sequence");
        slots.pop_front();
    } else throw sequence_error(call,"unsupported callback sequence operation");
    return true;
}
