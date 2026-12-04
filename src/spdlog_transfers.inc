// Member transfers for the checked fenced schedule. Protocol-only state is
// local to the path; this schedule has no modeled user procedure calls.
bool spdlog_protocol=false;
bool headers_checked=false;
std::set<OwnerGroup> pools;
std::map<OwnerGroup,std::string> message_labels;
std::vector<std::string> protocol_events,protocol_checks;
std::map<std::string,unsigned> protocol_metrics;
Cursor logger_pool_field=clang_getNullCursor();
Cursor message_worker=clang_getNullCursor();
unsigned protocol_line=0;

void protocol_event(const OwnerGroup& pool,const std::string& action,const std::string& detail="") {
    using namespace json_output;
    protocol_events.push_back(obj({{"pool",number(pool.instance)},{"event",quote(action)},
        {"line",number(protocol_line)},{"detail",quote(detail)}}));
}

#include "spdlog_cache_state.inc"

std::set<OwnerGroup> gated_pools;

static Cursor named_member(Cursor record,const std::string& label) {
    for (auto child:children(record)) if (name(child)==label) return child;
    throw std::runtime_error("unavailable spdlog declaration: "+label);
}

void protocol_edge(const OwnerGroup& owner,const std::string& slot,const Value& value,Cursor site) {
    auto& edges=graph.at(owner)[slot];
    edges.clear();
    if (value.group) edges.push_back({*value.group,slot,position(site,true),call_lines,clang_getNullCursor(),
                                      clang_getCursorLocation(site),value.stored});
}

std::optional<Value> spdlog_allocation(Cursor call,const Slots& bindings,const Context& ctx) {
    auto record=record_for(allocated_type(call));
    auto type=qualified_decl(record);
    if (type=="spdlog::details::thread_pool") {
        if (!headers_checked) {
            cache_effects=validate_spdlog_schedule(entry_function,0);
            headers_checked=true;
        }
        auto obj=allocate({position(call),ctx});
        pools.insert(obj);
        protocol_event(obj,"worker_started");
        auto alias=named_member(record,"item_type");
        auto message=record_for(clang_getTypedefDeclUnderlyingType(alias));
        message_worker=named_member(message,"worker_ptr");
        if (clang_Cursor_getNumArguments(call)==3) gated_pools.insert(obj);
        else {
            // The reviewed shutdown lambda captures the shared atomic by value.
            auto callback=clang_Cursor_getArgument(call,3);
            bool captured=false;
            auto visit=[&](auto& self,Cursor node)->void {
                auto decl=clang_getCursorReferenced(node);
                if (decl.kind==CXCursor_VarDecl && pointer_kind(decl)=="shared_ptr") {
                    auto value=read(local_slot(position(decl)));
                    protocol_edge(obj,"on_thread_stop.capture",value,callback);
                    captured=true;
                }
                for (auto child:children(node)) self(self,child);
            };
            visit(visit,callback);
            if (!captured) throw std::runtime_error("unresolved shutdown callback capture");
        }
        return Value(obj);
    }
    if (type=="spdlog::async_logger") {
        auto sink=eval(clang_Cursor_getArgument(call,1),bindings,ctx);
        auto pool=eval(clang_Cursor_getArgument(call,2),bindings,ctx);
        auto obj=allocate({position(call),ctx});
        logger_pool_field=named_member(record,"thread_pool_");
        write({0,obj,logger_pool_field},pool,call);
        protocol_edge(obj,"logger.sinks",sink,call);
        return Value(obj);
    }
    return std::nullopt;
}

