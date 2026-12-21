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

unsigned PathState::new_element(unsigned container,Value value) {
    auto id=next_member--;
    elements.emplace(id,ContainerCell{container,value});
    return id;
}

void PathState::declare_container(Cursor var,Cursor init) {
    auto ctor=expression_call(init);
    auto decl=clang_getCursorReferenced(ctor);
    auto id=position(var);
    if (ctor.kind==CXCursor_CallExpr && decl.kind==CXCursor_Constructor) {
        int argc=clang_Cursor_getNumArguments(ctor);
        if (argc==0) {
            containers.try_emplace(id);
            return;
        }
        if (argc==1 && clang_CXXConstructor_isCopyConstructor(decl)) {
            auto source=containers.find(sequence_source(clang_Cursor_getArgument(ctor,0)));
            if (source!=containers.end()) {
                auto& copy=containers[id];
                for (auto cell:source->second.sequence)
                    copy.sequence.push_back(new_element(id,elements.at(cell).value));
                for (const auto& [key,cell]:source->second.keyed)
                    copy.keyed.emplace(key,new_element(id,elements.at(cell).value));
                return;
            }
        }
    }
    throw std::runtime_error("unsupported container initializer on line "+std::to_string(position(var,true)));
}

void PathState::container_roots(std::set<OwnerGroup>& roots,const std::map<unsigned,unsigned>* borrowed) const {
    // A borrowed cell is represented by the callee's parameter until writeback.
    for (const auto& [id,cell]:elements)
        if (cell.value.group && (!borrowed || !borrowed->count(id))) roots.insert(*cell.value.group);
}

void PathState::clear_container(ContainerSlots& slots) {
    for (auto id:slots.sequence) elements.erase(id);
    for (const auto& item:slots.keyed) elements.erase(item.second);
    slots={};
}

void PathState::drop_container(unsigned id) {
    auto it=containers.find(id);
    if (it==containers.end()) return;
    clear_container(it->second);
    containers.erase(it);
}

unsigned PathState::element_slot(Cursor expression) {
    auto call=expression_call(expression);
    auto slots=local_container(call);
    if (!slots) return 0;
    const auto op=name(clang_getCursorReferenced(call));
    if (op=="front" || op=="back") {
        if (slots->sequence.empty()) throw std::runtime_error("empty sequence access");
        return op=="front"?slots->sequence.front():slots->sequence.back();
    }
    if (op!="at" && op!="operator[]") return 0;
    const auto subscript=op=="operator[]";
    auto base=subscript?clang_Cursor_getArgument(call,0):method_base(call);
    auto index=clang_Cursor_getArgument(call,subscript?1:0);
    const auto kind=container_kind(clang_getCursorType(base));
    if (kind==ContainerKind::IntegerMap || kind==ContainerKind::StringMap) {
        ContainerSlots::Key key=kind==ContainerKind::StringMap ? ContainerSlots::Key(string_key(index)) : ContainerSlots::Key(constant_container_key(index));
        auto it=slots->keyed.find(key);
        if (it!=slots->keyed.end()) return it->second;
        if (!subscript) throw std::runtime_error("map::at missing key");
        return slots->keyed[key]=new_element(container_receiver(call),{});
    }
    const auto key=constant_container_key(index);
    if (key<0 || static_cast<size_t>(key)>=slots->sequence.size()) throw std::runtime_error("sequence index out of range");
    return slots->sequence[static_cast<size_t>(key)];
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
        auto id=container_receiver(stmt);
        require_stable_range(id,stmt);
        int argc=clang_Cursor_getNumArguments(stmt);
        if (op=="clear" && argc==0) clear_container(*slots);
        else if ((op=="pop_back" || op=="pop_front") && argc==0) {
            if (slots->sequence.empty()) throw std::runtime_error("pop from empty sequence");
            elements.erase(op=="pop_back"?slots->sequence.back():slots->sequence.front());
            if (op=="pop_back") slots->sequence.pop_back();
            else slots->sequence.pop_front();
        } else if ((op=="push_back" || op=="emplace_back") && argc==1) {
            auto arg=clang_Cursor_getArgument(stmt,0);
            if (pointer_kind(arg)!="shared_ptr") throw std::runtime_error("unsupported sequence insertion");
            // Capacity is unknown. A vector append may invalidate existing aliases.
            if (pointer_kind(method_base(stmt))=="vector") {
                for (const auto& [ref,slot]:references) {
                    auto it=elements.find(slot.local);
                    if (it!=elements.end() && it->second.container==id)
                        throw std::runtime_error("possible vector reference invalidation");
                }
            }
            slots->sequence.push_back(new_element(id,consume(arg,fn,locals)));
        } else if (op=="erase" && argc==1) {
            auto kind=container_kind(clang_getCursorType(method_base(stmt)));
            auto arg=clang_Cursor_getArgument(stmt,0);
            if (kind==ContainerKind::Sequence) throw std::runtime_error("unsupported sequence iterator erase");
            ContainerSlots::Key key=kind==ContainerKind::StringMap ? ContainerSlots::Key(string_key(arg)) : ContainerSlots::Key(constant_container_key(arg));
            if (auto it=slots->keyed.find(key);it!=slots->keyed.end()) {
                elements.erase(it->second);
                slots->keyed.erase(it);
            }
        } else throw std::runtime_error("unsupported container operation "+op+" on line "+std::to_string(position(stmt,true)));
        return true;
    }
    // Element assignment and reset use the same location/write path as aliases.
    return false;
}
