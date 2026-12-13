#include "engine/path_state.hpp"

void PathState::board_alias(Cursor site,const char* operation,const Value& value,const char* kind) {
    using namespace json_output;
    bt_state.board_aliases.push_back(obj({{"operation",quote(operation)},{"kind",quote(kind)},{"line",number(position(site,true))},
        {"instance",value.stored?number(value.stored->allocation.instance):"null"},
        {"offset_bytes",value.stored?number(value.stored->offset):"null"}}));
}

Value PathState::board_parent(OwnerGroup board) const {
    auto it=parents.find(board);
    if (it==parents.end() || !it->second.group || !graph.count(*it->second.group)) return {};
    return it->second;
}

Value PathState::navigate_parent(Cursor call) {
    spd_state.protocol_line=position(call,true);
    auto board=board_receiver(call);
    auto parent=board_parent(board);
    if (parent.group) cache_store(CacheSite::BoardParent,board,parent);
    board_alias(call,"parent",parent,"shared");
    return parent;
}

std::optional<StoredAddress> PathState::navigate_root(Cursor call) {
    spd_state.protocol_line=position(call,true);
    auto board=board_receiver(call);
    Value current(board);
    auto prev=board_parent(board);
    cache_store(CacheSite::BoardRoot,board,prev);
    std::set<OwnerGroup> visited;
    while (prev.group) {
        if (!visited.insert(*prev.group).second) throw std::runtime_error("cyclic Blackboard root navigation");
        current=prev;
        prev=board_parent(*current.group);
    }
    board_alias(call,"rootBlackboard",current,"raw");
    return current.stored;
}

Value PathState::lookup_entry(Cursor call) {
    spd_state.protocol_line=position(call,true);
    auto key=board_key(call);
    const auto requested_key=key;
    auto board=key_owner(call,key);
    const auto& entries=bt_state.board_entries[board];
    auto it=entries.find(key);
    Value entry;
    if (it!=entries.end()) {
        entry=it->second;
        cache_store(CacheSite::BoardLookup,board,entry);
    }
    if (!clang_CXXMethod_isConst(clang_getCursorReferenced(call)))
        cache_store(CacheSite::MutableLookup,board,entry,nullptr,&requested_key);
    if (!entry.group) return {};
    board_alias(call,"getEntry",entry,"shared");
    return entry;
}

void PathState::store_entry(Cursor site,const OwnerGroup& board,const std::string& key,Value payload) {
    auto& entry=bt_state.board_entries[board][key];
    if (!entry.group) {
        entry=Value(allocate({bt_state.bt_impl->allocation,calls->push(context,site),bt_state.bt_impl->file}));
        protocol_edge(board,"key:"+key,entry,site);
        cache_store(CacheSite::BoardCreate,board,entry,nullptr,&key);
    }
    protocol_edge(*entry.group,"Entry::value",payload,site);
    board_alias(site,"set",entry,"entry");
}

void PathState::lock_entry(Cursor var,Cursor call) {
    auto entry=lookup_entry(call);
    std::optional<StoredAddress> address;
    if (entry.group) {
        cache_store(CacheSite::BoardLocked,board_receiver(call),entry);
        auto bits=clang_Cursor_getOffsetOfField(bt_state.bt_impl->value_field);
        if (bits<0 || bits%8) throw std::runtime_error("unresolved Entry::value layout");
        address=StoredAddress{*entry.group,bits/8,{field_id(bt_state.bt_impl->value_field)}};
    }
    bt_state.locked_views[position(var)]=address;
    board_alias(call,"getAnyLocked",Value({},address),"borrowed Entry::value");
}

OwnerGroup PathState::board_receiver(Cursor call) {
    auto base=expression_call(method_base(call));
    if (std_call(base,"operator->")) return subobject(base,locals).allocation;
    auto board=read(location(base,locals));
    return live_address(board,call).allocation;
}

