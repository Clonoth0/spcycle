#include "engine/path_state.hpp"

std::string PathState::cache_info(const CacheKey& key,const CacheSlot& slot) const {
    using namespace json_output;
    const auto& e=cache_state.cache_effects.at(key.site);
    const auto storage=e.storage==CacheStorage::Member?"pool_member":
        e.storage==CacheStorage::ThreadLocal?"thread_local":"static";
    return obj({{"name",quote(name(e.declaration))},{"storage",quote(storage)},{"strength",quote(e.strong?"strong":"weak")},
        {"owner_instance",number(key.owner)},{"slot",number(key.index)},{"source_slot",slot.source>=0?number(slot.source):"null"},
        {"input",quote(slot.source==-2?"empty":slot.source==-1?"operation":"slot")},{"writer_thread",quote(slot.writer?"worker":"main")},
        {"writer_pool",number(slot.writer)},{"target",slot.value.group?number(slot.value.group->instance):"null"},
        {"declaration",Diagnostics::location(clang_getCursorLocation(e.declaration))},{"write",Diagnostics::location(slot.write)}});
}

void PathState::cache_event(const CacheKey& key,const CacheSlot& slot,const std::string& action) {
    using namespace json_output;
    cache_state.cache_events.push_back(obj({{"action",quote(action)},{"probe_line",number(spd_state.protocol_line)},{"cache",cache_info(key,slot)}}));
}

void PathState::cache_store(CacheSite site,const OwnerGroup& pool,Value rhs,CacheDeltas* deltas,
                 const std::string* actual_key) {
    auto it=cache_state.cache_effects.find(site);
    if (it==cache_state.cache_effects.end()) return;
    const auto& e=it->second;
    size_t thread=(site==CacheSite::Dispatch || site==CacheSite::Sink || site==CacheSite::BackendFlush)?pool.instance:0;
    size_t owner=e.storage==CacheStorage::Member?pool.instance:e.storage==CacheStorage::ThreadLocal?thread:0;
    auto assign=[&](const CacheTransfer& op) {
        if (op.guard) {
            using namespace json_output;
            if (!actual_key) throw std::runtime_error("missing key at guarded cache transfer");
            bool take=(*actual_key==op.guard->literal)==op.guard->equal;
            cache_state.cache_decisions.push_back(obj({{"key",quote(*actual_key)},{"equals",quote(op.guard->literal)},
                {"equal_test",op.guard->equal?"true":"false"},{"taken",take?"true":"false"},
                {"guard",Diagnostics::location(op.guard->location)},{"write",Diagnostics::location(op.write)}}));
            if (!take) return;
        }
        Value value=rhs;
        if (op.source>=0) {
            auto previous=cache_state.cache_slots.find({site,owner,static_cast<unsigned>(op.source)});
            value=previous==cache_state.cache_slots.end()?Value{}:previous->second.value;
        } else if (op.source==-2) value={};
        CacheKey key{site,owner,op.destination};
        auto [slot,inserted]=cache_state.cache_slots.try_emplace(key,CacheSlot{});
        auto& current=slot->second;
        if (inserted) current.initialized=++cache_state.cache_sequence;
        else {
            cache_event(key,current,"overwrite");
            if (deltas && e.strong && current.value.group) deltas->push_back({*current.value.group,-1});
        }
        current.writer=thread;
        current.write=op.write;
        current.source=op.source;
        current.value=value;
        if (e.storage==CacheStorage::Member) write({0,pool,e.declaration},value,e.declaration);
        if (deltas && e.strong && value.group) deltas->push_back({*value.group,1});
        cache_event(key,current,"store");
    };
    if (e.transfers.empty()) assign({0,-1,e.assignment});
    else for (const auto& op:e.transfers) assign(op);
}

std::vector<PathState::CacheKey> PathState::cache_teardown_order(CacheStorage storage,size_t owner) const {
    std::vector<CacheKey> keys;
    for (const auto& [key,slot]:cache_state.cache_slots)
        if (cache_state.cache_effects.at(key.site).storage==storage && key.owner==owner) keys.push_back(key);
    // An array is one static declaration. Its elements destruct in reverse subscript order.
    auto rank=[&](CacheKey k) {
        auto first=cache_state.cache_slots.lower_bound({k.site,k.owner,0});
        return std::make_pair(first->second.initialized,k.index);
    };
    std::sort(keys.begin(),keys.end(),[&](auto a,auto b){return rank(a)>rank(b);});
    return keys;
}

Value PathState::clear_cache(const CacheKey& key,const char* event) {
    auto slot=cache_state.cache_slots.at(key);
    cache_event(key,slot,event);
    cache_state.cache_slots.erase(key);
    return cache_state.cache_effects.at(key.site).strong?slot.value:Value{};
}

std::set<OwnerGroup> PathState::persistent_roots() const {
    auto roots=outer_roots;
    callback_roots(roots);
    for (const auto& item:containers) item.second.retain(roots);
    for (const auto& [key,slot]:cache_state.cache_slots) {
        const auto& effect=cache_state.cache_effects.at(key.site);
        if (effect.storage!=CacheStorage::Member && effect.strong && slot.value.group) roots.insert(*slot.value.group);
    }
    return roots;
}

