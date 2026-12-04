// Summaries of the audited out-of-line Blackboard operations, on the same
// control-block graph and cache slots as the rest of the executor.
const BlackboardImplementation* bt_impl=nullptr;
std::map<OwnerGroup,std::map<std::string,Value>> board_entries;
std::map<unsigned,std::optional<StoredAddress>> locked_views;
std::vector<std::string> board_aliases;
std::optional<int> board_return;

void board_alias(Cursor site,const char* operation,const Value& value,const char* kind) {
    using namespace json_output;
    board_aliases.push_back(obj({{"operation",quote(operation)},{"kind",quote(kind)},{"line",number(position(site,true))},
        {"instance",value.stored?number(value.stored->allocation.instance):"null"},
        {"offset_bytes",value.stored?number(value.stored->offset):"null"}}));
}

Value board_parent(OwnerGroup board) const {
    auto it=parents.find(board);
    if (it==parents.end() || !it->second.group || !graph.count(*it->second.group)) return {};
    return it->second;
}

Value navigate_parent(Cursor call) {
    protocol_line=position(call,true);
    auto board=board_receiver(call);
    auto parent=board_parent(board);
    if (parent.group) cache_store(CacheSite::BoardParent,board,parent);
    board_alias(call,"parent",parent,"shared");
    return parent;
}

std::optional<StoredAddress> navigate_root(Cursor call) {
    protocol_line=position(call,true);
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

Value lookup_entry(Cursor call) {
    protocol_line=position(call,true);
    auto key=board_key(call);
    const auto requested_key=key;
    auto board=key_owner(call,key);
    const auto& entries=board_entries[board];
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

void store_entry(Cursor site,const OwnerGroup& board,const std::string& key,Value payload) {
    auto& entry=board_entries[board][key];
    if (!entry.group) {
        entry=Value(allocate({bt_impl->allocation,calls->push(context,site),bt_impl->file}));
        protocol_edge(board,"key:"+key,entry,site);
        cache_store(CacheSite::BoardCreate,board,entry,nullptr,&key);
    }
    protocol_edge(*entry.group,"Entry::value",payload,site);
    board_alias(site,"set",entry,"entry");
}

void lock_entry(Cursor var,Cursor call) {
    auto entry=lookup_entry(call);
    std::optional<StoredAddress> address;
    if (entry.group) {
        cache_store(CacheSite::BoardLocked,board_receiver(call),entry);
        auto bits=clang_Cursor_getOffsetOfField(bt_impl->value_field);
        if (bits<0 || bits%8) throw std::runtime_error("unresolved Entry::value layout");
        address=StoredAddress{*entry.group,bits/8,{field_id(bt_impl->value_field)}};
    }
    locked_views[position(var)]=address;
    board_alias(call,"getAnyLocked",Value({},address),"borrowed Entry::value");
}