OwnerGroup PathState::key_owner(Cursor call, std::string& key) {
    OwnerGroup obj=board_receiver(call);
    if (key.empty() || key.front()!='@' || bt_method(call,"Blackboard","unset")) return obj;
    key.erase(0,1);
    std::set<OwnerGroup> seen;
    while (parents.count(obj) && parents.at(obj).group && graph.count(*parents.at(obj).group)) {
        if (!seen.insert(obj).second) throw std::runtime_error("cyclic Blackboard parent navigation");
        obj=*parents.at(obj).group;
    }
    return obj;
}

Value PathState::board_get(Cursor call, bool output) {
    auto key=board_key(call);
    auto board=key_owner(call,key);
    auto& fields=graph.at(board);
    auto it=fields.find("key:"+key);
    if (it==fields.end()) {
        if (!output) throw NoNormalReturn{};
        return {};
    }
    const auto type=clang_getCanonicalType(output ? clang_getCursorType(clang_Cursor_getArgument(call,1))
                                                  : clang_getCursorType(call));
    if (key_types[board][key]!=str(clang_getTypeSpelling(type)))
        throw std::runtime_error("Blackboard get type mismatch for "+key);
    Value result=field_values[board]["key:"+key];
    if (output) write(location(clang_Cursor_getArgument(call,1),locals),result,call);
    return result;
}

void PathState::board_store(Cursor call) {
    auto key=board_key(call);
    auto board=key_owner(call,key);
    auto& fields=graph.at(board);
    if (bt_method(call,"Blackboard","unset")) {
        if (bt_state.bt_impl) bt_state.board_entries[board].erase(key);
        fields.erase("key:"+key);
        field_values[board].erase("key:"+key);
        key_types[board].erase(key);
        return;
    }
    auto arg=clang_Cursor_getArgument(call,1);
    auto type=clang_getCanonicalType(clang_getCursorType(arg));
    auto spelling=str(clang_getTypeSpelling(type));
    if (clang_isConstQualifiedType(type) && spelling.find("const ")==0) spelling.erase(0,6);
    auto& stored=key_types[board][key];
    if (!stored.empty() && stored!=spelling)
        throw std::runtime_error("Blackboard set changes key type for "+key);
    stored=spelling;
    Value target;
    if (pointer_kind(arg)=="shared_ptr") target=eval(arg,locals,context);
    else if (!passive(arg)) throw std::runtime_error("unsupported Blackboard payload");
    if (bt_state.bt_impl) {
        store_entry(call,board,key,target);
        field_values[board]["key:"+key]=target;
        return;
    }
    auto& edges=fields["key:"+key];
    edges.clear();
    field_values[board]["key:"+key]=target;
    if (target.group) edges.push_back({*target.group,"["+key+"]",position(call,true),call_lines,
                                 clang_getNullCursor(),clang_getCursorLocation(call),target.stored});
}

Value PathState::tree_value(Cursor expr) {
    Cursor call=expression_call(expr);
    auto decl=clang_getCursorReferenced(call);
    if (bt_method(call,"BehaviorTreeFactory","createTree")) {
        auto arg=clang_Cursor_getArgument(call,1);
        if (!(arg.kind==CXCursor_UnexposedExpr && children(arg).empty()))
            return eval(arg,locals,context);
        // libclang represents the omitted argument by an empty placeholder.
        auto parts=children(clang_Cursor_getArgument(decl,1));
        if (parts.empty() || !bt_method(expression_call(parts.back()),"Blackboard","create"))
            throw std::runtime_error("unknown createTree default board");
        OwnerGroup obj{position(call),context};
        return allocate(obj);
    }
    if (decl.kind==CXCursor_Constructor && call.kind==CXCursor_CallExpr) {
        int count=clang_Cursor_getNumArguments(call);
        if (!count) return {};
        if (count==1) call=expression_call(clang_Cursor_getArgument(call,0));
    }
    if (name(call)=="move" && in_std(clang_getCursorReferenced(call))) {
        auto var=clang_getCursorReferenced(expression_call(clang_Cursor_getArgument(call,0)));
        unsigned id=position(var);
        if (trees.count(id)) {
            auto root=locals.at(id);
            locals.at(id)={};
            return root;
        }
    }
    throw std::runtime_error("unsupported Tree ownership transfer on line "+std::to_string(position(expr,true)));
}