std::vector<std::string> PathState::cache_paths(Value watched,Cursor& cause) {
    using namespace json_output;
    std::vector<std::string> paths;
    if (!watched.group) return paths;
    for (const auto& [key,slot]:cache_state.cache_slots) {
        const auto& e=cache_state.cache_effects.at(key.site);
        if (!e.strong || !slot.value.group) continue;
        std::deque<std::pair<OwnerGroup,std::vector<std::string>>> todo{{*slot.value.group,{}}};
        std::set<OwnerGroup> visited;
        while (!todo.empty()) {
            auto [at,edges]=std::move(todo.front()); todo.pop_front();
            if (!visited.insert(at).second) continue;
            if (at.instance==watched.group->instance) {
                if (spd_state.spdlog_protocol) cache_holders.insert(field_id(e.declaration));
                paths.push_back(obj({{"cache",cache_info(key,slot)},{"strong_path",array(edges)}}));
                if (clang_Cursor_isNull(cause)) cause=e.declaration;
                break;
            }
            for (const auto& [field,arcs]:graph.at(at)) for (const auto& arc:arcs) {
                auto next=edges;
                next.push_back(obj({{"from",number(at.instance)},{"field",quote(arc.field)},{"to",number(arc.target.instance)}}));
                todo.emplace_back(arc.target,std::move(next));
            }
        }
    }
    return paths;
}

void PathState::check_observer(const std::string& metric,bool satisfied,Cursor site,Value watched,Cursor fallback) {
    using namespace json_output;
    spd_state.protocol_metrics[metric]=satisfied;
    if (!satisfied && spd_state.spdlog_protocol && !clang_Cursor_isNull(fallback) &&
        ((metric=="pool_expired_at_release" && pointer_kind(fallback)=="shared_ptr") ||
         (metric=="queued_logger_alive" && pointer_kind(fallback)=="weak_ptr")))
        protocol_obligations.insert(field_id(fallback));
    Cursor cause=clang_getNullCursor();
    auto paths=!satisfied && watched.group && graph.count(*watched.group)?cache_paths(watched,cause):std::vector<std::string>{};
    if (clang_Cursor_isNull(cause)) cause=fallback;
    const bool named=!clang_Cursor_isNull(cause);
    spd_state.protocol_checks.push_back(obj({{"contract",quote(metric)},{"line",number(position(site,true))},
        {"object_instance",watched.group?number(watched.group->instance):"null"},
        {"field",named?quote(name(cause)):"null"},{"field_kind",named?quote(pointer_kind(cause)):"null"},
        {"declaration",named?Diagnostics::location(clang_getCursorLocation(cause)):"null"},
        {"cache_paths",array(paths)},{"verdict",quote(satisfied?"satisfied":"violated")}}));
}

void PathState::visit_expiry(Cursor node,const std::string& requested,bool invert) {
    if (node.kind==CXCursor_CallExpr && std_call(node,"expired")) {
        auto receiver=expression_call(method_base(node));
        auto decl=clang_getCursorReferenced(receiver);
        const auto metric=!requested.empty()?requested:name(decl)=="sink_probe"?"sink_released":
                          name(decl)=="pending_logger"?"queued_logger_expired_final":"";
        if (metric.empty()) return;
        auto value=weak_handles.at(position(decl));
        bool expired=!value.group || !graph.count(*value.group);
        Cursor field=metric=="pool_expired_at_release"?spd_state.logger_pool_field:
            metric=="queued_logger_alive"?spd_state.message_worker:clang_getNullCursor();
        check_observer(metric,invert?!expired:expired,node,value,field);
        return;
    }
    for (auto child:children(node)) visit_expiry(child,requested,invert);
}

std::string PathState::protocol_result(unsigned exit_line) {
    spd_state.protocol_line=exit_line;
    auto before=live_count();
    for (auto storage:{CacheStorage::ThreadLocal,CacheStorage::Static}) {
        for (auto key:cache_teardown_order(storage,0)) {
            clear_cache(key,storage==CacheStorage::Static?"static_destruction":"main_thread_exit");
            release();
        }
    }
    using namespace json_output;
    if (bt_state.bt_impl) return obj({{"scope",quote("reviewed_blackboard_release")},{"implementation",quote(bt_state.bt_impl->file)},
        {"return_value",bt_state.board_return?std::to_string(*bt_state.board_return):"null"},{"contracts",array(spd_state.protocol_checks)},
        {"input",input_model()},{"cache_decisions",array(cache_state.cache_decisions)},
        {"aliases",array(bt_state.board_aliases)},{"cache_events",array(cache_state.cache_events)},{"live_after_entry_locals",number(before)},
        {"live_after_termination",number(live_count())}});
    std::vector<std::pair<std::string,std::string>> metrics;
    for (const char* key:{"pool_expired_at_release","worker_stopped_at_release","accepted","late","shutdown_errors",
                          "queued_logger_alive","queued_delivered","released_after_drain","queued_logger_expired_final","sink_released"}) {
        auto it=spd_state.protocol_metrics.find(std::string(key)=="queued_delivered" ? "queued" : key);
        metrics.push_back({key,number(it==spd_state.protocol_metrics.end()?0:it->second)});
    }
    return obj({{"scope",quote("reviewed_single_worker_fifo")},
        {"flush_tail",quote("worker-local flush handle released before caller continues")},
        {"cache_events",array(cache_state.cache_events)},{"live_after_main_locals",number(before)},{"live_after_termination",number(live_count())},
        {"metrics",obj(metrics)},{"contracts",array(spd_state.protocol_checks)},{"events",array(spd_state.protocol_events)}});
}