// A dequeued message keeps the worker_ptr field alive through dispatch. Its
// destruction then releases that field before dispatching the next message.
std::optional<OwnerGroup> drain_message(const OwnerGroup& pool,CacheDeltas* deltas=nullptr) {
    auto& fields=graph.at(pool);
    auto pending=fields.find("pending message");
    if (pending==fields.end()) return {};
    if (gated_pools.count(pool)) throw std::runtime_error("worker blocked before drain");
    const auto message=pending->second.at(0).target;
    auto worker=read({0,message,message_worker});
    bool live=worker.group && graph.count(*worker.group);
    const auto& label=message_labels.at(message);
    if (live) {
        cache_store(CacheSite::Dispatch,pool,worker,deltas);
        if (cache_effects.count(CacheSite::Sink)) {
            const auto& sinks=graph.at(*worker.group).at("logger.sinks");
            if (sinks.size()!=1) throw std::runtime_error("unreviewed sink list");
            cache_store(CacheSite::Sink,pool,Value(sinks.front().target),deltas);
        }
        ++protocol_metrics[label];
    }
    protocol_event(pool,live?"delivered":"expired_executor",label);
    pending->second.erase(pending->second.begin());
    if (pending->second.empty()) fields.erase(pending);
    return message;
}

bool spdlog_statement(Cursor stmt) {
    auto fn=clang_getCursorReferenced(stmt);
    if (stmt.kind!=CXCursor_CallExpr) return false;
    auto method=name(fn);
    if (in_std(fn) && method=="set_value") {
        if (gated_pools.size()!=1) throw std::runtime_error("unresolved worker gate");
        protocol_event(*gated_pools.begin(),"gate_opened");
        gated_pools.clear();
        return true;
    }
    // The reviewed reporting footer writes observations to stdout.
    if (in_std(fn) && method=="operator<<") { visit_expiry(stmt); return true; }
    auto klass=qualified_decl(clang_getCursorSemanticParent(fn));
    if (klass!="spdlog::logger" && klass!="spdlog::async_logger") return false;
    if (method!="info" && method!="flush" && method!="set_pattern" && method!="set_error_handler") return false;
    auto logger=subobject(expression_call(method_base(stmt)),locals).allocation;
    if (method=="set_pattern" || method=="set_error_handler") return true;
    Location slot{0,logger,logger_pool_field};
    auto observed=read(slot);
    auto pool=load_owner(slot,stmt);
    bool live=pool.group && graph.count(*pool.group);
    if (pointer_kind(logger_pool_field)=="weak_ptr" || weakened(slot)) {
        if (live) lock_temporaries.insert(*pool.group);
        if (observed.group) protocol_event(*observed.group,live?"pool_lock_acquired":"pool_lock_expired",method);
    }
    if (!live) {
        ++protocol_metrics["shutdown_errors"];
        return true;
    }
    if (method=="flush") {
        if (gated_pools.count(*pool.group)) throw std::runtime_error("flush before worker gate opens");
        cache_store(CacheSite::Flush,*pool.group,pool);
        release();
        while (drain_message(*pool.group)) release();
        if (cache_effects.count(CacheSite::BackendFlush)) {
            const auto& sinks=graph.at(logger).at("logger.sinks");
            if (sinks.size()!=1) throw std::runtime_error("unreviewed flush sink list");
            cache_store(CacheSite::BackendFlush,*pool.group,Value(sinks.front().target));
            release();
        }
        protocol_event(*pool.group,"flush_acknowledged");
    } else {
        cache_store(CacheSite::PostLog,*pool.group,Value(logger));
        auto& fifo=graph.at(*pool.group)["pending message"];
        if (fifo.size()>=8) throw std::runtime_error("blocking enqueue on full modeled pool");
        std::string label;
        auto visit=[&](auto& self,Cursor node)->void {
            if (node.kind==CXCursor_StringLiteral) label=name(node);
            for (auto child:children(node)) self(self,child);
        };
        visit(visit,clang_Cursor_getArgument(stmt,0));
        if (label.size()<2 || label.front()!='"' || label.back()!='"')
            throw std::runtime_error("unresolved log message literal");
        auto message=allocate({position(stmt),context});
        message_labels.emplace(message,label.substr(1,label.size()-2));
        Location executor{0,message,message_worker};
        write(executor,Value(logger),stmt);
        protocol_event(*pool.group,(pointer_kind(message_worker)=="shared_ptr" || strengthened(executor))?
                       "message_owns_executor":"message_observes_executor",message_labels.at(message));
        fifo.push_back({message,"pending message",position(stmt,true),call_lines,clang_getNullCursor(),
                        clang_getCursorLocation(stmt),Value(message).stored});
        protocol_event(*pool.group,"enqueued",label.substr(1,label.size()-2));
    }
    return true;
}