std::optional<PathState::CleanupPair> PathState::cleanup_targets(const BlackboardCleanup& site,Cursor reset) const {
    auto w=weak_handles.find(site.observer);
    auto local=locals.find(position(local_reference(reset)));
    if (w==weak_handles.end() || !w->second.group || local==locals.end() || !local->second.group) return {};
    const auto& parent=*w->second.group;
    auto values=field_values.find(parent);
    if (values==field_values.end()) return {};
    auto keyed=values->second.find("key:"+site.key);
    if (keyed==values->second.end() || !keyed->second.group) return {};
    const auto& child=*keyed->second.group;
    auto reverse=parents.find(child);
    if (reverse==parents.end() || !reverse->second.group || reverse->second.group->instance!=parent.instance ||
        (local->second.group->instance!=parent.instance && local->second.group->instance!=child.instance)) return {};
    return CleanupPair{parent,child};
}

std::optional<PathState> PathState::isolated_cleanup_pair(const CleanupPair& pair) const {
    std::set<OwnerGroup> group{pair.first,pair.second};
    if (!escaped.empty() || group.size()!=2) return {};
    for (const auto& [slot,v]:locals) if (v.group && group.count(*v.group)) return {};
    for (const auto& [slot,v]:static_owners) if (v.group && group.count(*v.group)) return {};
    for (const auto& g:persistent_roots()) if (group.count(g)) return {};
    if (returned.group && group.count(*returned.group)) return {};
    for (const auto& [from,fields]:graph) if (!group.count(from))
        for (const auto& [key,edges]:fields) for (const auto& edge:edges)
            if (group.count(edge.target)) return {};
    auto focused=*this;
    focused.locals.clear();
    focused.static_owners.clear();
    focused.returned={};
    focused.outer_roots.clear();
    focused.cache_state.cache_slots.clear();
    focused.allocated=group;
    focused.graph.clear();
    for (const auto& g:group) {
        auto found=graph.find(g);
        if (found==graph.end()) continue;
        auto& fields=focused.graph[g];
        for (const auto& [key,edges]:found->second)
            for (const auto& edge:edges) if (group.count(edge.target)) fields[key].push_back(edge);
    }
    // A surviving pair must be retained by its own strong cycle.
    if (!focused.graph.empty()) {
        OwnershipGraph view(focused.graph);
        if (view.cores.size()!=1 || view.cores.front().size()!=2) return {};
        bool parent_link=false;
        for (const auto& arc:view.arcs)
            if (view.nodes[arc.from].instance==pair.second.instance && view.nodes[arc.to].instance==pair.first.instance &&
                arc.edge.field=="parent_bb_") parent_link=true;
        if (!parent_link) return {};
    }
    return focused;
}

std::string PathState::board_observation() const {
    using namespace json_output;
    return obj({{"aliases",array(bt_state.board_aliases)},{"guard_path",array(cache_state.cache_decisions)},{"observer_line",number(board_observer?board_observer->first:0)},
                {"observer_instance",number(board_observer?board_observer->second:0)}});
}

void PathState::verify_board_observation(unsigned line) const {
    if (bt_state.board_return!=1 || !board_observer)
        variant->fail("released_at_return","Blackboard",line,input_model(),"required lifetime or business guard failed");
    if (!variant->expected_board_observations.count(board_observation()))
        variant->fail("alias_identity","Blackboard",line,input_model(),"navigation, entry or observed object changed");
}
